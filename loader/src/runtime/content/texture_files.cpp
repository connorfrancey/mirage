#include "runtime/content/texture_files.h"

#include "runtime/content/model_files.h"
#include "runtime/content/resource_pack.h"

#include <UnrealLib/Assets/BulkData.hpp>
#include <UnrealLib/Assets/SkeletalMesh.hpp>
#include <UnrealLib/Assets/Sound.hpp>
#include <UnrealLib/Assets/StaticMesh.hpp>
#include <UnrealLib/Core/Error.hpp>
#include <UnrealLib/Linker/Linker.hpp>
#include <UnrealLib/Names/NameTable.hpp>
#include <UnrealLib/Package/CompressedChunk.hpp>
#include <UnrealLib/Package/ObjectTables.hpp>
#include <UnrealLib/Package/Package.hpp>
#include <UnrealLib/Package/PackageSummary.hpp>
#include <UnrealLib/Properties/PropertyTag.hpp>
#include <UnrealLib/Properties/PropertyValue.hpp>
#include <UnrealLib/Serialization/BinaryReader.hpp>
#include <UnrealLib/Serialization/BinaryWriter.hpp>
#include <UnrealLib/Writer/PackageWriter.hpp>

#include <stb_dxt.h>
#include <stb_image.h>
#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include <stb_vorbis.c>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>

namespace mirage::textures
{
    namespace fs = std::filesystem;
    using namespace UnrealLib;
    using Assets::PixelFormat;

    namespace
    {
        std::runtime_error Fail(const std::string& what) { return std::runtime_error(what); }

