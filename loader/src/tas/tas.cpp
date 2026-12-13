#include "tas/tas.h"
#include "tas/engine.h"
#include "tas/mtas_demo.h"
#include "tas/practice.h"
#include "tas/snapshot_index.h"

#include "game/game.h"
#include "game/levels.h"
#include "game/player_state.h"
#include "paths.h"
#include "runtime/hang.h"
#include "unload.h"
#include "util/glz_compat.h"

#include "sdk/SDK.hpp"
#include <Windows.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace tas
{
    namespace
    {
        std::atomic<bool> g_initialized{false};
        std::atomic<int> g_sessionMode{0}; // 0 idle, 1 recording, 2 playing
        std::atomic<std::uint64_t> g_revision{1};

        std::mutex g_mutex; // Protects replay/options/status/controller/pending commands
        Options g_options;
        Replay g_replay;
        bool g_unsaved = false;
        FrameController g_fc;

        // Session diagnostics
        SyncTracker g_syncTracker;
        TelemetryBuffer g_telemetry;
        SnapshotIndex g_snapshots;
        long long g_desyncFrame = -1;
        std::string g_desyncInfo;
        std::size_t g_corrections = 0;
        std::size_t g_syncChecked = 0;
        bool g_verified = false;
        std::string g_message;
        Sync g_lastPlayer{};

        // Pending input captured by InputFilter during Recording (game thread)
        std::vector<engine::RawInput> g_deferredInputs;
        std::mutex g_deferredMutex;

        // Pending commands queued from any thread, executed on game thread
        std::mutex g_cmdMutex;
        std::vector<std::function<void()>> g_commands;

        void QueueCommand(std::function<void()> fn)
        {
            {
                std::lock_guard lock(g_cmdMutex);
                g_commands.push_back(std::move(fn));
            }
            // If no active session is pumping FrameHandler, run on the next engine tick
            if (g_sessionMode.load(std::memory_order_acquire) == 0)
            {
                game::RunOnGameThread([]
                {
                    std::vector<std::function<void()>> batch;
                    {
                        std::lock_guard lock(g_cmdMutex);
                        batch.swap(g_commands);
                    }
                    for (auto &f: batch) f();
                });
            }
        }

        void DrainCommandsOnGameThread()
        {
            std::vector<std::function<void()>> batch;
            {
                std::lock_guard lock(g_cmdMutex);
                batch.swap(g_commands);
            }
            for (auto &f: batch) f();
        }

        Sync ReadPlayerSync()
        {
            Sync s{};
            auto *pawn = game::Pawn();
            if (!pawn) return s;
            s.x = pawn->Location.X;
            s.y = pawn->Location.Y;
            s.z = pawn->Location.Z;
            s.vx = pawn->Velocity.X;
            s.vy = pawn->Velocity.Y;
            s.vz = pawn->Velocity.Z;
            s.state = static_cast<std::uint8_t>(pawn->MovementState.GetValue());
            s.present = 1;
            return s;
        }

        SyncFingerprint ReadSyncFingerprint(std::uint32_t frame)
        {
            SyncFingerprint fp{};
            fp.frame = frame;
            auto *pawn = game::Pawn();
            if (!pawn)
            {
                fp.stateHash = ComputeFingerprintHash(fp);
                return fp;
            }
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
            fp.stateHash = ComputeFingerprintHash(fp);
            return fp;
        }

        TelemetrySample ReadTelemetrySample(std::uint32_t frame, double simTime, float dt)
        {
            TelemetrySample s{};
            s.frame = frame;
            s.simTime = simTime;
            s.dt = dt;
            auto *pawn = game::Pawn();
            if (!pawn) return s;
            constexpr float kUnrealToDeg = 360.f / 65536.f;
            s.flags = TelemetryFlags::kPresent;
            s.x = pawn->Location.X;
            s.y = pawn->Location.Y;
            s.z = pawn->Location.Z;
            s.vx = pawn->Velocity.X;
            s.vy = pawn->Velocity.Y;
            s.vz = pawn->Velocity.Z;
            s.yaw = static_cast<float>(pawn->Rotation.Yaw) * kUnrealToDeg;
            s.pitch = static_cast<float>(pawn->Rotation.Pitch) * kUnrealToDeg;
            s.roll = static_cast<float>(pawn->Rotation.Roll) * kUnrealToDeg;
            if (auto *ctrl = game::Controller())
            {
                s.viewYaw = static_cast<float>(ctrl->Rotation.Yaw) * kUnrealToDeg;
                s.viewPitch = static_cast<float>(ctrl->Rotation.Pitch) * kUnrealToDeg;
            }
            s.movementState = static_cast<std::uint8_t>(pawn->MovementState.GetValue());
            s.physicsMode = static_cast<std::uint8_t>(pawn->Physics.GetValue());
            return s;
        }

        std::string FNameToString(int index, int number)
        {
            Classes::FName n(index);
            n.Number = number;
            return n.GetName();
        }

        void BumpRevision(bool markUnsaved = true)
        {
            g_revision.fetch_add(1, std::memory_order_acq_rel);
            if (markUnsaved) g_unsaved = true;
        }

        void WriteAutosaveLocked()
        {
            if (g_replay.FrameCount() == 0) return;
            const auto dir = AutosaveFolder();
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);

            const auto now = std::chrono::system_clock::now();
            const std::time_t tt = std::chrono::system_clock::to_time_t(now);
            std::tm tm{};
            localtime_s(&tm, &tt);
            char stamp[64];
            std::snprintf(stamp, sizeof stamp, "autosave-%04d%02d%02d-%02d%02d%02d%s",
                          tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                          tm.tm_hour, tm.tm_min, tm.tm_sec, kFileExtension);
            std::string err;
            if (!g_replay.Save(dir / stamp, &err))
                spdlog::warn("TAS: autosave failed: {}", err);

            // Prune oldest autosaves beyond kAutosaves
            std::vector<std::filesystem::directory_entry> files;
            for (const auto &e: std::filesystem::directory_iterator(dir, ec))
            {
                if (e.is_regular_file() && e.path().extension() == kFileExtension)
                    files.push_back(e);
            }
            if (files.size() > static_cast<std::size_t>(kAutosaves))
            {
                std::sort(files.begin(), files.end(), [](const auto &a, const auto &b)
                {
                    return a.last_write_time() < b.last_write_time();
                });
                const std::size_t removeCount = files.size() - static_cast<std::size_t>(kAutosaves);
                for (std::size_t i = 0; i < removeCount; ++i)
                    std::filesystem::remove(files[i].path(), ec);
            }
        }

        void TriggerStartCommandLocked(StartKind start, const std::string &command, const std::string &map,
                                       const std::string &checkpoint)
        {
            if (start == StartKind::Command && !command.empty())
            {
                game::ConsoleCommand(command);
                return;
            }
            if (start == StartKind::Checkpoint && !map.empty())
            {
                const auto maps = levels::Maps();
                for (int mi = 0; mi < static_cast<int>(maps.size()); ++mi)
                {
                    if (maps[static_cast<std::size_t>(mi)].label == map ||
                        maps[static_cast<std::size_t>(mi)].file == map)
                    {
                        int cpIndex = 0;
                        if (!checkpoint.empty())
                        {
                            const auto &cps = maps[static_cast<std::size_t>(mi)].checkpoints;
                            for (int ci = 0; ci < static_cast<int>(cps.size()); ++ci)
                            {
                                if (cps[static_cast<std::size_t>(ci)] == checkpoint)
                                {
                                    cpIndex = ci + 1;
                                    break;
                                }
                            }
                        }
                        levels::Load(mi, cpIndex, levels::Method::Game, false);
                        return;
                    }
                }
                spdlog::warn("TAS: map '{}' not found in level list", map);
            }
        }

        void EndSessionLocked(const std::string &reason, bool autosave)
        {
            const bool wasRecording = (g_fc.GetMode() == Mode::Recording);
            if (wasRecording && autosave) WriteAutosaveLocked();

            g_fc.Stop();
            g_sessionMode.store(0, std::memory_order_release);
            engine::SetFrameHandler(nullptr);
            engine::SetInputFilter(nullptr);
            engine::SuspendVirtualClock(false);
            engine::UseVirtualClock(false);
            engine::SetFixedRand(false);
            engine::SetWorldRendering(true);
            engine::ReleaseAllHeldKeys();
            game::SetInputBlockedSuspended(false);
            {
                std::lock_guard dlock(g_deferredMutex);
                g_deferredInputs.clear();
            }
            g_message = reason;
        }

        bool InputFilterCallback(const engine::RawInput &in)
        {
            const int mode = g_sessionMode.load(std::memory_order_acquire);
            if (mode == 2) return true; // Playing: drop real input
            if (mode == 1)
            {
                // Recording: defer real input to start of next simulation frame for deterministic ordering
                std::lock_guard dlock(g_deferredMutex);
                g_deferredInputs.push_back(in);
                return true;
            }
            return false;
        }

        void ApplyCameraKeysLocked(std::size_t frame)
        {
            if (g_replay.camera.empty()) return;
            const auto &keys = g_replay.camera;
            if (frame < keys.front().frame || frame > keys.back().frame) return;

            float yawDeg = keys.front().yaw;
            float pitchDeg = keys.front().pitch;
            auto it = std::lower_bound(keys.begin(), keys.end(), static_cast<std::uint32_t>(frame),
                                       [](const CameraKey &k, std::uint32_t f) { return k.frame < f; });
            if (it != keys.end() && it->frame == frame)
            {
                yawDeg = it->yaw;
                pitchDeg = it->pitch;
            } else if (it != keys.begin() && it != keys.end())
            {
                const CameraKey &a = *(it - 1);
                const CameraKey &b = *it;
                if (a.ease == Ease::Hold || b.frame == a.frame)
                {
                    yawDeg = a.yaw;
                    pitchDeg = a.pitch;
                } else
                {
                    float t = static_cast<float>(frame - a.frame) / static_cast<float>(b.frame - a.frame);
                    if (a.ease == Ease::Smooth) t = t * t * (3.f - 2.f * t);
                    yawDeg = a.yaw + (b.yaw - a.yaw) * t;
                    pitchDeg = a.pitch + (b.pitch - a.pitch) * t;
                }
            }

            if (auto *ctrl = game::Controller())
            {
                constexpr float kDegToUnreal = 65536.f / 360.f;
                ctrl->Rotation.Yaw = static_cast<int>(std::lround(yawDeg * kDegToUnreal));
                ctrl->Rotation.Pitch = static_cast<int>(std::lround(pitchDeg * kDegToUnreal));
            }
        }

        void CompareSyncLocked(std::size_t frame, const Sync &actual)
        {
            if (frame >= g_replay.sync.size() || frame >= g_replay.syncValidUntil) return;
            const Sync &expected = g_replay.sync[frame];
            if (actual == expected)
            {
                ++g_syncChecked;
                return;
            }

            const float dx = actual.x - expected.x;
            const float dy = actual.y - expected.y;
            const float dz = actual.z - expected.z;
            const float posErr = std::sqrt(dx * dx + dy * dy + dz * dz);
            const float dvx = actual.vx - expected.vx;
            const float dvy = actual.vy - expected.vy;
            const float dvz = actual.vz - expected.vz;
            const float velErr = std::sqrt(dvx * dvx + dvy * dvy + dvz * dvz);

            char info[160];
            if (actual.present != expected.present)
                std::snprintf(info, sizeof info, "player presence mismatch (expected %u, got %u)",
                              expected.present, actual.present);
            else if (actual.state != expected.state)
                std::snprintf(info, sizeof info, "movement state mismatch (expected %u, got %u)",
                              expected.state, actual.state);
            else if (posErr > 0.f)
                std::snprintf(info, sizeof info, "position off by %.4f UU (vel off %.4f)", posErr, velErr);
            else
                std::snprintf(info, sizeof info, "velocity off by %.4f UU/s", velErr);

            if (g_desyncFrame < 0)
            {
                g_desyncFrame = static_cast<long long>(frame);
                g_desyncInfo = info;
                spdlog::warn("TAS desync at frame {}: {}", frame, info);
            }

            if (g_options.onDesync == OnDesync::Correct &&
                actual.present && expected.present && actual.state == expected.state &&
                posErr <= g_options.correctMax)
            {
                if (auto *pawn = game::Pawn())
                {
                    pawn->Location.X = expected.x;
                    pawn->Location.Y = expected.y;
                    pawn->Location.Z = expected.z;
                    pawn->Velocity.X = expected.vx;
                    pawn->Velocity.Y = expected.vy;
                    pawn->Velocity.Z = expected.vz;
                    ++g_corrections;
                }
            } else if (g_options.onDesync == OnDesync::Pause)
            {
                g_fc.SetPaused(true, engine::RealSeconds());
                g_message = "Desync at frame " + std::to_string(frame) + ": " + info;
            } else if (g_options.onDesync == OnDesync::Stop)
            {
                EndSessionLocked("Stopped on desync at frame " + std::to_string(frame), false);
            }
        }

        bool FrameHandlerCallback()
        {
            DrainCommandsOnGameThread();

            // Wait loop for Paused / Pacing while keeping hang detector & ImGui responsive
            while (true)
            {
                if (unload::Requested())
                {
                    std::lock_guard lock(g_mutex);
                    EndSessionLocked("Unloading", true);
                    return false;
                }

                StepDecision step;
                {
                    std::lock_guard lock(g_mutex);
                    if (!g_fc.IsActive() || g_fc.IsArmed()) return false;

                    const std::size_t f = g_fc.CurrentFrame();
                    if (g_fc.GetMode() == Mode::Playing && f >= g_replay.FrameCount())
                    {
                        g_verified = (g_desyncFrame < 0 && g_corrections == 0 &&
                                      g_syncChecked > 0 && g_syncChecked == g_replay.syncValidUntil);
                        switch (g_options.atEnd)
                        {
                            case AtEnd::Stop:
                                EndSessionLocked(g_verified ? "Playback verified" : "Playback finished", false);
                                return false;
                            case AtEnd::Pause:
                                g_fc.SetPaused(true, engine::RealSeconds());
                                g_message = g_verified ? "Playback verified (paused at end)" : "Playback reached end";
                                break;
                            case AtEnd::Record:
                                g_fc.TakeOver(g_options.recordHz, g_options.realtimeCap, engine::RealSeconds());
                                g_sessionMode.store(1, std::memory_order_release);
                                g_message = "Recording continued from end";
                                break;
                            case AtEnd::Loop:
                                g_fc.StartPlaying(g_replay.FrameCount(), g_options.speed,
                                                  g_replay.start != StartKind::Now, engine::RealSeconds());
                                g_desyncFrame = -1;
                                g_desyncInfo.clear();
                                g_corrections = 0;
                                g_syncChecked = 0;
                                g_verified = false;
                                engine::ReleaseAllHeldKeys();
                                engine::SeedRand(g_replay.seed);
                                if (g_replay.start != StartKind::Now)
                                {
                                    engine::UseVirtualClock(false);
                                    TriggerStartCommandLocked(g_replay.start, g_replay.command, g_replay.map,
                                                              g_replay.checkpoint);
                                    return false;
                                }
                                break;
                        }
                    }

                    const double playDt = (g_fc.GetMode() == Mode::Playing && f < g_replay.FrameCount())
                                              ? static_cast<double>(g_replay.frames[f].dt)
                                              : 0.0;
                    step = g_fc.Evaluate(engine::RealSeconds(), playDt);
                }

                if (step.action == StepAction::Passthrough) return false;

                if (step.action == StepAction::WaitPaused)
                {
                    engine::SuspendVirtualClock(true);
                    mirage::hang::BeatGame();
                    Sleep(5);
                    DrainCommandsOnGameThread();
                    continue;
                }

                if (step.action == StepAction::WaitPace)
                {
                    engine::SuspendVirtualClock(true);
                    mirage::hang::BeatGame();
                    const DWORD ms = static_cast<DWORD>(std::clamp(step.waitSeconds * 1000.0, 1.0, 10.0));
                    Sleep(ms);
                    DrainCommandsOnGameThread();
                    continue;
                }

                // StepAction::Execute — run exactly one simulation frame!
                engine::SuspendVirtualClock(false);
                engine::SetFrameTime(step.virtualTime, step.dt);

                std::lock_guard lock(g_mutex);
                engine::SetWorldRendering(!(g_fc.IsSeeking() && g_options.seekWithoutRendering));

                const Sync player = ReadPlayerSync();
                g_lastPlayer = player;
                const auto curFrameU32 = static_cast<std::uint32_t>(step.frameIndex);
                g_telemetry.Record(ReadTelemetrySample(curFrameU32, step.virtualTime, static_cast<float>(step.dt)));

                // Adaptive Tier 1 player-state keyframe capture (zstd-compressed, budgeted)
                if (g_options.snapshots && player.present &&
                    g_snapshots.ShouldCapture(curFrameU32, g_snapshots.Stats().lastCaptureMs))
                {
                    const double t0 = engine::RealSeconds();
                    const auto snapJson = player_state::Capture();
                    if (!snapJson.is_null())
                    {
                        const std::string raw = jc::dump(snapJson);
                        const double capMs = (engine::RealSeconds() - t0) * 1000.0;
                        g_snapshots.Store(curFrameU32, step.virtualTime, g_replay.seed,
                                          SnapshotTier::PlayerState, raw, false, capMs);
                    }
                }

                if (g_fc.GetMode() == Mode::Recording)
                {
                    g_replay.BeginFrame(static_cast<float>(step.dt));
                    g_replay.sync.push_back(player);
                    g_replay.fingerprints.push_back(ReadSyncFingerprint(curFrameU32));
                    g_replay.syncValidUntil = static_cast<std::uint32_t>(g_replay.FrameCount());

                    std::vector<engine::RawInput> pending;
                    {
                        std::lock_guard dlock(g_deferredMutex);
                        pending.swap(g_deferredInputs);
                    }
                    for (const engine::RawInput &in: pending)
                    {
                        Event ev;
                        ev.name = g_replay.NameIndex(FNameToString(in.nameIndex, in.nameNumber));
                        ev.kind = in.axis ? EventKind::Axis : static_cast<EventKind>(in.event);
                        ev.gamepad = in.gamepad ? 1 : 0;
                        ev.value = in.value;
                        ev.value2 = in.value2;
                        g_replay.AddEvent(ev, static_cast<std::uint8_t>(std::clamp(in.controllerId, 0, 255)));
                        engine::Inject(in);
                    }
                    BumpRevision(true);
                } else if (g_fc.GetMode() == Mode::Playing)
                {
                    const std::size_t fi = step.frameIndex;
                    if (fi < g_replay.fingerprints.size() && g_replay.fingerprints[fi].frame == curFrameU32)
                    {
                        const SyncFingerprint actualFp = ReadSyncFingerprint(curFrameU32);
                        if (!g_syncTracker.Check(g_replay.fingerprints[fi], actualFp) && g_desyncFrame < 0)
                        {
                            if (const auto &rep = g_syncTracker.FirstDesync())
                            {
                                g_desyncFrame = static_cast<long long>(rep->frame);
                                g_desyncInfo = rep->summary;
                            }
                        }
                    }
                    CompareSyncLocked(fi, player);
                    if (!g_fc.IsActive()) return false; // OnDesync::Stop ended session

                    if (fi < g_replay.FrameCount())
                    {
                        const Frame &fr = g_replay.frames[fi];
                        for (std::uint32_t j = 0; j < fr.count; ++j)
                        {
                            const std::size_t idx = fr.first + j;
                            const Event &ev = g_replay.events[idx];
                            const std::string &nameStr = g_replay.Name(ev.name);
                            const Classes::FName fn(nameStr.c_str());
                            if (fn.Index == 0) continue;

                            engine::RawInput in;
                            in.nameIndex = fn.Index;
                            in.nameNumber = fn.Number;
                            in.axis = (ev.kind == EventKind::Axis);
                            in.event = in.axis ? 0 : static_cast<int>(ev.kind);
                            in.value = ev.value;
                            in.value2 = ev.value2;
                            in.gamepad = ev.gamepad != 0;
                            in.controllerId = g_replay.ControllerOf(idx);
                            if (!in.axis)
                            {
                                const int vk = MtasKeyCode(nameStr);
                                if (vk > 0 && vk < 256)
                                    engine::SetPendingKeyState(vk, in.event == 0 || in.event == 3);
                            }
                            engine::Inject(in);
                        }
                        ApplyCameraKeysLocked(fi);
                    }
                }

                g_fc.CommitFrame(step.dt, engine::RealSeconds());
                return true;
            }
        }

        void OnLevelLoadCallback(bool finished)
        {
            if (!finished) return;
            engine::ResetInputTarget();
            std::lock_guard lock(g_mutex);
            if (!g_fc.IsActive() || !g_fc.IsArmed()) return;
            if (g_replay.start != StartKind::Command && g_replay.start != StartKind::Checkpoint) return;

            g_fc.ArmTriggered(engine::RealSeconds());
            engine::SeedRand(g_replay.seed);
            engine::SetFixedRand(g_replay.extensions.count("mtas.fixed_rand") != 0, 16383);
            engine::UseVirtualClock(true);
            engine::SetInputFilter(&InputFilterCallback);
            engine::SetFrameHandler(&FrameHandlerCallback);
            game::SetInputBlockedSuspended(true);
            g_message = g_fc.GetMode() == Mode::Recording ? "Recording started" : "Playback started";
        }

        void OnPlayerDeathCallback(bool after)
        {
            if (after) return;
            std::lock_guard lock(g_mutex);
            if (g_fc.GetMode() != Mode::Recording || g_fc.IsArmed()) return;
            if (g_replay.start == StartKind::Now) return;

            if (g_options.onDeath == OnDeath::Restart)
            {
                const StartKind sk = g_replay.start;
                const std::string cmd = g_replay.command;
                const std::string map = g_replay.map;
                const std::string cp = g_replay.checkpoint;
                QueueCommand([sk, cmd, map, cp] { Record(sk, cmd, map, cp); });
            } else if (g_options.onDeath == OnDeath::Rewind)
            {
                QueueCommand([] { Rewind(); });
            }
        }
    } // namespace

    bool Init()
    {
        if (g_initialized.load(std::memory_order_acquire)) return true;
        if (!engine::Available()) return false;

        std::error_code ec;
        std::filesystem::create_directories(Folder(), ec);
        std::filesystem::create_directories(AutosaveFolder(), ec);

        game::OnLevelLoad(&OnLevelLoadCallback);
        game::OnPlayerDeath(&OnPlayerDeathCallback);
        g_initialized.store(true, std::memory_order_release);
        spdlog::info("TAS 2.0 session engine initialized");
        return true;
    }

    void Shutdown()
    {
        if (!g_initialized.exchange(false, std::memory_order_acq_rel)) return;
        std::lock_guard lock(g_mutex);
        EndSessionLocked("Shutdown", true);
    }

    bool Available() { return g_initialized.load(std::memory_order_acquire) && engine::Available(); }

    int SessionMode() { return g_sessionMode.load(std::memory_order_acquire); }

    void SetOptions(const Options &options)
    {
        std::lock_guard lock(g_mutex);
        g_options = options;
        g_fc.SetSpeed(g_options.speed, engine::RealSeconds());
        g_fc.SetFixedHz(g_options.recordHz, g_options.realtimeCap);
        g_snapshots.SetBaseInterval(static_cast<std::uint32_t>(std::max(1, g_options.keyframeInterval)));
        g_snapshots.SetBudgetBytes(static_cast<std::uint64_t>(std::max(1, g_options.snapshotBudgetMB)) * 1024ull * 1024ull);
    }

    Status GetStatus()
    {
        std::lock_guard lock(g_mutex);
        const SnapshotStats ss = g_snapshots.Stats();
        Status s;
        s.available = Available();
        s.mode = g_fc.GetMode();
        s.armed = g_fc.IsArmed();
        s.paused = g_fc.IsPaused();
        s.seeking = g_fc.IsSeeking();
        s.frame = g_fc.CurrentFrame();
        s.frames = g_replay.FrameCount();
        s.time = g_fc.VirtualTime();
        s.desyncFrame = g_desyncFrame;
        s.desyncInfo = g_desyncInfo;
        s.corrections = g_corrections;
        s.syncChecked = g_syncChecked;
        s.verified = g_verified;
        s.message = g_message;
        s.snapshots = g_options.snapshots;
        s.snapshotsOff = g_options.snapshots ? std::string() : std::string("Disabled in options");
        s.keyframes = ss.count;
        s.snapshotBytes = ss.storedBytes;
        s.captureMs = ss.lastCaptureMs;
        s.restoreMs = ss.lastRestoreMs;
        s.player = g_lastPlayer;
        return s;
    }

    std::vector<Issue> Preflight()
    {
        std::lock_guard lock(g_mutex);
        std::vector<Issue> issues;
        if (g_replay.FrameCount() == 0)
            issues.push_back({Issue::Level::Info, "No replay loaded.", false});
        if (g_replay.start == StartKind::Now)
            issues.push_back({Issue::Level::Warning, "Start mode is 'now': run is a macro and cannot be level-start verified.", false});
        if (g_replay.gameStamp != 0 && engine::Available() && g_replay.gameStamp != engine::GameStamp())
            issues.push_back({Issue::Level::Problem, "Replay was recorded on a different MirrorsEdge.exe build.", false});
        if (!g_options.gameplayMods.empty())
            issues.push_back({Issue::Level::Warning, "Active gameplay mods: " + g_options.gameplayMods, false});
        return issues;
    }

    void ResetSync()
    {
        std::lock_guard lock(g_mutex);
        g_replay.sync.clear();
        g_replay.fingerprints.clear();
        g_replay.syncValidUntil = 0;
        g_syncTracker.Reset();
        g_desyncFrame = -1;
        g_desyncInfo.clear();
        g_corrections = 0;
        g_syncChecked = 0;
        g_verified = false;
        BumpRevision(true);
    }

    std::optional<DesyncReport> GetFirstDesync()
    {
        std::lock_guard lock(g_mutex);
        return g_syncTracker.FirstDesync();
    }

    std::optional<TelemetrySample> LatestTelemetry() { return g_telemetry.Latest(); }

    std::vector<TelemetrySample> CopyRecentTelemetry(std::size_t maxCount)
    {
        return g_telemetry.CopyRecent(maxCount);
    }

    TelemetrySummary GetTelemetrySummary() { return g_telemetry.Summarize(); }

    void Record(StartKind start, const std::string &command, const std::string &map, const std::string &checkpoint)
    {
        QueueCommand([start, command, map, checkpoint]
        {
            std::lock_guard lock(g_mutex);
            if (!Available()) return;
            if (g_fc.IsActive()) EndSessionLocked("Restarting recording", true);

            g_replay.Clear();
            g_replay.start = start;
            g_replay.command = command;
            g_replay.map = map;
            g_replay.checkpoint = checkpoint;
            g_replay.fixedHz = g_options.recordHz;
            g_replay.gameStamp = engine::GameStamp();
            g_replay.botName = "Mirage TAS";
            g_replay.botVersion = "2.0.0";
            g_replay.created = static_cast<std::uint64_t>(std::time(nullptr));
            if (!g_options.gameplayMods.empty()) g_replay.extensions["gameplay_mods"] = g_options.gameplayMods;

            g_syncTracker.Reset();
            g_telemetry.Clear();
            g_snapshots.Clear();
            g_desyncFrame = -1;
            g_desyncInfo.clear();
            g_corrections = 0;
            g_syncChecked = 0;
            g_verified = false;
            BumpRevision(true);

            const bool armed = (start == StartKind::Command || start == StartKind::Checkpoint);
            g_fc.StartRecording(g_options.recordHz, g_options.realtimeCap, armed, engine::RealSeconds());
            g_sessionMode.store(1, std::memory_order_release);

            if (armed)
            {
                g_message = "Armed: waiting for level load";
                TriggerStartCommandLocked(start, command, map, checkpoint);
            } else
            {
                engine::SeedRand(g_replay.seed);
                engine::SetFixedRand(false);
                engine::UseVirtualClock(true);
                engine::SetInputFilter(&InputFilterCallback);
                engine::SetFrameHandler(&FrameHandlerCallback);
                game::SetInputBlockedSuspended(true);
                g_message = "Recording";
            }
        });
    }

    void Play()
    {
        QueueCommand([]
        {
            std::lock_guard lock(g_mutex);
            if (!Available() || g_replay.FrameCount() == 0) return;
            if (g_fc.IsActive()) EndSessionLocked("Restarting playback", false);

            g_syncTracker.Reset();
            g_telemetry.Clear();
            g_desyncFrame = -1;
            g_desyncInfo.clear();
            g_corrections = 0;
            g_syncChecked = 0;
            g_verified = false;

            const bool armed = (g_replay.start == StartKind::Command || g_replay.start == StartKind::Checkpoint);
            g_fc.StartPlaying(g_replay.FrameCount(), g_options.speed, armed, engine::RealSeconds());
            g_sessionMode.store(2, std::memory_order_release);

            if (armed)
            {
                g_message = "Armed playback: loading level";
                TriggerStartCommandLocked(g_replay.start, g_replay.command, g_replay.map, g_replay.checkpoint);
            } else
            {
                engine::SeedRand(g_replay.seed);
                engine::SetFixedRand(g_replay.extensions.count("mtas.fixed_rand") != 0, 16383);
                engine::UseVirtualClock(true);
                engine::SetInputFilter(&InputFilterCallback);
                engine::SetFrameHandler(&FrameHandlerCallback);
                game::SetInputBlockedSuspended(true);
                g_message = "Playing";
            }
        });
    }

    void Restart()
    {
        QueueCommand([]
        {
            Mode mode = Mode::Idle;
            StartKind start = StartKind::Now;
            std::string cmd, map, cp;
            {
                std::lock_guard lock(g_mutex);
                mode = g_fc.GetMode();
                start = g_replay.start;
                cmd = g_replay.command;
                map = g_replay.map;
                cp = g_replay.checkpoint;
            }
            if (mode == Mode::Recording) Record(start, cmd, map, cp);
            else Play();
        });
    }

    void Stop()
    {
        QueueCommand([]
        {
            std::lock_guard lock(g_mutex);
            if (g_fc.IsActive()) EndSessionLocked("Stopped", true);
        });
    }

    void TogglePause()
    {
        QueueCommand([]
        {
            std::lock_guard lock(g_mutex);
            g_fc.TogglePause(engine::RealSeconds());
            g_message = g_fc.IsPaused() ? "Paused" : "Resumed";
        });
    }

    void Advance(int frames)
    {
        QueueCommand([frames]
        {
            std::lock_guard lock(g_mutex);
            if (g_fc.Advance(frames, engine::RealSeconds()))
                g_message = "Stepping " + std::to_string(frames) + " frame(s)";
        });
    }

    void TakeOver()
    {
        QueueCommand([]
        {
            std::lock_guard lock(g_mutex);
            if (g_fc.GetMode() != Mode::Playing || g_fc.IsArmed()) return;
            const std::size_t at = g_fc.CurrentFrame();
            g_replay.Truncate(at);
            g_snapshots.DropAfter(static_cast<std::uint32_t>(at));
            ++g_replay.rerecords;
            g_fc.TakeOver(g_options.recordHz, g_options.realtimeCap, engine::RealSeconds());
            g_sessionMode.store(1, std::memory_order_release);
            BumpRevision(true);
            g_message = "Took over recording at frame " + std::to_string(at);
        });
    }

    void Goto(std::size_t frame)
    {
        QueueCommand([frame]
        {
            std::lock_guard lock(g_mutex);
            if (!Available() || g_replay.FrameCount() == 0) return;
            const std::size_t target = std::min(frame, g_replay.FrameCount());
            if (g_fc.GetMode() == Mode::Playing && !g_fc.IsArmed() && target >= g_fc.CurrentFrame())
            {
                g_fc.BeginSeek(target, engine::RealSeconds());
                g_message = "Seeking to frame " + std::to_string(target);
                return;
            }

            // Fast Tier 1 snapshot restore if a valid keyframe exists at or before target
            if (g_options.snapshots)
            {
                if (const auto snapFrame = g_snapshots.NearestAtOrBefore(static_cast<std::uint32_t>(target)))
                {
                    std::string raw;
                    SnapshotEntry meta;
                    const double t0 = engine::RealSeconds();
                    if (g_snapshots.Load(*snapFrame, raw, &meta))
                    {
                        const jc::json parsed = jc::parse(raw);
                        if (!parsed.is_null() && player_state::Apply(parsed))
                        {
                            g_snapshots.RecordRestoreMs((engine::RealSeconds() - t0) * 1000.0);
                            game::StateRestored();
                            engine::ReleaseAllHeldKeys();
                            engine::SeedRand(meta.seed);
                            engine::UseVirtualClock(true);
                            engine::SetInputFilter(&InputFilterCallback);
                            engine::SetFrameHandler(&FrameHandlerCallback);
                            game::SetInputBlockedSuspended(true);
                            g_fc.StartPlaying(g_replay.FrameCount(), g_options.speed, false, engine::RealSeconds());
                            g_fc.SyncPosition(*snapFrame, meta.simTime, engine::RealSeconds());
                            g_fc.BeginSeek(target, engine::RealSeconds());
                            g_sessionMode.store(2, std::memory_order_release);
                            g_message = "Restored snapshot @" + std::to_string(*snapFrame) +
                                        " -> seeking to " + std::to_string(target);
                            return;
                        }
                    }
                }
            }

            // Fallback: restart playback from beginning and seek to target
            if (g_replay.start == StartKind::Now)
            {
                g_message = "Cannot seek backward on a 'now' macro without a snapshot";
                return;
            }
            if (g_fc.IsActive()) EndSessionLocked("Seeking", false);
            g_desyncFrame = -1;
            g_desyncInfo.clear();
            g_corrections = 0;
            g_syncChecked = 0;
            g_verified = false;
            g_fc.StartPlaying(g_replay.FrameCount(), g_options.speed, true, engine::RealSeconds());
            g_fc.BeginSeek(target, engine::RealSeconds());
            g_sessionMode.store(2, std::memory_order_release);
            g_message = "Seeking to frame " + std::to_string(target);
            TriggerStartCommandLocked(g_replay.start, g_replay.command, g_replay.map, g_replay.checkpoint);
        });
    }

    void FrameBack(int frames)
    {
        std::size_t target = 0;
        {
            std::lock_guard lock(g_mutex);
            const std::size_t cur = g_fc.CurrentFrame();
            const std::size_t back = static_cast<std::size_t>(std::max(1, frames));
            target = cur > back ? (cur - back) : 0;
        }
        Goto(target);
    }

    void GotoBookmark(int step)
    {
        std::size_t target = 0;
        bool found = false;
        {
            std::lock_guard lock(g_mutex);
            const std::size_t cur = g_fc.CurrentFrame();
            if (step > 0)
            {
                for (const Marker &m: g_replay.markers)
                {
                    if (m.frame > cur)
                    {
                        target = m.frame;
                        found = true;
                        break;
                    }
                }
            } else if (step < 0)
            {
                for (auto it = g_replay.markers.rbegin(); it != g_replay.markers.rend(); ++it)
                {
                    if (it->frame < cur)
                    {
                        target = it->frame;
                        found = true;
                        break;
                    }
                }
            }
        }
        if (found) Goto(target);
    }

    void Rewind()
    {
        std::size_t target = 0;
        {
            std::lock_guard lock(g_mutex);
            if (g_replay.FrameCount() == 0) return;
            const double curTime = g_fc.VirtualTime();
            const double dstTime = std::max(0.0, curTime - static_cast<double>(g_options.rewindSeconds));
            target = g_replay.FrameAtTime(dstTime);
            ++g_replay.rerecords;
        }
        Goto(target);
    }

    void KeyCameraFromView(std::uint32_t frame)
    {
        QueueCommand([frame]
        {
            auto *ctrl = game::Controller();
            if (!ctrl) return;
            constexpr float kUnrealToDeg = 360.f / 65536.f;
            CameraKey key;
            key.frame = frame;
            key.yaw = static_cast<float>(ctrl->Rotation.Yaw) * kUnrealToDeg;
            key.pitch = static_cast<float>(ctrl->Rotation.Pitch) * kUnrealToDeg;
            key.ease = Ease::Smooth;

            std::lock_guard lock(g_mutex);
            auto it = std::lower_bound(g_replay.camera.begin(), g_replay.camera.end(), frame,
                                       [](const CameraKey &k, std::uint32_t f) { return k.frame < f; });
            if (it != g_replay.camera.end() && it->frame == frame) *it = key;
            else g_replay.camera.insert(it, key);
            BumpRevision(true);
        });
    }

    void WithReplay(const std::function<void(Replay &)> &fn)
    {
        if (!fn) return;
        std::lock_guard lock(g_mutex);
        fn(g_replay);
        BumpRevision(true);
    }

    std::uint64_t ReplayRevision() { return g_revision.load(std::memory_order_acquire); }

    std::string ReplayBytes()
    {
        std::lock_guard lock(g_mutex);
        return g_replay.Serialize();
    }

    bool SetReplayBytes(const std::string &data, std::string *error)
    {
        Replay next;
        if (!next.Deserialize(data, error)) return false;
        std::lock_guard lock(g_mutex);
        g_replay = std::move(next);
        BumpRevision(true);
        return true;
    }

    bool LoadFile(const std::filesystem::path &path, std::string *error)
    {
        Replay next;
        const std::string ext = path.extension().string();
        bool ok = false;
        if (ext == ".json" || ext == ".JSON")
        {
            ok = next.ImportJson(path, error);
        } else if (ext == ".demo" || ext == ".DEMO")
        {
            Demo d;
            ok = d.LoadMtas(path, error);
            if (ok) next = Replay::FromMtasDemo(d);
        } else
        {
            ok = next.Load(path, error);
        }
        if (!ok) return false;
        std::lock_guard lock(g_mutex);
        g_replay = std::move(next);
        g_unsaved = false;
        BumpRevision(false);
        return true;
    }

    bool SaveFile(const std::filesystem::path &path, std::string *error)
    {
        std::lock_guard lock(g_mutex);
        const std::string ext = path.extension().string();
        bool ok = false;
        if (ext == ".json" || ext == ".JSON")
            ok = g_replay.ExportJson(path, error);
        else if (ext == ".demo" || ext == ".DEMO")
            ok = g_replay.ToMtasDemo().SaveMtas(path, error);
        else
            ok = g_replay.Save(path, error);
        if (ok) g_unsaved = false;
        return ok;
    }

    void Clear()
    {
        Stop();
        std::lock_guard lock(g_mutex);
        g_replay.Clear();
        g_unsaved = false;
        BumpRevision(false);
    }

    std::filesystem::path Folder() { return paths::Dir() / "replays"; }

    std::filesystem::path AutosaveFolder() { return Folder() / "autosaves"; }

    bool Unsaved()
    {
        std::lock_guard lock(g_mutex);
        return g_unsaved;
    }
} // namespace tas
