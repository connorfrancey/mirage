// mirage_upscale: turns a texture dump (mirage-textures.json + images, from `mirage assets --dump-textures`) into an
// upscaled one that `mirage pack build` then encodes into a resource pack. Offline, never in the game.
//
//   mirage_upscale run <in dir> <out dir> [options]
//   mirage_upscale models <models dir>          (lists which model files are present)
//
// Diffuse textures go through a neural network (OpenCV dnn_superres, CPU); normal maps, masks, grayscale maps and UI
// textures are resized conventionally, each in the way that keeps what it stores (see upscale_core.h).

#include "upscale_core.h"
#include "util/glz_compat.h"

#include <opencv2/core/utils/logger.hpp>
#include <opencv2/imgcodecs.hpp>

#include <atomic>
#include <condition_variable>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;
namespace up = mirage::upscale;

namespace
{
	std::atomic<bool> g_cancel{false};

	std::string ReadText(const fs::path& file)
	{
		std::ifstream in(file, std::ios::binary);
		if (!in) throw std::runtime_error("can't read " + file.string());
		std::ostringstream ss;
		ss << in.rdbuf();
		return ss.str();
	}

	struct Job
	{
		std::string path;       // Object path (manifest "path"), or the file name without extension
		fs::path file;          // Relative to the input folder
		std::string compression, lodGroup;
		std::size_t entry = 0;  // Index into the manifest's textures, or npos
		long long w = 0, h = 0; // From the manifest (0 when unknown)
	};

	struct Args
	{
		fs::path in, out;
		up::Options opt;
		std::string filter;
		std::set<std::string> kinds;       // Empty = all
		std::string forceKind;
		int threads = 0;
		bool overwrite = false;
		fs::path report;
	};

	bool ParseKind(const std::string& s, up::Kind& k)
	{
		for (const auto c : {up::Kind::Diffuse, up::Kind::Normal, up::Kind::Grayscale, up::Kind::Mask, up::Kind::Ui})
			if (s == up::KindName(c)) { k = c; return true; }
		return false;
	}

	int Models(const fs::path& dir)
	{
		for (const char* m : {"edsr", "espcn", "fsrcnn", "lapsrn"}) {
			std::string have;
			for (int s : {2, 3, 4})
				if (fs::is_regular_file(dir / up::ModelFile(m, s))) have += " x" + std::to_string(s);
			std::printf("%-7s %s\n", m, have.empty() ? "(none)" : have.c_str());
		}
		return 0;
	}

	// Bounds the memory of the images being processed at once. The tool is 32-bit (2 GB of address space), and a 4096x4096
	// texture upscaled 4x needs hundreds of MB: jobs wait for room instead of failing to allocate. A job larger than the
	// whole budget runs alone.
	class MemoryGate
	{
	public:
		explicit MemoryGate(long long budget) : budget_(budget) {}
		void Acquire(long long bytes)
		{
			std::unique_lock lock(m_);
			cv_.wait(lock, [&] { return used_ == 0 || used_ + bytes <= budget_; });
			used_ += bytes;
		}
		void Release(long long bytes)
		{
			{
				std::lock_guard lock(m_);
				used_ -= bytes;
			}
			cv_.notify_all();
		}

	private:
		std::mutex m_;
		std::condition_variable cv_;
		long long budget_, used_ = 0;
	};

