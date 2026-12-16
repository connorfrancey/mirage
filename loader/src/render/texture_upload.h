#pragma once
// Pixels a mod writes into its render target (step 51: a texture a mod updates over time). The game thread queues a
// frame of pixels; the render thread copies it into the target's D3D9 texture at the next EndScene (the device is only
// touched there): a D3DPOOL_SYSTEMMEM surface filled with the pixels, then UpdateSurface into the texture's top level.
//
// The texture is found from the engine's resource (UTexture::Resource, an FTextureRenderTarget2DResource) without
// hard-coded offsets: an RHI texture handle in it (the IDirect3DTexture9 is the pointer just before where it points)
// whose texture has a D3D9 texture's vtable (taken from one Mirage makes once), the target's size and the default pool. The newest frame per target wins; nothing is done while no mod writes.
#include <cstdint>
#include <vector>

namespace Classes
{
    class UTextureRenderTarget2D;
}

namespace mirage::texture_upload
{
    // `pixels` (width * height, 0xAARRGGBB, rows top first) into `target` at the next EndScene. False when the size isn't
    // the target's or it has no resource yet. Game thread; the target must stay alive (a mod's kept render target).
    bool Queue(Classes::UTextureRenderTarget2D* target, std::vector<std::uint32_t> pixels, int width, int height);

    // Uploads done and failed since the menu started (the self-test and the log read them)
    struct Stats
    {
        unsigned uploaded = 0, failed = 0;
    };

    Stats Counts();
}