        std::string Lower(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c)
            {
                return static_cast<char>(std::tolower(c));
            });
            return s;
        }

        std::string Utf8(const fs::path& p)
        {
            const std::u8string s = p.filename().u8string();
            return std::string(s.begin(), s.end());
        }

        std::vector<std::byte> ReadFile(const fs::path& file, std::uint64_t offset = 0, std::uint64_t size = UINT64_MAX)
        {
            std::ifstream in(file, std::ios::binary);
            if (!in) throw Fail("can't open " + Utf8(file));
            in.seekg(0, std::ios::end);
            const std::uint64_t total = static_cast<std::uint64_t>(in.tellg());
            if (offset > total) throw Fail(Utf8(file) + " is shorter than expected");
            size = std::min(size, total - offset);
            std::vector<std::byte> out(static_cast<std::size_t>(size));
            in.seekg(static_cast<std::streamoff>(offset));
            if (size && !in.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(size)))
                throw Fail("can't read " + Utf8(file));
            return out;
        }

        bool PowerOfTwo(int v) { return v > 0 && (v & (v - 1)) == 0; }

        // The power of two nearest `v` (in steps of doubling), at most 4096 (the game's largest textures)
        int NearestPowerOfTwo(int v)
        {
            int p = 1;
            while (p < 4096 && p * 3 < v * 2) p *= 2; // The next doubling while v is past the halfway (1.5x) mark
            return p;
        }

        // `rgba` resampled to `w` x `h` (bilinear, pixel centres matched; enough between sizes less than 2x apart, which
        // the nearest power of two always is)
        std::vector<std::uint8_t> Resample(const std::uint8_t* rgba, int sw, int sh, int w, int h)
        {
            std::vector<std::uint8_t> out(static_cast<std::size_t>(w) * h * 4);
            for (int y = 0; y < h; ++y)
            {
                const float fy = std::clamp(
                    (static_cast<float>(y) + 0.5f) * static_cast<float>(sh) / static_cast<float>(h) - 0.5f, 0.f,
                    static_cast<float>(sh - 1));
                const int y0 = static_cast<int>(fy), y1 = std::min(y0 + 1, sh - 1);
                const float ty = fy - static_cast<float>(y0);
                for (int x = 0; x < w; ++x)
                {
                    const float fx = std::clamp(
                        (static_cast<float>(x) + 0.5f) * static_cast<float>(sw) / static_cast<float>(w) - 0.5f, 0.f,
                        static_cast<float>(sw - 1));
                    const int x0 = static_cast<int>(fx), x1 = std::min(x0 + 1, sw - 1);
                    const float tx = fx - static_cast<float>(x0);
                    const auto at = [&](int px, int py, int ch)
                    {
                        return static_cast<float>(rgba[(static_cast<std::size_t>(py) * sw + px) * 4 + ch]);
                    };
                    for (int ch = 0; ch < 4; ++ch)
                    {
                        const float top = at(x0, y0, ch) + (at(x1, y0, ch) - at(x0, y0, ch)) * tx;
                        const float bottom = at(x0, y1, ch) + (at(x1, y1, ch) - at(x0, y1, ch)) * tx;
                        out[(static_cast<std::size_t>(y) * w + x) * 4 + ch] = static_cast<std::uint8_t>(std::lround(
                            top + (bottom - top) * ty));
                    }
                }
            }
            return out;
        }

        // One 4x4 block of RGBA from (bx, by), edge pixels repeated past the surface
        void Block(const std::uint8_t* rgba, int w, int h, int bx, int by, std::uint8_t out[64])
        {
            for (int y = 0; y < 4; ++y)
                for (int x = 0; x < 4; ++x)
                {
                    const int sx = std::min(bx + x, w - 1), sy = std::min(by + y, h - 1);
                    std::memcpy(out + (y * 4 + x) * 4, rgba + (static_cast<std::size_t>(sy) * w + sx) * 4, 4);
                }
        }

        // A path from per-object accessors: "Outer.Name", with the package name in front unless the outermost object
        // is a package itself (a copy brought in from another package)
        std::string ObjectPath(ObjectIndex index, const std::string& packageName,
                               const std::function<std::string(ObjectIndex)>& name,
                               const std::function<ObjectIndex(ObjectIndex)>& outer,
                               const std::function<std::string(ObjectIndex)>& className)
        {
            std::vector<std::string> parts;
            ObjectIndex top = index;
            for (ObjectIndex o = index; !o.is_null() && parts.size() < 64; o = outer(o))
            {
                parts.push_back(name(o));
                top = o;
            }
            std::string path;
            for (auto it = parts.rbegin(); it != parts.rend(); ++it) path += (path.empty() ? "" : ".") + *it;
            if (Lower(className(top)) != "package") path = packageName + "." + path;
            return Lower(path);
        }

        Property * FindProperty(std::vector<Property>& props, std::string_view name)
        {
            for (Property& p: props)
                if (p.array_index == 0 && p.name.size() == name.size() &&
                    std::equal(p.name.begin(), p.name.end(), name.begin(),
                               [](char a, char b)
                               {
                                   return std::tolower(static_cast<unsigned char>(a)) == std::tolower(
                                              static_cast<unsigned char>(b));
                               }))
                    return &p;
            return nullptr;
        }

        Property& AddProperty(std::vector<Property>& props, PackageModel& model, const std::string& name,
                              PropertyType type,
                              const char* typeName, std::int32_t size)
        {
            Property p;
            p.name = name;
            PropertyTag tag;
            tag.name = model.make_name(name);
            tag.type_name = model.make_name(typeName);
            tag.type = type;
            tag.size = size;
            p.tag = tag;
            props.push_back(std::move(p));
            return props.back();
        }

        void SetInt(std::vector<Property>& props, PackageModel& model, const std::string& name, std::int32_t value)
        {
            Property* p = FindProperty(props, name);
            if (!p) p = &AddProperty(props, model, name, PropertyType::Int, "IntProperty", 4);
            p->value.value = value;
        }

        void SetBool(std::vector<Property>& props, PackageModel& model, const std::string& name, bool value)
        {
            Property* p = FindProperty(props, name);
            if (!p) p = &AddProperty(props, model, name, PropertyType::Bool, "BoolProperty", 0);
            p->value.value = value;
            if (p->tag) p->tag->bool_value = value;
        }

        void SetName(std::vector<Property>& props, PackageModel& model, const std::string& name, std::string_view value)
        {
            Property* p = FindProperty(props, name);
            if (!p) p = &AddProperty(props, model, name, PropertyType::Name, "NameProperty", 8);
            p->value.value = NameValue{model.make_name(value)};
        }

        struct Sound
        {
            std::vector<std::byte> ogg;
            std::int32_t channels;
            std::int32_t rate;
            float duration;
        };

        Sound ReadSound(const fs::path& file)
        {
            constexpr std::uint64_t maxBytes = 32 * 1024 * 1024;
            auto bytes = ReadFile(file, 0, maxBytes + 1);
            if (bytes.size() > maxBytes) throw Fail("Ogg Vorbis file exceeds 32 MiB");
            if (Assets::detect_audio_container(bytes) != Assets::AudioContainer::Ogg)
                throw Fail("expected an Ogg Vorbis stream");
            int error = 0;
            const std::unique_ptr<stb_vorbis, decltype(&stb_vorbis_close)> stream(
                stb_vorbis_open_memory(reinterpret_cast<const unsigned char *>(bytes.data()),
                                       static_cast<int>(bytes.size()), &error, nullptr), stb_vorbis_close);
            if (!stream) throw Fail("invalid Ogg Vorbis headers (decoder error " + std::to_string(error) + ")");
            const stb_vorbis_info info = stb_vorbis_get_info(stream.get());
            const unsigned samples = stb_vorbis_stream_length_in_samples(stream.get());
            if (samples == 0 || stb_vorbis_get_error(stream.get()) != VORBIS__no_error)
                throw Fail("Ogg Vorbis stream has no readable duration");
            if (info.channels < 1 || info.channels > 2 || info.sample_rate == 0 || info.sample_rate > 48000)
                throw Fail("expected mono or stereo Ogg Vorbis at up to 48 kHz");
            return {
                std::move(bytes), info.channels, static_cast<std::int32_t>(info.sample_rate),
                static_cast<float>(samples) / static_cast<float>(info.sample_rate)
            };
        }

        std::vector<std::byte> SoundData(const SerializationContext& ctx, const Sound& sound, std::uint64_t base)
        {
            BinaryWriter writer(ctx);
            BulkData empty{};
            write_bulk_data(writer, empty, {}, base); // RawData
            BulkData pc{};
            pc.element_count = static_cast<std::int32_t>(sound.ogg.size());
            write_bulk_data(writer, pc, sound.ogg, base);
            write_bulk_data(writer, empty, {}, base); // Xbox 360
            write_bulk_data(writer, empty, {}, base); // PS3
            return writer.take();
        }

        // The texture's native data (version 536 layout, see UnrealLib read_texture2d): source art, then the mips,
        // every payload inline and uncompressed. `base`: the absolute offset of the first byte in the package image,
        // for the bulk data offsets.
        std::vector<std::byte> NativeData(const SerializationContext& ctx, BulkData sourceArt, const Encoded& enc,
                                          std::uint64_t base)
        {
            BinaryWriter w(ctx);
            write_bulk_data(w, sourceArt, {}, base);
            w.write_i32(static_cast<std::int32_t>(enc.mips.size()));
            for (const Mip& m: enc.mips)
            {
                BulkData rec;
                rec.flags = 0;
                rec.element_count = static_cast<std::int32_t>(m.data.size());
                write_bulk_data(w, rec, m.data, base);
                w.write_i32(m.width);
                w.write_i32(m.height);
            }
            return w.take();
        }

        // Streamed Texture2D native data (version 536): mips [0, firstInlineMip) reference external .mrpd shard
        // offsets via StoreInSeparateFile; mips [firstInlineMip, mipCount) are written inline.
        std::vector<std::byte> NativeDataStreamed(const SerializationContext& ctx, BulkData sourceArt,
                                                  const packs::TextureEntry& entry,
                                                  const std::vector<std::vector<std::byte>>& inlineMips,
                                                  std::uint64_t base)
        {
            BinaryWriter w(ctx);
            write_bulk_data(w, sourceArt, {}, base);
            w.write_i32(static_cast<std::int32_t>(entry.mips.size()));
            for (std::size_t i = 0; i < entry.mips.size(); ++i)
            {
                const packs::MipRecord& mip = entry.mips[i];
                BulkData rec;
                if (i < entry.firstInlineMip)
                {
                    rec.flags = BulkDataFlag::StoreInSeparateFile;
                    rec.element_count = static_cast<std::int32_t>(mip.byteSize);
                    rec.size_on_disk = static_cast<std::int32_t>(mip.byteSize);
                    rec.offset_in_file = static_cast<std::int32_t>(mip.offset);
                    write_bulk_data(w, rec, {}, base);
                } else
                {
                    const auto& bytes = inlineMips[i - entry.firstInlineMip];
                    rec.flags = 0;
                    rec.element_count = static_cast<std::int32_t>(bytes.size());
                    write_bulk_data(w, rec, bytes, base);
                }
                w.write_i32(static_cast<std::int32_t>(mip.width));
                w.write_i32(static_cast<std::int32_t>(mip.height));
            }
            return w.take();
        }
    }

    bool CanEncode(PixelFormat f)
    {
        return f == PixelFormat::DXT1 || f == PixelFormat::DXT3 || f == PixelFormat::DXT5 || f == PixelFormat::A8R8G8B8
               ||
               f == PixelFormat::G8;
    }

    std::string NormalizePath(std::string path)
    {
        path = Lower(std::move(path));
        std::replace(path.begin(), path.end(), '/', '.');
        return path;
    }

    std::vector<std::byte> EncodeSurface(const std::uint8_t* rgba, int w, int h, PixelFormat format)
    {
        std::vector<std::byte> out;
        switch (format)
        {
            case PixelFormat::DXT1:
            case PixelFormat::DXT3:
            case PixelFormat::DXT5:
            {
                const std::size_t blockBytes = format == PixelFormat::DXT1 ? 8 : 16;
                const int bw = (w + 3) / 4, bh = (h + 3) / 4;
                out.resize(static_cast<std::size_t>(bw) * bh * blockBytes);
                auto* const base = reinterpret_cast<unsigned char *>(out.data());
                const auto rows = [&](int first, int last)
                {
                    // Block rows [first, last)
                    std::uint8_t block[64];
                    unsigned char* dst = base + static_cast<std::size_t>(first) * bw * blockBytes;
                    for (int by = first; by < last; ++by)
                        for (int bx = 0; bx < bw; ++bx, dst += blockBytes)
                        {
                            Block(rgba, w, h, bx * 4, by * 4, block);
                            if (format == PixelFormat::DXT1)
                            {
                                stb_compress_dxt_block(dst, block, 0, STB_DXT_HIGHQUAL);
                            } else if (format == PixelFormat::DXT5)
                            {
                                stb_compress_dxt_block(dst, block, 1, STB_DXT_HIGHQUAL);
                            } else
                            {
                                // DXT3: 4-bit explicit alpha (two pixels a byte, low nibble first), then the colour block
                                for (int i = 0; i < 8; ++i)
                                    dst[i] = static_cast<unsigned char>(
                                        (block[(i * 2) * 4 + 3] >> 4) | (block[(i * 2 + 1) * 4 + 3] & 0xF0));
                                stb_compress_dxt_block(dst + 8, block, 0, STB_DXT_HIGHQUAL);
                            }
                        }
                };
                // The blocks don't depend on each other (and stb_dxt keeps no state), so large surfaces are encoded in
                // bands of rows on several threads: the same bytes, a fraction of the wait (the engine waits for the
                // package while this runs). Small mips aren't worth a thread.
                constexpr int kRowsPerThread = 16;
                const int threads = std::clamp(std::min(static_cast<int>(std::thread::hardware_concurrency()), 8), 1,
                                               std::max(1, bh / kRowsPerThread));
                if (threads == 1)
                {
                    rows(0, bh);
                } else
                {
                    std::vector<std::thread> pool;
                    pool.reserve(static_cast<std::size_t>(threads - 1));
                    for (int t = 1; t < threads; ++t) pool.emplace_back(rows, bh * t / threads, bh * (t + 1) / threads);
                    rows(0, bh / threads);
                    for (std::thread& th: pool) th.join();
                }
                break;
            }
            case PixelFormat::A8R8G8B8:
                out.resize(static_cast<std::size_t>(w) * h * 4);
                for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i)
                {
                    // B, G, R, A in memory
                    out[i * 4 + 0] = std::byte{rgba[i * 4 + 2]};
                    out[i * 4 + 1] = std::byte{rgba[i * 4 + 1]};
                    out[i * 4 + 2] = std::byte{rgba[i * 4 + 0]};
                    out[i * 4 + 3] = std::byte{rgba[i * 4 + 3]};
                }
                break;
            case PixelFormat::G8:
                out.resize(static_cast<std::size_t>(w) * h);
                for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i)
                    out[i] = std::byte(
                        static_cast<std::uint8_t>(
                            (rgba[i * 4] * 77 + rgba[i * 4 + 1] * 150 + rgba[i * 4 + 2] * 29) >> 8));
                break;
            default:
                throw Fail(std::string("can't encode ") + std::string(Assets::to_string(format)) +
                           ": give the replacement as a .dds in that format");
        }
        return out;
    }

    Encoded EncodeChain(const std::uint8_t* rgba, int w, int h, PixelFormat format)
    {
        if (!PowerOfTwo(w) || !PowerOfTwo(h))
            throw Fail(
                "the image is " + std::to_string(w) + "x" + std::to_string(h) + ": both sides must be powers of two");
        if (!CanEncode(format))
            throw Fail(std::string("can't encode ") + std::string(Assets::to_string(format)) +
                       ": give the replacement as a .dds in that format");
        Encoded enc;
        enc.format = format;
        std::vector<std::uint8_t> level(rgba, rgba + static_cast<std::size_t>(w) * h * 4), next;
        for (;;)
        {
            enc.mips.push_back({w, h, EncodeSurface(level.data(), w, h, format)});
            if (w == 1 && h == 1) break;
            const int nw = std::max(1, w / 2), nh = std::max(1, h / 2);
            next.assign(static_cast<std::size_t>(nw) * nh * 4, 0);
            for (int y = 0; y < nh; ++y)
            {
                // Box filter: the 2x2 (or 2x1 / 1x2) pixels each new one covers
                const std::uint8_t* row0 = level.data() + static_cast<std::size_t>(std::min(y * 2, h - 1)) * w * 4;
                const std::uint8_t* row1 = level.data() + static_cast<std::size_t>(std::min(y * 2 + 1, h - 1)) * w * 4;
                std::uint8_t* out = next.data() + static_cast<std::size_t>(y) * nw * 4;
                for (int x = 0; x < nw; ++x)
                {
                    const std::size_t x0 = static_cast<std::size_t>(std::min(x * 2, w - 1)) * 4;
                    const std::size_t x1 = static_cast<std::size_t>(std::min(x * 2 + 1, w - 1)) * 4;
                    for (int c = 0; c < 4; ++c)
                        out[x * 4 + c] = static_cast<std::uint8_t>(
                            (row0[x0 + c] + row0[x1 + c] + row1[x0 + c] + row1[x1 + c] + 2) / 4);
                }
            }
            level.swap(next);
            w = nw;
            h = nh;
        }
        return enc;
    }

    Encoded ParseDds(const std::vector<std::byte>& file)
    {
        const auto u32 = [&](std::size_t at)
        {
            std::uint32_t v = 0;
            std::memcpy(&v, file.data() + at, 4);
            return v;
        };
        if (file.size() < 128 || std::memcmp(file.data(), "DDS ", 4) != 0 || u32(4) != 124) throw
                Fail("not a DDS file");
        const int h = static_cast<int>(u32(12)), w = static_cast<int>(u32(16));
        const std::uint32_t mipCount = std::max<std::uint32_t>(1, u32(28));
        const std::uint32_t pfFlags = u32(80), fourCC = u32(84), bits = u32(88);
        const auto cc = [](const char* s)
        {
            return static_cast<std::uint32_t>(s[0]) | s[1] << 8 | s[2] << 16 | s[3] << 24;
        };
        Encoded enc;
        if (pfFlags & 0x4)
        {
            // DDPF_FOURCC
            if (fourCC == cc("DXT1")) enc.format = PixelFormat::DXT1;
            else if (fourCC == cc("DXT3")) enc.format = PixelFormat::DXT3;
            else if (fourCC == cc("DXT5")) enc.format = PixelFormat::DXT5;
            else throw Fail(
                "the DDS isn't DXT1, DXT3, DXT5, 32-bit ARGB or 8-bit luminance (DX10 headers aren't read)");
        } else if ((pfFlags & 0x40) && bits == 32 && u32(92) == 0x00FF0000 && u32(96) == 0x0000FF00 && u32(100) ==
                   0x000000FF)
        {
            enc.format = PixelFormat::A8R8G8B8;
        } else if ((pfFlags & 0x20000) && bits == 8)
        {
            enc.format = PixelFormat::G8;
        } else
        {
            throw Fail("the DDS isn't DXT1, DXT3, DXT5, 32-bit ARGB or 8-bit luminance");
        }
        if (!PowerOfTwo(w) || !PowerOfTwo(h))
            throw Fail(
                "the DDS is " + std::to_string(w) + "x" + std::to_string(h) + ": both sides must be powers of two");
        std::size_t at = 128;
        int mw = w, mh = h;
        for (std::uint32_t i = 0; i < mipCount; ++i)
        {
            const auto size = Assets::surface_size(enc.format, static_cast<std::uint32_t>(mw),
                                                   static_cast<std::uint32_t>(mh));
            if (!size || at + *size > file.size()) throw Fail("the DDS is shorter than its header says");
            enc.mips.push_back({
                mw, mh, std::vector<std::byte>(file.begin() + static_cast<std::ptrdiff_t>(at),
                                               file.begin() + static_cast<std::ptrdiff_t>(at + *size))
            });
            at += static_cast<std::size_t>(*size);
            if (mw == 1 && mh == 1) break;
            mw = std::max(1, mw / 2);
            mh = std::max(1, mh / 2);
        }
        return enc;
    }

    Encoded LoadReplacement(const fs::path& file, PixelFormat target)
    {
        return EncodeImage(ReadFile(file), Lower(file.extension().string()) == ".dds", target);
    }

    std::vector<std::byte> TextureData(const SerializationContext& ctx, const Encoded& encoded, std::uint64_t base)
    {
        return NativeData(ctx, {}, encoded, base);
    }

    Encoded EncodeImage(const std::vector<std::byte>& bytes, bool dds, PixelFormat target, Pixels pixels)
    {
        if (dds)
        {
            if (pixels == Pixels::FlipGreen) throw Fail(
                "a DDS normal map is taken as stored, so its green can't be flipped: give it as a PNG");
            if (pixels == Pixels::Gloss) throw Fail(
                "a DDS roughness map is taken as stored, so it can't be made a specular map: give it as a PNG");
            return ParseDds(bytes);
        }
        int w = 0, h = 0, comp = 0;
        stbi_uc* rgba = stbi_load_from_memory(reinterpret_cast<const stbi_uc *>(bytes.data()),
                                              static_cast<int>(bytes.size()),
                                              &w, &h, &comp, 4);
        if (!rgba) throw Fail(std::string("can't read the image: ") + stbi_failure_reason());
        for (std::size_t i = 0; pixels != Pixels::AsStored && i < static_cast<std::size_t>(w) * h; ++i)
        {
            stbi_uc* px = rgba + i * 4;
            if (pixels == Pixels::FlipGreen) px[1] = static_cast<stbi_uc>(255 - px[1]);
            else px[0] = px[1] = px[2] = static_cast<stbi_uc>(255 - px[1]);
        }
        try
        {
            // The game's textures are powers of two on each side: another size is resampled to the nearest
            if (!PowerOfTwo(w) || !PowerOfTwo(h))
            {
                const int pw = NearestPowerOfTwo(w), ph = NearestPowerOfTwo(h);
                const std::vector<std::uint8_t> sized = Resample(rgba, w, h, pw, ph);
                stbi_image_free(rgba);
                rgba = nullptr;
                return EncodeChain(sized.data(), pw, ph, target);
            }
            Encoded enc = EncodeChain(rgba, w, h, target);
            stbi_image_free(rgba);
            return enc;
        } catch (...)
        {
            stbi_image_free(rgba);
            throw;
        }
    }

    bool IsModelFile(const fs::path& file)
    {
        const std::string ext = Lower(file.extension().string());
        return ext == ".glb" || ext == ".gltf" || ext == ".fbx" || ext == ".obj";
    }

    bool IsSoundFile(const fs::path& file) { return Lower(file.extension().string()) == ".ogg"; }

    std::vector<std::string> ScanReplaceable(const fs::path& package)
    {
        std::vector<std::byte> head = ReadFile(package, 0, 64 * 1024);
        BinaryReader sr{std::span<const std::byte>(head)};
        const PackageSummary s = read_package_summary(sr);
        const SerializationContext ctx = s.context();
        const std::size_t headerEnd = static_cast<std::size_t>(std::max<std::int32_t>(s.header_size, 0));
        if (headerEnd == 0) return {};

        // The image up to the end of the tables
        std::vector<std::byte> image;
        if (!s.is_compressed())
        {
            image = headerEnd <= head.size()
                        ? std::vector<std::byte>(head.begin(), head.begin() + static_cast<std::ptrdiff_t>(headerEnd))
                        : ReadFile(package, 0, headerEnd);
        } else
        {
            image.assign(headerEnd, std::byte{0});
            const std::size_t summaryEnd = static_cast<std::size_t>(s.compressed_chunks.front().uncompressed_offset);
            std::memcpy(image.data(), head.data(), std::min({summaryEnd, head.size(), headerEnd}));
            const CompressionMethod method = compression_method_from_flags(s.compression_flags);
            for (const CompressedChunkInfo& c: s.compressed_chunks)
            {
                if (static_cast<std::size_t>(c.uncompressed_offset) >= headerEnd) continue;
                const std::vector<std::byte> stored = ReadFile(package, static_cast<std::uint64_t>(c.compressed_offset),
                                                               static_cast<std::uint64_t>(c.compressed_size));
                CompressedChunkInfo local = c;
                local.compressed_offset = 0;
                std::vector<std::byte> out(static_cast<std::size_t>(c.uncompressed_size));
                decompress_chunk(stored, local, method, out, ctx);
                const std::size_t n = std::min(out.size(), headerEnd - static_cast<std::size_t>(c.uncompressed_offset));
                std::memcpy(image.data() + c.uncompressed_offset, out.data(), n);
            }
        }

        BinaryReader r(std::span<const std::byte>(image), ctx);
        std::vector<NameEntry> names(static_cast<std::size_t>(s.name_count));
        r.seek(static_cast<std::size_t>(s.name_offset));
        for (auto& n: names) n = read_name_entry(r);
        std::vector<ImportEntry> imports(static_cast<std::size_t>(s.import_count));
        r.seek(static_cast<std::size_t>(s.import_offset));
        for (auto& i: imports) i = read_import_entry(r);
        std::vector<ExportEntry> exports(static_cast<std::size_t>(s.export_count));
        r.seek(static_cast<std::size_t>(s.export_offset));
        for (auto& e: exports) e = read_export_entry(r);

        const auto text = [&](const FName& n)
        {
            if (n.index < 0 || static_cast<std::size_t>(n.index) >= names.size()) return std::string("?");
            std::string t = names[static_cast<std::size_t>(n.index)].text.text;
            if (n.number > 0) t += "_" + std::to_string(n.number - 1);
            return t;
        };
        const auto name = [&](ObjectIndex o)
        {
            if (o.is_export() && o.export_index() < exports.size()) return text(exports[o.export_index()].object_name);
            if (o.is_import() && o.import_index() < imports.size()) return text(imports[o.import_index()].object_name);
            return std::string("?");
        };
        const auto outer = [&](ObjectIndex o)
        {
            if (o.is_export() && o.export_index() < exports.size()) return exports[o.export_index()].outer;
            if (o.is_import() && o.import_index() < imports.size()) return imports[o.import_index()].outer;
            return ObjectIndex{};
        };
        const auto className = [&](ObjectIndex o)
        {
            if (o.is_import()) return o.import_index() < imports.size()
                                          ? text(imports[o.import_index()].class_name)
                                          : std::string("?");
            if (!o.is_export() || o.export_index() >= exports.size()) return std::string("?");
            const ObjectIndex c = exports[o.export_index()].class_index;
            return c.is_null() ? std::string("Class") : name(c);
        };

        const std::string packageName = Lower(package.stem().string());
        std::vector<std::string> out;
        for (std::size_t i = 0; i < exports.size(); ++i)
        {
            const ObjectIndex idx = ObjectIndex::from_export(i);
            const std::string cls = className(idx);
            if (!Assets::is_texture2d_class(cls) && cls != "StaticMesh" && cls != "SkeletalMesh" && cls !=
                "SoundNodeWave") continue;
            out.push_back(ObjectPath(idx, packageName, name, outer, className));
        }
        return out;
    }

    Overlay BuildOverlay(const fs::path& file, const std::vector<Replacement>& replacements, bool compress)
    {
        Overlay result;
        Linker linker;
        // Class hierarchies resolve through the game's script packages: search the CookedPC folder the file is in
        for (fs::path dir = file.parent_path(); !dir.empty(); dir = dir.parent_path())
        {
            if (Lower(dir.filename().string()) == "cookedpc")
            {
                linker.add_search_path(dir);
                break;
            }
            if (dir == dir.parent_path()) break;
        }
        const Package& pkg = linker.load(file);
        const SerializationContext ctx = pkg.context();
        if (ctx.file_version >= 567) throw Fail("only Mirror's Edge's package version (536) is written");
        const std::string packageName = Lower(pkg.name());

        std::map<std::string, const Replacement *> wanted;
        for (const Replacement& r: replacements) wanted[NormalizePath(r.path)] = &r;

        struct Edit
        {
            ObjectIndex index;
            std::size_t propertiesOffset = 0, propertiesEnd = 0, oldNative = 0, nativeStart = 0;
            std::vector<Property> properties;
            BulkData sourceArt;
            Encoded encoded;
            PixelFormat original = PixelFormat::Unknown;
            PackTextureRef pack;
            bool streamable = false;
            std::vector<std::vector<std::byte>> packInlineMips;
            std::shared_ptr<Assets::StaticMesh> mesh; // A mesh's replacement (else a texture's)
            std::shared_ptr<Assets::StaticMesh> bodyOf; // A replaced mesh's RB_BodySetup, given this mesh's shape
            std::shared_ptr<Assets::SkeletalMesh> skeletal; // A skeletal mesh's replacement
            std::optional<Sound> sound;
            std::string path;
        };
        std::vector<Edit> edits;
        for (std::size_t i = 0; i < pkg.exports().size(); ++i)
        {
            const ObjectIndex idx = ObjectIndex::from_export(i);
            const std::string cls = pkg.class_name(idx);
            const bool isSkeletal = cls == "SkeletalMesh";
            const bool isMesh = cls == "StaticMesh" || isSkeletal;
            const bool isSound = cls == "SoundNodeWave";
            if (!isMesh && !isSound && !Assets::is_texture2d_class(cls)) continue;
            const std::string path = ObjectPath(idx, packageName, [&](ObjectIndex o) { return pkg.object_name(o); },
                                                [&](ObjectIndex o) { return pkg.outer(o); },
                                                [&](ObjectIndex o) { return pkg.class_name(o); });
            const auto it = wanted.find(path);
            if (it == wanted.end()) continue;
            if (it->second->pack)
            {
                if (isSound || isMesh)
                {
                    result.problems.push_back(path + ": a resource pack texture can only replace a Texture2D");
                    continue;
                }
                try
                {
                    const packs::TextureEntry& entry = *it->second->pack.entry;
                    if (entry.mips.empty()) throw Fail("pack texture has no mips");
                    if (entry.firstInlineMip >= entry.mips.size())
                        throw Fail("pack texture firstInlineMip exceeds mip count");
                    const Assets::Texture2D tex = Assets::read_texture2d(linker, ObjectRef{&pkg, idx});
                    ObjectProperties op = linker.read_properties(ObjectRef{&pkg, idx});
                    bool origNeverStream = false;
                    if (const Property* ns = FindProperty(op.properties, "NeverStream"))
                    {
                        if (const auto* b = std::get_if<bool>(&ns->value.value)) origNeverStream = *b;
                    }
                    const bool streamable =
                        (entry.flags & packs::kTexFlagForceNeverStream) == 0 &&
                        cls != "LightMapTexture2D" &&
                        cls != "ShadowMapTexture2D" &&
                        !origNeverStream &&
                        entry.firstInlineMip > 0;
                    Edit e;
                    e.index = idx;
                    e.path = path;
                    e.propertiesOffset = op.header.properties_offset;
                    e.propertiesEnd = op.end_offset;
                    e.oldNative = pkg.export_data(i).size() - op.end_offset;
                    e.properties = std::move(op.properties);
                    e.sourceArt = tex.source_art;
                    e.original = tex.format;
                    e.pack = it->second->pack;
                    e.streamable = streamable;
                    if (streamable)
                    {
                        e.packInlineMips.reserve(entry.mips.size() - entry.firstInlineMip);
                        for (std::size_t m = entry.firstInlineMip; m < entry.mips.size(); ++m)
                            e.packInlineMips.push_back(e.pack.reader->ReadMip(entry.mips[m]));
                    } else
                    {
                        e.encoded.format = entry.format;
                        e.encoded.mips.reserve(entry.mips.size());
                        for (const packs::MipRecord& mip: entry.mips)
                            e.encoded.mips.push_back({
                                static_cast<int>(mip.width),
                                static_cast<int>(mip.height),
                                e.pack.reader->ReadMip(mip)
                            });
                    }
                    edits.push_back(std::move(e));
                } catch (const std::exception& ex)
                {
                    result.problems.push_back(path + ": " + ex.what());
                }
                continue;
            }
            if (isSound != IsSoundFile(it->second->file))
            {
                result.problems.push_back(
                    path + ": use an .ogg file for a SoundNodeWave and name it by the wave's full path");
                continue;
            }
            if (isSound)
            {
                try
                {
                    if (ctx.file_version != 536) throw Fail(
                        "sound replacement requires Mirror's Edge PC package version 536");
                    (void) Assets::read_sound_wave(linker, ObjectRef{&pkg, idx});
                    ObjectProperties op = linker.read_properties(ObjectRef{&pkg, idx});
                    Edit e;
                    e.index = idx;
                    e.path = path;
                    e.propertiesOffset = op.header.properties_offset;
                    e.propertiesEnd = op.end_offset;
                    e.oldNative = pkg.export_data(i).size() - op.end_offset;
                    e.properties = std::move(op.properties);
                    e.sound = ReadSound(it->second->file);
                    edits.push_back(std::move(e));
                } catch (const std::exception& ex)
                {
                    result.problems.push_back(path + ": " + ex.what());
                }
                continue;
            }
            if (isMesh != IsModelFile(it->second->file))
            {
                result.problems.push_back(path + ": " + (isMesh
                                                             ? "a mesh is replaced by a model file (glb, gltf, fbx, obj)"
                                                             : "a texture is replaced by an image, not a model"));
                continue;
            }
            // The converted model of a mesh's replacement (current: converted since the model last changed)
            const auto converted = [&](const fs::path& model)
            {
                models::MeshData data;
                std::string error;
                if (!models::ReadMeshFile(model.string() + ".mmesh", data, &error))
                    throw Fail(
                        model.filename().string() + " isn't converted: run `mirage model " + model.filename().string() +
                        " --convert` (" + error + ")");
                if (data.sourceHash != models::HashFile(model.string()))
                    throw Fail(model.filename().string() + " changed since it was converted: run `mirage model " +
                               model.filename().string() + " --convert` again");
                return data;
            };
            if (isSkeletal)
            {
                try
                {
                    const Assets::SkeletalMesh original = Assets::read_skeletal_mesh(linker, ObjectRef{&pkg, idx});
                    ObjectProperties op = linker.read_properties(ObjectRef{&pkg, idx});
                    Edit e;
                    e.index = idx;
                    e.path = path;
                    e.propertiesOffset = op.header.properties_offset;
                    e.propertiesEnd = op.end_offset;
                    e.oldNative = pkg.export_data(i).size() - op.end_offset;
                    e.properties = std::move(op.properties);
                    e.skeletal = std::make_shared<Assets::SkeletalMesh>(
                        models::MakeSkeletalMesh(converted(it->second->file), original, pkg.profile().assets));
                    edits.push_back(std::move(e));
                } catch (const std::exception& ex)
                {
                    result.problems.push_back(path + ": " + ex.what());
                }
                continue;
            }
            if (isMesh)
            {
                try
                {
                    const Assets::StaticMesh original = Assets::read_static_mesh(linker, ObjectRef{&pkg, idx});
                    const models::MeshData data = converted(it->second->file);
                    // Section by section the original's materials (the last one for any more sections than it had)
                    std::vector<ObjectIndex> materials;
                    if (!original.lods.empty())
                        for (const auto& sec: original.lods.front().sections) materials.push_back(sec.material);
                    auto mesh = std::make_shared<Assets::StaticMesh>(models::MakeStaticMesh(
                        data, original.name, [&](std::size_t i, const std::string&)
                        {
                            return materials.empty() ? ObjectIndex{} : materials[std::min(i, materials.size() - 1)];
                        }));
                    mesh->body_setup = original.body_setup;
                    mesh->internal_version = original.internal_version;
                    mesh->thumbnail_angle = original.thumbnail_angle;
                    mesh->thumbnail_distance = original.thumbnail_distance;
                    mesh->trailing_float = original.trailing_float;
                    ObjectProperties op = linker.read_properties(ObjectRef{&pkg, idx});
                    Edit e;
                    e.index = idx;
                    e.path = path;
                    e.propertiesOffset = op.header.properties_offset;
                    e.propertiesEnd = op.end_offset;
                    e.oldNative = pkg.export_data(i).size() - op.end_offset;
                    e.properties = std::move(op.properties);
                    e.mesh = mesh;
                    // Its rigid body (the original's RB_BodySetup subobject, kept for its properties) takes the model's shape
                    if (original.body_setup.is_export() && pkg.class_name(original.body_setup) == "RB_BodySetup")
                    {
                        const std::size_t b = original.body_setup.export_index();
                        ObjectProperties bp = linker.read_properties(ObjectRef{&pkg, original.body_setup});
                        Edit body;
                        body.index = original.body_setup;
                        body.path = path + ".body";
                        body.propertiesOffset = bp.header.properties_offset;
                        body.propertiesEnd = bp.end_offset;
                        body.oldNative = pkg.export_data(b).size() - bp.end_offset;
                        body.properties = std::move(bp.properties);
                        body.bodyOf = mesh;
                        edits.push_back(std::move(body));
                    }
                    edits.push_back(std::move(e));
                } catch (const std::exception& ex)
                {
                    result.problems.push_back(path + ": " + ex.what());
                }
                continue;
            }
            try
            {
                const Assets::Texture2D tex = Assets::read_texture2d(linker, ObjectRef{&pkg, idx});
                ObjectProperties op = linker.read_properties(ObjectRef{&pkg, idx});
                Edit e;
                e.index = idx;
                e.path = path;
                e.propertiesOffset = op.header.properties_offset;
                e.propertiesEnd = op.end_offset;
                e.oldNative = pkg.export_data(i).size() - op.end_offset;
                e.properties = std::move(op.properties);
                e.sourceArt = tex.source_art;
                e.original = tex.format;
                e.encoded = LoadReplacement(it->second->file, tex.format);
                edits.push_back(std::move(e));
            } catch (const std::exception& ex)
            {
                result.problems.push_back(path + ": " + ex.what());
            }
        }
        if (edits.empty()) return result;

        PackageModel model = PackageModel::from_package(pkg);
        const auto native = [&](const Edit& e, std::uint64_t base)
        {
            if (e.bodyOf) return std::vector<std::byte>(4); // PreCachedPhysData: none (PhysX cooks the new shape)
            if (e.sound) return SoundData(ctx, *e.sound, base);
            if (e.skeletal)
                return Assets::write_skeletal_mesh(*e.skeletal, ctx, pkg.profile().assets,
                                                   [&](std::string_view text) { return model.make_name(text); }, base);
            if (e.mesh) return Assets::write_static_mesh(*e.mesh, ctx, base);
            if (e.pack && e.streamable)
                return NativeDataStreamed(ctx, e.sourceArt, *e.pack.entry, e.packInlineMips, base);
            return NativeData(ctx, e.sourceArt, e.encoded, base);
        };
        for (Edit& e: edits)
        {
            if (e.bodyOf)
            {
                std::erase_if(e.properties, [](const Property& p) { return Lower(p.name) == "agggeom"; });
                e.properties.push_back(models::BodyGeometry(model, linker, *e.bodyOf));
                replace_properties(model, e.index, e.propertiesOffset, e.propertiesEnd, e.properties);
                auto& data = model.export_data[e.index.export_index()];
                e.nativeStart = data.size() - e.oldNative;
                data.resize(e.nativeStart);
                const auto bytes = native(e, 0);
                data.insert(data.end(), bytes.begin(), bytes.end());
                continue;
            }
            if (e.sound || e.mesh || e.skeletal)
            {
                if (e.sound)
                {
                    SetInt(e.properties, model, "NumChannels", e.sound->channels);
                    SetInt(e.properties, model, "SampleRate", e.sound->rate);
                    Property* duration = FindProperty(e.properties, "Duration");
                    if (!duration) duration = &AddProperty(e.properties, model, "Duration", PropertyType::Float,
                                                           "FloatProperty", 4);
                    duration->value.value = e.sound->duration;
                }
                // The new triangles are the collision, not the original's simple shapes
                if (e.mesh)
                {
                    SetBool(e.properties, model, "UseSimpleLineCollision", false);
                    SetBool(e.properties, model, "UseSimpleBoxCollision", false);
                }
                replace_properties(model, e.index, e.propertiesOffset, e.propertiesEnd, e.properties);
                auto& data = model.export_data[e.index.export_index()];
                e.nativeStart = data.size() - e.oldNative;
                data.resize(e.nativeStart);
                const auto bytes = native(e, 0);
                data.insert(data.end(), bytes.begin(), bytes.end());
                continue;
            }
            if (e.pack)
            {
                const packs::TextureEntry& entry = *e.pack.entry;
                SetInt(e.properties, model, "SizeX", static_cast<std::int32_t>(entry.width));
                SetInt(e.properties, model, "SizeY", static_cast<std::int32_t>(entry.height));
                SetInt(e.properties, model, "MipTailBaseIdx", static_cast<std::int32_t>(entry.mips.size()) - 1);
                SetInt(e.properties, model, "LODBias", 0);
                if (entry.format != e.original)
                {
                    Property* f = FindProperty(e.properties, "Format");
                    if (!f) throw Fail(e.path + " has no Format property");
                    f->value.value = EnumValue{model.make_name(Assets::to_string(entry.format))};
                }
                if (e.streamable)
                {
                    SetBool(e.properties, model, "NeverStream", false);
                    SetName(e.properties, model, "TextureFileCacheName",
                            e.pack.reader->VirtualTfcName(entry.mips[0].shardIndex));
                } else
                {
                    SetBool(e.properties, model, "NeverStream", true);
                    std::erase_if(e.properties, [](const Property& p) { return Lower(p.name) == "texturefilecachename"; });
                }
            } else
            {
                const Mip& top = e.encoded.mips.front();
                SetInt(e.properties, model, "SizeX", top.width);
                SetInt(e.properties, model, "SizeY", top.height);
                SetInt(e.properties, model, "MipTailBaseIdx", static_cast<std::int32_t>(e.encoded.mips.size()) - 1);
                SetBool(e.properties, model, "NeverStream", true);
                if (e.encoded.format != e.original)
                {
                    Property* f = FindProperty(e.properties, "Format");
                    if (!f) throw Fail(e.path + " has no Format property");
                    f->value.value = EnumValue{model.make_name(Assets::to_string(e.encoded.format))};
                }
            }
            replace_properties(model, e.index, e.propertiesOffset, e.propertiesEnd, e.properties);
            auto& data = model.export_data[e.index.export_index()];
            e.nativeStart = data.size() - e.oldNative;
            data.resize(e.nativeStart);
            const auto bytes = native(e, 0);
            data.insert(data.end(), bytes.begin(), bytes.end());
        }

        // The bulk data offsets are absolute: lay the package out once to learn where each export lands, then write
        // the native data again with the right base (same sizes, so the layout doesn't move)
        {
            Package laid;
            laid.load_from_memory(write_package(model), pkg.name());
            for (Edit& e: edits)
            {
                const std::uint64_t base = static_cast<std::uint64_t>(laid.exports()[e.index.export_index()].
                                               serial_offset) + e.nativeStart;
                auto& data = model.export_data[e.index.export_index()];
                const auto bytes = native(e, base);
                data.resize(e.nativeStart);
                data.insert(data.end(), bytes.begin(), bytes.end());
            }
        }
        WriteOptions options;
        options.compression = compress
                                  ? compression_method_from_flags(pkg.summary().compression_flags)
                                  : CompressionMethod::None;
        // The package flag says how it is stored, apart from the chunk table: the engine trusts it
        if (options.compression == CompressionMethod::None) model.summary.package_flags &= ~PackageFlag::Compressed;
        result.bytes = write_package(model, options);
        for (const Edit& e: edits)
            if (!e.bodyOf) result.replaced.push_back(e.path);
        return result;
    }
}
