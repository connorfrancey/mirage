#include "tas/engine.h"
#include "runtime/engine/symbols.h"
#include "game/game.h"
#include "game/object_ref.h"

#include <Windows.h>

#include "core/hooking.h"
#include "game/uobject.h"

#include "sdk/SDK.hpp"
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <intrin.h>
#include <mutex>
#include <unordered_set>

namespace tas::engine
{
    namespace
    {
        // While the virtual clock runs, the game thread sees a 10 MHz performance counter (what mtas uses too): the same tick
        // values on every machine, whatever its real counter frequency.
        constexpr long long kVirtualFrequency = 10'000'000;

        std::atomic<bool> g_available{false};
        std::atomic<DWORD> g_gameThread{0};

        // Engine time globals (found next to the frame timing function, see Init)
        double *g_delta = nullptr; // this frame's delta seconds
        double *g_current = nullptr; // current time (seconds)
        double *g_last = nullptr; // previous frame's time
        double *g_secondsPerCycle = nullptr; // 1 / performance counter frequency
        double g_realSecondsPerCycle = 0.0;

        std::atomic<FrameHandler> g_frameHandler{nullptr};
        std::atomic<InputFilter> g_inputFilter{nullptr};
        std::atomic<InputMonitor> g_inputMonitor{nullptr};

        // Virtual clock (game thread)
        std::atomic<bool> g_virtual{false}; // read by every thread that asks for the time
        std::atomic<bool> g_suspended{false}; // SuspendVirtualClock
        long long g_virtualTicks = 0; // counter value at the start of this frame
        long long g_frameTicks = 1; // length of this frame in ticks
        long long g_calls = 0; // QueryPerformanceCounter calls this frame
        double g_virtualSeconds = 0.0;

        // Deterministic rand() override (for mtas parity, where rand() returns 16383)
        std::atomic<bool> g_fixedRand{false};
        std::atomic<int> g_fixedRandValue{16383};

        // Input
        thread_local int t_injectDepth = 0;
        std::mutex g_inputMutex;
        void *g_lastClient = nullptr; // `this` and viewport of the last real input call
        void *g_lastViewport = nullptr;
        std::uintptr_t g_inputGlobal = 0; // mtas: **global = the viewport, client at +0x20, FViewport at +4

        // Pending one-shot GetKeyState answers (1 = down, 2 = up), matching mtas's GetKeyStateKeyboard
        std::array<std::atomic<uint8_t>, 256> g_pendingKeyState{};

        // Keys currently held down via Inject(), packed as (nameIndex << 32) | uint32(nameNumber)
        std::unordered_set<std::uint64_t> g_heldKeys;

        using Time_t = void(__fastcall*)(void *, void *);
        using InputKey_t = int(__thiscall*)(void *, void *, int, int, int, int, float, int);
        using InputAxis_t = int(__thiscall*)(void *, void *, int, int, int, float, float, int);
        using QPC_t = BOOL(WINAPI*)(LARGE_INTEGER *);
        using TickCount_t = DWORD(WINAPI*)();
        using TickCount64_t = ULONGLONG(WINAPI*)();
        using GetKeyState_t = SHORT(WINAPI*)(int);
        using srand_t = void(__cdecl*)(unsigned);
        using rand_t = int(__cdecl*)();

        Time_t oTime = nullptr;
        InputKey_t oInputKey = nullptr;
        InputAxis_t oInputAxis = nullptr;
        QPC_t oQPC = nullptr;
        QPC_t oQPF = nullptr;
        TickCount_t oGetTickCount = nullptr;
        TickCount64_t oGetTickCount64 = nullptr;
        TickCount_t oTimeGetTime = nullptr;
        GetKeyState_t oGetKeyState = nullptr;
        srand_t g_srand = nullptr;
        rand_t oRand = nullptr;

        struct InjectGuard
        {
            InjectGuard() { ++t_injectDepth; }
            ~InjectGuard() { --t_injectDepth; }
            InjectGuard(const InjectGuard &) = delete;
            InjectGuard &operator=(const InjectGuard &) = delete;
        };

