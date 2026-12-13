#include "tas/render_capture.h"
#include "tas/engine.h"
#include "tas/mtas_demo.h"
#include "tas/sync.h"

#include "game/game.h"
#include "game/player_state.h"
#include "hooks.h"
#include "paths.h"
#include "unload.h"
#include "util/glz_compat.h"

#include "sdk/SDK.hpp"
#include <Windows.h>
#include <d3d9.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifndef MIRAGE_USE_FFMPEG
#define MIRAGE_USE_FFMPEG 1
#endif
#ifndef MIRAGE_FFMPEG_PATH
#define MIRAGE_FFMPEG_PATH ""
#endif

namespace tas::render
{
    namespace
    {
        std::string ResolveFfmpegExecutable(const std::string &requested)
        {
            if (!requested.empty() && requested != "ffmpeg" && requested != "ffmpeg.exe")
                return requested;
            const std::string configured = MIRAGE_FFMPEG_PATH;
            if (!configured.empty()) return configured;
            return requested.empty() ? std::string("ffmpeg") : requested;
        }

        using jc::json;

        struct GraphicsConfig
        {
            std::string preset = "high"; // keep, low, medium, high, ultra
            float fov = 0.f;             // 0 = keep
            unsigned msaa = 0;           // 0, 2, 4, 8
            bool hud = true;
            int postProcess = -1;        // -1 = preset/keep, 0 = off, 1 = on
            int bloom = -1;
            int motionBlur = -1;
            int shadows = -1;
            int fog = -1;
            int decals = -1;
            int particles = -1;
            float gamma = 0.f;           // 0 = keep
            int screenPercentage = 0;    // 0 = keep
            std::vector<std::string> execCommands;
        };

        struct CheckpointBinding
        {
            int slot = 0;
            std::string saveKey; // lower-case UE3 key name (e.g. "f5")
            std::string loadKey; // lower-case UE3 key name (e.g. "f6")
            int saveVk = 0;
            int loadVk = 0;
        };

        struct RenderJob
        {
            std::string demoPath;
            std::string outputPath;
            unsigned width = 1920;
            unsigned height = 1080;
            double fps = 60.0;
            std::string fpsMode = "cfr"; // cfr, blend, interpolate, native
            std::string ffmpeg = "ffmpeg";
            std::string codec = "libx264";
            int crf = 16;
            std::string preset = "medium";
            std::string pixFmt = "yuv420p";
            std::vector<std::string> extraArgs;
            GraphicsConfig graphics;
            std::vector<CheckpointBinding> checkpoints;
            bool checkpointPassthrough = false;
            bool headless = true;
            bool deterministic = true;
            bool quit = true;
            std::size_t startFrame = 0;
            std::size_t endFrame = 0; // 0 = full demo
        };

        bool g_requested = false;
        RenderJob g_job;
        ULONGLONG g_startedAt = 0;

        // ---- Playback & capture shared state ------------------------------------------------------------------------
        Demo g_demo;
        std::atomic<bool> g_playing{false};
        std::atomic<bool> g_playbackDone{false};
        std::atomic<bool> g_captureArmed{false};
        std::atomic<bool> g_captureWanted{false};
        std::atomic<bool> g_captureError{false};
        std::atomic<std::size_t> g_simFrame{0};
        std::atomic<std::size_t> g_capturedFrames{0};
        std::atomic<unsigned> g_bbWidth{0};
        std::atomic<unsigned> g_bbHeight{0};
        std::atomic<int> g_loadsFinished{0};
        std::atomic<std::uint32_t> g_runSyncHash{2166136261u};
        std::atomic<std::uint32_t> g_syncSampledFrames{0};
        double g_simTime = 0.0;
        double g_simDtOverride = 0.0;
        std::unordered_map<int, json> g_checkpoints; // slot -> player_state::Capture() snapshot (game thread only)

