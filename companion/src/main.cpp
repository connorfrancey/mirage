// MirageCompanion: the 64-bit process beside the 32-bit game. It holds what does not fit in the game's address space:
// a store of named blobs (saved replays, configs, caches) and the background work that goes with them. The loader talks
// to it over the named pipe (kPipeName) and publishes state through the shared telemetry block (kTelemetryName).
// The loader starts it and ends it with a job object, so it never outlives the game.

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "mirage/companion_protocol.h"

namespace
{
    using namespace mirage::companion;

    constexpr DWORD kPipeBuffer = 64 * 1024;
    constexpr std::size_t kFrameSize = sizeof(MessageHeader) + kMaxPayload;

    std::wstring g_storeDir;               // %LOCALAPPDATA%\MirageCompanion\store
    TelemetryBlock* g_telemetry = nullptr; // Mapped on first use: the loader may start after us
    HANDLE g_telemetryMapping = nullptr;
    bool g_stop = false;

    // %LOCALAPPDATA%\MirageCompanion\store, created on first use
    bool PrepareStore()
    {
        wchar_t local[MAX_PATH]{};
        if (!GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH)) return false;
        const std::wstring base = std::wstring(local) + L"\\MirageCompanion";
        CreateDirectoryW(base.c_str(), nullptr);
        g_storeDir = base + L"\\store";
        CreateDirectoryW(g_storeDir.c_str(), nullptr);
        return true;
    }

    std::wstring PathFor(const char* key)
    {
        std::wstring name(key, key + std::strlen(key)); // Keys are [A-Za-z0-9_-] (IsValidKey): plain ASCII
        return g_storeDir + L"\\" + name + L".bin";
    }

    // Writes to a temporary file and renames it over the old one: a crash mid-write keeps the previous blob
    std::uint32_t SaveBlob(const char* key, const std::byte* data, std::size_t size)
    {
        const std::wstring path = PathFor(key);
        const std::wstring temp = path + L".tmp";
        HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return kStatusIoError;
        DWORD written = 0;
        const bool ok = WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr) && written == size;
        CloseHandle(file);
        if (!ok || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
        {
            DeleteFileW(temp.c_str());
            return kStatusIoError;
        }
        return kStatusOk;
    }

    std::uint32_t LoadBlob(const char* key, std::vector<std::byte>& out)
    {
        HANDLE file = CreateFileW(PathFor(key).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return GetLastError() == ERROR_FILE_NOT_FOUND ? kStatusNotFound : kStatusIoError;
        LARGE_INTEGER size{};
        std::uint32_t status = kStatusIoError;
        if (GetFileSizeEx(file, &size) && size.QuadPart <= static_cast<LONGLONG>(kMaxPayload))
        {
            out.resize(static_cast<std::size_t>(size.QuadPart));
            DWORD read = 0;
            if (ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &read, nullptr) && read == out.size())
                status = kStatusOk;
        }
        CloseHandle(file);
        return status;
    }

    // The newest sample, copied out of the ring. The loader may write the slot while we copy: the frame number tells the
    // reader which sample it got, and a torn one is the cost of not locking a 60 Hz writer.
    bool LatestSample(TelemetrySample& out)
    {
        if (!g_telemetry)
        {
            g_telemetryMapping = OpenFileMappingA(FILE_MAP_READ, FALSE, kTelemetryName);
            if (!g_telemetryMapping) return false;
            g_telemetry = static_cast<TelemetryBlock*>(
                MapViewOfFile(g_telemetryMapping, FILE_MAP_READ, 0, 0, sizeof(TelemetryBlock)));
            if (!g_telemetry) return false;
        }
        if (g_telemetry->magic != kMagic || g_telemetry->version != kVersion) return false;
        const std::uint32_t written = g_telemetry->writeIndex;
        if (written == 0) return false;
        out = g_telemetry->samples[(written - 1) % kRingCapacity];
        return true;
    }

    // Runs one request. Returns the status; `reply` receives the response payload.
    std::uint32_t Handle(Op op, const std::byte* payload, std::uint32_t size, std::vector<std::byte>& reply)
    {
        switch (op)
        {
            case Op::Ping:
            {
                const std::uint32_t version = kVersion;
                reply.resize(sizeof version);
                std::memcpy(reply.data(), &version, sizeof version);
                return kStatusOk;
            }
            case Op::Echo:
                reply.assign(payload, payload + size);
                return kStatusOk;
            case Op::SaveData:
            {
                if (size < kKeyChars) return kStatusBadRequest;
                char key[kKeyChars + 1]{};
                std::memcpy(key, payload, kKeyChars);
                if (!IsValidKey(key)) return kStatusBadRequest;
                if (!PrepareStore()) return kStatusIoError;
                return SaveBlob(key, payload + kKeyChars, size - kKeyChars);
            }
            case Op::LoadData:
            {
                if (size != kKeyChars) return kStatusBadRequest;
                char key[kKeyChars + 1]{};
                std::memcpy(key, payload, kKeyChars);
                if (!IsValidKey(key)) return kStatusBadRequest;
                if (!PrepareStore()) return kStatusIoError;
                return LoadBlob(key, reply);
            }
            case Op::LatestTelemetry:
            {
                if (size != 0) return kStatusBadRequest;
                TelemetrySample sample{};
                if (!LatestSample(sample)) return kStatusNotFound;
                reply.resize(sizeof sample);
                std::memcpy(reply.data(), &sample, sizeof sample);
                return kStatusOk;
            }
            case Op::Shutdown:
                g_stop = true;
                return kStatusOk;
        }
        return kStatusBadRequest;
    }

    void Serve(HANDLE pipe)
    {
        std::vector<std::byte> in(kFrameSize), out;
        while (!g_stop)
        {
            DWORD read = 0;
            if (!ReadFile(pipe, in.data(), static_cast<DWORD>(in.size()), &read, nullptr)) return; // Client closed
            MessageHeader request{};
            if (read >= sizeof request) std::memcpy(&request, in.data(), sizeof request);

            std::uint32_t status = kStatusBadRequest;
            out.clear();
            const bool framed = read >= sizeof request && request.magic == kMagic && request.version == kVersion &&
                                request.payloadSize == read - sizeof request;
            if (framed)
                status = Handle(static_cast<Op>(request.op), in.data() + sizeof request, request.payloadSize, out);

            MessageHeader response{};
            response.magic = kMagic;
            response.version = kVersion;
            response.op = request.op;
            response.requestId = request.requestId;
            response.status = status;
            response.payloadSize = status == kStatusOk ? static_cast<std::uint32_t>(out.size()) : 0;

            std::vector<std::byte> frame(sizeof response + response.payloadSize);
            std::memcpy(frame.data(), &response, sizeof response);
            if (response.payloadSize) std::memcpy(frame.data() + sizeof response, out.data(), response.payloadSize);
            DWORD written = 0;
            if (!WriteFile(pipe, frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr)) return;
        }
    }
} // namespace

int wmain()
{
    if (!PrepareStore()) return 1;

    // One companion per session: the first pipe instance is exclusive
    bool first = true;
    while (!g_stop)
    {
        DWORD flags = PIPE_ACCESS_DUPLEX;
        if (first) flags |= FILE_FLAG_FIRST_PIPE_INSTANCE;
        HANDLE pipe = CreateNamedPipeA(kPipeName, flags, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                                       PIPE_UNLIMITED_INSTANCES, kPipeBuffer, kPipeBuffer, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE)
        {
            // Another companion holds the pipe: this one has nothing to do
            return first && GetLastError() == ERROR_ACCESS_DENIED ? 0 : 1;
        }
        first = false;
        if (ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) Serve(pipe);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
    if (g_telemetry) UnmapViewOfFile(g_telemetry);
    if (g_telemetryMapping) CloseHandle(g_telemetryMapping);
    return 0;
}