        std::uint64_t KeyId(int index, int number)
        {
            return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(index)) << 32) |
                   static_cast<std::uint32_t>(number);
        }

        bool OnGameThreadVirtual()
        {
            return g_virtual.load(std::memory_order_relaxed) && !g_suspended.load(std::memory_order_relaxed) &&
                   GetCurrentThreadId() == g_gameThread.load(std::memory_order_relaxed);
        }

        // Safe readable-memory check using VirtualQuery (avoids deprecated IsBadReadPtr guard-page faults).
        bool IsReadable(std::uintptr_t at, std::size_t size)
        {
            if (at < 0x10000 || size == 0) return false;
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(reinterpret_cast<const void *>(at), &mbi, sizeof mbi) != sizeof mbi) return false;
            if (mbi.State != MEM_COMMIT) return false;
            const DWORD prot = mbi.Protect;
            if ((prot & (PAGE_NOACCESS | PAGE_GUARD)) != 0) return false;
            constexpr DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                        PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
            if ((prot & kReadable) == 0) return false;
            const auto regionEnd = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            return at + size <= regionEnd;
        }

        // ---- hooks ------------------------------------------------------------------------------------------------------------
        // The engine's frame timing (mtas: "UpdateEngine"). Takes no arguments; ecx/edx are passed through untouched in case it
        // is a member function.
        std::uintptr_t g_callerStack = 0; // the game thread's stack pointer where the engine called the frame timing

        void __fastcall TimeHook(void *ecx, void *edx)
        {
            g_gameThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
            g_callerStack = reinterpret_cast<std::uintptr_t>(_AddressOfReturnAddress());
            if (const auto handler = g_frameHandler.load(std::memory_order_acquire); handler && handler()) return;
            oTime(ecx, edx);
        }

        BOOL WINAPI QpcHook(LARGE_INTEGER *out)
        {
            if (out && OnGameThreadVirtual())
            {
                // Moves forward a tick per call so time never stands still inside a frame, but never into the next frame.
                out->QuadPart = g_virtualTicks + g_calls;
                if (g_calls + 1 < g_frameTicks) ++g_calls;
                return TRUE;
            }
            return oQPC(out);
        }

        BOOL WINAPI QpfHook(LARGE_INTEGER *out)
        {
            if (out && OnGameThreadVirtual())
            {
                out->QuadPart = kVirtualFrequency;
                return TRUE;
            }
            return oQPF(out);
        }

        DWORD WINAPI GetTickCountHook()
        {
            if (OnGameThreadVirtual()) return static_cast<DWORD>(g_virtualSeconds * 1000.0);
            return oGetTickCount();
        }

        ULONGLONG WINAPI GetTickCount64Hook()
        {
            if (OnGameThreadVirtual()) return static_cast<ULONGLONG>(g_virtualSeconds * 1000.0);
            return oGetTickCount64 ? oGetTickCount64() : GetTickCountHook();
        }

        DWORD WINAPI TimeGetTimeHook()
        {
            if (OnGameThreadVirtual()) return static_cast<DWORD>(g_virtualSeconds * 1000.0);
            return oTimeGetTime ? oTimeGetTime() : GetTickCountHook();
        }

        SHORT WINAPI GetKeyStateHook(int vk)
        {
            if (vk > 0 && vk < 256 && GetCurrentThreadId() == g_gameThread.load(std::memory_order_relaxed))
            {
                const uint8_t pending = g_pendingKeyState[static_cast<std::size_t>(vk)].exchange(
                    0, std::memory_order_acq_rel);
                if (pending == 1) return static_cast<SHORT>(0x8000);
                if (pending == 2) return 0;
            }
            return oGetKeyState ? oGetKeyState(vk) : 0;
        }

        int __cdecl RandHook()
        {
            if (g_fixedRand.load(std::memory_order_relaxed) &&
                GetCurrentThreadId() == g_gameThread.load(std::memory_order_relaxed))
                return g_fixedRandValue.load(std::memory_order_relaxed);
            return oRand ? oRand() : 0;
        }

        int __fastcall InputKeyHook(void *self, void * /*edx*/, void *viewport, int controllerId, int nameIndex,
                                    int nameNumber,
                                    int event, float amount, int gamepad)
        {
            if (t_injectDepth == 0)
            {
                {
                    std::lock_guard lock(g_inputMutex);
                    g_lastClient = self;
                    g_lastViewport = viewport;
                }
                if (const auto filter = g_inputFilter.load(std::memory_order_acquire))
                {
                    RawInput in;
                    in.nameIndex = nameIndex;
                    in.nameNumber = nameNumber;
                    in.event = event;
                    in.value = amount;
                    in.gamepad = gamepad != 0;
                    in.controllerId = controllerId;
                    if (filter(in)) return 0;
                }
                if (const auto monitor = g_inputMonitor.load(std::memory_order_acquire))
                {
                    RawInput in;
                    in.nameIndex = nameIndex;
                    in.nameNumber = nameNumber;
                    in.event = event;
                    in.value = amount;
                    in.gamepad = gamepad != 0;
                    in.controllerId = controllerId;
                    monitor(in);
                }
            }
            return oInputKey(self, viewport, controllerId, nameIndex, nameNumber, event, amount, gamepad);
        }

        int __fastcall InputAxisHook(void *self, void * /*edx*/, void *viewport, int controllerId, int nameIndex,
                                     int nameNumber,
                                     float delta, float deltaTime, int gamepad)
        {
            if (t_injectDepth == 0)
            {
                {
                    std::lock_guard lock(g_inputMutex);
                    g_lastClient = self;
                    g_lastViewport = viewport;
                }
                if (const auto filter = g_inputFilter.load(std::memory_order_acquire))
                {
                    RawInput in;
                    in.nameIndex = nameIndex;
                    in.nameNumber = nameNumber;
                    in.axis = true;
                    in.value = delta;
                    in.value2 = deltaTime;
                    in.gamepad = gamepad != 0;
                    in.controllerId = controllerId;
                    if (filter(in)) return 0;
                }
                if (const auto monitor = g_inputMonitor.load(std::memory_order_acquire))
                {
                    RawInput in;
                    in.nameIndex = nameIndex;
                    in.nameNumber = nameNumber;
                    in.axis = true;
                    in.value = delta;
                    in.value2 = deltaTime;
                    in.gamepad = gamepad != 0;
                    in.controllerId = controllerId;
                    monitor(in);
                }
            }
            return oInputAxis(self, viewport, controllerId, nameIndex, nameNumber, delta, deltaTime, gamepad);
        }

        // ---- helpers ----------------------------------------------------------------------------------------------------------
        bool InImage(const void *p)
        {
            const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
            const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
            const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
            const auto a = reinterpret_cast<std::uintptr_t>(p);
            return a >= base && a < base + nt->OptionalHeader.SizeOfImage;
        }

        bool Hook(void *target, void *detour, void **original, const char *what)
        {
            if (!target)
            {
                spdlog::warn("TAS: target {} not found", what);
                return false;
            }
            if (const hooking::Status st = hooking::Install(target, detour, original, what); !st)
            {
                spdlog::error("TAS: could not hook {}: {}", what, st.error);
                return false;
            }
            return true;
        }

        bool HookApi(const wchar_t *module, const char *name, void *detour, void **original)
        {
            HMODULE m = GetModuleHandleW(module);
            void *target = m ? reinterpret_cast<void *>(GetProcAddress(m, name)) : nullptr;
            return Hook(target, detour, original, name);
        }

        template<class T>
        T ReadPtr(std::uintptr_t at)
        {
            if (!IsReadable(at, sizeof(T))) return T{};
            return *reinterpret_cast<const T *>(at);
        }

        // The viewport client and viewport to inject into: mtas's pointer chain if it resolves, else the last real call's.
        bool InputTarget(void *&client, void *&viewport)
        {
            if (g_inputGlobal)
            {
                const auto p1 = ReadPtr<std::uintptr_t>(g_inputGlobal);
                const auto viewportObj = ReadPtr<std::uintptr_t>(p1);
                const auto c = ReadPtr<std::uintptr_t>(viewportObj + 0x20);
                if (viewportObj && c && IsReadable(c, sizeof(void *)) && IsReadable(viewportObj + 4, sizeof(void *)))
                {
                    client = reinterpret_cast<void *>(c);
                    viewport = reinterpret_cast<void *>(viewportObj + 4);
                    return true;
                }
            }
            std::lock_guard lock(g_inputMutex);
            client = g_lastClient;
            viewport = g_lastViewport;
            return client && viewport && IsReadable(reinterpret_cast<std::uintptr_t>(client), sizeof(void *)) &&
                   IsReadable(reinterpret_cast<std::uintptr_t>(viewport), sizeof(void *));
        }

        Classes::UGameViewportClient *GameViewport()
        {
            static game::ObjectRef<Classes::UGameEngine> engine{"Game engine"};
            auto *e = engine.Find([](Classes::UObject *o)
            {
                return game::IsA(o, Classes::UGameEngine::StaticClass()) && !game::IsDefaultObject(o);
            });
            return e ? e->GameViewport : nullptr;
        }
    } // namespace

    bool Init()
    {
        if (g_available.load(std::memory_order_acquire)) return true;

        // Frame timing and the time globals, located exactly as in mtas (MainHooks): the pattern sits inside the timing
        // function, the globals are operands of the instructions that follow it.
        auto *p = mirage::symbols::Find<std::uint8_t>("FrameTimingAnchor"); // runtime/engine/symbols.toml
        if (!p)
        {
            spdlog::error("TAS: frame timing pattern not found: TAS/replays are unavailable");
            return false;
        }
        const std::uint8_t *at = p + 7;
        g_delta = *reinterpret_cast<double * const*>(at + 2);
        g_current = *reinterpret_cast<double * const*>(at + 8);
        g_last = *reinterpret_cast<double * const*>(at + 14);
        g_secondsPerCycle = *reinterpret_cast<double * const*>(at + 49);
        void *timeFn = const_cast<std::uint8_t *>(at - 78);
        if (!InImage(g_delta) || !InImage(g_current) || !InImage(g_last) || !InImage(g_secondsPerCycle))
        {
            spdlog::error("TAS: the time globals don't point into the game: unsupported game version?");
            g_delta = g_current = g_last = g_secondsPerCycle = nullptr;
            return false;
        }
        g_realSecondsPerCycle = *g_secondsPerCycle;
        mirage::symbols::Provide("FrameTiming", reinterpret_cast<std::uintptr_t>(timeFn), "code",
                                 "The frame timing function (the frame's delta time)");
        spdlog::info("TAS: timing at {}, delta {} current {} last {} seconds/cycle {} ({:.3g})", timeFn,
                     static_cast<void *>(g_delta), static_cast<void *>(g_current), static_cast<void *>(g_last),
                     static_cast<void *>(g_secondsPerCycle), g_realSecondsPerCycle);

        void *inputKey = mirage::symbols::Find<void>("InputKey");
        void *inputAxis = mirage::symbols::Find<void>("InputAxis");
        if (!inputKey || !inputAxis)
        {
            spdlog::error("TAS: input patterns not found: TAS/replays are unavailable");
            return false;
        }
        if (const std::uintptr_t ig = mirage::symbols::Find("InputGlobal"))
            g_inputGlobal = ig;
        else
            spdlog::warn("TAS: input base pattern not found, injecting through the last real input's viewport");

        if (HMODULE crt = GetModuleHandleW(L"msvcr80.dll"))
        {
            g_srand = reinterpret_cast<srand_t>(GetProcAddress(crt, "srand"));
            if (void *randFn = reinterpret_cast<void *>(GetProcAddress(crt, "rand")))
                Hook(randFn, reinterpret_cast<void *>(&RandHook), reinterpret_cast<void **>(&oRand), "msvcr80!rand");
        }
        if (!g_srand) spdlog::warn("TAS: msvcr80!srand not found: random events won't be seeded (runs may desync)");

        bool ok = Hook(timeFn, reinterpret_cast<void *>(&TimeHook), reinterpret_cast<void **>(&oTime),
                       "frame timing") &&
                  Hook(inputKey, reinterpret_cast<void *>(&InputKeyHook), reinterpret_cast<void **>(&oInputKey),
                       "InputKey") &&
                  Hook(inputAxis, reinterpret_cast<void *>(&InputAxisHook), reinterpret_cast<void **>(&oInputAxis),
                       "InputAxis") &&
                  HookApi(L"kernel32.dll", "QueryPerformanceCounter", reinterpret_cast<void *>(&QpcHook),
                          reinterpret_cast<void **>(&oQPC)) &&
                  HookApi(L"kernel32.dll", "QueryPerformanceFrequency", reinterpret_cast<void *>(&QpfHook),
                          reinterpret_cast<void **>(&oQPF)) &&
                  HookApi(L"kernel32.dll", "GetTickCount", reinterpret_cast<void *>(&GetTickCountHook),
                          reinterpret_cast<void **>(&oGetTickCount));
        if (!ok) return false;
        // Optional: not every Windows/game setup has these loaded.
        HookApi(L"kernel32.dll", "GetTickCount64", reinterpret_cast<void *>(&GetTickCount64Hook),
                reinterpret_cast<void **>(&oGetTickCount64));
        if (GetModuleHandleW(L"winmm.dll"))
            HookApi(L"winmm.dll", "timeGetTime", reinterpret_cast<void *>(&TimeGetTimeHook),
                    reinterpret_cast<void **>(&oTimeGetTime));
        if (GetModuleHandleW(L"user32.dll"))
            HookApi(L"user32.dll", "GetKeyState", reinterpret_cast<void *>(&GetKeyStateHook),
                    reinterpret_cast<void **>(&oGetKeyState));

        g_available.store(true, std::memory_order_release);
        spdlog::info("TAS ready");
        return true;
    }

    void Shutdown()
    {
        g_frameHandler.store(nullptr, std::memory_order_release);
        g_inputFilter.store(nullptr, std::memory_order_release);
        g_inputMonitor.store(nullptr, std::memory_order_release);
        g_fixedRand.store(false, std::memory_order_release);
        g_suspended.store(false, std::memory_order_release);
        for (auto &slot: g_pendingKeyState) slot.store(0, std::memory_order_relaxed);
        UseVirtualClock(false);
        SetWorldRendering(true);
        ResetInputTarget();
        g_heldKeys.clear();
    }

    bool Available() { return g_available.load(std::memory_order_acquire); }

    std::uintptr_t CallerStack() { return g_callerStack; }

    bool IsGameThread() { return GetCurrentThreadId() == g_gameThread.load(std::memory_order_relaxed); }

    void SetFrameHandler(FrameHandler handler) { g_frameHandler.store(handler, std::memory_order_release); }

    void UseVirtualClock(bool on)
    {
        if (!g_secondsPerCycle || !g_current || !g_last) return;
        if (on == g_virtual.load(std::memory_order_relaxed)) return;
        g_virtual.store(on, std::memory_order_release);
        if (on)
        {
            g_calls = 0;
            g_frameTicks = 1;
            *g_secondsPerCycle = 1.0 / static_cast<double>(kVirtualFrequency);
        } else
        {
            // Hand the engine back a clock it can continue from: real time everywhere, so its next delta is small.
            *g_secondsPerCycle = g_realSecondsPerCycle;
            const double now = RealSeconds();
            *g_current = now;
            *g_last = now;
        }
    }

    void SetFrameTime(double seconds, double dt)
    {
        if (!g_delta || !g_current || !g_last) return;
        if (!std::isfinite(dt) || dt <= 0.0) dt = 1.0 / 60.0;
        if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
        g_virtualSeconds = seconds;
        g_virtualTicks = std::llround(seconds * static_cast<double>(kVirtualFrequency));
        g_frameTicks = std::max<long long>(1, std::llround(dt * static_cast<double>(kVirtualFrequency)));
        g_calls = 0;
        *g_delta = dt;
        *g_current = seconds;
        *g_last = seconds - dt;
    }

    double RealSeconds()
    {
        LARGE_INTEGER t{}, f{};
        (oQPC ? oQPC : &QueryPerformanceCounter)(&t);
        (oQPF ? oQPF : &QueryPerformanceFrequency)(&f);
        return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart ? f.QuadPart : 1);
    }

    void SuspendVirtualClock(bool suspend) { g_suspended.store(suspend, std::memory_order_release); }

    void SetInputFilter(InputFilter filter) { g_inputFilter.store(filter, std::memory_order_release); }
    void SetInputMonitor(InputMonitor monitor) { g_inputMonitor.store(monitor, std::memory_order_release); }

    void SetPendingKeyState(int vk, bool down)
    {
        if (vk > 0 && vk < 256)
            g_pendingKeyState[static_cast<std::size_t>(vk)].store(down ? 1 : 2, std::memory_order_release);
    }

    void ResetInputTarget()
    {
        std::lock_guard lock(g_inputMutex);
        g_lastClient = nullptr;
        g_lastViewport = nullptr;
        for (auto &slot: g_pendingKeyState) slot.store(0, std::memory_order_relaxed);
    }

    void ReleaseAllHeldKeys()
    {
        if (g_heldKeys.empty()) return;
        std::vector<std::uint64_t> toRelease(g_heldKeys.begin(), g_heldKeys.end());
        g_heldKeys.clear();
        for (std::uint64_t id: toRelease)
        {
            RawInput up;
            up.nameIndex = static_cast<int>(id >> 32);
            up.nameNumber = static_cast<int>(id & 0xFFFFFFFFu);
            up.event = 1; // Released
            up.value = 0.f;
            Inject(up);
        }
    }

    bool Inject(const RawInput &in)
    {
        if (!oInputKey || !oInputAxis) return false;
        void *client = nullptr;
        void *viewport = nullptr;
        if (!InputTarget(client, viewport)) return false;

        if (!in.axis && in.nameIndex != 0)
        {
            const std::uint64_t id = KeyId(in.nameIndex, in.nameNumber);
            if (in.event == 0 || in.event == 3) g_heldKeys.insert(id);
            else if (in.event == 1) g_heldKeys.erase(id);
        }

        if (const auto monitor = g_inputMonitor.load(std::memory_order_acquire)) monitor(in);
        InjectGuard guard;
        if (in.axis)
            oInputAxis(client, viewport, in.controllerId, in.nameIndex, in.nameNumber, in.value, in.value2, in.gamepad);
        else
            oInputKey(client, viewport, in.controllerId, in.nameIndex, in.nameNumber, in.event, in.value, in.gamepad);
        return true;
    }

    void SeedRand(std::uint32_t seed)
    {
        if (g_srand) g_srand(seed);
    }

    void SetFixedRand(bool on, int value)
    {
        g_fixedRandValue.store(value, std::memory_order_release);
        g_fixedRand.store(on, std::memory_order_release);
    }

    void SetWorldRendering(bool on)
    {
        if (auto *vp = GameViewport()) vp->bDisableWorldRendering = on ? 0 : 1;
    }

    std::uint32_t GameStamp()
    {
        const auto base = reinterpret_cast<const std::uint8_t *>(GetModuleHandleW(nullptr));
        const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
        return reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew)->FileHeader.TimeDateStamp;
    }
} // namespace tas::engine
