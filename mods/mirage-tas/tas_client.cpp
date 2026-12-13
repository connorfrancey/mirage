#include "tas_client.h"

#include <glaze/glaze.hpp>

#include <algorithm>
#include <string>

namespace tas_ui
{
    namespace
    {
        using Json = glz::generic_i64;

        Json ParseJson(const std::string &text)
        {
            Json j;
            constexpr glz::opts kOpts{.comments = true, .error_on_unknown_keys = false};
            if (glz::read<kOpts>(j, text)) return {};
            return j;
        }

        const Json &Member(const Json &j, std::string_view key)
        {
            static const Json kNull;
            if (!j.is_object()) return kNull;
            const auto &obj = j.get_object();
            const auto it = obj.find(key);
            return it == obj.end() ? kNull : it->second;
        }

        template<class T>
        T Value(const Json &j, std::string_view key, T fallback)
        {
            const Json &m = Member(j, key);
            if constexpr (std::is_same_v<T, bool>)
            {
                const auto *b = m.get_if<bool>();
                return b ? *b : fallback;
            } else if constexpr (std::is_same_v<T, std::string>)
            {
                const auto *s = m.get_if<std::string>();
                return s ? *s : fallback;
            } else
            {
                return m.is_number() ? m.as<T>() : fallback;
            }
        }

        std::string ReadString(auto fn)
        {
            const uint32_t need = fn(nullptr, 0);
            if (need == 0) return {};
            std::string buf(need + 1, '\0');
            const uint32_t got = fn(buf.data(), static_cast<uint32_t>(buf.size()));
            buf.resize(std::min<std::size_t>(got, buf.size() - 1));
            return buf;
        }
    } // namespace

    bool Available()
    {
        return MIRAGE_API_HAS(&mirage::Api(), tas_available) && mirage::Api().tas_available() != 0;
    }

    TasStatus GetStatus()
    {
        TasStatus s;
        if (!MIRAGE_API_HAS(&mirage::Api(), tas_status)) return s;
        const std::string raw = ReadString([](char *b, uint32_t c) { return mirage::Api().tas_status(b, c); });
        const Json j = ParseJson(raw);
        if (!j.is_object()) return s;

        s.available = Value(j, "available", false);
        s.mode = Value(j, "mode", 0);
        s.armed = Value(j, "armed", false);
        s.paused = Value(j, "paused", false);
        s.seeking = Value(j, "seeking", false);
        s.frame = Value<std::uint64_t>(j, "frame", 0);
        s.frames = Value<std::uint64_t>(j, "frames", 0);
        s.time = Value<double>(j, "time", 0.0);
        s.desyncFrame = Value<std::int64_t>(j, "desyncFrame", -1);
        s.desyncInfo = Value<std::string>(j, "desyncInfo", {});
        s.corrections = Value<std::uint64_t>(j, "corrections", 0);
        s.syncChecked = Value<std::uint64_t>(j, "syncChecked", 0);
        s.verified = Value(j, "verified", false);
        s.message = Value<std::string>(j, "message", {});
        s.snapshots = Value(j, "snapshots", false);
        s.snapshotsOff = Value<std::string>(j, "snapshotsOff", {});
        s.keyframes = Value<std::uint64_t>(j, "keyframes", 0);
        s.snapshotBytes = Value<std::uint64_t>(j, "snapshotBytes", 0);
        s.captureMs = Value<double>(j, "captureMs", 0.0);
        s.restoreMs = Value<double>(j, "restoreMs", 0.0);

        const Json &pl = Member(j, "player");
        if (pl.is_array() && pl.get_array().size() >= 8)
        {
            const auto &a = pl.get_array();
            s.px = a[0].is_number() ? a[0].as<float>() : 0.f;
            s.py = a[1].is_number() ? a[1].as<float>() : 0.f;
            s.pz = a[2].is_number() ? a[2].as<float>() : 0.f;
            s.vx = a[3].is_number() ? a[3].as<float>() : 0.f;
            s.vy = a[4].is_number() ? a[4].as<float>() : 0.f;
            s.vz = a[5].is_number() ? a[5].as<float>() : 0.f;
            s.moveState = a[6].is_number() ? a[6].as<int>() : 0;
            s.playerPresent = a[7].is_number() && a[7].as<int>() != 0;
        }
        return s;
    }

