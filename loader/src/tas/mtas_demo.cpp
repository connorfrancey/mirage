#include "tas/mtas_demo.h"
#include "util/glz_compat.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>

namespace tas
{
    namespace
    {
        // Exact binary layout of mtas's FRAME struct (MSVC x86 default alignment).
        struct MtasMouseMove
        {
            float change;
            float delta; // > 0 => MouseX, < 0 => MouseY, 0 => end of list
        };
        static_assert(sizeof(MtasMouseMove) == 8);

        struct MtasKeySlot
        {
            std::int16_t keycode; // > 0 => keydown, < 0 => keyup, 0 => end of list
            std::uint16_t alias[0x20]; // UTF-16LE key name
        };
        static_assert(sizeof(MtasKeySlot) == 66);

        struct MtasRawFrame
        {
            MtasMouseMove mouseMoves[0x10];
            MtasKeySlot keys[100];
        };
        static_assert(sizeof(MtasRawFrame) == 6728);

        // Header offsets matching mtas's DEMO_V1 and DEMO (v2) structs:
        //   0x000: uint32_t version
        //   0x004: uint16_t command[0xFF] (510 bytes) + 2 bytes padding -> 0x204
        //   V1: 0x204: uint32_t frame_count; 0x208: MtasRawFrame frames[...]
        //   V2: 0x204: float position[5];    0x218: uint32_t frame_count; 0x21c: MtasRawFrame frames[...]
        constexpr std::size_t kCmdOffset = 4;
        constexpr std::size_t kCmdChars = 0xFF;
        constexpr std::size_t kV1CountOffset = 0x204;
        constexpr std::size_t kV1FramesOffset = 0x208;
        constexpr std::size_t kV2PosOffset = 0x204;
        constexpr std::size_t kV2CountOffset = 0x218;
        constexpr std::size_t kV2FramesOffset = 0x21C;

        template<class T>
        T ReadLE(const std::uint8_t *p)
        {
            T v{};
            std::memcpy(&v, p, sizeof(T));
            return v;
        }

        template<class T>
        void WriteLE(std::vector<std::uint8_t> &out, const T &v)
        {
            const auto *b = reinterpret_cast<const std::uint8_t *>(&v);
            out.insert(out.end(), b, b + sizeof(T));
        }

        std::string Utf16ToUtf8(const std::uint16_t *src, std::size_t maxChars)
        {
            std::string out;
            for (std::size_t i = 0; i < maxChars; ++i)
            {
                const std::uint16_t c = src[i];
                if (c == 0) break;
                if (c < 0x80)
                {
                    out.push_back(static_cast<char>(c));
                } else if (c < 0x800)
                {
                    out.push_back(static_cast<char>(0xC0 | (c >> 6)));
                    out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
                } else
                {
                    out.push_back(static_cast<char>(0xE0 | (c >> 12)));
                    out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
                }
            }
            return out;
        }

        void Utf8ToUtf16Fixed(const std::string &src, std::uint16_t *dst, std::size_t maxChars)
        {
            std::memset(dst, 0, maxChars * sizeof(std::uint16_t));
            std::size_t w = 0;
            for (std::size_t i = 0; i < src.size() && w + 1 < maxChars; ++i)
            {
                const auto c = static_cast<unsigned char>(src[i]);
                dst[w++] = c < 0x80 ? static_cast<std::uint16_t>(c) : static_cast<std::uint16_t>('?');
            }
        }

