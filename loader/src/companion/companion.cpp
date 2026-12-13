#include "companion/companion.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <spdlog/spdlog.h>

namespace mirage::companion
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        constexpr DWORD kReplyTimeoutMs = 2000; // A companion that stops answering must not stall the queue for long
        constexpr std::size_t kMaxQueued = 64;
        constexpr auto kLaunchEvery = std::chrono::seconds(5);

        struct Pending
        {
            Op op;
            std::vector<std::byte> payload;
            Reply reply;
        };

        // One static instance: the worker is the only thread that touches the pipe. The game thread only enqueues, and
        // publishes into the mapping under `mappingMutex`, so Stop() can unmap it without a publisher still writing.
        struct Link
        {
            std::atomic<bool> running{false};
            std::atomic<bool> connected{false};

            std::mutex mappingMutex;
            HANDLE mapping = nullptr;
            TelemetryBlock* block = nullptr;

            HANDLE job = nullptr; // Kill-on-close: the companion ends with the game, even if the game crashes
            std::filesystem::path exe;
            bool warnedMissing = false;
            Clock::time_point lastLaunch{};

            std::thread worker;
            std::mutex mutex; // Guards queue, stopping, nextRequestId
            std::condition_variable wake;
            std::deque<Pending> queue;
            bool stopping = false;
            std::uint32_t nextRequestId = 1;
        };

        Link g_link;

        // Overlapped transfer with a timeout. Returns false when the pipe fails or the companion is too slow.
        bool Transfer(HANDLE pipe, HANDLE event, bool write, void* data, DWORD size, DWORD& transferred)
        {
            OVERLAPPED ov{};
            ov.hEvent = event;
            const BOOL started = write ? WriteFile(pipe, data, size, nullptr, &ov) : ReadFile(pipe, data, size, nullptr, &ov);
            if (!started && GetLastError() != ERROR_IO_PENDING) return false;
            if (WaitForSingleObject(event, kReplyTimeoutMs) != WAIT_OBJECT_0)
            {
                CancelIoEx(pipe, &ov);
                GetOverlappedResult(pipe, &ov, &transferred, TRUE); // Wait out the cancel before ov goes away
                return false;
            }
            return GetOverlappedResult(pipe, &ov, &transferred, FALSE) != FALSE;
        }

        // Launches the companion once, suspended and then assigned to the job, so it cannot outlive the game.
        void Launch(Link& link)
        {
            if (link.exe.empty() || !std::filesystem::exists(link.exe))
            {
                if (!link.warnedMissing)
                    spdlog::info("Companion: {} not found next to the mod folder; companion features are off",
                                 link.exe.filename().string());
                link.warnedMissing = true;
                return;
            }
            STARTUPINFOW si{};
            si.cb = sizeof si;
            PROCESS_INFORMATION pi{};
            std::wstring cmd = L"\"" + link.exe.wstring() + L"\"";
            const std::wstring dir = link.exe.parent_path().wstring();
            if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                                CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi))
            {
                spdlog::warn("Companion: could not start it (error {})", GetLastError());
                return;
            }
            if (link.job) AssignProcessToJobObject(link.job, pi.hProcess);
            ResumeThread(pi.hThread);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            spdlog::info("Companion: started {}", link.exe.filename().string());
        }

        // The pipe to a companion, or nullptr when none answers yet. Launches one when none exists.
        HANDLE OpenPipe(Link& link)
        {
            HANDLE pipe = CreateFileA(kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_OVERLAPPED, nullptr);
            if (pipe == INVALID_HANDLE_VALUE)
            {
                if (GetLastError() == ERROR_FILE_NOT_FOUND && Clock::now() - link.lastLaunch >= kLaunchEvery)
                {
                    link.lastLaunch = Clock::now();
                    Launch(link);
                }
                return nullptr;
            }
            DWORD mode = PIPE_READMODE_MESSAGE;
            SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);
            return pipe;
        }

        // One request and its response on an open pipe. False when the exchange fails or the reply does not match.
        bool Exchange(HANDLE pipe, HANDLE event, std::uint32_t requestId, const Pending& job, std::uint32_t& status,
                      std::vector<std::byte>& reply)
        {
            std::vector<std::byte> frame(sizeof(MessageHeader) + job.payload.size());
            MessageHeader header{};
            header.magic = kMagic;
            header.version = kVersion;
            header.op = static_cast<std::uint32_t>(job.op);
            header.requestId = requestId;
            header.payloadSize = static_cast<std::uint32_t>(job.payload.size());
            std::memcpy(frame.data(), &header, sizeof header);
            if (!job.payload.empty()) std::memcpy(frame.data() + sizeof header, job.payload.data(), job.payload.size());

            DWORD transferred = 0;
            if (!Transfer(pipe, event, true, frame.data(), static_cast<DWORD>(frame.size()), transferred)) return false;

            std::vector<std::byte> incoming(sizeof(MessageHeader) + kMaxPayload);
            if (!Transfer(pipe, event, false, incoming.data(), static_cast<DWORD>(incoming.size()), transferred))
                return false;
            if (transferred < sizeof(MessageHeader)) return false;

            MessageHeader answer{};
            std::memcpy(&answer, incoming.data(), sizeof answer);
            if (answer.magic != kMagic || answer.version != kVersion || answer.requestId != requestId ||
                answer.op != header.op || answer.payloadSize != transferred - sizeof(MessageHeader))
                return false;
            status = answer.status;
            reply.assign(incoming.begin() + sizeof(MessageHeader), incoming.begin() + transferred);
            return true;
        }

        void Run(Link& link)
        {
            HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            HANDLE pipe = nullptr;
            while (true)
            {
                if (!pipe)
                {
                    pipe = OpenPipe(link);
                    link.connected = pipe != nullptr;
                    if (!pipe)
                    {
                        std::unique_lock lock(link.mutex);
                        if (link.wake.wait_for(lock, std::chrono::milliseconds(500), [&] { return link.stopping; }))
                            break;
                        continue;
                    }
                }

                Pending job;
                {
                    std::unique_lock lock(link.mutex);
                    link.wake.wait_for(lock, std::chrono::milliseconds(100),
                                       [&] { return link.stopping || !link.queue.empty(); });
                    if (link.stopping) break;
                    if (link.queue.empty()) continue;
                    job = std::move(link.queue.front());
                    link.queue.pop_front();
                }

                std::uint32_t requestId = 0;
                {
                    std::lock_guard lock(link.mutex);
                    requestId = link.nextRequestId++;
                }
                std::uint32_t status = kStatusUnreachable;
                std::vector<std::byte> reply;
                if (Exchange(pipe, event, requestId, job, status, reply))
                {
                    if (job.reply) job.reply(status, reply);
                    continue;
                }
                // The companion went away or spoke out of turn: drop the pipe and reconnect on the next pass
                CloseHandle(pipe);
                pipe = nullptr;
                link.connected = false;
                if (job.reply) job.reply(kStatusUnreachable, {});
            }

            // Stopping: whatever is still queued gets its answer now
            if (pipe) CloseHandle(pipe);
            link.connected = false;
            std::deque<Pending> rest;
            {
                std::lock_guard lock(link.mutex);
                rest.swap(link.queue);
            }
            for (Pending& job: rest)
                if (job.reply) job.reply(kStatusUnreachable, {});
            if (event) CloseHandle(event);
        }
    } // namespace

    bool Start(const std::filesystem::path& dir)
    {
        if (g_link.running.load()) return true;

        g_link.mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                            static_cast<DWORD>(sizeof(TelemetryBlock)), kTelemetryName);
        if (!g_link.mapping)
        {
            spdlog::warn("Companion: telemetry mapping failed (error {}); companion features are off", GetLastError());
            return false;
        }
        g_link.block = static_cast<TelemetryBlock*>(
            MapViewOfFile(g_link.mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(TelemetryBlock)));
        if (!g_link.block)
        {
            CloseHandle(g_link.mapping);
            g_link.mapping = nullptr;
            spdlog::warn("Companion: could not map the telemetry block (error {})", GetLastError());
            return false;
        }
        g_link.block->magic = kMagic;
        g_link.block->version = kVersion;
        g_link.block->capacity = kRingCapacity;

        g_link.job = CreateJobObjectA(nullptr, nullptr);
        if (g_link.job)
        {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(g_link.job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
        }
        g_link.exe = dir / kCompanionExe;
        {
            std::lock_guard lock(g_link.mutex);
            g_link.stopping = false;
        }
        g_link.running = true;
        g_link.worker = std::thread([] { Run(g_link); });
        return true;
    }

    void Stop()
    {
        if (!g_link.running.exchange(false)) return;
        {
            std::lock_guard lock(g_link.mutex);
            g_link.stopping = true;
        }
        g_link.wake.notify_all();
        if (g_link.worker.joinable()) g_link.worker.join();

        {
            std::lock_guard lock(g_link.mappingMutex);
            if (g_link.block) UnmapViewOfFile(g_link.block);
            g_link.block = nullptr;
        }
        if (g_link.mapping) CloseHandle(g_link.mapping);
        g_link.mapping = nullptr;
        if (g_link.job) CloseHandle(g_link.job); // Ends the companion if it is still up
        g_link.job = nullptr;
    }

    bool Connected() { return g_link.connected.load(); }

    void PublishTelemetry(const TelemetrySample& sample)
    {
        std::lock_guard lock(g_link.mappingMutex);
        TelemetryBlock* block = g_link.block;
        if (!block) return;
        std::atomic_ref<std::uint32_t> writeIndex(block->writeIndex);
        const std::uint32_t index = writeIndex.load(std::memory_order_relaxed);
        block->samples[index % kRingCapacity] = sample;
        writeIndex.store(index + 1, std::memory_order_release);
    }

    bool Request(Op op, std::span<const std::byte> payload, Reply reply)
    {
        if (!g_link.running.load() || payload.size() > kMaxPayload) return false;
        {
            std::lock_guard lock(g_link.mutex);
            if (g_link.stopping || g_link.queue.size() >= kMaxQueued) return false;
            g_link.queue.push_back(Pending{op, std::vector<std::byte>(payload.begin(), payload.end()), std::move(reply)});
        }
        g_link.wake.notify_one();
        return true;
    }
} // namespace mirage::companion
