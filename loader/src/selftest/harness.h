#pragma once
// Internal harness shared by the self-test suites under loader/src/selftest/.
// The public entry points remain in loader/src/selftest.h.

#include "selftest.h"
#include "core/module.h"

#if MIRAGE_GAME
#include "game/game.h"
#include "sdk/SDK.hpp"
#endif

#include <atomic>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace selftest::detail
{
    struct Options
    {
        std::vector<std::string> modTests;
        // "Mod tests": only these mods' tests (all when empty): `mirage mod test`
        std::string map = "edge_p";
        int checkpoint = 2; // 0/1 = start of the level: the Prologue's intro cutscene holds the player there
        unsigned ticks = 10; // Engine ticks (and frames) each module stays on
        std::set<std::string> only, skip;
        bool quit = true;
        // The engine's frame rate cap (62) off while testing, and TAS playbacks that don't depend on pacing as fast as they
        // go: the waits count frames and ticks, so they pass as fast as the PC draws. Off: the game as players run it.
        bool fast = true;
        bool keepLevel = false; // Run from the menu: test in the level the player is in (no level load)
        bool safeMode = false; // mirage game-test --safe-mode: the tool planted the start marker, so no mod loads
    };

    struct Step
    {
        std::string name;
        bool ok = true;
        std::vector<std::string> problems, notes;
        double seconds = 0.0;
    };

    // Records the frame/tick counters and the log position when a step starts, and checks them when it ends.
    class Probe
    {
    public:
        explicit Probe(Step &step);

        // `minFrames` frames must have been drawn, the game must have ticked (unless a level load may have stopped it),
        // and nothing may have logged an error. Warnings become notes.
        void Check(unsigned minFrames, bool expectTicks);

        // An error the step causes on purpose (a crash it provokes): log lines containing `part` aren't problems
        void Expect(std::string part);

        void Problem(std::string text);

    private:
        Step &step_;
        std::vector<std::string> expected_;
        unsigned frames_ = 0;
        unsigned long long ticks_ = 0;
        std::uint64_t logId_ = 0;
        std::uint64_t start_ = 0;
    };

    // ---- Shared runner state ----------------------------------------------------------------------------------------
    extern Options g_options;
    extern bool g_aborted;

    // ---- String helpers ---------------------------------------------------------------------------------------------
    std::string Lower(std::string s);
    std::string Trim(const std::string &s);
    std::set<std::string> SplitList(const std::string &s);

    // ---- Step lifecycle ---------------------------------------------------------------------------------------------
    Step &Begin(std::string name);
    void End(Step &s);

    // ---- Waiting and thread dispatch --------------------------------------------------------------------------------
    bool Wait(double seconds);
    bool WaitFor(double seconds, const std::function<bool()> &cond);
    bool WaitTicks(unsigned n, double timeout = 10.0);
    bool OnRenderThread(std::function<void()> fn, double timeout = 5.0);

#if MIRAGE_GAME
    extern std::atomic<int> g_loadsFinished;
    // Where the level step left the player (a step that needs room around the player goes back there: earlier steps can
    // reach later checkpoints, so a checkpoint restart may be somewhere else)
    extern Classes::FVector g_levelStart;
    extern bool g_haveLevelStart;

    using Classes::ATdPlayerController;
    using Classes::ATdPlayerPawn;

    unsigned long long Ticks();
    bool SettleAfterLoad(double seconds);
    bool OnGameThread(std::function<void()> fn, double timeout = 5.0);
    std::string PlayerNotReady();
    std::string WaitPlayerReady(double timeout = 30.0);
    std::string Verify(const std::function<std::string()> &check);

    // The player, for checks: both or a problem text.
    template<class F>
    std::string WithPlayer(F &&f)
    {
        ATdPlayerPawn *pawn = game::Pawn();
        ATdPlayerController *pc = game::Controller();
        if (!pawn || !pc) return "no player to check";
        return f(pawn, pc);
    }

    std::string Expect(bool ok, const char *what);
    float Distance(const Classes::FVector &a, const Classes::FVector &b);
    int SharedInt(const char *mod, const char *key);
    std::string KeyFor(ATdPlayerController *pc, const std::string &command, const char *fallback);
    void WaitGrounded();
    bool ModLoaded(const std::string &id);
    bool RestartAndWait(double timeout = 30.0);
    double GameSeconds();
    bool KeyEvent(const std::string &key, bool down);
    bool HoldKey(const std::string &key, double seconds, const std::function<void()> &each = {});
    float StandingJump();
#endif

    // ---- Module suite (modules.cpp) ---------------------------------------------------------------------------------
    bool Selected(const Module &m);
    void TestModule(Module &m);
    void TestAllOn(const std::vector<Module *> &mods);

#if MIRAGE_GAME
    // ---- Engine suite (engine.cpp) ----------------------------------------------------------------------------------
    void TestMirageRuntime();
    void TestMirageLayouts();
    void TestMirageCalls();
    void TestMirageFunctionHooks();
    void TestEngineSymbols();
    void TestEngineScriptEvents();
    void TestEngineConsole();
    void TestEngineDeath();
    void TestCacheSystem();
    void TestMemoryManager();
    void TestCrashReporter();

    // ---- Mods suite (mods.cpp) --------------------------------------------------------------------------------------
    void TestMirageMods();
    void TestMirageLifecycle();
    void TestMirageModHooks();
    void TestCSharpMods();
    void TestConflicts();
    void TestSafeMode();
    void TestDeclarationReload();
    void TestModTests();
    void TestProfiler();
    void TestMirageUi();
    void TestOptionsMenu();

    // ---- Scripting suite (scripting.cpp) ----------------------------------------------------------------------------
    void TestMirageScriptPatch();
    void TestScriptInjection();
    void TestScriptInjectionMods();
    void TestNativesLua();
    void TestConsole();

    // ---- Classes suite (classes.cpp) --------------------------------------------------------------------------------
    void TestClassesProbe();
    void TestClassesSource();
    void TestClassesExample();
    void TestClassesLua();
    void TestClassesCSharp();
    void TestClassStates();
    void TestAI();

    // ---- Kismet suite (kismet.cpp) ----------------------------------------------------------------------------------
    void TestKismetRead();
    void TestKismetEdit();
    void TestKismetLayer();

    // ---- World suite (world.cpp) ------------------------------------------------------------------------------------
    void TestLevelLayers();
    void TestModMaps();
    void TestEditorMap();
    void TestMission();
    void TestPhysics();
    void TestTriggers();
    void TestPieces();
    void TestWorldAccess();
    void TestWorldAccessCs();
    void TestChangeLog();
    void TestPathBuilding();

    // ---- Movement & gameplay suite (movement.cpp) -------------------------------------------------------------------
    void TestMovementTuning();
    void TestCustomMoveProbe();
    void TestCustomMove();
    void TestAnimation();
    void TestAnimationBrowser();
    void TestWalkthrough();
    void TestCustomAnimation();
    void TestVehicles();
    void TestGrapple();
    void TestBlink();
    void TestFieldLab();
#if MIRAGE_FEATURE_TAS
    void TestTasEngine();
#endif

    // ---- Content & rendering suite (content.cpp) --------------------------------------------------------------------
    void TestMirageContent();
    void TestMirageTextures();
    void TestMirageResourcePacks();
    void TestModels();
    void TestMaterials();
    void TestMeshReplacement();
    void TestArms();
    void TestSound();
    void TestPostfx();

    // ---- Editors & inspection suite (editors.cpp) -------------------------------------------------------------------
    void TestCollisionInspect();
    void TestCollisionStatic();
    void TestKismetEditor();
    void TestScriptEditor();
    void TestLevelEditor();
#if MIRAGE_FEATURE_OBJECT_INSPECTOR
    void TestObjectInspector();
#endif
#endif
} // namespace selftest::detail
