#pragma once
/** @file
 * @brief Texture upscaling for mirage_upscale: classification, conventional and AI (OpenCV dnn_superres) resizing, and
 * the quality metrics that show what an upscale changed. Header only; no game or UnrealLib dependency.
 *
 * Kinds are processed differently on purpose: a normal map is a field of vectors, not a photograph, so it is resized and
 * its vectors renormalized; masks keep hard edges; only diffuse-like images go through the neural network.
 */

#include <opencv2/core.hpp>
#include <opencv2/dnn_superres.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/photo.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace mirage::upscale
{
	enum class Kind { Diffuse, Normal, Grayscale, Mask, Ui };
	enum class Backend { Resize, Dnn };

	inline const char* KindName(Kind k)
	{
		switch (k) {
			case Kind::Diffuse: return "diffuse";
			case Kind::Normal: return "normal";
			case Kind::Grayscale: return "grayscale";
			case Kind::Mask: return "mask";
			case Kind::Ui: return "ui";
		}
		return "diffuse";
	}

	inline std::string Lower(std::string s)
	{
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}

	inline bool Contains(std::string_view hay, std::string_view needle) { return hay.find(needle) != std::string_view::npos; }

	/** What an image probably is. The engine's own settings (the dump manifest's compression and LOD group) decide when
	 * present; the name is only a fallback. A wrong guess is overridden with the tool's --kind option. */
	inline Kind Classify(std::string_view compression, std::string_view lodGroup, std::string_view path)
	{
		const std::string c = Lower(std::string(compression)), g = Lower(std::string(lodGroup)), n = Lower(std::string(path));
		if (Contains(c, "normalmap")) return Kind::Normal;
		if (Contains(g, "ui")) return Kind::Ui;
		if (Contains(c, "masks") || Contains(c, "alpha")) return Kind::Mask;
		if (Contains(c, "grayscale") || Contains(c, "displacement")) return Kind::Grayscale;
		if (Contains(g, "lightmap") || Contains(g, "shadowmap")) return Kind::Grayscale;
		if (Contains(g, "normalmap")) return Kind::Normal;
		if (Contains(g, "specular")) return Kind::Grayscale;
		const auto tail = [&](std::string_view suffix) { return n.size() >= suffix.size() && n.compare(n.size() - suffix.size(), suffix.size(), suffix) == 0; };
		if (tail("_n") || tail("_nm") || tail("_normal") || Contains(n, "_normal")) return Kind::Normal;
		if (tail("_m") || tail("_mask") || Contains(n, "_mask")) return Kind::Mask;
		if (tail("_s") || tail("_spec") || tail("_r") || tail("_ao") || tail("_h")) return Kind::Grayscale;
		return Kind::Diffuse;
	}

	struct Options
	{
		int scale = 2;
		Backend backend = Backend::Dnn;
		std::string model = "espcn";            // edsr, espcn, fsrcnn, lapsrn
		std::filesystem::path modelsDir;
		int interp = cv::INTER_LANCZOS4;        // Conventional resize, and the alpha channel's
		int tile = 128;                         // DNN input tile (pixels): bounds memory on large textures
		int tilePad = 8;                        // Context around a tile, cut off again after upscaling
		float sharpen = 0.0f;                   // Unsharp amount after upscaling (0 = off)
		bool denoise = false;                   // Light non-local-means denoise before upscaling (diffuse)
	};

	inline int InterpFromName(std::string name, bool& ok)
	{
		name = Lower(std::move(name));
		ok = true;
		if (name == "nearest") return cv::INTER_NEAREST;
		if (name == "linear") return cv::INTER_LINEAR;
		if (name == "cubic") return cv::INTER_CUBIC;
		if (name == "lanczos") return cv::INTER_LANCZOS4;
		ok = false;
		return cv::INTER_LANCZOS4;
	}

	/** Conventional resize by an integer factor. */
	inline cv::Mat Resize(const cv::Mat& src, int scale, int interp)
	{
		cv::Mat out;
		cv::resize(src, out, cv::Size(src.cols * scale, src.rows * scale), 0, 0, interp);
		return out;
	}

	/** Brings every vector of a normal map back to length 1 after resizing blurred them. The three colour channels are
	 * the vector, in whatever order the file keeps them (normalising is order independent). 8-bit in, 8-bit out. */
	inline void RenormalizeNormals(cv::Mat& bgr)
	{
		if (bgr.type() != CV_8UC3) throw std::runtime_error("a normal map needs 3 8-bit channels");
		for (int y = 0; y < bgr.rows; ++y) {
			auto* row = bgr.ptr<cv::Vec3b>(y);
			for (int x = 0; x < bgr.cols; ++x) {
				float v[3];
				for (int i = 0; i < 3; ++i) v[i] = row[x][i] / 127.5f - 1.0f;
				const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
				if (len < 0.02f) { row[x] = cv::Vec3b(255, 128, 128); continue; }  // Under ~2 levels: no direction, so flat (facing out)
				for (int i = 0; i < 3; ++i)
					row[x][i] = cv::saturate_cast<uchar>((v[i] / len * 0.5f + 0.5f) * 255.0f + 0.5f);
			}
		}
	}

	/** Mean vector length error of a normal map (0 = every vector has length 1), for validating output. */
	inline double NormalLengthError(const cv::Mat& bgr)
	{
		double sum = 0;
		for (int y = 0; y < bgr.rows; ++y) {
			const auto* row = bgr.ptr<cv::Vec3b>(y);
			for (int x = 0; x < bgr.cols; ++x) {
				float l = 0;
				for (int i = 0; i < 3; ++i) { const float v = row[x][i] / 127.5f - 1.0f; l += v * v; }
				sum += std::abs(std::sqrt(l) - 1.0f);
			}
		}
		return sum / (static_cast<double>(bgr.rows) * bgr.cols);
	}

	inline std::string ModelFile(const std::string& model, int scale)
	{
		std::string upper = model;
		std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
		return upper + "_x" + std::to_string(scale) + ".pb";
	}

	/** One neural network, loaded once and reused for every texture. Scales a 3-channel 8-bit image in tiles. The model
	 * files are <MODEL>_x2.pb, _x3.pb, _x4.pb in a folder. */
	class DnnUpscaler
	{
	public:
		DnnUpscaler(const std::filesystem::path& dir, const std::string& model, int scale) : model_(Lower(model))
		{
			int step = scale;
			if (!Exists(dir, model_, step)) {
				// A 4x request with only a 2x model runs the network twice
				if (scale == 4 && Exists(dir, model_, 2)) step = 2;
				else throw std::runtime_error("model file not found: " + (dir / ModelFile(model_, scale)).string() +
											  " (see `mirage pack models`)");
			}
			step_ = step;
			passes_ = scale / step;
			sr_.readModel((dir / ModelFile(model_, step)).string());
			sr_.setModel(model_, step);
			sr_.setPreferableBackend(cv::dnn::DNN_BACKEND_OPENCV);
			sr_.setPreferableTarget(cv::dnn::DNN_TARGET_CPU);
		}

		/** Scale `bgr` (CV_8UC3). `cancel` is checked between tiles. */
		cv::Mat Upscale(const cv::Mat& bgr, int tile, int pad, const std::atomic<bool>* cancel = nullptr)
		{
			cv::Mat cur = bgr;
			for (int pass = 0; pass < passes_; ++pass) cur = OnePass(cur, tile, pad, cancel);
			return cur;
		}

	private:
		static bool Exists(const std::filesystem::path& dir, const std::string& model, int scale)
		{
			return std::filesystem::is_regular_file(dir / ModelFile(model, scale));
		}

		cv::Mat OnePass(const cv::Mat& src, int tile, int pad, const std::atomic<bool>* cancel)
		{
			const int s = step_;
			cv::Mat out(src.rows * s, src.cols * s, CV_8UC3);
			for (int y0 = 0; y0 < src.rows; y0 += tile) {
				for (int x0 = 0; x0 < src.cols; x0 += tile) {
					if (cancel && cancel->load()) throw std::runtime_error("cancelled");
					const int x1 = std::min(x0 + tile, src.cols), y1 = std::min(y0 + tile, src.rows);
					const int px0 = std::max(x0 - pad, 0), py0 = std::max(y0 - pad, 0);
					const int px1 = std::min(x1 + pad, src.cols), py1 = std::min(y1 + pad, src.rows);
					cv::Mat up;
					sr_.upsample(src(cv::Rect(px0, py0, px1 - px0, py1 - py0)).clone(), up);
					up(cv::Rect((x0 - px0) * s, (y0 - py0) * s, (x1 - x0) * s, (y1 - y0) * s))
						.copyTo(out(cv::Rect(x0 * s, y0 * s, (x1 - x0) * s, (y1 - y0) * s)));
				}
			}
			return out;
		}

		cv::dnn_superres::DnnSuperResImpl sr_;
		std::string model_;
		int step_ = 2;
		int passes_ = 1;
	};

	inline void Sharpen(cv::Mat& img, float amount)
	{
		if (amount <= 0.0f) return;
		cv::Mat blur;
		cv::GaussianBlur(img, blur, cv::Size(0, 0), 1.0);
		cv::addWeighted(img, 1.0 + amount, blur, -amount, 0, img);
	}

	/** Upscale one decoded image (as cv::imread with IMREAD_UNCHANGED gives it: 1, 3 or 4 8-bit channels) by
	 * options.scale. Alpha is kept and resized by conventional means. `dnn` is only used for diffuse images with
	 * Backend::Dnn and may be null otherwise. */
	inline cv::Mat Process(const cv::Mat& src, Kind kind, const Options& opt, DnnUpscaler* dnn,
						   const std::atomic<bool>* cancel = nullptr)
	{
		if (src.empty()) throw std::runtime_error("empty image");
		if (src.depth() != CV_8U) throw std::runtime_error("only 8-bit images are supported");
		if (src.channels() != 1 && src.channels() != 3 && src.channels() != 4)
			throw std::runtime_error("unsupported channel count " + std::to_string(src.channels()));

		cv::Mat alpha, color = src;
		if (src.channels() == 4) {
			std::vector<cv::Mat> ch;
			cv::split(src, ch);
			alpha = ch[3];
			ch.pop_back();
			cv::merge(ch, color);
		}

		const int interp = kind == Kind::Mask ? cv::INTER_NEAREST : kind == Kind::Normal ? cv::INTER_CUBIC : opt.interp;
		cv::Mat up;
		const bool useDnn = opt.backend == Backend::Dnn && kind == Kind::Diffuse && color.channels() == 3 && dnn;
		if (useDnn) {
			cv::Mat in = color;
			if (opt.denoise) cv::fastNlMeansDenoisingColored(in, in, 3, 3, 7, 21);
			up = dnn->Upscale(in, opt.tile, opt.tilePad, cancel);
		} else {
			up = Resize(color, opt.scale, interp);
		}
		if (kind == Kind::Normal && up.channels() == 3) RenormalizeNormals(up);
		if (kind == Kind::Diffuse || kind == Kind::Ui) Sharpen(up, opt.sharpen);

		if (alpha.empty()) return up;
		const cv::Mat a = Resize(alpha, opt.scale, kind == Kind::Mask ? cv::INTER_NEAREST : cv::INTER_CUBIC);
		std::vector<cv::Mat> ch;
		cv::split(up, ch);
		if (ch.size() == 1) ch.assign(3, ch[0]);
		ch.push_back(a);
		cv::Mat merged;
		cv::merge(ch, merged);
		return merged;
	}

	// ---- Quality metrics (original vs processed). Both images must have the same size and type. -------------------

	struct Metrics
	{
		double mse = 0, mae = 0, psnr = 0, ssim = 0;
	};

	inline double Ssim(const cv::Mat& a8, const cv::Mat& b8)
	{
		cv::Mat a, b;
		a8.convertTo(a, CV_32F);
		b8.convertTo(b, CV_32F);
		const double c1 = 6.5025, c2 = 58.5225;  // (0.01*255)^2, (0.03*255)^2
		const cv::Size k(11, 11);
		cv::Mat mu1, mu2, s11, s22, s12;
		cv::GaussianBlur(a, mu1, k, 1.5);
		cv::GaussianBlur(b, mu2, k, 1.5);
		cv::GaussianBlur(a.mul(a), s11, k, 1.5);
		cv::GaussianBlur(b.mul(b), s22, k, 1.5);
		cv::GaussianBlur(a.mul(b), s12, k, 1.5);
		const cv::Mat mu1sq = mu1.mul(mu1), mu2sq = mu2.mul(mu2), mu12 = mu1.mul(mu2);
		s11 -= mu1sq;
		s22 -= mu2sq;
		s12 -= mu12;
		const cv::Mat num = (2 * mu12 + c1).mul(2 * s12 + c2);
		const cv::Mat den = (mu1sq + mu2sq + c1).mul(s11 + s22 + c2);
		cv::Mat map;
		cv::divide(num, den, map);
		const cv::Scalar m = cv::mean(map);
		double sum = 0;
		for (int i = 0; i < map.channels(); ++i) sum += m[i];
		return sum / map.channels();
	}

	inline Metrics Compare(const cv::Mat& a, const cv::Mat& b)
	{
		if (a.size() != b.size() || a.type() != b.type()) throw std::runtime_error("images differ in size or type");
		Metrics m;
		cv::Mat diff;
		cv::absdiff(a, b, diff);
		diff.convertTo(diff, CV_32F);
		const cv::Scalar mae = cv::mean(diff);
		const cv::Scalar mse = cv::mean(diff.mul(diff));
		for (int i = 0; i < a.channels(); ++i) { m.mae += mae[i]; m.mse += mse[i]; }
		m.mae /= a.channels();
		m.mse /= a.channels();
		m.psnr = m.mse <= 1e-12 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / m.mse);
		m.ssim = Ssim(a, b);
		return m;
	}

	/** How much an upscale changed the picture: the result shrunk back to the original size against the original.
	 * High PSNR/SSIM means it kept the content; a low one flags artifacts or an over-processed texture. */
	inline Metrics RoundTrip(const cv::Mat& original, const cv::Mat& upscaled)
	{
		cv::Mat back;
		cv::resize(upscaled, back, original.size(), 0, 0, cv::INTER_AREA);
		return Compare(original, back);
	}
} // namespace mirage::upscale
