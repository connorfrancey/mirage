#pragma once
// A progress bar and time left on the level loading screen. The engine reports no "percent loaded", so the bar is
// learned. While a level loads, a sampler records how many objects the engine has created (the global object array
// grows steadily as packages are serialized and post-loaded) against time, and when the load finishes that curve is
// remembered under the level's map package. The next load of the map is placed on the remembered curve: progress is
// how far along it the same object count was, the time left is what remained at that point scaled by this load's pace.
// The first load of a map has no curve and shows a moving bar with the elapsed time.

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace mirage::load_progress
{
    // Starts watching the game's file opens, which name the map being loaded (after files::Install).
    void Init();

    // Stops the sampler (before the DLL goes).
    void Shutdown();

    // A level load began (finished false) or ended. Game thread.
    void OnLevelLoad(bool finished, const std::string& map);

    // The bar, while a level loads. Render thread, inside the ImGui frame.
    void Draw();

    // One remembered load of a map: how many objects had been created after how many seconds, ending with the
    // whole load. The next load of the map is placed on it.
    struct Curve
    {
        std::vector<std::pair<unsigned long long, double>> points; // (objects created, seconds), both non-decreasing
        double seconds = 0;                                        // The whole load
        unsigned long long units = 0;                              // Objects created by the whole load
        bool Valid() const { return seconds > 0.2 && units > 0 && points.size() >= 2; }
    };

    // Where the remembered load was when it had created `units` objects: seconds from its start (clamped to its length).
    inline double EquivalentTime(const Curve& c, unsigned long long units)
    {
        if (!c.Valid() || units == 0) return 0.0;
        if (units >= c.units) return c.seconds;
        const auto hi = std::lower_bound(c.points.begin(), c.points.end(), units,
                                         [](const auto& p, unsigned long long b) { return p.first < b; });
        if (hi == c.points.begin()) return hi->second;
        if (hi == c.points.end()) return c.seconds;
        const auto lo = hi - 1;
        if (hi->first == lo->first) return hi->second;
        const double f = static_cast<double>(units - lo->first) / static_cast<double>(hi->first - lo->first);
        return lo->second + f * (hi->second - lo->second);
    }

    struct Estimate
    {
        bool known = false;  // False without a remembered load (the first one of a map)
        float progress = 0;  // 0..0.99
        double eta = -1;     // Seconds left, -1 while it is too early to say
    };

    // Progress and time left, for a load that has created `units` objects after `elapsed` seconds. The progress is how far along the
    // remembered load the same number of objects was; the time left is what remained of it at that point, scaled by
    // how much slower or faster this load runs than that one.
    inline Estimate EstimateLoad(const Curve& c, unsigned long long units, double elapsed)
    {
        Estimate e;
        if (!c.Valid()) return e;
        e.known = true;
        const double then = EquivalentTime(c, units);
        e.progress = std::min(0.99f, static_cast<float>(then / c.seconds));
        if (then >= 0.5 && elapsed >= 0.5) {
            const double pace = std::clamp(elapsed / then, 0.4, 4.0);
            e.eta = std::max(0.0, (c.seconds - then) * pace);
        }
        return e;
    }
}
