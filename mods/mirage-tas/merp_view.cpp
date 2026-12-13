#include "merp_view.h"

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace tas_ui
{
    namespace
    {
        constexpr char kMagic[4] = {'M', 'E', 'R', 'P'};

        constexpr std::uint32_t Tag(const char (&s)[5])
        {
            return static_cast<std::uint32_t>(static_cast<unsigned char>(s[0])) |
                   (static_cast<std::uint32_t>(static_cast<unsigned char>(s[1])) << 8) |
                   (static_cast<std::uint32_t>(static_cast<unsigned char>(s[2])) << 16) |
                   (static_cast<std::uint32_t>(static_cast<unsigned char>(s[3])) << 24);
        }

        constexpr std::uint32_t kHead = Tag("HEAD");
        constexpr std::uint32_t kMeta = Tag("META");
        constexpr std::uint32_t kName = Tag("NAME");
        constexpr std::uint32_t kTime = Tag("TIME");
        constexpr std::uint32_t kEvnt = Tag("EVNT");
        constexpr std::uint32_t kSync = Tag("SYNC");
        constexpr std::uint32_t kMark = Tag("MARK");
        constexpr std::uint32_t kSplt = Tag("SPLT");
        constexpr std::uint32_t kEnd = Tag("END ");

        constexpr std::uint64_t kFnvOffset = 1469598103934665603ull;
        constexpr std::uint64_t kFnvPrime = 1099511628211ull;

        std::uint64_t Fnv(const void *data, std::size_t size)
        {
            std::uint64_t h = kFnvOffset;
            const auto *p = static_cast<const std::uint8_t *>(data);
            for (std::size_t i = 0; i < size; ++i) h = (h ^ p[i]) * kFnvPrime;
            return h;
        }

        struct HeadChunk
        {
            std::uint8_t start = 0;
            std::uint8_t reserved[3]{};
            float fixedHz = 60.f;
            std::uint32_t seed = 0x4D455250;
            std::uint32_t gameStamp = 0;
            std::uint32_t rerecords = 0;
            std::uint64_t created = 0;
            std::uint32_t frameCount = 0;
            std::uint32_t eventCount = 0;
            std::uint32_t syncValidUntil = 0;
            std::uint32_t flags = 0;
        };
        static_assert(sizeof(HeadChunk) == 48);

        struct Reader
        {
            const char *p = nullptr;
            const char *end = nullptr;
            std::size_t Left() const { return static_cast<std::size_t>(end - p); }

            template<class T>
            bool Get(T &v)
            {
                static_assert(std::is_trivially_copyable_v<T>);
                if (Left() < sizeof v) return false;
                std::memcpy(&v, p, sizeof v);
                p += sizeof v;
                return true;
            }

            bool Str(std::string &s)
            {
                std::uint32_t n = 0;
                if (!Get(n) || n > (1u << 20) || Left() < n) return false;
                s.assign(p, n);
                p += n;
                return true;
            }
        };

        struct Writer
        {
            std::string buf;
            std::size_t sizeAt = 0;

            template<class T>
            void Put(const T &v)
            {
                static_assert(std::is_trivially_copyable_v<T>);
                buf.append(reinterpret_cast<const char *>(&v), sizeof v);
            }

            void Str(const std::string &s)
            {
                Put(static_cast<std::uint32_t>(s.size()));
                buf.append(s);
            }

            void Raw(const void *p, std::size_t n)
            {
                if (n > 0) buf.append(static_cast<const char *>(p), n);
            }

            void Begin(std::uint32_t tag)
            {
                Put(tag);
                sizeAt = buf.size();
                Put(std::uint32_t{0});
            }

            void End()
            {
                const auto sz = static_cast<std::uint32_t>(buf.size() - sizeAt - 4);
                std::memcpy(&buf[sizeAt], &sz, 4);
            }
        };
    } // namespace

    bool MerpReplay::Parse(const std::string &bytes)
    {
        if (bytes.size() < 8 || std::memcmp(bytes.data(), kMagic, 4) != 0) return false;
        Reader r{bytes.data() + 4, bytes.data() + bytes.size()};
        std::uint16_t ver = 0, flags = 0;
        if (!r.Get(ver) || !r.Get(flags) || ver < 1 || ver > 2) return false;

        MerpReplay out;
        std::uint32_t frameCount = 0;
        std::vector<float> dts;
        std::vector<std::pair<std::uint32_t, MerpEvent>> rawEvents;
        bool sawHead = false, sawEnd = false;

        while (r.Left() > 0)
        {
            std::uint32_t tag = 0, sz = 0;
            if (!r.Get(tag) || !r.Get(sz) || r.Left() < sz) return false;
            Reader c{r.p, r.p + sz};
            r.p += sz;

            if (tag == kHead)
            {
                HeadChunk h{};
                if (!c.Get(h) || h.frameCount > 10'000'000u) return false;
                out.start = h.start;
                out.fixedHz = h.fixedHz;
                out.seed = h.seed;
                out.gameStamp = h.gameStamp;
                out.rerecords = h.rerecords;
                out.created = h.created;
                out.syncValidUntil = h.syncValidUntil;
                frameCount = h.frameCount;
                sawHead = true;
            } else if (tag == kMeta)
            {
                if (!c.Str(out.command) || !c.Str(out.map) || !c.Str(out.checkpoint) ||
                    !c.Str(out.author) || !c.Str(out.description) ||
                    !c.Str(out.botName) || !c.Str(out.botVersion))
                    return false;
            } else if (tag == kName)
            {
                std::uint32_t n = 0;
                if (!c.Get(n) || n > 65535u) return false;
                out.names.resize(n);
                for (std::uint32_t i = 0; i < n; ++i)
                    if (!c.Str(out.names[i])) return false;
            } else if (tag == kTime)
            {
                dts.resize(sz / sizeof(float));
                if (!dts.empty()) std::memcpy(dts.data(), c.p, dts.size() * sizeof(float));
            } else if (tag == kEvnt)
            {
                const std::size_t n = sz / (sizeof(std::uint32_t) + sizeof(MerpEvent));
                rawEvents.resize(n);
                for (std::size_t i = 0; i < n; ++i)
                    if (!c.Get(rawEvents[i].first) || !c.Get(rawEvents[i].second)) return false;
            } else if (tag == kSync)
            {
                out.sync.resize(sz / sizeof(MerpSync));
                if (!out.sync.empty()) std::memcpy(out.sync.data(), c.p, out.sync.size() * sizeof(MerpSync));
            } else if (tag == kMark)
            {
                std::uint32_t n = 0;
                if (!c.Get(n) || n > 1'000'000u) return false;
                out.markers.resize(n);
                for (std::uint32_t i = 0; i < n; ++i)
                    if (!c.Get(out.markers[i].frame) || !c.Str(out.markers[i].name)) return false;
            } else if (tag == kSplt)
            {
                std::uint32_t n = 0;
                if (!c.Get(n) || n > 1'000'000u) return false;
                out.splits.resize(n);
                for (std::uint32_t i = 0; i < n; ++i)
                    if (!c.Get(out.splits[i].frame) || !c.Get(out.splits[i].time) ||
                        !c.Str(out.splits[i].name) || !c.Str(out.splits[i].condition))
                        return false;
            } else if (tag == kEnd)
            {
                sawEnd = true;
                break;
            }
        }
        if (!sawHead || !sawEnd) return false;

        const float defDt = out.fixedHz > 0.f ? (1.f / out.fixedHz) : (1.f / 60.f);
        out.frames.resize(frameCount);
        for (std::uint32_t i = 0; i < frameCount; ++i)
            out.frames[i].dt = (i < dts.size()) ? dts[i] : defDt;
        out.events.reserve(rawEvents.size());
        for (const auto &[fi, ev]: rawEvents)
        {
            if (fi >= frameCount) return false;
            out.events.push_back(ev);
            ++out.frames[fi].count;
        }
        std::uint32_t cur = 0;
        for (MerpFrame &f: out.frames)
        {
            f.first = cur;
            cur += f.count;
        }
        *this = std::move(out);
        return true;
    }

    std::string MerpReplay::Serialize() const
    {
        Writer w;
        w.Raw(kMagic, 4);
        w.Put<std::uint16_t>(2);
        w.Put<std::uint16_t>(0);

        w.Begin(kHead);
        HeadChunk h{};
        h.start = start;
        h.fixedHz = fixedHz;
        h.seed = seed;
        h.gameStamp = gameStamp;
        h.rerecords = rerecords;
        h.created = created;
        h.frameCount = static_cast<std::uint32_t>(frames.size());
        h.eventCount = static_cast<std::uint32_t>(events.size());
        h.syncValidUntil = syncValidUntil;
        w.Put(h);
        w.End();

        w.Begin(kMeta);
        w.Str(command);
        w.Str(map);
        w.Str(checkpoint);
        w.Str(author);
        w.Str(description);
        w.Str(botName);
        w.Str(botVersion);
        w.End();

        if (!names.empty())
        {
            w.Begin(kName);
            w.Put(static_cast<std::uint32_t>(names.size()));
            for (const auto &n: names) w.Str(n);
            w.End();
        }
        if (!frames.empty())
        {
            w.Begin(kTime);
            for (const auto &f: frames) w.Put(f.dt);
            w.End();
        }
        if (!events.empty())
        {
            w.Begin(kEvnt);
            for (std::size_t fi = 0; fi < frames.size(); ++fi)
                for (std::uint32_t j = 0; j < frames[fi].count; ++j)
                {
                    w.Put(static_cast<std::uint32_t>(fi));
                    w.Put(events[frames[fi].first + j]);
                }
            w.End();
        }
        if (!sync.empty())
        {
            w.Begin(kSync);
            w.Raw(sync.data(), sync.size() * sizeof(MerpSync));
            w.End();
        }
        if (!markers.empty())
        {
            w.Begin(kMark);
            w.Put(static_cast<std::uint32_t>(markers.size()));
            for (const auto &m: markers)
            {
                w.Put(m.frame);
                w.Str(m.name);
            }
            w.End();
        }
        if (!splits.empty())
        {
            w.Begin(kSplt);
            w.Put(static_cast<std::uint32_t>(splits.size()));
            for (const auto &s: splits)
            {
                w.Put(s.frame);
                w.Put(s.time);
                w.Str(s.name);
                w.Str(s.condition);
            }
            w.End();
        }

        const std::uint64_t hash = Fnv(w.buf.data(), w.buf.size());
        w.Begin(kEnd);
        w.Put(hash);
        w.End();
        return std::move(w.buf);
    }

    std::uint16_t MerpReplay::NameIndex(const std::string &name)
    {
        for (std::size_t i = 0; i < names.size(); ++i)
            if (names[i] == name) return static_cast<std::uint16_t>(i);
        names.push_back(name);
        return static_cast<std::uint16_t>(names.size() - 1);
    }

    const std::string &MerpReplay::Name(std::uint16_t idx) const
    {
        static const std::string kEmpty;
        return idx < names.size() ? names[idx] : kEmpty;
    }

    double MerpReplay::Duration() const
    {
        double t = 0.0;
        for (const auto &f: frames) t += f.dt;
        return t;
    }

    void MerpReplay::InsertBlankFrames(std::size_t at, std::size_t count)
    {
        if (count == 0) return;
        at = std::min(at, frames.size());
        const std::uint32_t evAt = at < frames.size() ? frames[at].first : static_cast<std::uint32_t>(events.size());
        const float dt = fixedHz > 0.f ? (1.f / fixedHz) : (1.f / 60.f);
        frames.insert(frames.begin() + static_cast<std::ptrdiff_t>(at), count, MerpFrame{dt, evAt, 0});
        if (!sync.empty() && at <= sync.size())
            sync.insert(sync.begin() + static_cast<std::ptrdiff_t>(at), count, MerpSync{});
        for (auto &m: markers) if (m.frame >= at) m.frame += static_cast<std::uint32_t>(count);
        for (auto &s: splits) if (s.frame >= at) s.frame += static_cast<std::uint32_t>(count);
        if (at < syncValidUntil) syncValidUntil = static_cast<std::uint32_t>(at);
    }

    void MerpReplay::EraseFrames(std::size_t at, std::size_t count)
    {
        if (count == 0 || at >= frames.size()) return;
        count = std::min(count, frames.size() - at);
        const std::size_t firstEv = frames[at].first;
        const std::size_t endEv = frames[at + count - 1].first + frames[at + count - 1].count;
        const auto removed = static_cast<std::uint32_t>(endEv - firstEv);
        events.erase(events.begin() + static_cast<std::ptrdiff_t>(firstEv),
                     events.begin() + static_cast<std::ptrdiff_t>(endEv));
        frames.erase(frames.begin() + static_cast<std::ptrdiff_t>(at),
                     frames.begin() + static_cast<std::ptrdiff_t>(at + count));
        for (std::size_t i = at; i < frames.size(); ++i) frames[i].first -= removed;
        if (at < sync.size())
            sync.erase(sync.begin() + static_cast<std::ptrdiff_t>(at),
                       sync.begin() + static_cast<std::ptrdiff_t>(std::min(sync.size(), at + count)));
        if (at < syncValidUntil) syncValidUntil = static_cast<std::uint32_t>(at);
    }

    void MerpReplay::AddEvent(std::size_t frame, const MerpEvent &ev)
    {
        if (frame >= frames.size()) return;
        MerpFrame &f = frames[frame];
        const std::size_t pos = f.first + f.count;
        events.insert(events.begin() + static_cast<std::ptrdiff_t>(pos), ev);
        ++f.count;
        for (std::size_t i = frame + 1; i < frames.size(); ++i) ++frames[i].first;
        if (frame < syncValidUntil) syncValidUntil = static_cast<std::uint32_t>(frame);
    }

    void MerpReplay::EraseEvent(std::size_t frame, std::size_t idxInFrame)
    {
        if (frame >= frames.size() || idxInFrame >= frames[frame].count) return;
        const std::size_t pos = frames[frame].first + idxInFrame;
        events.erase(events.begin() + static_cast<std::ptrdiff_t>(pos));
        --frames[frame].count;
        for (std::size_t i = frame + 1; i < frames.size(); ++i) --frames[i].first;
        if (frame < syncValidUntil) syncValidUntil = static_cast<std::uint32_t>(frame);
    }

    void MerpReplay::SetMarker(std::uint32_t frame, std::string name)
    {
        if (name.empty()) name = "Frame " + std::to_string(frame);
        auto it = std::lower_bound(markers.begin(), markers.end(), frame,
                                   [](const MerpMarker &m, std::uint32_t f) { return m.frame < f; });
        if (it != markers.end() && it->frame == frame) it->name = std::move(name);
        else markers.insert(it, MerpMarker{frame, std::move(name)});
    }

    void MerpReplay::AddSplit(std::uint32_t frame, std::string name)
    {
        if (name.empty()) name = "Split @" + std::to_string(frame);
        double t = 0.0;
        for (std::size_t i = 0; i < std::min<std::size_t>(frame, frames.size()); ++i) t += frames[i].dt;
        auto it = std::lower_bound(splits.begin(), splits.end(), frame,
                                   [](const MerpSplit &s, std::uint32_t f) { return s.frame < f; });
        splits.insert(it, MerpSplit{frame, t, std::move(name), "manual"});
    }

    void UndoStack::Push(const MerpReplay &before)
    {
        undo_.push_back(before);
        if (undo_.size() > 64) undo_.pop_front();
        redo_.clear();
    }

    bool UndoStack::Undo(MerpReplay &cur)
    {
        if (undo_.empty()) return false;
        redo_.push_back(std::move(cur));
        cur = std::move(undo_.back());
        undo_.pop_back();
        return true;
    }

    bool UndoStack::Redo(MerpReplay &cur)
    {
        if (redo_.empty()) return false;
        undo_.push_back(std::move(cur));
        cur = std::move(redo_.back());
        redo_.pop_back();
        return true;
    }
} // namespace tas_ui
