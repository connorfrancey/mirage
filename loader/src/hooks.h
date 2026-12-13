#pragma once
#include <string>
#include <functional>

struct IDirect3DDevice9;

namespace hooks
{
    bool Install();

    void Uninstall();

    unsigned EndSceneCalls(); // How often the EndScene hook ran: 0 a few seconds after Install means it never fires
    // Runs `fn` on the render thread inside the next ImGui frame (before the menu draws), where clicks in the menu run.
    // Dropped if the hooks are removed first.
    void RunOnRenderThread(std::function<void()> fn);

    // Runs `fn` once with the game's device, on the render thread at the next EndScene (TAS snapshots hook it).
    void OnDevice(void (*fn)(IDirect3DDevice9 *));

    // Runs before every device Reset (render thread): whatever holds D3DPOOL_DEFAULT objects must let go of them.
    void OnBeforeReset(void (*fn)());

    // Called on the render thread inside EndScene right before the Mirage ImGui menu is drawn (so captured frames have
    // pure game output). Pass nullptr to stop capturing.
    void SetFrameCapture(void (*fn)(IDirect3DDevice9 *));

    // Headless render mode: hides the Mirage menu, forces windowed D3D9 Reset to `width x height` with `msaa` samples
    // and immediate present, and moves the game window offscreen without minimizing (avoiding D3DERR_DEVICELOST).
    void SetHeadlessMode(bool on, unsigned width = 0, unsigned height = 0, unsigned msaa = 0);

    // While the game thread stands still (a paused TAS session blocks it at the start of a frame) the game draws
    // nothing, and the menu with it. CaptureFrames(true) keeps a copy of every frame; DrawWhileStalled(), called on the
    // stalled thread every few ms, then draws the menu over the last frame and presents it. It only draws once the
    // renderer has been idle for a few calls; true when it presented a frame.
    void CaptureFrames(bool on);

    bool DrawWhileStalled();

    // While set, every menu frame draws only `fn` (the crash window: nothing else of the menu runs once the game has
    // crashed). nullptr: the menu again. Any thread.
    void SetExclusiveDraw(void (*fn)());

    unsigned long RenderThreadId(); // The thread EndScene last ran on (0 before the first frame)
    void *GameWindow(); // The game's window, an HWND (nullptr before the first frame)
    unsigned StalledFrames();

    // Vertices the menu's ImGui frame drew last time (the menu window, every module's overlay): the self-test's "does this
    // module draw" check.
    unsigned MenuVertices(); // frames DrawWhileStalled presented so far (the self-test checks pausing with it)
    // The same per draw list ("Speedometer 300, ##Foreground 116"), for the self-test's messages: built only once asked
    // for (DescribeDrawLists(true)), every frame from then on.
    void DescribeDrawLists(bool on);

    std::string MenuDrawLists();
}