        std::string LowerKey(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c)
            {
                return static_cast<char>(std::tolower(c));
            });
            return s;
        }

        // Checks if a recorded key event matches a configured checkpoint save/load binding.
        // Returns true if the event was handled (and should be consumed unless checkpointPassthrough is set).
        bool HandleCheckpointEvent(const DemoEvent &ev, std::size_t frameIdx)
        {
            if (ev.axis || g_job.checkpoints.empty()) return false;
            const bool isDown = (ev.event == 0 || ev.event == 3);
            const std::string keyLow = LowerKey(ev.key);

            for (const CheckpointBinding &b: g_job.checkpoints)
            {
                const bool matchSave = (!b.saveKey.empty() && keyLow == b.saveKey) || (b.saveVk > 0 && ev.vk == b.saveVk);
                const bool matchLoad = (!b.loadKey.empty() && keyLow == b.loadKey) || (b.loadVk > 0 && ev.vk == b.loadVk);
                if (!matchSave && !matchLoad) continue;

                if (isDown)
                {
                    if (matchSave)
                    {
                        json snap = player_state::Capture();
                        if (!snap.is_null())
                        {
                            g_checkpoints[b.slot] = std::move(snap);
                            spdlog::info("TAS render: frame {} saved checkpoint slot {}", frameIdx, b.slot);
                        } else
                        {
                            spdlog::warn("TAS render: frame {} failed to capture checkpoint slot {}", frameIdx, b.slot);
                        }
                    } else if (matchLoad)
                    {
                        auto it = g_checkpoints.find(b.slot);
                        if (it != g_checkpoints.end())
                        {
                            if (player_state::Apply(it->second))
                                spdlog::info("TAS render: frame {} teleported to checkpoint slot {}", frameIdx, b.slot);
                            else
                                spdlog::warn("TAS render: frame {} failed to apply checkpoint slot {}", frameIdx, b.slot);
                        } else
                        {
                            spdlog::warn("TAS render: frame {} load checkpoint slot {} ignored (no save yet)", frameIdx,
                                         b.slot);
                        }
                    }
                }
                return !g_job.checkpointPassthrough;
            }
            return false;
        }

        // Synchronizes each simulated frame with its corresponding EndScene capture so 1 sim frame == 1 captured frame.
        std::mutex g_syncMutex;
        std::condition_variable g_syncCv;
        bool g_frameCapturedSignal = false;

        // Bounded BGRA frame queue between render thread and FFmpeg pipe writer thread.
        // Dynamically caps frame count to <= 96 MB so 4K (33 MB/frame) never exhausts 32-bit x86 address space.
        constexpr std::size_t kMaxQueueMemoryBytes = 96u * 1024u * 1024u;
        constexpr std::size_t kMaxQueuedFramesHard = 8;
        std::size_t MaxQueuedFramesFor(std::size_t frameBytes)
        {
            if (frameBytes == 0) return 2;
            return std::clamp<std::size_t>(kMaxQueueMemoryBytes / frameBytes, 2, kMaxQueuedFramesHard);
        }
        struct CapturedFrame
        {
            unsigned width = 0;
            unsigned height = 0;
            std::vector<std::uint8_t> bgra;
        };
        std::mutex g_queueMutex;
        std::condition_variable g_queueCv;
        std::deque<CapturedFrame> g_queue;
        std::deque<std::vector<std::uint8_t>> g_pool;
        bool g_writerStop = false;
        std::string g_writerError;
        std::thread g_writerThread;

        // Double-buffered D3D9 capture surfaces (owned and released strictly on the render thread).
        // Frame N transfers into g_sysMem[g_sysSlot] while we read back frame N-1 from g_sysMem[1 - g_sysSlot],
        // eliminating per-frame GPU pipeline stalls.
        IDirect3DSurface9 *g_resolveRT = nullptr;
        IDirect3DSurface9 *g_sysMem[2] = {nullptr, nullptr};
        int g_sysSlot = 0;
        bool g_sysPending = false;
        unsigned g_surfW = 0, g_surfH = 0;
        D3DFORMAT g_surfFmt = D3DFMT_UNKNOWN;

        // FFmpeg child process handles.
        HANDLE g_ffmpegStdinWrite = nullptr;
        HANDLE g_ffmpegProcess = nullptr;
        HANDLE g_ffmpegLogFile = nullptr;

        std::filesystem::path ResultPath() { return paths::Dir() / "tas-render-result.json"; }
        std::filesystem::path FfmpegLogPath() { return paths::Dir() / "tas-render-ffmpeg.log"; }

        std::wstring Utf8ToWide(const std::string &s)
        {
            if (s.empty()) return {};
            const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
            if (n <= 0) return {};
            std::wstring out(static_cast<std::size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
            return out;
        }

        std::wstring QuoteArg(const std::wstring &arg)
        {
            if (arg.empty()) return L"\"\"";
            if (arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
            std::wstring out = L"\"";
            for (wchar_t c: arg)
            {
                if (c == L'"') out += L"\\\"";
                else out.push_back(c);
            }
            out += L"\"";
            return out;
        }

        void WriteResult(bool finished, bool ok, const std::string &stage, const std::string &error = {})
        {
            json root = jc::new_object();
            root["finished"] = finished;
            root["ok"] = ok;
            root["stage"] = stage;
            root["error"] = error;
            root["frame"] = static_cast<int>(g_simFrame.load(std::memory_order_relaxed));
            root["frames"] = static_cast<int>(g_demo.FrameCount());
            root["captured"] = static_cast<int>(g_capturedFrames.load(std::memory_order_relaxed));
            root["width"] = static_cast<int>(g_bbWidth.load(std::memory_order_relaxed));
            root["height"] = static_cast<int>(g_bbHeight.load(std::memory_order_relaxed));
            root["seconds"] = static_cast<double>(GetTickCount64() - g_startedAt) / 1000.0;
            root["output"] = g_job.outputPath;
            {
                char hashBuf[16];
                std::snprintf(hashBuf, sizeof hashBuf, "0x%08X", g_runSyncHash.load(std::memory_order_relaxed));
                root["syncHash"] = std::string(hashBuf);
                root["syncFrames"] = static_cast<int>(g_syncSampledFrames.load(std::memory_order_relaxed));
            }

            const auto path = ResultPath();
            const auto tmp = path.string() + ".tmp";
            {
                std::ofstream out(tmp, std::ios::trunc);
                out << jc::dump(root, true);
            }
            for (int attempt = 0; attempt < 20; ++attempt)
            {
                if (MoveFileExA(tmp.c_str(), path.string().c_str(), MOVEFILE_REPLACE_EXISTING)) return;
                Sleep(25);
            }
        }

        void ReleaseCaptureSurfaces()
        {
            if (g_resolveRT)
            {
                g_resolveRT->Release();
                g_resolveRT = nullptr;
            }
            for (int i = 0; i < 2; ++i)
            {
                if (g_sysMem[i])
                {
                    g_sysMem[i]->Release();
                    g_sysMem[i] = nullptr;
                }
            }
            g_sysSlot = 0;
            g_sysPending = false;
            g_surfW = 0;
            g_surfH = 0;
            g_surfFmt = D3DFMT_UNKNOWN;
        }

        void OnBeforeReset()
        {
            ReleaseCaptureSurfaces();
        }

        void OnLevelLoad(bool finished)
        {
            if (!finished)
            {
                tas::engine::ResetInputTarget();
                return;
            }
            ++g_loadsFinished;
        }

        bool WaitFor(double seconds, const std::function<bool()> &cond)
        {
            const ULONGLONG end = GetTickCount64() + static_cast<ULONGLONG>(seconds * 1000.0);
            while (GetTickCount64() < end)
            {
                if (cond()) return true;
                if (unload::Requested()) return false;
                Sleep(2);
            }
            return cond();
        }

        bool RunOnGameThreadSync(std::function<void()> fn, double timeout = 10.0)
        {
            auto done = std::make_shared<std::atomic<bool>>(false);
            game::RunOnGameThread([fn = std::move(fn), done]()
            {
                fn();
                done->store(true, std::memory_order_release);
            });
            return WaitFor(timeout, [done] { return done->load(std::memory_order_acquire); });
        }

        // ---- FFmpeg process + writer thread -------------------------------------------------------------------------
        bool StartFfmpeg(unsigned width, unsigned height, double srcFps, std::string &error)
        {
#if !MIRAGE_USE_FFMPEG
            (void) width;
            (void) height;
            (void) srcFps;
            error = "FFmpeg support is disabled in this build (reconfigure with -DUSE_FFMPEG=ON)";
            return false;
#else
            const auto outPath = std::filesystem::path(Utf8ToWide(g_job.outputPath));
            if (outPath.has_parent_path())
            {
                std::error_code ec;
                std::filesystem::create_directories(outPath.parent_path(), ec);
            }

            SECURITY_ATTRIBUTES sa{};
            sa.nLength = sizeof sa;
            sa.bInheritHandle = TRUE;

            HANDLE stdinRead = nullptr, stdinWrite = nullptr;
            // 32 MB pipe buffer (~1 full 4K BGRA frame) minimizes kernel context switches per frame.
            if (!CreatePipe(&stdinRead, &stdinWrite, &sa, 32 * 1024 * 1024))
            {
                error = "CreatePipe for ffmpeg stdin failed (" + std::to_string(GetLastError()) + ")";
                return false;
            }
            SetHandleInformation(stdinWrite, HANDLE_FLAG_INHERIT, 0);

            const std::wstring logW = FfmpegLogPath().wstring();
            g_ffmpegLogFile = CreateFileW(logW.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

            // Build FFmpeg command line
            std::vector<std::wstring> args;
            args.push_back(Utf8ToWide(ResolveFfmpegExecutable(g_job.ffmpeg)));
            args.push_back(L"-y");
            args.push_back(L"-hide_banner");
            args.push_back(L"-f");
            args.push_back(L"rawvideo");
            args.push_back(L"-pix_fmt");
            args.push_back(L"bgra");
            args.push_back(L"-video_size");
            args.push_back(std::to_wstring(width) + L"x" + std::to_wstring(height));
            args.push_back(L"-framerate");
            {
                char fpsBuf[32];
                std::snprintf(fpsBuf, sizeof fpsBuf, "%.6f", srcFps);
                args.push_back(Utf8ToWide(fpsBuf));
            }
            args.push_back(L"-i");
            args.push_back(L"pipe:0");

            // Frame-rate conversion filter when output FPS differs from source demo FPS (in non-native modes)
            const double outFps = g_job.fps > 0.0 ? g_job.fps : srcFps;
            const bool fpsDiffers = std::fabs(outFps - srcFps) > 0.01;
            if (fpsDiffers && g_job.fpsMode != "native")
            {
                char vfBuf[160];
                if (g_job.fpsMode == "interpolate")
                    std::snprintf(vfBuf, sizeof vfBuf, "minterpolate=fps=%.6f:mi_mode=mci:mc_mode=aobmc:vsbmc=1",
                                  outFps);
                else if (g_job.fpsMode == "blend")
                    std::snprintf(vfBuf, sizeof vfBuf, "fps=%.6f,tblend=all_mode=average", outFps);
                else
                    std::snprintf(vfBuf, sizeof vfBuf, "fps=%.6f", outFps);
                args.push_back(L"-vf");
                args.push_back(Utf8ToWide(vfBuf));
            }

            args.push_back(L"-r");
            {
                char fpsBuf[32];
                std::snprintf(fpsBuf, sizeof fpsBuf, "%.6f", outFps);
                args.push_back(Utf8ToWide(fpsBuf));
            }
            const std::string codec = g_job.codec.empty() ? "libx264" : g_job.codec;
            const std::string presetLower = LowerKey(g_job.preset.empty() ? "fast" : g_job.preset);
            args.push_back(L"-an");
            args.push_back(L"-c:v");
            args.push_back(Utf8ToWide(codec));
            const int q = std::clamp(g_job.crf, 0, 51);
            if (codec == "h264_nvenc" || codec == "hevc_nvenc" || codec == "av1_nvenc")
            {
                std::wstring nvPreset = L"p4";
                if (presetLower.size() == 2 && presetLower[0] == 'p' && presetLower[1] >= '1' && presetLower[1] <= '7')
                    nvPreset = Utf8ToWide(presetLower);
                else if (presetLower == "ultrafast" || presetLower == "superfast")
                    nvPreset = L"p1";
                else if (presetLower == "veryfast")
                    nvPreset = L"p2";
                else if (presetLower == "faster")
                    nvPreset = L"p3";
                else if (presetLower == "fast")
                    nvPreset = L"p4";
                else if (presetLower == "medium" || presetLower == "balanced")
                    nvPreset = L"p5";
                else if (presetLower == "slow")
                    nvPreset = L"p6";
                else if (presetLower == "slower" || presetLower == "veryslow" || presetLower == "quality")
                    nvPreset = L"p7";

                args.push_back(L"-rc");
                args.push_back(L"vbr");
                args.push_back(L"-cq");
                args.push_back(std::to_wstring(q));
                args.push_back(L"-b:v");
                args.push_back(L"0");
                args.push_back(L"-preset");
                args.push_back(nvPreset);
                args.push_back(L"-tune");
                args.push_back(L"hq");
            } else if (codec == "h264_amf" || codec == "hevc_amf" || codec == "av1_amf")
            {
                std::wstring amfQuality = L"speed";
                if (presetLower == "speed" || presetLower == "ultrafast" || presetLower == "superfast" ||
                    presetLower == "veryfast" || presetLower == "faster" || presetLower == "fast")
                    amfQuality = L"speed";
                else if (presetLower == "balanced" || presetLower == "medium")
                    amfQuality = L"balanced";
                else if (presetLower == "quality" || presetLower == "slow" || presetLower == "slower" ||
                         presetLower == "veryslow")
                    amfQuality = L"quality";

                args.push_back(L"-usage");
                args.push_back(L"transcoding");
                args.push_back(L"-quality");
                args.push_back(amfQuality);
                args.push_back(L"-rc");
                args.push_back(L"qvbr");
                args.push_back(L"-qvbr_quality_level");
                args.push_back(std::to_wstring(q));
            } else if (codec == "h264_qsv" || codec == "hevc_qsv" || codec == "av1_qsv")
            {
                args.push_back(L"-global_quality");
                args.push_back(std::to_wstring(q));
            } else if (codec == "libx264" || codec == "libx265")
            {
                args.push_back(L"-crf");
                args.push_back(std::to_wstring(q));
                args.push_back(L"-preset");
                args.push_back(Utf8ToWide(g_job.preset.empty() ? "fast" : g_job.preset));
                args.push_back(L"-threads");
                args.push_back(L"0");
            } else if (codec == "libsvtav1")
            {
                args.push_back(L"-crf");
                args.push_back(std::to_wstring(q));
                args.push_back(L"-preset");
                args.push_back(L"8");
            }
            if (!g_job.pixFmt.empty())
            {
                args.push_back(L"-pix_fmt");
                args.push_back(Utf8ToWide(g_job.pixFmt));
            }
            if (LowerKey(outPath.extension().string()) == ".mp4")
            {
                args.push_back(L"-movflags");
                args.push_back(L"+faststart");
            }
            for (const std::string &extra: g_job.extraArgs) args.push_back(Utf8ToWide(extra));
            args.push_back(outPath.wstring());

            std::wstring cmdLine;
            for (std::size_t i = 0; i < args.size(); ++i)
            {
                if (i > 0) cmdLine.push_back(L' ');
                cmdLine += QuoteArg(args[i]);
            }
            spdlog::info("TAS render: launching ffmpeg (codec={} {}x{} src={:.3f}fps out={:.3f}fps)", codec, width,
                         height, srcFps, outFps);

            STARTUPINFOW si{};
            si.cb = sizeof si;
            si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
            si.wShowWindow = SW_HIDE;
            si.hStdInput = stdinRead;
            si.hStdOutput = g_ffmpegLogFile != INVALID_HANDLE_VALUE ? g_ffmpegLogFile : nullptr;
            si.hStdError = g_ffmpegLogFile != INVALID_HANDLE_VALUE ? g_ffmpegLogFile : nullptr;

            PROCESS_INFORMATION pi{};
            std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
            mutableCmd.push_back(L'\0');

            const BOOL ok = CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                           nullptr, nullptr, &si, &pi);
            CloseHandle(stdinRead);
            if (!ok)
            {
                const DWORD err = GetLastError();
                CloseHandle(stdinWrite);
                if (g_ffmpegLogFile && g_ffmpegLogFile != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(g_ffmpegLogFile);
                    g_ffmpegLogFile = nullptr;
                }
                error = "could not start ffmpeg (error " + std::to_string(err) +
                        "; check that ffmpeg is installed and on PATH or pass --ffmpeg)";
                return false;
            }
            CloseHandle(pi.hThread);
            g_ffmpegProcess = pi.hProcess;
            g_ffmpegStdinWrite = stdinWrite;

            {
                std::lock_guard lock(g_queueMutex);
                g_writerStop = false;
                g_writerError.clear();
            }
            g_writerThread = std::thread([]()
            {
                while (true)
                {
                    CapturedFrame frame;
                    {
                        std::unique_lock lock(g_queueMutex);
                        g_queueCv.wait(lock, [] { return g_writerStop || !g_queue.empty(); });
                        if (g_queue.empty())
                        {
                            if (g_writerStop) break;
                            continue;
                        }
                        frame = std::move(g_queue.front());
                        g_queue.pop_front();
                    }
                    g_queueCv.notify_one();

                    const std::uint8_t *ptr = frame.bgra.data();
                    std::size_t left = frame.bgra.size();
                    while (left > 0)
                    {
                        DWORD written = 0;
                        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(left, 1u << 24));
                        if (!WriteFile(g_ffmpegStdinWrite, ptr, chunk, &written, nullptr) || written == 0)
                        {
                            {
                                std::lock_guard lock(g_queueMutex);
                                g_writerError = "ffmpeg pipe write failed (" + std::to_string(GetLastError()) +
                                                "; see " + FfmpegLogPath().string() + ")";
                            }
                            g_captureError.store(true, std::memory_order_release);
                            g_queueCv.notify_all();
                            g_syncCv.notify_all();
                            break;
                        }
                        ptr += written;
                        left -= written;
                    }

                    // Return buffer to pool to avoid per-frame allocations (capped by 32-bit RAM budget)
                    {
                        std::lock_guard lock(g_queueMutex);
                        const std::size_t maxPool = MaxQueuedFramesFor(frame.bgra.size());
                        if (g_pool.size() < maxPool)
                            g_pool.push_back(std::move(frame.bgra));
                    }
                    if (g_captureError.load(std::memory_order_acquire)) break;
                }
            });
            return true;
#endif
        }

        bool StopFfmpeg(std::string &error)
        {
            {
                std::lock_guard lock(g_queueMutex);
                g_writerStop = true;
            }
            g_queueCv.notify_all();
            if (g_writerThread.joinable()) g_writerThread.join();

            if (g_ffmpegStdinWrite)
            {
                CloseHandle(g_ffmpegStdinWrite);
                g_ffmpegStdinWrite = nullptr;
            }

            DWORD exitCode = 0;
            if (g_ffmpegProcess)
            {
                WaitForSingleObject(g_ffmpegProcess, 60000);
                GetExitCodeProcess(g_ffmpegProcess, &exitCode);
                CloseHandle(g_ffmpegProcess);
                g_ffmpegProcess = nullptr;
            }
            if (g_ffmpegLogFile && g_ffmpegLogFile != INVALID_HANDLE_VALUE)
            {
                CloseHandle(g_ffmpegLogFile);
                g_ffmpegLogFile = nullptr;
            }

            {
                std::lock_guard lock(g_queueMutex);
                g_queue.clear();
                g_pool.clear();
                if (!g_writerError.empty())
                {
                    error = g_writerError;
                    return false;
                }
            }
            if (exitCode != 0)
            {
                error = "ffmpeg exited with code " + std::to_string(exitCode) + " (see " + FfmpegLogPath().string() +
                        ")";
                return false;
            }
            return true;
        }

        void ReadbackSurfaceToQueue(IDirect3DSurface9 *surf, unsigned width, unsigned height)
        {
            if (!surf || width == 0 || height == 0) return;
            if (g_captureError.load(std::memory_order_acquire)) return;
            D3DLOCKED_RECT lr{};
            if (FAILED(surf->LockRect(&lr, nullptr, D3DLOCK_READONLY))) return;

            const std::size_t rowBytes = static_cast<std::size_t>(width) * 4;
            const std::size_t totalBytes = rowBytes * height;
            const std::size_t maxQueued = MaxQueuedFramesFor(totalBytes);

            std::vector<std::uint8_t> buf;
            {
                std::unique_lock lock(g_queueMutex);
                g_queueCv.wait(lock, [maxQueued]
                {
                    return g_writerStop || g_queue.size() < maxQueued ||
                           g_captureError.load(std::memory_order_relaxed);
                });
                if (g_writerStop || g_captureError.load(std::memory_order_acquire))
                {
                    surf->UnlockRect();
                    return;
                }
                if (!g_pool.empty())
                {
                    buf = std::move(g_pool.front());
                    g_pool.pop_front();
                }
            }
            try
            {
                buf.resize(totalBytes);
            } catch (const std::bad_alloc &)
            {
                surf->UnlockRect();
                spdlog::error("TAS render: out of 32-bit memory allocating {} MB frame buffer",
                              totalBytes / (1024 * 1024));
                g_captureError.store(true, std::memory_order_release);
                return;
            }

            const auto *srcRow = static_cast<const std::uint8_t *>(lr.pBits);
            std::uint8_t *dstRow = buf.data();
            if (static_cast<std::size_t>(lr.Pitch) == rowBytes)
            {
                std::memcpy(dstRow, srcRow, totalBytes);
            } else
            {
                for (unsigned y = 0; y < height; ++y)
                {
                    std::memcpy(dstRow, srcRow, rowBytes);
                    srcRow += lr.Pitch;
                    dstRow += rowBytes;
                }
            }
            surf->UnlockRect();

            {
                std::lock_guard lock(g_queueMutex);
                if (!g_writerStop)
                    g_queue.push_back({width, height, std::move(buf)});
            }
            g_queueCv.notify_one();
            g_capturedFrames.fetch_add(1, std::memory_order_relaxed);
        }

        // ---- Render-thread backbuffer capture -----------------------------------------------------------------------
        void CaptureCallback(IDirect3DDevice9 *dev)
        {
            if (!dev) return;

            IDirect3DSurface9 *bb = nullptr;
            if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return;

            D3DSURFACE_DESC desc{};
            if (FAILED(bb->GetDesc(&desc)))
            {
                bb->Release();
                return;
            }
            g_bbWidth.store(desc.Width, std::memory_order_relaxed);
            g_bbHeight.store(desc.Height, std::memory_order_relaxed);

            if (!g_captureArmed.load(std::memory_order_acquire) || !g_captureWanted.exchange(false, std::memory_order_acq_rel))
            {
                bb->Release();
                return;
            }

            // Recreate double-buffered capture surfaces if dimensions or format changed
            if (!g_sysMem[0] || !g_sysMem[1] || g_surfW != desc.Width || g_surfH != desc.Height || g_surfFmt != desc.Format)
            {
                ReleaseCaptureSurfaces();
                const D3DFORMAT fmt = (desc.Format == D3DFMT_A8R8G8B8 || desc.Format == D3DFMT_X8R8G8B8)
                                          ? desc.Format
                                          : D3DFMT_X8R8G8B8;
                if (desc.MultiSampleType != D3DMULTISAMPLE_NONE || desc.Format != fmt)
                {
                    if (FAILED(dev->CreateRenderTarget(desc.Width, desc.Height, fmt, D3DMULTISAMPLE_NONE, 0, FALSE,
                                                       &g_resolveRT, nullptr)))
                    {
                        bb->Release();
                        g_captureError.store(true, std::memory_order_release);
                        return;
                    }
                }
                for (int i = 0; i < 2; ++i)
                {
                    if (FAILED(dev->CreateOffscreenPlainSurface(desc.Width, desc.Height, fmt, D3DPOOL_SYSTEMMEM,
                                                                &g_sysMem[i], nullptr)))
                    {
                        ReleaseCaptureSurfaces();
                        bb->Release();
                        g_captureError.store(true, std::memory_order_release);
                        return;
                    }
                }
                g_surfW = desc.Width;
                g_surfH = desc.Height;
                g_surfFmt = fmt;
            }

            IDirect3DSurface9 *src = bb;
            if (g_resolveRT)
            {
                if (SUCCEEDED(dev->StretchRect(bb, nullptr, g_resolveRT, nullptr, D3DTEXF_NONE)))
                    src = g_resolveRT;
            }

            // Async double-buffered readback: kick off GPU->RAM transfer for THIS frame while reading back PREVIOUS frame.
            const int writeSlot = g_sysSlot;
            const int readSlot = 1 - g_sysSlot;
            const bool copyOk = SUCCEEDED(dev->GetRenderTargetData(src, g_sysMem[writeSlot]));
            bb->Release();

            if (g_sysPending)
                ReadbackSurfaceToQueue(g_sysMem[readSlot], desc.Width, desc.Height);
            g_sysPending = copyOk;
            g_sysSlot = readSlot;

            // Notify game thread that this frame's capture completed
            {
                std::lock_guard lock(g_syncMutex);
                g_frameCapturedSignal = true;
            }
            g_syncCv.notify_one();
        }

        // ---- Game-thread TAS playback -------------------------------------------------------------------------------
        bool DropRealInput(const tas::engine::RawInput &)
        {
            return g_playing.load(std::memory_order_relaxed);
        }

        bool FrameHandler()
        {
            if (!g_playing.load(std::memory_order_acquire)) return false;

            const std::size_t idx = g_simFrame.load(std::memory_order_relaxed);
            const std::size_t limit = g_job.endFrame > 0
                                          ? std::min(g_job.endFrame, g_demo.FrameCount())
                                          : g_demo.FrameCount();

            if (idx >= limit || unload::Requested() || g_captureError.load(std::memory_order_acquire))
            {
                tas::engine::ReleaseAllHeldKeys();
                tas::engine::UseVirtualClock(false);
                tas::engine::SetFixedRand(false);
                g_playing.store(false, std::memory_order_release);
                g_playbackDone.store(true, std::memory_order_release);
                return false;
            }

            // Wait for the previous frame's backbuffer capture before advancing to the next tick (1:1 lockstep).
            // When launched with -onethread, the render thread IS the game thread, so EndScene already runs
            // synchronously between ticks — never block on ourselves.
            const bool sameThread = (hooks::RenderThreadId() == GetCurrentThreadId());
            if (!sameThread && idx > g_job.startFrame && g_captureArmed.load(std::memory_order_acquire))
            {
                std::unique_lock lock(g_syncMutex);
                g_syncCv.wait_for(lock, std::chrono::milliseconds(2000), []
                {
                    return g_frameCapturedSignal || unload::Requested() ||
                           g_captureError.load(std::memory_order_relaxed);
                });
                g_frameCapturedSignal = false;
            }

            // Record per-frame deterministic gameplay fingerprint into rolling run sync digest.
            if (auto *pawn = game::Pawn())
            {
                tas::SyncFingerprint fp{};
                fp.frame = static_cast<std::uint32_t>(idx);
                fp.x = pawn->Location.X;
                fp.y = pawn->Location.Y;
                fp.z = pawn->Location.Z;
                fp.vx = pawn->Velocity.X;
                fp.vy = pawn->Velocity.Y;
                fp.vz = pawn->Velocity.Z;
                fp.yaw = pawn->Rotation.Yaw;
                fp.pitch = pawn->Rotation.Pitch;
                fp.roll = pawn->Rotation.Roll;
                fp.movementState = static_cast<std::uint8_t>(pawn->MovementState.GetValue());
                fp.physicsMode = static_cast<std::uint8_t>(pawn->Physics.GetValue());
                fp.present = 1;
                if (fp.physicsMode == 1) fp.flags |= 1u;
                if (pawn->bIsCrouched) fp.flags |= 2u;
                const std::uint32_t fh = tas::ComputeFingerprintHash(fp);
                std::uint32_t h = g_runSyncHash.load(std::memory_order_relaxed);
                h ^= fh;
                h *= 16777619u;
                g_runSyncHash.store(h, std::memory_order_relaxed);
                g_syncSampledFrames.fetch_add(1, std::memory_order_relaxed);
            }

            const DemoFrame &df = g_demo.frames[idx];
            const double dt = g_simDtOverride > 0.0 ? g_simDtOverride : static_cast<double>(df.dt);
            g_simTime += dt;
            tas::engine::SetFrameTime(g_simTime, dt);

            for (std::uint32_t i = 0; i < df.eventCount; ++i)
            {
                const DemoEvent &ev = g_demo.events[df.firstEvent + i];
                if (HandleCheckpointEvent(ev, idx)) continue;
                const Classes::FName name(ev.key.c_str());
                if (name.Index == 0) continue;

                tas::engine::RawInput in;
                in.nameIndex = name.Index;
                in.nameNumber = name.Number;
                in.axis = ev.axis;
                in.event = ev.event;
                in.value = ev.value;
                in.value2 = ev.value2;
                in.gamepad = ev.gamepad;
                if (!ev.axis && ev.vk > 0 && ev.vk < 256)
                    tas::engine::SetPendingKeyState(ev.vk, ev.event == 0 || ev.event == 3);
                tas::engine::Inject(in);
            }

            if (idx >= g_job.startFrame && g_captureArmed.load(std::memory_order_acquire))
            {
                {
                    std::lock_guard lock(g_syncMutex);
                    g_frameCapturedSignal = false;
                }
                g_captureWanted.store(true, std::memory_order_release);
            }

            g_simFrame.store(idx + 1, std::memory_order_release);
            return true;
        }

        void ApplyGraphicsSettings(const GraphicsConfig &g)
        {
            const auto exec = [](const std::string &cmd)
            {
                if (!cmd.empty()) game::ConsoleCommand(cmd);
            };

            // Force UE3's 62 FPS frame limit so rendering & physics stay locked to Mirror's Edge's 62 Hz tick.
            exec("set Engine.GameEngine bSmoothFrameRate True");
            exec("set Engine.GameEngine MaxSmoothedFrameRate 62.0");
            if (g_job.deterministic)
            {
                // Lock down common UE3 / PhysX desync sources:
                // 1. Force synchronous sublevel streaming so doors/elevators/triggers never shift frames.
                exec("set Engine.LevelStreaming bShouldBlockOnLoad True");
                exec("set Engine.WorldInfo bBlockOnLoad True");
                // 2. Disable GPU PhysX & lock physics substepping for consistent rigid-body/cloth math.
                exec("set Engine.Engine bDisablePhysXHardwareSupport True");
                exec("set Engine.WorldInfo MaxPhysicsSubsteps 1");
                // 3. Drain any in-flight async loading before frame 0 begins.
                exec("FlushAsyncLoading");
            }

            // Presets via UE3 Scalability/Show commands
            if (g.preset == "low")
            {
                exec("Scale Set DynamicShadows False");
                exec("Scale Set MotionBlur False");
                exec("Scale Set DepthOfField False");
                exec("Scale Set Bloom False");
                exec("Scale Set MaxAnisotropy 1");
                exec("Scale Set DetailMode 0");
            } else if (g.preset == "medium")
            {
                exec("Scale Set DynamicShadows True");
                exec("Scale Set MotionBlur False");
                exec("Scale Set DepthOfField False");
                exec("Scale Set Bloom True");
                exec("Scale Set MaxAnisotropy 4");
                exec("Scale Set DetailMode 1");
            } else if (g.preset == "high")
            {
                exec("Scale Set DynamicShadows True");
                exec("Scale Set MotionBlur True");
                exec("Scale Set DepthOfField True");
                exec("Scale Set Bloom True");
                exec("Scale Set MaxAnisotropy 8");
                exec("Scale Set DetailMode 2");
            } else if (g.preset == "ultra")
            {
                exec("Scale Set DynamicShadows True");
                exec("Scale Set MotionBlur True");
                exec("Scale Set DepthOfField True");
                exec("Scale Set Bloom True");
                exec("Scale Set MaxAnisotropy 16");
                exec("Scale Set DetailMode 2");
                exec("Scale Set SkeletalMeshLODBias -1");
                exec("Scale Set ParticleLODBias -1");
            }

            if (g.shadows >= 0) exec(g.shadows ? "Scale Set DynamicShadows True" : "Scale Set DynamicShadows False");
            if (g.bloom >= 0) exec(g.bloom ? "Scale Set Bloom True" : "Scale Set Bloom False");
            if (g.motionBlur >= 0) exec(g.motionBlur ? "Scale Set MotionBlur True" : "Scale Set MotionBlur False");
            if (g.postProcess == 0) exec("Show PostProcess");
            if (g.fog == 0) exec("Show Fog");
            if (g.decals == 0) exec("Show Decals");
            if (g.particles == 0) exec("Show Particles");
            if (!g.hud) exec("Show HUD");
            if (g.fov > 1.f && g.fov < 179.f)
            {
                char buf[32];
                std::snprintf(buf, sizeof buf, "FOV %.2f", g.fov);
                exec(buf);
            }
            if (g.gamma > 0.1f)
            {
                char buf[32];
                std::snprintf(buf, sizeof buf, "Gamma %.2f", g.gamma);
                exec(buf);
            }
            if (g.screenPercentage > 0)
            {
                exec("Scale Set ScreenPercentage " + std::to_string(std::clamp(g.screenPercentage, 25, 200)));
            }
            for (const std::string &cmd: g.execCommands) exec(cmd);
        }

        BOOL CALLBACK CloseGameWindow(HWND h, LPARAM)
        {
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == GetCurrentProcessId() && !GetWindow(h, GW_OWNER))
                PostMessageW(h, WM_CLOSE, 0, 0);
            return TRUE;
        }
    } // namespace

    bool Requested()
    {
        const auto path = paths::Dir() / "tas-render.json";
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        const std::string text{std::istreambuf_iterator<char>(in), {}};
        in.close();
        std::error_code ec;
        std::filesystem::remove(path, ec); // Delete immediately so a crash never loops
        std::filesystem::remove(ResultPath(), ec);

        const json root = jc::parse(text);
        if (!root.is_object())
        {
            spdlog::error("TAS render: tas-render.json is not a valid JSON object");
            return false;
        }

        g_job = RenderJob{};
        g_job.demoPath = jc::value(root, "demo", std::string());
        g_job.outputPath = jc::value(root, "output", std::string());
        g_job.width = static_cast<unsigned>(std::max(16, jc::value(root, "width", 1920)));
        g_job.height = static_cast<unsigned>(std::max(16, jc::value(root, "height", 1080)));
        g_job.fps = std::clamp(jc::value(root, "fps", 62.0), 1.0, 62.0);
        g_job.fpsMode = jc::value(root, "fpsMode", std::string("cfr"));
        g_job.ffmpeg = jc::value(root, "ffmpeg", std::string("ffmpeg"));
        g_job.codec = jc::value(root, "codec", std::string("libx264"));
        g_job.crf = jc::value(root, "crf", 19);
        g_job.preset = jc::value(root, "preset", std::string("medium"));
        g_job.pixFmt = jc::value(root, "pixFmt", std::string("yuv420p"));
        g_job.headless = jc::value(root, "headless", true);
        g_job.deterministic = jc::value(root, "deterministic", true);
        g_job.quit = jc::value(root, "quit", true);
        g_job.startFrame = static_cast<std::size_t>(std::max(0, jc::value(root, "startFrame", 0)));
        g_job.endFrame = static_cast<std::size_t>(std::max(0, jc::value(root, "endFrame", 0)));
        if (jc::contains(root, "extraArgs"))
        {
            for (const auto &a: jc::items(root, "extraArgs"))
                if (a.is_string()) g_job.extraArgs.push_back(a.get<std::string>());
        }
        if (jc::contains(root, "graphics") && root["graphics"].is_object())
        {
            const json &g = root["graphics"];
            g_job.graphics.preset = jc::value(g, "preset", std::string("high"));
            g_job.graphics.fov = jc::value(g, "fov", 0.f);
            g_job.graphics.msaa = static_cast<unsigned>(std::max(0, jc::value(g, "msaa", 0)));
            g_job.graphics.hud = jc::value(g, "hud", true);
            g_job.graphics.postProcess = jc::value(g, "postProcess", -1);
            g_job.graphics.bloom = jc::value(g, "bloom", -1);
            g_job.graphics.motionBlur = jc::value(g, "motionBlur", -1);
            g_job.graphics.shadows = jc::value(g, "shadows", -1);
            g_job.graphics.fog = jc::value(g, "fog", -1);
            g_job.graphics.decals = jc::value(g, "decals", -1);
            g_job.graphics.particles = jc::value(g, "particles", -1);
            g_job.graphics.gamma = jc::value(g, "gamma", 0.f);
            g_job.graphics.screenPercentage = jc::value(g, "screenPercentage", 0);
            if (jc::contains(g, "exec"))
            {
                for (const auto &c: jc::items(g, "exec"))
                    if (c.is_string()) g_job.graphics.execCommands.push_back(c.get<std::string>());
            }
        }

        g_job.checkpointPassthrough = jc::value(root, "checkpointPassthrough", false);
        if (jc::contains(root, "checkpoints"))
        {
            for (const auto &c: jc::items(root, "checkpoints"))
            {
                if (!c.is_object()) continue;
                CheckpointBinding b;
                b.slot = jc::value(c, "slot", 0);
                b.saveKey = LowerKey(jc::value(c, "saveKey", std::string()));
                b.loadKey = LowerKey(jc::value(c, "loadKey", std::string()));
                b.saveVk = jc::value(c, "saveVk", MtasKeyCode(b.saveKey));
                b.loadVk = jc::value(c, "loadVk", MtasKeyCode(b.loadKey));
                if (!b.saveKey.empty() || !b.loadKey.empty() || b.saveVk > 0 || b.loadVk > 0)
                    g_job.checkpoints.push_back(std::move(b));
            }
        }
        g_startedAt = GetTickCount64();
        g_requested = true;
        // Arm headless mode immediately during startup so the game window is hidden before the first frame appears.
        if (g_job.headless)
            hooks::SetHeadlessMode(true, g_job.width, g_job.height, g_job.graphics.msaa);
        spdlog::info("TAS render requested: demo='{}' -> '{}' ({}x{} @ {:.2f}fps, mode={}, preset={})",
                     g_job.demoPath, g_job.outputPath, g_job.width, g_job.height, g_job.fps, g_job.fpsMode,
                     g_job.graphics.preset);
        WriteResult(false, true, "init");
        return true;
    }

    void Run()
    {
        if (!g_requested) return;

        auto fail = [](const std::string &stage, const std::string &err)
        {
            spdlog::error("TAS render FAILED ({}): {}", stage, err);
            WriteResult(true, false, stage, err);
            Shutdown();
            if (g_job.quit) EnumWindows(CloseGameWindow, 0);
        };

        std::string err;
        if (!g_demo.Load(std::filesystem::path(Utf8ToWide(g_job.demoPath)), &err))
        {
            fail("load-demo", err);
            return;
        }
        if (g_demo.FrameCount() == 0)
        {
            fail("load-demo", "demo contains 0 frames");
            return;
        }
        spdlog::info("TAS render: loaded {} demo ({} frames, {:.2f} s, cmd='{}')", DemoFormatName(g_demo.format),
                     g_demo.FrameCount(), g_demo.Duration(), g_demo.command);

        WriteResult(false, true, "waiting-for-d3d");
        if (!WaitFor(30.0, [] { return hooks::EndSceneCalls() > 0; }))
        {
            fail("waiting-for-d3d", "EndScene never ran within 30 s");
            return;
        }
        if (!WaitFor(30.0, [] { return game::Ready() && tas::engine::Available(); }))
        {
            fail("waiting-for-engine", "game or TAS engine did not become ready within 30 s");
            return;
        }

        // Wait until UE3 finishes startup / intro movies and creates a PlayerController so ConsoleCommand() works.
        WriteResult(false, true, "waiting-for-controller");
        {
            std::atomic<bool> hasCtrl{false};
            const bool ctrlOk = WaitFor(45.0, [&hasCtrl]
            {
                RunOnGameThreadSync([&hasCtrl] { hasCtrl.store(game::Controller() != nullptr, std::memory_order_release); }, 1.0);
                return hasCtrl.load(std::memory_order_acquire);
            });
            if (!ctrlOk)
            {
                fail("waiting-for-controller", "PlayerController did not appear within 45 s (still in intro movies?)");
                return;
            }
        }

        auto execCmdWithRetry = [](const std::string &cmd, double timeoutSec = 15.0) -> bool
        {
            std::atomic<bool> ok{false};
            return WaitFor(timeoutSec, [&cmd, &ok]
            {
                RunOnGameThreadSync([&cmd, &ok]
                {
                    ok.store(game::ConsoleCommand(cmd), std::memory_order_release);
                }, 2.0);
                if (ok.load(std::memory_order_acquire)) return true;
                Sleep(200);
                return false;
            });
        };

        static bool hooksWired = false;
        if (!hooksWired)
        {
            hooks::OnBeforeReset(&OnBeforeReset);
            game::OnLevelLoad(&OnLevelLoad);
            hooksWired = true;
        }

        if (g_job.headless)
            hooks::SetHeadlessMode(true, g_job.width, g_job.height, g_job.graphics.msaa);
        hooks::SetFrameCapture(&CaptureCallback);

        // Apply requested resolution via UE3's `setres WxHw`
        WriteResult(false, true, "set-resolution");
        {
            const std::string cmd = "setres " + std::to_string(g_job.width) + "x" + std::to_string(g_job.height) + "w";
            if (!execCmdWithRetry(cmd, 15.0))
                spdlog::warn("TAS render: '{}' returned false (continuing with current backbuffer)", cmd);
            WaitFor(10.0, []
            {
                return g_bbWidth.load(std::memory_order_relaxed) == g_job.width &&
                       g_bbHeight.load(std::memory_order_relaxed) == g_job.height;
            });
            if (g_job.headless)
                hooks::SetHeadlessMode(true, g_job.width, g_job.height, g_job.graphics.msaa);
        }

        const unsigned capW = g_bbWidth.load(std::memory_order_relaxed) ? g_bbWidth.load() : g_job.width;
        const unsigned capH = g_bbHeight.load(std::memory_order_relaxed) ? g_bbHeight.load() : g_job.height;
        spdlog::info("TAS render: backbuffer ready at {}x{} (requested {}x{})", capW, capH, g_job.width, g_job.height);

        // Load demo's level if it specifies a start command
        if (!g_demo.command.empty())
        {
            WriteResult(false, true, "load-level");
            const int before = g_loadsFinished.load();
            spdlog::info("TAS render: executing level command '{}'", g_demo.command);
            if (!execCmdWithRetry(g_demo.command, 15.0))
            {
                fail("load-level", "ConsoleCommand('" + g_demo.command + "') failed (no PlayerController)");
                return;
            }
            if (!WaitFor(120.0, [before] { return g_loadsFinished.load() > before; }))
            {
                fail("load-level", "level load did not finish within 120 s");
                return;
            }
            WaitFor(30.0, [] { return game::GetStatus().hasPawn && !game::IsLoading(); });
        }

        // Apply graphics settings before playback starts
        WriteResult(false, true, "apply-graphics");
        RunOnGameThreadSync([] { ApplyGraphicsSettings(g_job.graphics); });
        Sleep(100);

        // Start FFmpeg encoder pipe
        WriteResult(false, true, "start-ffmpeg");
        const double srcFps = (g_job.fpsMode == "native" && g_job.fps > 0.0)
                                  ? g_job.fps
                                  : static_cast<double>(g_demo.fixedHz > 0.f ? g_demo.fixedHz : kMtasFixedHz);
        if (!StartFfmpeg(capW, capH, srcFps, err))
        {
            fail("start-ffmpeg", err);
            return;
        }

        // Launch deterministic playback on the game thread
        WriteResult(false, true, "rendering");
        g_simFrame.store(0, std::memory_order_release);
        g_capturedFrames.store(0, std::memory_order_release);
        g_runSyncHash.store(2166136261u, std::memory_order_release);
        g_syncSampledFrames.store(0, std::memory_order_release);
        g_captureError.store(false, std::memory_order_release);
        g_playbackDone.store(false, std::memory_order_release);
        g_simTime = 0.0;
        g_simDtOverride = (g_job.fpsMode == "native" && g_job.fps > 0.0) ? (1.0 / g_job.fps) : 0.0;

        RunOnGameThreadSync([]
        {
            g_checkpoints.clear();
            tas::engine::SeedRand(g_demo.seed);
            tas::engine::SetFixedRand(g_demo.mtasFixedRand, 16383);
            tas::engine::UseVirtualClock(true);
            tas::engine::SetInputFilter(&DropRealInput);
            tas::engine::SetFrameHandler(&FrameHandler);
            g_captureArmed.store(true, std::memory_order_release);
            g_playing.store(true, std::memory_order_release);
        });

        // Poll and publish progress until playback completes (or FFmpeg fails)
        ULONGLONG lastWrite = GetTickCount64();
        while (!g_playbackDone.load(std::memory_order_acquire) &&
               !g_captureError.load(std::memory_order_acquire) && !unload::Requested())
        {
            if (GetTickCount64() - lastWrite >= 500)
            {
                WriteResult(false, true, "rendering");
                lastWrite = GetTickCount64();
            }
            Sleep(25);
        }

        g_captureArmed.store(false, std::memory_order_release);
        g_captureWanted.store(false, std::memory_order_release);
        tas::engine::SetFrameHandler(nullptr);
        tas::engine::SetInputFilter(nullptr);
        hooks::SetFrameCapture(nullptr);

        WriteResult(false, true, "finalizing");
        // Flush the final double-buffered frame on the render thread before closing FFmpeg stdin
        {
            auto flushed = std::make_shared<std::atomic<bool>>(false);
            hooks::RunOnRenderThread([flushed]()
            {
                if (g_sysPending && g_sysMem[1 - g_sysSlot])
                {
                    ReadbackSurfaceToQueue(g_sysMem[1 - g_sysSlot], g_surfW, g_surfH);
                    g_sysPending = false;
                }
                ReleaseCaptureSurfaces();
                flushed->store(true, std::memory_order_release);
            });
            WaitFor(5.0, [flushed] { return flushed->load(std::memory_order_acquire); });
        }
        const bool ffOk = StopFfmpeg(err);
        hooks::SetHeadlessMode(false);

        if (!ffOk)
        {
            fail("finalizing", err);
            return;
        }

        spdlog::info("TAS render: DONE ({} frames captured, syncHash=0x{:08X} across {} frames -> '{}')",
                     g_capturedFrames.load(), g_runSyncHash.load(), g_syncSampledFrames.load(), g_job.outputPath);
        WriteResult(true, true, "done");
        if (g_job.quit) EnumWindows(CloseGameWindow, 0);
    }

    void Shutdown()
    {
        g_playing.store(false, std::memory_order_release);
        g_captureArmed.store(false, std::memory_order_release);
        g_captureWanted.store(false, std::memory_order_release);
        tas::engine::SetFrameHandler(nullptr);
        tas::engine::SetInputFilter(nullptr);
        hooks::SetFrameCapture(nullptr);
        hooks::SetHeadlessMode(false);
        {
            std::lock_guard lock(g_syncMutex);
            g_frameCapturedSignal = true;
        }
        g_syncCv.notify_all();
        std::string ignored;
        StopFfmpeg(ignored);
    }
} // namespace tas::render
