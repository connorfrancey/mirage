#include "tas/replay.h"
#include "tas/mtas_demo.h"
#include "util/glz_compat.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <type_traits>

namespace tas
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
        constexpr std::uint32_t kCtrl = Tag("CTRL");
        constexpr std::uint32_t kSync = Tag("SYNC");
        constexpr std::uint32_t kSynx = Tag("SYNX");
        constexpr std::uint32_t kExtn = Tag("EXTN");
        constexpr std::uint32_t kCamk = Tag("CAMK");
        constexpr std::uint32_t kMark = Tag("MARK");
        constexpr std::uint32_t kNote = Tag("NOTE");
        constexpr std::uint32_t kSplt = Tag("SPLT");
        constexpr std::uint32_t kMods = Tag("MODS");
        constexpr std::uint32_t kBrch = Tag("BRCH");
        constexpr std::uint32_t kEnd = Tag("END ");

        constexpr std::uint64_t kFnvOffset = 1469598103934665603ull;
        constexpr std::uint64_t kFnvPrime = 1099511628211ull;

        std::uint64_t Fnv(const void *data, std::size_t size, std::uint64_t h = kFnvOffset)
        {
            const auto *p = static_cast<const std::uint8_t *>(data);
            for (std::size_t i = 0; i < size; ++i) h = (h ^ p[i]) * kFnvPrime;
            return h;
        }

        bool SameFloatBits(float a, float b)
        {
            std::uint32_t ba = 0, bb = 0;
            std::memcpy(&ba, &a, sizeof ba);
            std::memcpy(&bb, &b, sizeof bb);
            return ba == bb;
        }

        bool SetError(std::string *error, std::string msg)
        {
            if (error) *error = std::move(msg);
            return false;
        }

        std::string LowerAscii(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c)
            {
                return static_cast<char>(std::tolower(c));
            });
            return s;
        }

        class Writer
        {
        public:
            template<class T>
            void Put(const T &v)
            {
                static_assert(std::is_trivially_copyable_v<T>);
                buf_.append(reinterpret_cast<const char *>(&v), sizeof v);
            }

            void Str(const std::string &s)
            {
                Put(static_cast<std::uint32_t>(s.size()));
                buf_.append(s);
            }

            void Raw(const void *p, std::size_t n)
            {
                if (n > 0) buf_.append(static_cast<const char *>(p), n);
            }

            void Begin(std::uint32_t tag)
            {
                Put(tag);
                sizeAt_ = buf_.size();
                Put(std::uint32_t{0});
            }

            void End()
            {
                const auto size = static_cast<std::uint32_t>(buf_.size() - sizeAt_ - 4);
                std::memcpy(&buf_[sizeAt_], &size, 4);
            }

            std::string &Buffer() { return buf_; }

        private:
            std::string buf_;
            std::size_t sizeAt_ = 0;
        };

        class Reader
        {
        public:
            Reader(const char *data, std::size_t size) : p_(data), end_(data + size) {}

            template<class T>
            bool Get(T &v)
            {
                static_assert(std::is_trivially_copyable_v<T>);
                if (Left() < sizeof v) return false;
                std::memcpy(&v, p_, sizeof v);
                p_ += sizeof v;
                return true;
            }

            bool Str(std::string &s, std::uint32_t maxBytes = kMaxReplayStringBytes)
            {
                std::uint32_t n = 0;
                if (!Get(n) || n > maxBytes || Left() < n) return false;
                s.assign(p_, n);
                p_ += n;
                return true;
            }

            bool Skip(std::size_t n)
            {
                if (Left() < n) return false;
                p_ += n;
                return true;
            }

            const char *Here() const { return p_; }
            std::size_t Left() const { return static_cast<std::size_t>(end_ - p_); }

        private:
            const char *p_ = nullptr;
            const char *end_ = nullptr;
        };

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

        bool HasNonZeroControllers(const std::vector<std::uint8_t> &controllers)
        {
            return std::any_of(controllers.begin(), controllers.end(), [](std::uint8_t c) { return c != 0; });
        }

        void EnsureControllerStorage(Replay &r)
        {
            if (r.eventControllers.size() != r.events.size())
                r.eventControllers.assign(r.events.size(), 0);
        }
    } // namespace

    bool Sync::operator==(const Sync &o) const
    {
        return present == o.present && state == o.state &&
               SameFloatBits(x, o.x) && SameFloatBits(y, o.y) && SameFloatBits(z, o.z) &&
               SameFloatBits(vx, o.vx) && SameFloatBits(vy, o.vy) && SameFloatBits(vz, o.vz);
    }

    bool SyncFingerprint::operator==(const SyncFingerprint &o) const
    {
        return frame == o.frame && present == o.present && movementState == o.movementState &&
               physicsMode == o.physicsMode && flags == o.flags && yaw == o.yaw && pitch == o.pitch &&
               roll == o.roll && rngState == o.rngState && stateHash == o.stateHash &&
               SameFloatBits(x, o.x) && SameFloatBits(y, o.y) && SameFloatBits(z, o.z) &&
               SameFloatBits(vx, o.vx) && SameFloatBits(vy, o.vy) && SameFloatBits(vz, o.vz) &&
               SameFloatBits(moveTimer, o.moveTimer);
    }

    void Replay::Clear()
    {
        start = StartKind::Now;
        command.clear();
        map.clear();
        checkpoint.clear();
        fixedHz = 60.f;
        seed = 0x4D455250;
        author.clear();
        description.clear();
        botName.clear();
        botVersion.clear();
        gameStamp = 0;
        rerecords = 0;
        created = 0;
        extensions.clear();
        names.clear();
        frames.clear();
        events.clear();
        eventControllers.clear();
        sync.clear();
        fingerprints.clear();
        camera.clear();
        markers.clear();
        notes.clear();
        splits.clear();
        mods.clear();
        branch = {};
        syncValidUntil = 0;
    }

    double Replay::Duration() const
    {
        double total = 0.0;
        for (const Frame &f: frames) total += static_cast<double>(f.dt);
        return total;
    }

    double Replay::TimeAtFrame(std::size_t frame) const
    {
        const std::size_t n = std::min(frame, frames.size());
        double total = 0.0;
        for (std::size_t i = 0; i < n; ++i) total += static_cast<double>(frames[i].dt);
        return total;
    }

    std::size_t Replay::FrameAtTime(double seconds) const
    {
        if (seconds <= 0.0 || frames.empty()) return 0;
        double acc = 0.0;
        for (std::size_t i = 0; i < frames.size(); ++i)
        {
            acc += static_cast<double>(frames[i].dt);
            if (acc >= seconds) return i;
        }
        return frames.size() - 1;
    }

    std::uint16_t Replay::NameIndex(const std::string &name)
    {
        for (std::size_t i = 0; i < names.size(); ++i)
            if (names[i] == name) return static_cast<std::uint16_t>(i);
        if (names.size() >= kMaxReplayNames) return static_cast<std::uint16_t>(names.size() - 1);
        names.push_back(name);
        return static_cast<std::uint16_t>(names.size() - 1);
    }

    const std::string &Replay::Name(std::uint16_t i) const
    {
        static const std::string kEmpty;
        return i < names.size() ? names[i] : kEmpty;
    }

    std::uint8_t Replay::ControllerOf(std::size_t eventIndex) const
    {
        return eventIndex < eventControllers.size() ? eventControllers[eventIndex] : 0;
    }

    void Replay::BeginFrame(float dt)
    {
        if (!std::isfinite(dt) || dt <= 0.f) dt = fixedHz > 0.f ? (1.f / fixedHz) : (1.f / 60.f);
        Frame f;
        f.dt = dt;
        f.first = static_cast<std::uint32_t>(events.size());
        f.count = 0;
        frames.push_back(f);
    }

    void Replay::AddEvent(const Event &e, std::uint8_t controllerId)
    {
        if (frames.empty()) BeginFrame(fixedHz > 0.f ? (1.f / fixedHz) : (1.f / 60.f));
        if (controllerId != 0 && eventControllers.size() != events.size())
            eventControllers.assign(events.size(), 0);
        events.push_back(e);
        if (!eventControllers.empty()) eventControllers.push_back(controllerId);
        ++frames.back().count;
    }

    void Replay::Truncate(std::size_t frame)
    {
        if (frame >= frames.size()) return;
        const std::size_t keepEvents = frames[frame].first;
        frames.resize(frame);
        events.resize(keepEvents);
        if (!eventControllers.empty()) eventControllers.resize(keepEvents);
        if (sync.size() > frame) sync.resize(frame);
        if (syncValidUntil > frame) syncValidUntil = static_cast<std::uint32_t>(frame);

        auto pruneBefore = [frame](auto &vec, auto getFrame)
        {
            vec.erase(std::remove_if(vec.begin(), vec.end(), [&](const auto &item)
            {
                return getFrame(item) >= frame;
            }), vec.end());
        };
        pruneBefore(fingerprints, [](const SyncFingerprint &s) { return s.frame; });
        pruneBefore(camera, [](const CameraKey &k) { return k.frame; });
        pruneBefore(markers, [](const Marker &m) { return m.frame; });
        pruneBefore(splits, [](const Split &s) { return s.frame; });
        notes.erase(std::remove_if(notes.begin(), notes.end(), [&](const Note &n)
        {
            return n.startFrame >= frame;
        }), notes.end());
        for (Note &n: notes)
            if (n.endFrame >= frame) n.endFrame = static_cast<std::uint32_t>(frame > 0 ? frame - 1 : 0);
    }

    void Replay::InvalidateSyncFrom(std::size_t frame)
    {
        if (frame < syncValidUntil) syncValidUntil = static_cast<std::uint32_t>(frame);
        fingerprints.erase(std::remove_if(fingerprints.begin(), fingerprints.end(), [&](const SyncFingerprint &s)
        {
            return s.frame >= frame;
        }), fingerprints.end());
    }

    void Replay::InsertFrames(std::size_t at, std::size_t count, float dt)
    {
        if (count == 0) return;
        if (at > frames.size()) at = frames.size();
        if (!std::isfinite(dt) || dt <= 0.f) dt = fixedHz > 0.f ? (1.f / fixedHz) : (1.f / 60.f);
        const std::uint32_t evAt = at < frames.size() ? frames[at].first : static_cast<std::uint32_t>(events.size());
        Frame blank{dt, evAt, 0};
        frames.insert(frames.begin() + static_cast<std::ptrdiff_t>(at), count, blank);
        if (!sync.empty())
        {
            if (at <= sync.size())
                sync.insert(sync.begin() + static_cast<std::ptrdiff_t>(at), count, Sync{});
        }
        const auto delta = static_cast<std::uint32_t>(count);
        for (CameraKey &k: camera)
            if (k.frame >= at) k.frame += delta;
        for (Marker &m: markers)
            if (m.frame >= at) m.frame += delta;
        for (Note &n: notes)
        {
            if (n.startFrame >= at) n.startFrame += delta;
            if (n.endFrame >= at) n.endFrame += delta;
        }
        for (Split &s: splits)
            if (s.frame >= at) s.frame += delta;
        InvalidateSyncFrom(at);
    }

    void Replay::EraseFrames(std::size_t at, std::size_t count)
    {
        if (count == 0 || at >= frames.size()) return;
        count = std::min(count, frames.size() - at);
        const std::size_t firstEv = frames[at].first;
        const std::size_t lastFrame = at + count - 1;
        const std::size_t endEv = frames[lastFrame].first + frames[lastFrame].count;
        const std::uint32_t removedEv = static_cast<std::uint32_t>(endEv - firstEv);

        events.erase(events.begin() + static_cast<std::ptrdiff_t>(firstEv),
                     events.begin() + static_cast<std::ptrdiff_t>(endEv));
        if (!eventControllers.empty())
            eventControllers.erase(eventControllers.begin() + static_cast<std::ptrdiff_t>(firstEv),
                                   eventControllers.begin() + static_cast<std::ptrdiff_t>(endEv));
        frames.erase(frames.begin() + static_cast<std::ptrdiff_t>(at),
                     frames.begin() + static_cast<std::ptrdiff_t>(at + count));
        for (std::size_t i = at; i < frames.size(); ++i) frames[i].first -= removedEv;

        if (at < sync.size())
        {
            const std::size_t eraseSync = std::min(count, sync.size() - at);
            sync.erase(sync.begin() + static_cast<std::ptrdiff_t>(at),
                       sync.begin() + static_cast<std::ptrdiff_t>(at + eraseSync));
        }

        const auto endFrame = static_cast<std::uint32_t>(at + count);
        const auto delta = static_cast<std::uint32_t>(count);
        auto shiftOrDrop = [&](auto &vec, auto getRef)
        {
            vec.erase(std::remove_if(vec.begin(), vec.end(), [&](auto &item)
            {
                const std::uint32_t f = getRef(item);
                return f >= at && f < endFrame;
            }), vec.end());
            for (auto &item: vec)
                if (getRef(item) >= endFrame) getRef(item) -= delta;
        };
        shiftOrDrop(camera, [](auto &k) -> std::uint32_t & { return k.frame; });
        shiftOrDrop(markers, [](auto &m) -> std::uint32_t & { return m.frame; });
        shiftOrDrop(splits, [](auto &s) -> std::uint32_t & { return s.frame; });
        notes.erase(std::remove_if(notes.begin(), notes.end(), [&](const Note &n)
        {
            return n.startFrame >= at && n.endFrame < endFrame;
        }), notes.end());
        for (Note &n: notes)
        {
            if (n.startFrame >= endFrame) n.startFrame -= delta;
            else if (n.startFrame >= at) n.startFrame = static_cast<std::uint32_t>(at);
            if (n.endFrame >= endFrame) n.endFrame -= delta;
            else if (n.endFrame >= at) n.endFrame = static_cast<std::uint32_t>(at > 0 ? at - 1 : 0);
            if (n.endFrame < n.startFrame) n.endFrame = n.startFrame;
        }
        InvalidateSyncFrom(at);
    }

    void Replay::InsertEvent(std::size_t frame, std::size_t indexInFrame, const Event &e, std::uint8_t controllerId)
    {
        if (frame >= frames.size()) return;
        Frame &f = frames[frame];
        const std::size_t clamped = std::min<std::size_t>(indexInFrame, f.count);
        const std::size_t pos = f.first + clamped;
        if (controllerId != 0) EnsureControllerStorage(*this);
        events.insert(events.begin() + static_cast<std::ptrdiff_t>(pos), e);
        if (!eventControllers.empty())
            eventControllers.insert(eventControllers.begin() + static_cast<std::ptrdiff_t>(pos), controllerId);
        ++f.count;
        for (std::size_t i = frame + 1; i < frames.size(); ++i) ++frames[i].first;
        InvalidateSyncFrom(frame);
    }

    void Replay::EraseEvent(std::size_t frame, std::size_t indexInFrame)
    {
        if (frame >= frames.size()) return;
        Frame &f = frames[frame];
        if (indexInFrame >= f.count) return;
        const std::size_t pos = f.first + indexInFrame;
        events.erase(events.begin() + static_cast<std::ptrdiff_t>(pos));
        if (!eventControllers.empty())
            eventControllers.erase(eventControllers.begin() + static_cast<std::ptrdiff_t>(pos));
        --f.count;
        for (std::size_t i = frame + 1; i < frames.size(); ++i) --frames[i].first;
        InvalidateSyncFrom(frame);
    }

    void Replay::ReplaceEvent(std::size_t frame, std::size_t indexInFrame, const Event &e, std::uint8_t controllerId)
    {
        if (frame >= frames.size()) return;
        const Frame &f = frames[frame];
        if (indexInFrame >= f.count) return;
        const std::size_t pos = f.first + indexInFrame;
        events[pos] = e;
        if (controllerId != 0) EnsureControllerStorage(*this);
        if (!eventControllers.empty()) eventControllers[pos] = controllerId;
        InvalidateSyncFrom(frame);
    }

    void Replay::SetFrameDt(std::size_t frame, float dt)
    {
        if (frame >= frames.size() || !std::isfinite(dt) || dt <= 0.f) return;
        frames[frame].dt = dt;
        InvalidateSyncFrom(frame);
    }

    FrameSlice Replay::CopyRange(std::size_t firstFrame, std::size_t count) const
    {
        FrameSlice out;
        if (firstFrame >= frames.size() || count == 0) return out;
        count = std::min(count, frames.size() - firstFrame);
        out.names = names;
        out.frames.reserve(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            const Frame &src = frames[firstFrame + i];
            Frame dst;
            dst.dt = src.dt;
            dst.first = static_cast<std::uint32_t>(out.events.size());
            dst.count = src.count;
            for (std::uint32_t j = 0; j < src.count; ++j)
            {
                const std::size_t idx = src.first + j;
                out.events.push_back(events[idx]);
                if (!eventControllers.empty()) out.controllers.push_back(eventControllers[idx]);
            }
            out.frames.push_back(dst);
        }
        return out;
    }

    void Replay::PasteRange(std::size_t atFrame, const FrameSlice &slice, bool replace)
    {
        if (slice.frames.empty()) return;
        if (atFrame > frames.size()) atFrame = frames.size();
        if (replace && atFrame < frames.size())
            EraseFrames(atFrame, std::min(slice.frames.size(), frames.size() - atFrame));

        InsertFrames(atFrame, slice.frames.size(), fixedHz > 0.f ? (1.f / fixedHz) : (1.f / 60.f));
        for (std::size_t i = 0; i < slice.frames.size(); ++i)
        {
            const Frame &sf = slice.frames[i];
            frames[atFrame + i].dt = sf.dt;
            for (std::uint32_t j = 0; j < sf.count; ++j)
            {
                const std::size_t idx = sf.first + j;
                if (idx >= slice.events.size()) break;
                Event ev = slice.events[idx];
                if (ev.name < slice.names.size()) ev.name = NameIndex(slice.names[ev.name]);
                const std::uint8_t ctrl = idx < slice.controllers.size() ? slice.controllers[idx] : 0;
                InsertEvent(atFrame + i, j, ev, ctrl);
            }
        }
    }

    void Replay::SetMarker(std::uint32_t frame, std::string name)
    {
        if (name.empty()) name = "Frame " + std::to_string(frame);
        auto it = std::lower_bound(markers.begin(), markers.end(), frame,
                                   [](const Marker &m, std::uint32_t f) { return m.frame < f; });
        if (it != markers.end() && it->frame == frame) it->name = std::move(name);
        else markers.insert(it, Marker{frame, std::move(name)});
    }

    bool Replay::EraseMarker(std::uint32_t frame)
    {
        auto it = std::lower_bound(markers.begin(), markers.end(), frame,
                                   [](const Marker &m, std::uint32_t f) { return m.frame < f; });
        if (it == markers.end() || it->frame != frame) return false;
        markers.erase(it);
        return true;
    }

    const Marker *Replay::MarkerAt(std::uint32_t frame) const
    {
        auto it = std::lower_bound(markers.begin(), markers.end(), frame,
                                   [](const Marker &m, std::uint32_t f) { return m.frame < f; });
        return (it != markers.end() && it->frame == frame) ? &(*it) : nullptr;
    }

    void Replay::AddNote(std::uint32_t startFrame, std::uint32_t endFrame, std::string text)
    {
        if (endFrame < startFrame) endFrame = startFrame;
        auto it = std::lower_bound(notes.begin(), notes.end(), startFrame,
                                   [](const Note &n, std::uint32_t f) { return n.startFrame < f; });
        notes.insert(it, Note{startFrame, endFrame, std::move(text)});
    }

    bool Replay::EraseNote(std::size_t index)
    {
        if (index >= notes.size()) return false;
        notes.erase(notes.begin() + static_cast<std::ptrdiff_t>(index));
        return true;
    }

    void Replay::AddSplit(std::uint32_t frame, std::string name, std::string condition)
    {
        if (name.empty()) name = "Split @" + std::to_string(frame);
        Split s;
        s.frame = frame;
        s.name = std::move(name);
        s.condition = std::move(condition);
        s.time = TimeAtFrame(frame);
        auto it = std::lower_bound(splits.begin(), splits.end(), frame,
                                   [](const Split &a, std::uint32_t f) { return a.frame < f; });
        splits.insert(it, std::move(s));
    }

    bool Replay::EraseSplit(std::size_t index)
    {
        if (index >= splits.size()) return false;
        splits.erase(splits.begin() + static_cast<std::ptrdiff_t>(index));
        return true;
    }

    std::size_t Replay::RenameKey(const std::string &from, const std::string &to)
    {
        if (from == to) return 0;
        const std::string fromLow = LowerAscii(from);
        std::vector<std::uint16_t> matching;
        for (std::size_t i = 0; i < names.size(); ++i)
            if (LowerAscii(names[i]) == fromLow) matching.push_back(static_cast<std::uint16_t>(i));
        if (matching.empty()) return 0;

        const std::uint16_t dst = NameIndex(to);
        std::size_t changed = 0;
        for (Event &e: events)
        {
            if (std::find(matching.begin(), matching.end(), e.name) != matching.end())
            {
                e.name = dst;
                ++changed;
            }
        }
        return changed;
    }

    bool Replay::Validate(std::string *error) const
    {
        if (frames.size() > kMaxReplayFrames)
            return SetError(error, "frame count exceeds limit");
        if (events.size() > kMaxReplayEvents)
            return SetError(error, "event count exceeds limit");
        if (names.size() > kMaxReplayNames)
            return SetError(error, "name table exceeds limit");
        if (!eventControllers.empty() && eventControllers.size() != events.size())
            return SetError(error, "eventControllers length mismatch");
        if (!sync.empty() && sync.size() != frames.size())
            return SetError(error, "sync length mismatch");

        std::size_t cursor = 0;
        for (std::size_t i = 0; i < frames.size(); ++i)
        {
            const Frame &f = frames[i];
            if (!std::isfinite(f.dt) || f.dt <= 0.f)
                return SetError(error, "non-positive or non-finite dt at frame " + std::to_string(i));
            if (f.first != cursor)
                return SetError(error, "frame event offset discontinuity at frame " + std::to_string(i));
            if (static_cast<std::size_t>(f.first) + f.count > events.size())
                return SetError(error, "frame event range out of bounds at frame " + std::to_string(i));
            for (std::uint32_t j = 0; j < f.count; ++j)
            {
                const Event &e = events[f.first + j];
                if (e.name >= names.size())
                    return SetError(error, "event name index out of range at frame " + std::to_string(i));
                if (!std::isfinite(e.value) || !std::isfinite(e.value2))
                    return SetError(error, "non-finite event value at frame " + std::to_string(i));
            }
            cursor += f.count;
        }
        if (cursor != events.size())
            return SetError(error, "trailing unreferenced events in replay");
        return true;
    }

    std::uint64_t Replay::InputHash() const
    {
        std::uint64_t h = kFnvOffset;
        h = Fnv(&start, sizeof start, h);
        h = Fnv(command.data(), command.size(), h);
        h = Fnv(map.data(), map.size(), h);
        h = Fnv(checkpoint.data(), checkpoint.size(), h);
        h = Fnv(&fixedHz, sizeof fixedHz, h);
        h = Fnv(&seed, sizeof seed, h);
        for (const Frame &f: frames)
        {
            h = Fnv(&f.dt, sizeof f.dt, h);
            h = Fnv(&f.count, sizeof f.count, h);
            for (std::uint32_t j = 0; j < f.count; ++j)
            {
                const std::size_t idx = f.first + j;
                const Event &e = events[idx];
                const std::string &nm = Name(e.name);
                h = Fnv(nm.data(), nm.size(), h);
                h = Fnv(&e.kind, sizeof e.kind, h);
                h = Fnv(&e.gamepad, sizeof e.gamepad, h);
                h = Fnv(&e.value, sizeof e.value, h);
                h = Fnv(&e.value2, sizeof e.value2, h);
                const std::uint8_t ctrl = ControllerOf(idx);
                if (ctrl != 0) h = Fnv(&ctrl, sizeof ctrl, h);
            }
        }
        return h;
    }

    std::uint64_t Replay::SyncHash() const
    {
        std::uint64_t h = kFnvOffset;
        if (!sync.empty()) h = Fnv(sync.data(), sync.size() * sizeof(Sync), h);
        if (!fingerprints.empty()) h = Fnv(fingerprints.data(), fingerprints.size() * sizeof(SyncFingerprint), h);
        return h;
    }

    std::string Replay::Serialize() const
    {
        Writer w;
        w.Raw(kMagic, 4);
        w.Put<std::uint16_t>(kMerpVersionCurrent);
        w.Put<std::uint16_t>(0);

        // HEAD
        w.Begin(kHead);
        HeadChunk head{};
        head.start = static_cast<std::uint8_t>(start);
        head.fixedHz = fixedHz;
        head.seed = seed;
        head.gameStamp = gameStamp;
        head.rerecords = rerecords;
        head.created = created;
        head.frameCount = static_cast<std::uint32_t>(frames.size());
        head.eventCount = static_cast<std::uint32_t>(events.size());
        head.syncValidUntil = syncValidUntil;
        w.Put(head);
        w.End();

        // META
        w.Begin(kMeta);
        w.Str(command);
        w.Str(map);
        w.Str(checkpoint);
        w.Str(author);
        w.Str(description);
        w.Str(botName);
        w.Str(botVersion);
        w.End();

        // NAME
        if (!names.empty())
        {
            w.Begin(kName);
            w.Put(static_cast<std::uint32_t>(names.size()));
            for (const std::string &n: names) w.Str(n);
            w.End();
        }

        // TIME (only if variable or differs from 1/fixedHz)
        const float expectedDt = fixedHz > 0.f ? (1.f / fixedHz) : 0.f;
        bool needTime = (fixedHz <= 0.f);
        if (!needTime)
        {
            for (const Frame &f: frames)
            {
                if (!SameFloatBits(f.dt, expectedDt))
                {
                    needTime = true;
                    break;
                }
            }
        }
        if (needTime && !frames.empty())
        {
            w.Begin(kTime);
            for (const Frame &f: frames) w.Put(f.dt);
            w.End();
        }

        // EVNT
        if (!events.empty())
        {
            w.Begin(kEvnt);
            for (std::size_t fi = 0; fi < frames.size(); ++fi)
            {
                const Frame &f = frames[fi];
                for (std::uint32_t j = 0; j < f.count; ++j)
                {
                    w.Put(static_cast<std::uint32_t>(fi));
                    w.Put(events[f.first + j]);
                }
            }
            w.End();
        }

        // CTRL (v2 optional)
        if (!events.empty() && HasNonZeroControllers(eventControllers))
        {
            w.Begin(kCtrl);
            w.Raw(eventControllers.data(), eventControllers.size());
            w.End();
        }

        // SYNC
        if (!sync.empty())
        {
            w.Begin(kSync);
            w.Raw(sync.data(), sync.size() * sizeof(Sync));
            w.End();
        }

        // SYNX (v2 extended fingerprints)
        if (!fingerprints.empty())
        {
            w.Begin(kSynx);
            w.Put(static_cast<std::uint32_t>(fingerprints.size()));
            w.Raw(fingerprints.data(), fingerprints.size() * sizeof(SyncFingerprint));
            w.End();
        }

        // CAMK
        if (!camera.empty())
        {
            w.Begin(kCamk);
            w.Put(static_cast<std::uint32_t>(camera.size()));
            w.Raw(camera.data(), camera.size() * sizeof(CameraKey));
            w.End();
        }

        // MARK
        if (!markers.empty())
        {
            w.Begin(kMark);
            w.Put(static_cast<std::uint32_t>(markers.size()));
            for (const Marker &m: markers)
            {
                w.Put(m.frame);
                w.Str(m.name);
            }
            w.End();
        }

        // NOTE (v2)
        if (!notes.empty())
        {
            w.Begin(kNote);
            w.Put(static_cast<std::uint32_t>(notes.size()));
            for (const Note &n: notes)
            {
                w.Put(n.startFrame);
                w.Put(n.endFrame);
                w.Str(n.text);
            }
            w.End();
        }

        // SPLT (v2)
        if (!splits.empty())
        {
            w.Begin(kSplt);
            w.Put(static_cast<std::uint32_t>(splits.size()));
            for (const Split &s: splits)
            {
                w.Put(s.frame);
                w.Put(s.time);
                w.Str(s.name);
                w.Str(s.condition);
            }
            w.End();
        }

        // MODS (v2)
        if (!mods.empty())
        {
            w.Begin(kMods);
            w.Put(static_cast<std::uint32_t>(mods.size()));
            for (const ModFingerprint &m: mods)
            {
                w.Str(m.id);
                w.Str(m.version);
                w.Str(m.hash);
            }
            w.End();
        }

        // BRCH (v2)
        if (branch.branchId != 0 || branch.parentBranchId != 0 || branch.revision != 0 || !branch.name.empty())
        {
            w.Begin(kBrch);
            w.Put(branch.branchId);
            w.Put(branch.parentBranchId);
            w.Put(branch.branchFrame);
            w.Put(branch.revision);
            w.Str(branch.name);
            w.End();
        }

        // EXTN
        if (!extensions.empty())
        {
            w.Begin(kExtn);
            w.Put(static_cast<std::uint32_t>(extensions.size()));
            for (const auto &[k, v]: extensions)
            {
                w.Str(k);
                w.Str(v);
            }
            w.End();
        }

        // END + FNV-1a checksum over all bytes prior to END tag
        const std::uint64_t hash = Fnv(w.Buffer().data(), w.Buffer().size());
        w.Begin(kEnd);
        w.Put(hash);
        w.End();

        return std::move(w.Buffer());
    }

    bool Replay::Deserialize(const std::string &data, std::string *error)
    {
        if (data.size() < 8) return SetError(error, "replay too small");
        if (std::memcmp(data.data(), kMagic, 4) != 0) return SetError(error, "invalid MERP magic");

        Reader r(data.data() + 4, data.size() - 4);
        std::uint16_t version = 0, flags = 0;
        if (!r.Get(version) || !r.Get(flags)) return SetError(error, "truncated MERP header");
        if (version < kMerpVersionV1 || version > kMerpVersionCurrent)
            return SetError(error, "unsupported MERP version " + std::to_string(version));

        Replay out;
        bool sawHead = false;
        bool sawEnd = false;
        std::uint32_t expectedFrames = 0;
        std::uint32_t expectedEvents = 0;
        std::vector<float> frameDts;
        std::vector<std::pair<std::uint32_t, Event>> rawEvents;

        while (r.Left() > 0)
        {
            const std::size_t tagOffset = static_cast<std::size_t>(r.Here() - data.data());
            std::uint32_t tag = 0, size = 0;
            if (!r.Get(tag) || !r.Get(size)) return SetError(error, "truncated chunk header");
            if (r.Left() < size) return SetError(error, "truncated chunk payload");

            Reader c(r.Here(), size);
            r.Skip(size);

            if (tag == kHead)
            {
                HeadChunk h{};
                if (!c.Get(h)) return SetError(error, "truncated HEAD chunk");
                if (h.frameCount > kMaxReplayFrames) return SetError(error, "HEAD frameCount exceeds limit");
                if (h.eventCount > kMaxReplayEvents) return SetError(error, "HEAD eventCount exceeds limit");
                out.start = static_cast<StartKind>(h.start);
                out.fixedHz = h.fixedHz;
                out.seed = h.seed;
                out.gameStamp = h.gameStamp;
                out.rerecords = h.rerecords;
                out.created = h.created;
                out.syncValidUntil = h.syncValidUntil;
                expectedFrames = h.frameCount;
                expectedEvents = h.eventCount;
                sawHead = true;
            } else if (tag == kMeta)
            {
                if (!c.Str(out.command) || !c.Str(out.map) || !c.Str(out.checkpoint) ||
                    !c.Str(out.author) || !c.Str(out.description) ||
                    !c.Str(out.botName) || !c.Str(out.botVersion))
                    return SetError(error, "truncated META chunk");
            } else if (tag == kName)
            {
                std::uint32_t count = 0;
                if (!c.Get(count) || count > kMaxReplayNames) return SetError(error, "invalid NAME count");
                out.names.resize(count);
                for (std::uint32_t i = 0; i < count; ++i)
                    if (!c.Str(out.names[i])) return SetError(error, "truncated NAME entry");
            } else if (tag == kTime)
            {
                if (size % sizeof(float) != 0) return SetError(error, "misaligned TIME chunk");
                const std::size_t n = size / sizeof(float);
                if (n > kMaxReplayFrames) return SetError(error, "TIME count exceeds limit");
                frameDts.resize(n);
                std::memcpy(frameDts.data(), c.Here(), size);
            } else if (tag == kEvnt)
            {
                constexpr std::size_t kEntrySize = sizeof(std::uint32_t) + sizeof(Event);
                if (size % kEntrySize != 0) return SetError(error, "misaligned EVNT chunk");
                const std::size_t n = size / kEntrySize;
                if (n > kMaxReplayEvents) return SetError(error, "EVNT count exceeds limit");
                rawEvents.resize(n);
                for (std::size_t i = 0; i < n; ++i)
                {
                    if (!c.Get(rawEvents[i].first) || !c.Get(rawEvents[i].second))
                        return SetError(error, "truncated EVNT entry");
                }
            } else if (tag == kCtrl)
            {
                if (size > kMaxReplayEvents) return SetError(error, "CTRL chunk exceeds limit");
                out.eventControllers.resize(size);
                std::memcpy(out.eventControllers.data(), c.Here(), size);
            } else if (tag == kSync)
            {
                if (size % sizeof(Sync) != 0) return SetError(error, "misaligned SYNC chunk");
                const std::size_t n = size / sizeof(Sync);
                if (n > kMaxReplayFrames) return SetError(error, "SYNC count exceeds limit");
                out.sync.resize(n);
                std::memcpy(out.sync.data(), c.Here(), size);
            } else if (tag == kSynx)
            {
                std::uint32_t count = 0;
                if (!c.Get(count) || count > kMaxReplayFrames) return SetError(error, "invalid SYNX count");
                if (c.Left() != static_cast<std::size_t>(count) * sizeof(SyncFingerprint))
                    return SetError(error, "truncated SYNX chunk");
                out.fingerprints.resize(count);
                if (count > 0) std::memcpy(out.fingerprints.data(), c.Here(), c.Left());
            } else if (tag == kCamk)
            {
                std::uint32_t count = 0;
                if (!c.Get(count) || count > kMaxReplayFrames) return SetError(error, "invalid CAMK count");
                if (c.Left() != static_cast<std::size_t>(count) * sizeof(CameraKey))
                    return SetError(error, "truncated CAMK chunk");
                out.camera.resize(count);
                if (count > 0) std::memcpy(out.camera.data(), c.Here(), c.Left());
            } else if (tag == kMark)
            {
                std::uint32_t count = 0;
                if (!c.Get(count) || count > kMaxReplayFrames) return SetError(error, "invalid MARK count");
                out.markers.resize(count);
                for (std::uint32_t i = 0; i < count; ++i)
                    if (!c.Get(out.markers[i].frame) || !c.Str(out.markers[i].name))
                        return SetError(error, "truncated MARK entry");
            } else if (tag == kNote)
            {
                std::uint32_t count = 0;
                if (!c.Get(count) || count > kMaxReplayFrames) return SetError(error, "invalid NOTE count");
                out.notes.resize(count);
                for (std::uint32_t i = 0; i < count; ++i)
                    if (!c.Get(out.notes[i].startFrame) || !c.Get(out.notes[i].endFrame) || !c.Str(out.notes[i].text))
                        return SetError(error, "truncated NOTE entry");
            } else if (tag == kSplt)
            {
                std::uint32_t count = 0;
                if (!c.Get(count) || count > kMaxReplayFrames) return SetError(error, "invalid SPLT count");
                out.splits.resize(count);
                for (std::uint32_t i = 0; i < count; ++i)
                    if (!c.Get(out.splits[i].frame) || !c.Get(out.splits[i].time) ||
                        !c.Str(out.splits[i].name) || !c.Str(out.splits[i].condition))
                        return SetError(error, "truncated SPLT entry");
            } else if (tag == kMods)
            {
                std::uint32_t count = 0;
                if (!c.Get(count) || count > 4096u) return SetError(error, "invalid MODS count");
                out.mods.resize(count);
                for (std::uint32_t i = 0; i < count; ++i)
                    if (!c.Str(out.mods[i].id) || !c.Str(out.mods[i].version) || !c.Str(out.mods[i].hash))
                        return SetError(error, "truncated MODS entry");
            } else if (tag == kBrch)
            {
                if (!c.Get(out.branch.branchId) || !c.Get(out.branch.parentBranchId) ||
                    !c.Get(out.branch.branchFrame) || !c.Get(out.branch.revision) || !c.Str(out.branch.name))
                    return SetError(error, "truncated BRCH chunk");
            } else if (tag == kExtn)
            {
                std::uint32_t count = 0;
                if (!c.Get(count) || count > 4096u) return SetError(error, "invalid EXTN count");
                for (std::uint32_t i = 0; i < count; ++i)
                {
                    std::string k, v;
                    if (!c.Str(k) || !c.Str(v)) return SetError(error, "truncated EXTN entry");
                    out.extensions.emplace(std::move(k), std::move(v));
                }
            } else if (tag == kEnd)
            {
                std::uint64_t expectedHash = 0;
                if (!c.Get(expectedHash)) return SetError(error, "truncated END chunk");
                const std::uint64_t actualHash = Fnv(data.data(), tagOffset);
                if (actualHash != expectedHash) return SetError(error, "MERP checksum mismatch");
                sawEnd = true;
                break;
            }
            // Unknown chunk tags are intentionally skipped for forward compatibility.
        }

        if (!sawHead) return SetError(error, "missing HEAD chunk");
        if (!sawEnd) return SetError(error, "missing END checksum chunk");
        if (!frameDts.empty() && frameDts.size() != expectedFrames)
            return SetError(error, "TIME count does not match HEAD frameCount");
        if (rawEvents.size() != expectedEvents)
            return SetError(error, "EVNT count does not match HEAD eventCount");

        const float defaultDt = out.fixedHz > 0.f ? (1.f / out.fixedHz) : (1.f / 60.f);
        out.frames.resize(expectedFrames);
        for (std::uint32_t i = 0; i < expectedFrames; ++i)
            out.frames[i].dt = frameDts.empty() ? defaultDt : frameDts[i];

        // Rebuild flat frames + events in monotonic frame order
        out.events.reserve(rawEvents.size());
        std::uint32_t prevFrame = 0;
        for (std::size_t i = 0; i < rawEvents.size(); ++i)
        {
            const std::uint32_t fi = rawEvents[i].first;
            if (fi >= expectedFrames) return SetError(error, "EVNT frame index out of range");
            if (i > 0 && fi < prevFrame) return SetError(error, "EVNT frame indices not monotonic");
            prevFrame = fi;
            out.events.push_back(rawEvents[i].second);
            ++out.frames[fi].count;
        }
        std::uint32_t cursor = 0;
        for (Frame &f: out.frames)
        {
            f.first = cursor;
            cursor += f.count;
        }

        if (!out.Validate(error)) return false;
        *this = std::move(out);
        return true;
    }

    bool Replay::Save(const std::filesystem::path &path, std::string *error) const
    {
        if (path.has_parent_path())
        {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
        }
        const std::string bytes = Serialize();
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) return SetError(error, "cannot open replay file for writing");
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) return SetError(error, "failed writing replay file");
        return true;
    }

    bool Replay::Load(const std::filesystem::path &path, std::string *error)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in) return SetError(error, "cannot open replay file");
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        return Deserialize(bytes, error);
    }

    bool Replay::ExportJson(const std::filesystem::path &path, std::string *error) const
    {
        using jc::json;
        json root = jc::new_object();
        root["format"] = "mirage-merp";
        root["version"] = static_cast<int>(kMerpVersionCurrent);
        root["start"] = StartName(start);
        if (!command.empty()) root["command"] = command;
        if (!map.empty()) root["map"] = map;
        if (!checkpoint.empty()) root["checkpoint"] = checkpoint;
        root["framerate"] = static_cast<double>(fixedHz);
        root["seed"] = static_cast<std::int64_t>(seed);
        root["frames"] = static_cast<std::int64_t>(frames.size());
        if (!author.empty()) root["author"] = author;
        if (!description.empty()) root["description"] = description;

        json inputs = jc::new_array();
        for (std::size_t fi = 0; fi < frames.size(); ++fi)
        {
            const Frame &f = frames[fi];
            for (std::uint32_t j = 0; j < f.count; ++j)
            {
                const std::size_t idx = f.first + j;
                const Event &e = events[idx];
                json ev = jc::new_object();
                ev["frame"] = static_cast<std::int64_t>(fi);
                ev["key"] = Name(e.name);
                ev["kind"] = KindName(e.kind);
                if (e.gamepad) ev["gamepad"] = true;
                const std::uint8_t ctrl = ControllerOf(idx);
                if (ctrl != 0) ev["controller"] = static_cast<int>(ctrl);
                if (e.kind == EventKind::Axis)
                {
                    ev["delta"] = static_cast<double>(e.value);
                    ev["dt"] = static_cast<double>(e.value2);
                } else if (e.value != 0.f && e.value != 1.f)
                {
                    ev["value"] = static_cast<double>(e.value);
                }
                jc::push(inputs, std::move(ev));
            }
        }
        root["inputs"] = std::move(inputs);

        if (!markers.empty())
        {
            json arr = jc::new_array();
            for (const Marker &m: markers)
                jc::push(arr, json{{"frame", static_cast<std::int64_t>(m.frame)}, {"name", m.name}});
            root["bookmarks"] = std::move(arr);
        }
        if (!splits.empty())
        {
            json arr = jc::new_array();
            for (const Split &s: splits)
                jc::push(arr, json{
                    {"frame", static_cast<std::int64_t>(s.frame)}, {"name", s.name},
                    {"condition", s.condition}, {"time", s.time}
                });
            root["splits"] = std::move(arr);
        }

        if (path.has_parent_path())
        {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
        }
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) return SetError(error, "cannot open JSON file for writing");
        out << jc::dump(root, true);
        if (!out) return SetError(error, "failed writing JSON replay");
        return true;
    }

    bool Replay::ImportJson(const std::filesystem::path &path, std::string *error)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in) return SetError(error, "cannot open JSON replay file");
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const jc::json root = jc::parse(text);
        if (!root.is_object()) return SetError(error, "invalid JSON replay");

        Replay out;
        const std::string startStr = LowerAscii(jc::value(root, "start", std::string("now")));
        if (startStr == "command") out.start = StartKind::Command;
        else if (startStr == "checkpoint") out.start = StartKind::Checkpoint;
        else if (startStr == "condition") out.start = StartKind::Condition;
        else out.start = StartKind::Now;

        out.command = jc::value(root, "command", std::string());
        out.map = jc::value(root, "map", std::string());
        out.checkpoint = jc::value(root, "checkpoint", std::string());
        out.fixedHz = static_cast<float>(jc::value(root, "framerate", 60.0));
        out.seed = static_cast<std::uint32_t>(jc::value(root, "seed", static_cast<std::int64_t>(0x4D455250)));
        out.author = jc::value(root, "author", std::string());
        out.description = jc::value(root, "description", std::string());

        std::size_t frameCount = static_cast<std::size_t>(std::max<std::int64_t>(
            0, jc::value(root, "frames", static_cast<std::int64_t>(0))));

        struct PendingEv
        {
            std::size_t frame = 0;
            Event ev;
            std::uint8_t ctrl = 0;
        };
        std::vector<PendingEv> pending;

        if (const auto &inputs = jc::member(root, "inputs"); inputs.is_array())
        {
            for (const auto &item: inputs.get_array())
            {
                if (!item.is_object()) continue;
                const auto f = static_cast<std::size_t>(std::max<std::int64_t>(
                    0, jc::value(item, "frame", static_cast<std::int64_t>(0))));
                if (f >= kMaxReplayFrames) return SetError(error, "JSON input frame exceeds limit");
                frameCount = std::max(frameCount, f + 1);

                const std::string key = jc::value(item, "key", std::string());
                if (key.empty()) continue;
                const std::string kindStr = LowerAscii(jc::value(item, "kind", std::string("pressed")));

                PendingEv pe;
                pe.frame = f;
                pe.ev.name = out.NameIndex(key);
                pe.ev.gamepad = jc::value(item, "gamepad", false) ? 1 : 0;
                pe.ctrl = static_cast<std::uint8_t>(std::clamp(jc::value(item, "controller", 0), 0, 255));
                if (kindStr == "axis")
                {
                    pe.ev.kind = EventKind::Axis;
                    pe.ev.value = static_cast<float>(jc::value(item, "delta", 0.0));
                    pe.ev.value2 = static_cast<float>(jc::value(item, "dt", 0.0));
                } else
                {
                    if (kindStr == "released" || kindStr == "up") pe.ev.kind = EventKind::Released;
                    else if (kindStr == "repeat") pe.ev.kind = EventKind::Repeat;
                    else if (kindStr == "doubleclick") pe.ev.kind = EventKind::DoubleClick;
                    else pe.ev.kind = EventKind::Pressed;
                    pe.ev.value = static_cast<float>(jc::value(item, "value", pe.ev.kind == EventKind::Released ? 0.0 : 1.0));
                }
                pending.push_back(pe);
            }
        }

        if (frameCount > kMaxReplayFrames) return SetError(error, "JSON frame count exceeds limit");
        std::stable_sort(pending.begin(), pending.end(),
                         [](const PendingEv &a, const PendingEv &b) { return a.frame < b.frame; });

        const float dt = out.fixedHz > 0.f ? (1.f / out.fixedHz) : (1.f / 60.f);
        std::size_t p = 0;
        for (std::size_t fi = 0; fi < frameCount; ++fi)
        {
            out.BeginFrame(dt);
            while (p < pending.size() && pending[p].frame == fi)
            {
                out.AddEvent(pending[p].ev, pending[p].ctrl);
                ++p;
            }
        }

        if (const auto &bms = jc::member(root, "bookmarks"); bms.is_array())
        {
            for (const auto &bm: bms.get_array())
            {
                if (!bm.is_object()) continue;
                const auto f = static_cast<std::uint32_t>(std::max<std::int64_t>(
                    0, jc::value(bm, "frame", static_cast<std::int64_t>(0))));
                out.SetMarker(f, jc::value(bm, "name", std::string()));
            }
        }
        if (const auto &sps = jc::member(root, "splits"); sps.is_array())
        {
            for (const auto &sp: sps.get_array())
            {
                if (!sp.is_object()) continue;
                const auto f = static_cast<std::uint32_t>(std::max<std::int64_t>(
                    0, jc::value(sp, "frame", static_cast<std::int64_t>(0))));
                out.AddSplit(f, jc::value(sp, "name", std::string()), jc::value(sp, "condition", std::string("manual")));
            }
        }

        if (!out.Validate(error)) return false;
        *this = std::move(out);
        return true;
    }

    Replay Replay::FromMtasDemo(const Demo &demo)
    {
        Replay r;
        r.start = demo.command.empty() ? StartKind::Now : StartKind::Command;
        r.command = demo.command;
        r.fixedHz = demo.fixedHz > 0.f ? demo.fixedHz : kMtasFixedHz;
        r.seed = demo.seed;
        if (demo.mtasFixedRand) r.extensions["mtas.fixed_rand"] = "1";
        if (demo.hasStartPosition)
        {
            char buf[128];
            std::snprintf(buf, sizeof buf, "%.6g,%.6g,%.6g,%.6g,%.6g",
                          demo.startPos[0], demo.startPos[1], demo.startPos[2], demo.startPos[3], demo.startPos[4]);
            r.extensions["mtas.start_pos"] = buf;
        }
        r.frames.reserve(demo.frames.size());
        r.events.reserve(demo.events.size());
        for (const DemoFrame &df: demo.frames)
        {
            r.BeginFrame(df.dt > 0.f ? df.dt : (1.f / r.fixedHz));
            for (std::uint32_t j = 0; j < df.eventCount; ++j)
            {
                const std::size_t idx = df.firstEvent + j;
                if (idx >= demo.events.size()) break;
                const DemoEvent &de = demo.events[idx];
                Event ev;
                ev.name = r.NameIndex(de.key);
                ev.kind = de.axis ? EventKind::Axis : static_cast<EventKind>(de.event);
                ev.gamepad = de.gamepad ? 1 : 0;
                ev.value = de.value;
                ev.value2 = de.value2;
                r.AddEvent(ev, 0);
            }
        }
        return r;
    }

    Demo Replay::ToMtasDemo() const
    {
        Demo d;
        d.format = DemoFormat::MtasV2;
        d.command = command;
        d.fixedHz = fixedHz > 0.f ? fixedHz : kMtasFixedHz;
        d.seed = seed;
        d.mtasFixedRand = extensions.count("mtas.fixed_rand") != 0;
        d.frames.reserve(frames.size());
        d.events.reserve(events.size());
        for (const Frame &f: frames)
        {
            DemoFrame df;
            df.dt = f.dt;
            df.firstEvent = static_cast<std::uint32_t>(d.events.size());
            df.eventCount = f.count;
            for (std::uint32_t j = 0; j < f.count; ++j)
            {
                const Event &ev = events[f.first + j];
                DemoEvent de;
                de.key = Name(ev.name);
                de.axis = (ev.kind == EventKind::Axis);
                de.vk = de.axis ? 0 : MtasKeyCode(de.key);
                de.event = de.axis ? 0 : static_cast<int>(ev.kind);
                de.value = ev.value;
                de.value2 = ev.value2;
                de.gamepad = ev.gamepad != 0;
                d.events.push_back(std::move(de));
            }
            d.frames.push_back(df);
        }
        return d;
    }

    const char *KindName(EventKind kind)
    {
        switch (kind)
        {
            case EventKind::Pressed: return "pressed";
            case EventKind::Released: return "released";
            case EventKind::Repeat: return "repeat";
            case EventKind::DoubleClick: return "doubleclick";
            case EventKind::Axis: return "axis";
        }
        return "unknown";
    }

    const char *StartName(StartKind kind)
    {
        switch (kind)
        {
            case StartKind::Now: return "now";
            case StartKind::Command: return "command";
            case StartKind::Checkpoint: return "checkpoint";
            case StartKind::Condition: return "condition";
        }
        return "now";
    }

    const char *EaseName(Ease ease)
    {
        switch (ease)
        {
            case Ease::Linear: return "linear";
            case Ease::Smooth: return "smooth";
            case Ease::Hold: return "hold";
        }
        return "smooth";
    }

    std::string Describe(const Replay &r, const Event &e)
    {
        const std::string &nm = r.Name(e.name);
        if (e.kind == EventKind::Axis)
        {
            char buf[64];
            std::snprintf(buf, sizeof buf, " %+.3f", static_cast<double>(e.value));
            return nm + buf;
        }
        switch (e.kind)
        {
            case EventKind::Pressed: return nm + " down";
            case EventKind::Released: return nm + " up";
            case EventKind::Repeat: return nm + " repeat";
            case EventKind::DoubleClick: return nm + " dblclick";
            default: return nm;
        }
    }
} // namespace tas