    void ApplyOptions(const TasOptions &opt)
    {
        if (!MIRAGE_API_HAS(&mirage::Api(), tas_set_options)) return;
        Json j = Json::object_t{};
        j["recordHz"] = static_cast<double>(opt.recordHz);
        j["realtimeCap"] = static_cast<double>(opt.realtimeCap);
        j["speed"] = static_cast<double>(opt.speed);
        j["onDesync"] = static_cast<std::int64_t>(opt.onDesync);
        j["correctMax"] = static_cast<double>(opt.correctMax);
        j["matchRecording"] = opt.matchRecording;
        j["blockStreaming"] = opt.blockStreaming;
        j["seekWithoutRendering"] = opt.seekWithoutRendering;
        j["atEnd"] = static_cast<std::int64_t>(opt.atEnd);
        j["onDeath"] = static_cast<std::int64_t>(opt.onDeath);
        j["rewindSeconds"] = static_cast<double>(opt.rewindSeconds);
        j["snapshots"] = opt.snapshots;
        j["keyframeInterval"] = static_cast<std::int64_t>(opt.keyframeInterval);
        j["snapshotBudgetMB"] = static_cast<std::int64_t>(opt.snapshotBudgetMB);

        std::string out;
        (void) glz::write_json(j, out);
        mirage::Api().tas_set_options(out.c_str());
    }

    int32_t Command(int32_t cmd, int64_t arg)
    {
        if (!MIRAGE_API_HAS(&mirage::Api(), tas_command)) return 0;
        return mirage::Api().tas_command(cmd, arg);
    }

    void Record(int32_t startKind, const std::string &command, const std::string &map, const std::string &checkpoint)
    {
        if (!MIRAGE_API_HAS(&mirage::Api(), tas_record)) return;
        mirage::Api().tas_record(startKind, command.c_str(), map.c_str(), checkpoint.c_str());
    }

    std::uint64_t ReplayRevision()
    {
        return MIRAGE_API_HAS(&mirage::Api(), tas_replay_revision) ? mirage::Api().tas_replay_revision() : 0;
    }

    std::string ReplayGet()
    {
        if (!MIRAGE_API_HAS(&mirage::Api(), tas_replay_get)) return {};
        const uint32_t sz = mirage::Api().tas_replay_get(nullptr, 0);
        if (sz == 0) return {};
        std::string out(sz, '\0');
        mirage::Api().tas_replay_get(out.data(), sz);
        return out;
    }

    bool ReplaySet(const std::string &bytes)
    {
        if (!MIRAGE_API_HAS(&mirage::Api(), tas_replay_set) || bytes.empty()) return false;
        return mirage::Api().tas_replay_set(bytes.data(), static_cast<uint32_t>(bytes.size())) != 0;
    }

    bool FileOp(bool save, const std::string &path, std::string &errorOut)
    {
        if (!MIRAGE_API_HAS(&mirage::Api(), tas_file)) return false;
        char err[512]{};
        const int32_t ok = mirage::Api().tas_file(save ? 1 : 0, path.c_str(), err, sizeof err);
        errorOut = err;
        return ok != 0;
    }

    std::string Folder(bool autosaves)
    {
        if (!MIRAGE_API_HAS(&mirage::Api(), tas_folder)) return {};
        return ReadString([autosaves](char *b, uint32_t c) { return mirage::Api().tas_folder(autosaves ? 1 : 0, b, c); });
    }

    std::vector<PreflightIssue> Preflight()
    {
        std::vector<PreflightIssue> out;
        if (!MIRAGE_API_HAS(&mirage::Api(), tas_preflight)) return out;
        const std::string raw = ReadString([](char *b, uint32_t c) { return mirage::Api().tas_preflight(b, c); });
        const Json j = ParseJson(raw);
        if (!j.is_array()) return out;
        for (const auto &item: j.get_array())
        {
            if (!item.is_object()) continue;
            out.push_back({Value(item, "level", 0), Value<std::string>(item, "text", {}), Value(item, "fixed", false)});
        }
        return out;
    }
} // namespace tas_ui