        std::string LowerAscii(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c)
            {
                return static_cast<char>(std::tolower(c));
            });
            return s;
        }

        bool SetError(std::string *error, std::string msg)
        {
            if (error) *error = std::move(msg);
            return false;
        }

        constexpr std::array<const char *, 256> kMtasKeys = []()
        {
            std::array<const char *, 256> t{};
            for (auto &s: t) s = "";
            t[0x01] = "LeftMouseButton";
            t[0x02] = "RightMouseButton";
            t[0x03] = "Cancel";
            t[0x04] = "MiddleMouseButton";
            t[0x05] = "ThumbMouseButton";
            t[0x06] = "ThumbMouseButton2";
            t[0x08] = "BackSpace";
            t[0x09] = "TAB";
            t[0x0C] = "Clear";
            t[0x0D] = "Enter";
            t[0x13] = "Pause";
            t[0x14] = "CAPSLOCK";
            t[0x1B] = "Escape";
            t[0x20] = "SpaceBar";
            t[0x21] = "PageUp";
            t[0x22] = "PageDown";
            t[0x23] = "End";
            t[0x24] = "Home";
            t[0x25] = "Left";
            t[0x26] = "Up";
            t[0x27] = "Right";
            t[0x28] = "Down";
            t[0x29] = "Select";
            t[0x2A] = "Print";
            t[0x2B] = "Execute";
            t[0x2D] = "Insert";
            t[0x2E] = "Delete";
            t[0x2F] = "Help";
            t[0x30] = "ZERO";
            t[0x31] = "ONE";
            t[0x32] = "TWO";
            t[0x33] = "THREE";
            t[0x34] = "FOUR";
            t[0x35] = "FIVE";
            t[0x36] = "SIX";
            t[0x37] = "SEVEN";
            t[0x38] = "EIGHT";
            t[0x39] = "NINE";
            t[0x41] = "A"; t[0x42] = "B"; t[0x43] = "C"; t[0x44] = "D"; t[0x45] = "E";
            t[0x46] = "F"; t[0x47] = "G"; t[0x48] = "H"; t[0x49] = "I"; t[0x4A] = "J";
            t[0x4B] = "K"; t[0x4C] = "L"; t[0x4D] = "M"; t[0x4E] = "N"; t[0x4F] = "O";
            t[0x50] = "P"; t[0x51] = "Q"; t[0x52] = "R"; t[0x53] = "S"; t[0x54] = "T";
            t[0x55] = "U"; t[0x56] = "V"; t[0x57] = "W"; t[0x58] = "X"; t[0x59] = "Y";
            t[0x5A] = "Z";
            t[0x60] = "NumPadZero"; t[0x61] = "NumPadOne"; t[0x62] = "NumPadTwo";
            t[0x63] = "NumPadThree"; t[0x64] = "NumPadFour"; t[0x65] = "NumPadFive";
            t[0x66] = "NumPadSix"; t[0x67] = "NumPadSeven"; t[0x68] = "NumPadEight";
            t[0x69] = "NumPadNine";
            t[0x6A] = "Multiply"; t[0x6B] = "Add"; t[0x6D] = "Subtract";
            t[0x6E] = "Decimal"; t[0x6F] = "Divide";
            t[0x70] = "F1"; t[0x71] = "F2"; t[0x72] = "F3"; t[0x73] = "F4";
            t[0x74] = "F5"; t[0x75] = "F6"; t[0x76] = "F7"; t[0x77] = "F8";
            t[0x78] = "F9"; t[0x79] = "F10"; t[0x7A] = "F11"; t[0x7B] = "F12";
            t[0x7C] = "F13"; t[0x7D] = "F14"; t[0x7E] = "F15"; t[0x7F] = "F16";
            t[0x80] = "F17"; t[0x81] = "F18"; t[0x82] = "F19"; t[0x83] = "F20";
            t[0x84] = "F21"; t[0x85] = "F22"; t[0x86] = "F23"; t[0x87] = "F24";
            t[0x90] = "NumLock"; t[0x91] = "ScrollLock";
            t[0xA0] = "LeftShift"; t[0xA1] = "RightShift";
            t[0xA2] = "LeftControl"; t[0xA3] = "RightControl";
            t[0xA4] = "LeftAlt"; t[0xA5] = "RightAlt";
            t[0xDB] = "LeftBracket"; t[0xDC] = "Backslash";
            t[0xDD] = "RightBracket"; t[0xDE] = "Quote";
            return t;
        }();
    } // namespace

    const char *MtasKeyName(int vk)
    {
        if (vk < 0 || vk >= 256) return "";
        return kMtasKeys[static_cast<std::size_t>(vk)];
    }

    int MtasKeyCode(const std::string &name)
    {
        const std::string want = LowerAscii(name);
        if (want.empty()) return 0;
        for (int i = 1; i < 256; ++i)
        {
            if (kMtasKeys[static_cast<std::size_t>(i)][0] != '\0' &&
                LowerAscii(kMtasKeys[static_cast<std::size_t>(i)]) == want)
                return i;
        }
        return 0;
    }

    const char *DemoFormatName(DemoFormat format)
    {
        switch (format)
        {
            case DemoFormat::MtasV1: return "mtas-v1";
            case DemoFormat::MtasV2: return "mtas-v2";
            case DemoFormat::Json: return "mirage-json";
            default: return "unknown";
        }
    }

    void Demo::Clear()
    {
        format = DemoFormat::Unknown;
        command.clear();
        fixedHz = kMtasFixedHz;
        seed = 0x4D455250;
        mtasFixedRand = false;
        hasStartPosition = false;
        std::memset(startPos, 0, sizeof startPos);
        frames.clear();
        events.clear();
    }

    double Demo::Duration() const
    {
        double sum = 0.0;
        for (const DemoFrame &f: frames) sum += static_cast<double>(f.dt);
        return sum;
    }

    bool Demo::Load(const std::filesystem::path &path, std::string *error)
    {
        const std::string ext = LowerAscii(path.extension().string());
        if (ext == ".json") return LoadJson(path, error);
        if (ext == ".demo") return LoadMtas(path, error);
        // Sniff header: mtas starts with uint32 version 1 or 2; JSON starts with '{' (after optional whitespace).
        std::ifstream in(path, std::ios::binary);
        if (!in) return SetError(error, "could not open " + path.string());
        char head[4]{};
        in.read(head, 4);
        if (in.gcount() >= 4)
        {
            const std::uint32_t ver = ReadLE<std::uint32_t>(reinterpret_cast<const std::uint8_t *>(head));
            if (ver == 1 || ver == 2) return LoadMtas(path, error);
        }
        for (char c: head)
        {
            if (c == '{') return LoadJson(path, error);
            if (!std::isspace(static_cast<unsigned char>(c))) break;
        }
        return SetError(error, "unrecognized demo format: " + path.string());
    }

    bool Demo::LoadMtas(const std::filesystem::path &path, std::string *error)
    {
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in) return SetError(error, "could not open mtas demo: " + path.string());
        const auto sz = in.tellg();
        if (sz <= 0) return SetError(error, "empty mtas demo: " + path.string());
        std::vector<std::uint8_t> buf(static_cast<std::size_t>(sz));
        in.seekg(0, std::ios::beg);
        if (!in.read(reinterpret_cast<char *>(buf.data()), sz))
            return SetError(error, "failed reading mtas demo: " + path.string());
        return LoadMtasBytes(buf.data(), buf.size(), error);
    }

    bool Demo::LoadMtasBytes(const std::uint8_t *data, std::size_t size, std::string *error)
    {
        if (!data || size < kV1FramesOffset)
            return SetError(error, "mtas demo is truncated (smaller than header)");

        const std::uint32_t version = ReadLE<std::uint32_t>(data);
        if (version != 1 && version != 2)
            return SetError(error, "unsupported mtas demo version " + std::to_string(version) + " (expected 1 or 2)");

        const std::size_t countOff = version == 1 ? kV1CountOffset : kV2CountOffset;
        const std::size_t framesOff = version == 1 ? kV1FramesOffset : kV2FramesOffset;
        if (size < framesOff)
            return SetError(error, "mtas demo v" + std::to_string(version) + " header truncated");

        const std::uint32_t frameCount = ReadLE<std::uint32_t>(data + countOff);
        // Guard against bogus frame counts before multiplication.
        constexpr std::uint32_t kMaxFrames = 10'000'000;
        if (frameCount > kMaxFrames)
            return SetError(error, "mtas demo frame_count out of range: " + std::to_string(frameCount));

        const std::size_t needed = framesOff + static_cast<std::size_t>(frameCount) * sizeof(MtasRawFrame);
        if (size < needed)
            return SetError(error, "mtas demo truncated: need " + std::to_string(needed) + " bytes, have " +
                                       std::to_string(size));

        Demo parsed;
        parsed.format = version == 1 ? DemoFormat::MtasV1 : DemoFormat::MtasV2;
        parsed.fixedHz = kMtasFixedHz;
        parsed.mtasFixedRand = true;
        parsed.command = Utf16ToUtf8(reinterpret_cast<const std::uint16_t *>(data + kCmdOffset), kCmdChars);

        if (version == 2)
        {
            bool anyNonZero = false;
            for (int i = 0; i < 5; ++i)
            {
                parsed.startPos[i] = ReadLE<float>(data + kV2PosOffset + static_cast<std::size_t>(i) * 4);
                if (std::isfinite(parsed.startPos[i]) && parsed.startPos[i] != 0.f) anyNonZero = true;
            }
            parsed.hasStartPosition = anyNonZero;
        }

        parsed.frames.reserve(frameCount);
        for (std::uint32_t fi = 0; fi < frameCount; ++fi)
        {
            const std::uint8_t *fp = data + framesOff + static_cast<std::size_t>(fi) * sizeof(MtasRawFrame);
            MtasRawFrame raw{};
            std::memcpy(&raw, fp, sizeof(MtasRawFrame));

            DemoFrame df;
            df.dt = kMtasFrameDt;
            df.firstEvent = static_cast<std::uint32_t>(parsed.events.size());

            // Keys first, matching mtas's DoFrameInput order.
            for (const MtasKeySlot &k: raw.keys)
            {
                if (k.keycode == 0) break;
                DemoEvent ev;
                ev.axis = false;
                const int absVk = k.keycode > 0 ? static_cast<int>(k.keycode) : -static_cast<int>(k.keycode);
                ev.vk = absVk;
                ev.event = k.keycode > 0 ? 0 : 1; // 0 = Pressed, 1 = Released
                ev.value = 1.f;
                ev.key = Utf16ToUtf8(k.alias, 0x20);
                if (ev.key.empty()) ev.key = MtasKeyName(absVk);
                if (!ev.key.empty()) parsed.events.push_back(std::move(ev));
            }

            // Mouse moves next, matching mtas's DoFrameInput: delta > 0 => MouseX, delta < 0 => MouseY.
            for (const MtasMouseMove &mm: raw.mouseMoves)
            {
                if (mm.delta == 0.f) break;
                if (!std::isfinite(mm.change) || !std::isfinite(mm.delta)) continue;
                DemoEvent ev;
                ev.axis = true;
                ev.key = mm.delta > 0.f ? "MouseX" : "MouseY";
                ev.value = mm.change;
                ev.value2 = mm.delta;
                parsed.events.push_back(std::move(ev));
            }

            df.eventCount = static_cast<std::uint32_t>(parsed.events.size()) - df.firstEvent;
            parsed.frames.push_back(df);
        }

        *this = std::move(parsed);
        return true;
    }

    bool Demo::SaveMtas(const std::filesystem::path &path, std::string *error) const
    {
        // Write mtas v2 format (matches mtas SaveDemo layout: sizeof(DEMO) + frame_count * sizeof(FRAME)).
        std::vector<std::uint8_t> out;
        out.reserve(kV2FramesOffset + (frames.size() + 1) * sizeof(MtasRawFrame));

        const std::uint32_t version = 2;
        WriteLE(out, version);

        std::uint16_t cmdBuf[kCmdChars]{};
        Utf8ToUtf16Fixed(command, cmdBuf, kCmdChars);
        const auto *cmdBytes = reinterpret_cast<const std::uint8_t *>(cmdBuf);
        out.insert(out.end(), cmdBytes, cmdBytes + sizeof cmdBuf);
        // 2-byte struct alignment padding before float position[5]
        out.push_back(0);
        out.push_back(0);

        for (int i = 0; i < 5; ++i) WriteLE(out, startPos[i]);

        const auto count = static_cast<std::uint32_t>(frames.size());
        WriteLE(out, count);

        for (const DemoFrame &df: frames)
        {
            MtasRawFrame raw{};
            std::size_t ki = 0, mi = 0;
            for (std::uint32_t ei = 0; ei < df.eventCount; ++ei)
            {
                const DemoEvent &ev = events[df.firstEvent + ei];
                if (ev.axis)
                {
                    if (mi < 0x10)
                    {
                        float delta = ev.value2;
                        if (delta == 0.f) delta = LowerAscii(ev.key) == "mousey" ? -kMtasFrameDt : kMtasFrameDt;
                        raw.mouseMoves[mi].change = ev.value;
                        raw.mouseMoves[mi].delta = delta;
                        ++mi;
                    }
                } else if (ki < 100)
                {
                    int vk = ev.vk ? ev.vk : MtasKeyCode(ev.key);
                    if (vk <= 0) vk = 0xFF;
                    raw.keys[ki].keycode = static_cast<std::int16_t>(ev.event == 1 ? -vk : vk);
                    Utf8ToUtf16Fixed(ev.key, raw.keys[ki].alias, 0x20);
                    ++ki;
                }
            }
            const auto *rb = reinterpret_cast<const std::uint8_t *>(&raw);
            out.insert(out.end(), rb, rb + sizeof(MtasRawFrame));
        }

        // Trailing zero frame to match mtas's `sizeof(DEMO) + frame_count * sizeof(FRAME)` sizing.
        MtasRawFrame tail{};
        const auto *tb = reinterpret_cast<const std::uint8_t *>(&tail);
        out.insert(out.end(), tb, tb + sizeof(MtasRawFrame));

        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f) return SetError(error, "could not write mtas demo: " + path.string());
        f.write(reinterpret_cast<const char *>(out.data()), static_cast<std::streamsize>(out.size()));
        if (!f) return SetError(error, "failed writing mtas demo: " + path.string());
        return true;
    }

    bool Demo::LoadJson(const std::filesystem::path &path, std::string *error)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in) return SetError(error, "could not open json replay: " + path.string());
        const std::string text{std::istreambuf_iterator<char>(in), {}};
        const jc::json root = jc::parse(text);
        if (!root.is_object()) return SetError(error, "json replay is not a JSON object");

        Demo parsed;
        parsed.format = DemoFormat::Json;
        parsed.command = jc::value(root, "command", std::string());
        parsed.fixedHz = jc::value(root, "framerate", 60.0f);
        if (!std::isfinite(parsed.fixedHz) || parsed.fixedHz <= 0.f) parsed.fixedHz = 60.0f;
        parsed.seed = static_cast<std::uint32_t>(jc::value(root, "seed", static_cast<int>(0x4D455250)));
        parsed.mtasFixedRand = jc::value(root, "mtasFixedRand", false);

        const float defaultDt = 1.0f / parsed.fixedHz;
        std::size_t frameCount = static_cast<std::size_t>(std::max(0, jc::value(root, "frames", 0)));

        // Collect events grouped by frame index
        struct RawItem
        {
            std::size_t frame;
            DemoEvent ev;
        };
        std::vector<RawItem> items;
        if (jc::contains(root, "inputs"))
        {
            for (const auto &j: jc::items(root, "inputs"))
            {
                if (!j.is_object()) continue;
                const int fi = jc::value(j, "frame", -1);
                if (fi < 0) continue;
                const auto fIdx = static_cast<std::size_t>(fi);
                if (fIdx + 1 > frameCount) frameCount = fIdx + 1;

                DemoEvent ev;
                ev.key = jc::value(j, "key", std::string());
                const std::string kind = LowerAscii(jc::value(j, "kind", std::string("pressed")));
                if (kind == "axis")
                {
                    ev.axis = true;
                    ev.value = jc::value(j, "value", 0.f);
                    ev.value2 = jc::value(j, "dt", defaultDt);
                } else
                {
                    ev.axis = false;
                    ev.event = (kind == "released" || kind == "up") ? 1
                               : (kind == "repeat") ? 2
                               : (kind == "doubleclick") ? 3
                               : 0;
                    ev.value = jc::value(j, "value", 1.f);
                    ev.vk = jc::value(j, "vk", MtasKeyCode(ev.key));
                }
                ev.gamepad = jc::value(j, "gamepad", false);
                items.push_back({fIdx, std::move(ev)});
            }
        }

        std::stable_sort(items.begin(), items.end(), [](const RawItem &a, const RawItem &b)
        {
            return a.frame < b.frame;
        });

        parsed.frames.resize(frameCount);
        for (auto &f: parsed.frames) f.dt = defaultDt;

        std::size_t cur = 0;
        for (std::size_t fi = 0; fi < frameCount; ++fi)
        {
            parsed.frames[fi].firstEvent = static_cast<std::uint32_t>(parsed.events.size());
            while (cur < items.size() && items[cur].frame == fi)
            {
                parsed.events.push_back(std::move(items[cur].ev));
                ++cur;
            }
            parsed.frames[fi].eventCount =
                static_cast<std::uint32_t>(parsed.events.size()) - parsed.frames[fi].firstEvent;
        }

        *this = std::move(parsed);
        return true;
    }

    bool Demo::ExportJson(const std::filesystem::path &path, std::string *error) const
    {
        jc::json root = jc::new_object();
        root["format"] = DemoFormatName(format);
        root["command"] = command;
        root["framerate"] = fixedHz;
        root["frames"] = static_cast<int>(frames.size());
        root["seed"] = static_cast<int>(seed);
        root["mtasFixedRand"] = mtasFixedRand;
        if (hasStartPosition)
        {
            jc::json pos = jc::new_array();
            for (float v: startPos) jc::push(pos, v);
            root["startPos"] = std::move(pos);
        }
        jc::json inputs = jc::new_array();
        for (std::size_t fi = 0; fi < frames.size(); ++fi)
        {
            const DemoFrame &df = frames[fi];
            for (std::uint32_t ei = 0; ei < df.eventCount; ++ei)
            {
                const DemoEvent &ev = events[df.firstEvent + ei];
                jc::json j = jc::new_object();
                j["frame"] = static_cast<int>(fi);
                j["key"] = ev.key;
                if (ev.axis)
                {
                    j["kind"] = "axis";
                    j["value"] = ev.value;
                    j["dt"] = ev.value2;
                } else
                {
                    j["kind"] = ev.event == 1 ? "released"
                                : ev.event == 2 ? "repeat"
                                : ev.event == 3 ? "doubleclick"
                                : "pressed";
                    j["value"] = ev.value;
                    if (ev.vk) j["vk"] = ev.vk;
                }
                if (ev.gamepad) j["gamepad"] = true;
                jc::push(inputs, std::move(j));
            }
        }
        root["inputs"] = std::move(inputs);

        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) return SetError(error, "could not write json replay: " + path.string());
        out << jc::dump(root, true);
        if (!out) return SetError(error, "failed writing json replay: " + path.string());
        return true;
    }
} // namespace tas