	int Run(const Args& a)
	{
		jc::json manifest;
		std::vector<Job> jobs;
		const fs::path manifestPath = a.in / "mirage-textures.json";
		if (fs::is_regular_file(manifestPath)) {
			std::string why;
			manifest = jc::parse(ReadText(manifestPath), why);
			if (!manifest.is_object()) throw std::runtime_error("bad mirage-textures.json: " + why);
			const auto& list = jc::member(manifest, "textures");
			if (list.is_array()) {
				const auto& arr = list.get_array();
				for (std::size_t i = 0; i < arr.size(); ++i)
					jobs.push_back({jc::as<std::string>(jc::member(arr[i], "path")),
									fs::path(jc::as<std::string>(jc::member(arr[i], "file"))),
									jc::as<std::string>(jc::member(arr[i], "compression")),
									jc::as<std::string>(jc::member(arr[i], "lod_group")), i,
									jc::as<long long>(jc::member(arr[i], "width")), jc::as<long long>(jc::member(arr[i], "height"))});
			}
		} else {
			for (const auto& e : fs::recursive_directory_iterator(a.in)) {
				const std::string ext = up::Lower(e.path().extension().string());
				if (e.is_regular_file() && (ext == ".png" || ext == ".tga" || ext == ".bmp" || ext == ".jpg"))
					jobs.push_back({e.path().stem().string(), fs::relative(e.path(), a.in), "", "", std::string::npos});
			}
		}
		const std::string filterLower = up::Lower(a.filter);
		std::erase_if(jobs, [&](const Job& j) { return !filterLower.empty() && up::Lower(j.path).find(filterLower) == std::string::npos; });
		if (jobs.empty()) throw std::runtime_error("no textures to process");

		const bool dnn = a.opt.backend == up::Backend::Dnn;
		if (dnn) {
			// Fail now, not once per texture
			up::DnnUpscaler probe(a.opt.modelsDir, a.opt.model, a.opt.scale);
		}
		const unsigned cap = sizeof(void*) == 4 ? 2u : 64u;   // More workers mostly add memory pressure on 32-bit
		unsigned workers = a.threads > 0 ? static_cast<unsigned>(a.threads)
										 : (dnn ? 1u : std::min(cap, std::max(1u, std::thread::hardware_concurrency())));
		workers = std::min<unsigned>(workers, static_cast<unsigned>(jobs.size()));
		fs::create_directories(a.out);

		struct Result
		{
			bool done = false, skipped = false;
			up::Kind kind = up::Kind::Diffuse;
			int w = 0, h = 0;
			up::Metrics m;
			std::string error;
		};
		std::vector<Result> results(jobs.size());
		std::atomic<std::size_t> next{0}, finished{0};
		std::mutex printMutex;
		MemoryGate gate(sizeof(void*) == 4 ? 450ll << 20 : 6ll << 30);
		up::Kind forced = up::Kind::Diffuse;
		const bool hasForced = !a.forceKind.empty() && ParseKind(a.forceKind, forced);
		const auto t0 = std::chrono::steady_clock::now();

		const auto worker = [&] {
			std::unique_ptr<up::DnnUpscaler> net;   // Each worker owns its network: inference is not thread safe
			for (;;) {
				const std::size_t i = next.fetch_add(1);
				if (i >= jobs.size() || g_cancel.load()) return;
				const Job& job = jobs[i];
				Result& r = results[i];
				// Source, decoded copy, output and a temporary: about 4 bytes per output pixel x channels x 3
				const long long cost = std::max<long long>(job.w, 256) * std::max<long long>(job.h, 256) * a.opt.scale *
									   a.opt.scale * 4 * 3;
				gate.Acquire(cost);
				struct Release { MemoryGate& g; long long n; ~Release() { g.Release(n); } } release{gate, cost};
				try {
					r.kind = hasForced ? forced : up::Classify(job.compression, job.lodGroup, job.path);
					if (!a.kinds.empty() && !a.kinds.contains(up::KindName(r.kind))) {
						r.skipped = true;
					} else {
						const fs::path outFile = (a.out / job.file).replace_extension(".png");
						cv::Mat src = cv::imread((a.in / job.file).string(), cv::IMREAD_UNCHANGED);
						if (src.empty()) throw std::runtime_error("can't decode " + (a.in / job.file).string());
						if (fs::exists(outFile) && !a.overwrite) {
							r.skipped = true;
						} else {
							if (dnn && r.kind == up::Kind::Diffuse && !net)
								net = std::make_unique<up::DnnUpscaler>(a.opt.modelsDir, a.opt.model, a.opt.scale);
							const cv::Mat out = up::Process(src, r.kind, a.opt, net.get(), &g_cancel);
							fs::create_directories(outFile.parent_path());
							if (!cv::imwrite(outFile.string(), out)) throw std::runtime_error("can't write " + outFile.string());
							r.w = out.cols;
							r.h = out.rows;
							// Only 8-bit with the same channel layout compares; 4 channels compare as written
							if (out.type() == src.type() && out.rows == src.rows * a.opt.scale) r.m = up::RoundTrip(src, out);
							r.done = true;
						}
					}
				} catch (const std::exception& ex) {
					r.error = ex.what();
				}
				const std::size_t n = finished.fetch_add(1) + 1;
				std::lock_guard lock(printMutex);
				if (!r.error.empty())
					std::printf("mirage_upscale: [%zu/%zu] FAILED %s: %s\n", n, jobs.size(), job.path.c_str(), r.error.c_str());
				else if (r.skipped)
					std::printf("mirage_upscale: [%zu/%zu] skipped %s (%s)\n", n, jobs.size(), job.path.c_str(), up::KindName(r.kind));
				else
					std::printf("mirage_upscale: [%zu/%zu] %s (%s) -> %dx%d  PSNR %.1f dB  SSIM %.3f\n", n, jobs.size(),
								job.path.c_str(), up::KindName(r.kind), r.w, r.h, r.m.psnr, r.m.ssim);
				std::fflush(stdout);
			}
		};
		std::vector<std::thread> pool;
		for (unsigned i = 0; i < workers; ++i) pool.emplace_back(worker);
		for (auto& t : pool) t.join();

		std::size_t done = 0, skipped = 0, failed = 0;
		for (const auto& r : results) {
			done += r.done;
			skipped += r.skipped;
			failed += !r.error.empty();
		}

		// The output manifest lists what is in the output folder: processed textures with their new size, and the ones
		// skipped because their image was already there (a resumed run).
		if (manifest.is_object()) {
			jc::json outList = jc::new_array();
			const auto& arr = jc::member(manifest, "textures").get_array();
			for (std::size_t i = 0; i < jobs.size(); ++i) {
				const Result& r = results[i];
				const Job& job = jobs[i];
				if (!r.error.empty() || (!r.done && !fs::exists((a.out / job.file).replace_extension(".png")))) continue;
				jc::json e = arr[job.entry];
				auto& o = e.get_object();
				o["file"] = (fs::path(job.file).replace_extension(".png")).generic_string();
				if (r.done) {
					o["width"] = static_cast<std::int64_t>(r.w);
					o["height"] = static_cast<std::int64_t>(r.h);
				}
				jc::push(outList, std::move(e));
			}
			manifest.get_object()["textures"] = std::move(outList);
			manifest.get_object()["format"] = std::string("png");
			std::ofstream(a.out / "mirage-textures.json", std::ios::binary) << jc::dump(manifest, true);
		}

		if (!a.report.empty()) {
			jc::json rep = jc::new_array();
			for (std::size_t i = 0; i < jobs.size(); ++i) {
				jc::json e = jc::new_object();
				auto& o = e.get_object();
				o["path"] = jobs[i].path;
				o["kind"] = std::string(up::KindName(results[i].kind));
				o["status"] = std::string(!results[i].error.empty() ? "failed" : results[i].skipped ? "skipped" : "done");
				if (!results[i].error.empty()) o["error"] = results[i].error;
				if (results[i].done) {
					o["width"] = static_cast<std::int64_t>(results[i].w);
					o["height"] = static_cast<std::int64_t>(results[i].h);
					o["psnr"] = results[i].m.psnr;
					o["ssim"] = results[i].m.ssim;
					o["mse"] = results[i].m.mse;
					o["mae"] = results[i].m.mae;
				}
				jc::push(rep, std::move(e));
			}
			std::ofstream(a.report, std::ios::binary) << jc::dump(rep, true);
		}

		const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		std::printf("mirage_upscale: %zu upscaled, %zu skipped, %zu failed in %.1fs%s (output: %s)\n", done, skipped, failed, secs,
					g_cancel.load() ? " (cancelled)" : "", a.out.string().c_str());
		return failed > 0 && done == 0 ? 1 : (g_cancel.load() ? 2 : 0);
	}

