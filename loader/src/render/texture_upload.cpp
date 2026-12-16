#include "render/texture_upload.h"

#include "core/cache/memory_cache.h"
#include "hooks.h"
#include "sdk/SDK.hpp"

#include <spdlog/spdlog.h>

#include <d3d9.h>

#include <atomic>
#include <cstring>
#include <map>
#include <mutex>

namespace mirage::texture_upload
{
    namespace
    {
        struct Pending
        {
            std::vector<std::uint32_t> pixels;
            int width = 0, height = 0;
        };

        std::mutex g_lock;
        std::map<void*, Pending> g_pending; // By the engine resource (FTextureResource*)
        bool g_scheduled = false;
        std::atomic<unsigned> g_uploaded{0}, g_failed{0};
        void* g_textureVtable = nullptr; // A D3D9 texture's (render thread)

        // A D3D9 render target texture of `width` x `height` at `object`, or nullptr
        IDirect3DTexture9* TextureAt(std::uintptr_t object, int width, int height)
        {
            const auto vtable = mem::Read<void*>(object);
            if (!vtable || *vtable != g_textureVtable) return nullptr;
            auto* t = reinterpret_cast<IDirect3DTexture9*>(object);
            D3DSURFACE_DESC desc{};
            return SUCCEEDED(t->GetLevelDesc(0, &desc)) && static_cast<int>(desc.Width) == width &&
                   static_cast<int>(desc.Height) == height && desc.Pool == D3DPOOL_DEFAULT ? t : nullptr;
        }

        // The D3D9 texture of an engine texture resource. Its RHI texture handles (FTexture::TextureRHI and the render
        // target's Texture2DRHI) point at the last field of the D3D9 RHI's 16-byte FD3D9Texture2D (vtable, reference
        // count, the IDirect3DTexture9, flags: FD3D9DynamicRHI::CreateTexture2D), so the texture is the pointer just
        // before where a handle points.
        IDirect3DTexture9* TextureIn(void* resource, int width, int height)
        {
            for (std::uintptr_t at = 0; at < 0x100; at += sizeof(void*))
            {
                const auto handle = mem::Read<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(resource) + at);
                if (!handle || *handle < 0x10000) continue;
                if (const auto t = mem::Read<std::uintptr_t>(*handle - sizeof(void*)); t && *t >= 0x10000)
                    if (IDirect3DTexture9* texture = TextureAt(*t, width, height)) return texture;
            }
            return nullptr;
        }

        bool Upload(IDirect3DDevice9* dev, void* resource, const Pending& p)
        {
            IDirect3DTexture9* texture = TextureIn(resource, p.width, p.height);
            if (!texture) return false;
            IDirect3DSurface9 *source = nullptr, *target = nullptr;
            bool done = false;
            if (SUCCEEDED(dev->CreateOffscreenPlainSurface(p.width, p.height, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &source,
                                                           nullptr)))
            {
                D3DLOCKED_RECT rect{};
                if (SUCCEEDED(source->LockRect(&rect, nullptr, 0)))
                {
                    for (int y = 0; y < p.height; ++y)
                        std::memcpy(static_cast<std::uint8_t*>(rect.pBits) + static_cast<std::size_t>(y) * rect.Pitch,
                                    p.pixels.data() + static_cast<std::size_t>(y) * p.width, p.width * 4u);
                    source->UnlockRect();
                    done = SUCCEEDED(texture->GetSurfaceLevel(0, &target)) &&
                           SUCCEEDED(dev->UpdateSurface(source, nullptr, target, nullptr));
                }
            }
            if (target) target->Release();
            if (source) source->Release();
            return done;
        }

        void Flush(IDirect3DDevice9* dev)
        {
            std::map<void*, Pending> run;
            {
                std::lock_guard lock(g_lock);
                run.swap(g_pending);
                g_scheduled = false;
            }
            if (!g_textureVtable)
            {
                IDirect3DTexture9* probe = nullptr;
                if (SUCCEEDED(dev->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &probe,
                                                 nullptr)))
                {
                    g_textureVtable = *reinterpret_cast<void**>(probe);
                    probe->Release();
                }
            }
            for (const auto& [resource, p]: run)
            {
                if (g_textureVtable && Upload(dev, resource, p)) ++g_uploaded;
                else if (g_failed++ == 0) spdlog::warn("texture_pixels: the render target's D3D9 texture wasn't found");
            }
        }
    }

    bool Queue(Classes::UTextureRenderTarget2D* target, std::vector<std::uint32_t> pixels, int width, int height)
    {
        if (!target || width != target->SizeX || height != target->SizeY ||
            pixels.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height))
            return false;
        void* resource = target->Resource.Dummy ? reinterpret_cast<void*>(target->Resource.Dummy) : nullptr;
        if (!resource) return false;
        bool schedule = false;
        {
            std::lock_guard lock(g_lock);
            g_pending[resource] = {std::move(pixels), width, height};
            schedule = !g_scheduled;
            g_scheduled = true;
        }
        if (schedule) hooks::OnDevice(&Flush);
        return true;
    }

    Stats Counts() { return {g_uploaded.load(), g_failed.load()}; }
}