	void Usage()
	{
		std::fprintf(stderr,
					 "usage: mirage_upscale run <in dir> <out dir> [--scale 2|3|4] [--backend dnn|resize]\n"
					 "           [--model edsr|espcn|fsrcnn|lapsrn] [--models-dir <dir>]\n"
					 "           [--interp lanczos|cubic|linear|nearest] [--filter <substr>] [--only <kinds>] [--kind <kind>]\n"
					 "           [--threads <n>] [--sharpen <0..1>] [--denoise] [--tile <px>] [--overwrite] [--report <file>]\n"
					 "       mirage_upscale models <models dir>\n"
					 "kinds: diffuse, normal, grayscale, mask, ui (--only a,b limits which are processed)\n");
	}
} // namespace

int main(int argc, char** argv)
{
	cv::utils::logging::setLogLevel(cv::utils::logging::LOG_LEVEL_ERROR);   // No plugin-probing chatter
	std::signal(SIGINT, [](int) { g_cancel = true; });
	try {
		const std::string mode = argc > 1 ? argv[1] : "";
		if (mode == "models" && argc == 3) return Models(argv[2]);
		if (mode != "run" || argc < 4) { Usage(); return 2; }
		Args a;
		a.in = argv[2];
		a.out = argv[3];
		a.opt.modelsDir = fs::path(argv[0]).parent_path() / "models";
		for (int i = 4; i < argc; ++i) {
			const std::string arg = argv[i];
			const auto value = [&]() -> std::string {
				if (i + 1 >= argc) throw std::runtime_error("missing value for " + arg);
				return argv[++i];
			};
			if (arg == "--scale") a.opt.scale = std::stoi(value());
			else if (arg == "--backend") {
				const std::string v = value();
				if (v == "dnn") a.opt.backend = up::Backend::Dnn;
				else if (v == "resize") a.opt.backend = up::Backend::Resize;
				else throw std::runtime_error("unknown backend " + v);
			} else if (arg == "--model") a.opt.model = up::Lower(value());
			else if (arg == "--models-dir") a.opt.modelsDir = value();
			else if (arg == "--interp") {
				bool ok = false;
				a.opt.interp = up::InterpFromName(value(), ok);
				if (!ok) throw std::runtime_error("unknown interpolation");
			} else if (arg == "--filter") a.filter = value();
			else if (arg == "--only") {
				std::stringstream ss(value());
				for (std::string k; std::getline(ss, k, ',');) a.kinds.insert(up::Lower(k));
			} else if (arg == "--kind") a.forceKind = up::Lower(value());
			else if (arg == "--threads") a.threads = std::stoi(value());
			else if (arg == "--sharpen") a.opt.sharpen = std::stof(value());
			else if (arg == "--tile") a.opt.tile = std::max(16, std::stoi(value()));
			else if (arg == "--denoise") a.opt.denoise = true;
			else if (arg == "--overwrite") a.overwrite = true;
			else if (arg == "--report") a.report = value();
			else throw std::runtime_error("unknown option " + arg);
		}
		if (a.opt.scale < 2 || a.opt.scale > 4) throw std::runtime_error("--scale must be 2, 3 or 4");
		if (!fs::is_directory(a.in)) throw std::runtime_error("input folder not found: " + a.in.string());
		return Run(a);
	} catch (const std::exception& ex) {
		std::fprintf(stderr, "mirage_upscale: %s\n", ex.what());
		return 1;
	}
}
