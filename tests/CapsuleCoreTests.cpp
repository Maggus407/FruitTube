// Checks the analysis and capsule geometry with signals whose picture is known in advance.

#include "SliceAnalyzer.h"
#include "TunnelScene.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <vector>

using namespace capsule;

namespace
{
constexpr double sampleRate = 48000.0;
constexpr int n = SliceAnalyzer::windowSize;
constexpr float twoPi = 6.28318530717958647692f;

int failures = 0;

void check (bool condition, const char* what)
{
    std::printf ("%s  %s\n", condition ? "ok  " : "FAIL", what);

    if (! condition)
        ++failures;
}

struct Stereo
{
    std::vector<float> left = std::vector<float> ((size_t) n);
    std::vector<float> right = std::vector<float> ((size_t) n);
};

Stereo sine (float hz, float leftGain, float rightGain)
{
    Stereo s;

    for (int i = 0; i < n; ++i)
    {
        const auto v = 0.5f * std::sin (twoPi * hz * (float) i / (float) sampleRate);
        s.left[(size_t) i] = v * leftGain;
        s.right[(size_t) i] = v * rightGain;
    }

    return s;
}

Slice run (Mode mode, const Stereo& signal, float gain = 1.0f)
{
    SliceAnalyzer analyzer;
    analyzer.setSampleRate (sampleRate);

    Slice slice;
    for (int i = 0; i < 20; ++i) // let the smoothing settle
        analyzer.analyze (mode, signal.left.data(), signal.right.data(), gain, 1.0 / 25.0, slice);

    return slice;
}

float maxOf (const Slice& slice, const std::function<float (const Point&)>& value)
{
    auto result = -1.0e9f;
    for (const auto& p : slice.points)
        result = std::max (result, value (p));
    return result;
}

Point widest (const Slice& slice)
{
    return *std::max_element (slice.points.begin(), slice.points.end(),
                              [] (const Point& a, const Point& b) { return std::abs (a.x) < std::abs (b.x); });
}

Point farthest (const Slice& slice)
{
    return *std::max_element (slice.points.begin(), slice.points.end(),
                              [] (const Point& a, const Point& b) { return std::hypot (a.x, a.y) < std::hypot (b.x, b.y); });
}

bool insideUnitCircle (const Slice& slice)
{
    return std::all_of (slice.points.begin(), slice.points.end(), [] (const Point& p)
    {
        return std::isfinite (p.x) && std::isfinite (p.y) && std::hypot (p.x, p.y) <= 1.0001f
            && p.intensity >= 0.0f && p.intensity <= 1.0001f;
    });
}
} // namespace

int main()
{
    // Frequency mode
    {
        const auto bass = run (Mode::frequency, sine (100.0f, 1.0f, 1.0f));
        const auto treble = run (Mode::frequency, sine (8000.0f, 1.0f, 1.0f));
        check (widest (bass).y < -0.4f, "frequency: 100 Hz bulges near the bottom");
        check (widest (treble).y > 0.4f, "frequency: 8 kHz bulges near the top");

        const auto mono = run (Mode::frequency, sine (1000.0f, 1.0f, 1.0f));
        const auto right = maxOf (mono, [] (const Point& p) { return p.x; });
        const auto left = maxOf (mono, [] (const Point& p) { return -p.x; });
        check (right > 0.3f && std::abs (right - left) < 0.01f, "frequency: mono is symmetric left/right");

        const auto leftOnly = run (Mode::frequency, sine (1000.0f, 1.0f, 0.0f));
        check (maxOf (leftOnly, [] (const Point& p) { return -p.x; }) > 0.3f, "frequency: left-only bulges left");
        check (maxOf (leftOnly, [] (const Point& p) { return p.x; }) < 0.02f, "frequency: left-only leaves the right side flat");

        const auto silence = run (Mode::frequency, sine (1000.0f, 0.0f, 0.0f));
        check (maxOf (silence, [] (const Point& p) { return std::abs (p.x); }) < 0.001f, "frequency: silence is flat");
        check (leftOnly.closed && (int) leftOnly.points.size() == 2 * SliceAnalyzer::numBands, "frequency: closed outline, two points per band");
    }

    // Phase mode
    {
        const auto mono = run (Mode::phase, sine (440.0f, 1.0f, 1.0f));
        check (maxOf (mono, [] (const Point& p) { return std::abs (p.x); }) < 1.0e-4f
                   && maxOf (mono, [] (const Point& p) { return std::abs (p.y); }) > 0.3f,
               "phase: mono is a vertical line");

        const auto inverted = run (Mode::phase, sine (440.0f, 1.0f, -1.0f));
        check (maxOf (inverted, [] (const Point& p) { return std::abs (p.y); }) < 1.0e-4f
                   && maxOf (inverted, [] (const Point& p) { return std::abs (p.x); }) > 0.3f,
               "phase: out-of-phase is a horizontal line");

        const auto leftOnly = run (Mode::phase, sine (440.0f, 1.0f, 0.0f));
        auto tilt = 0.0f;
        for (const auto& p : leftOnly.points)
            tilt += p.x * p.y;
        check (tilt < -0.1f, "phase: left-only leans toward the upper left");
    }

    // Spikes mode
    {
        const auto mono = farthest (run (Mode::spikes, sine (440.0f, 1.0f, 1.0f)));
        check (std::abs (mono.x) < 0.01f && std::abs (mono.y) > 0.3f, "spikes: mono points straight up/down");

        const auto inverted = farthest (run (Mode::spikes, sine (440.0f, 1.0f, -1.0f)));
        check (std::abs (inverted.y) < 0.01f && std::abs (inverted.x) > 0.3f, "spikes: out-of-phase points sideways");

        const auto leftOnly = farthest (run (Mode::spikes, sine (440.0f, 1.0f, 0.0f)));
        check (leftOnly.x * leftOnly.y < -0.05f, "spikes: left-only points to the upper left / lower right diagonal");
    }

    // Loud noise with maximum sensitivity must stay inside the circle in every mode.
    {
        std::mt19937 rng (1234);
        std::uniform_real_distribution<float> noise (-1.0f, 1.0f);
        Stereo loud;
        for (int i = 0; i < n; ++i)
        {
            loud.left[(size_t) i] = noise (rng);
            loud.right[(size_t) i] = noise (rng);
        }

        check (insideUnitCircle (run (Mode::frequency, loud, 16.0f)), "frequency: loud noise stays inside the circle");
        check (insideUnitCircle (run (Mode::phase, loud, 16.0f)), "phase: loud noise stays inside the circle");
        check (insideUnitCircle (run (Mode::spikes, loud, 16.0f)), "spikes: loud noise stays inside the circle");
    }

    // Smoothing follows real time, not the number of calls.
    {
        const auto tone = sine (1000.0f, 1.0f, 1.0f);

        const auto widthAfter = [&tone] (int calls, double secondsPerCall)
        {
            SliceAnalyzer analyzer;
            analyzer.setSampleRate (sampleRate);
            Slice slice;

            for (int i = 0; i < calls; ++i)
                analyzer.analyze (Mode::frequency, tone.left.data(), tone.right.data(), 1.0f, secondsPerCall, slice);

            return maxOf (slice, [] (const Point& p) { return p.x; });
        };

        const auto slow = widthAfter (2, 1.0 / 25.0);
        const auto fast = widthAfter (12, 1.0 / 150.0);
        check (slow > 0.1f && std::abs (slow - fast) < 0.01f, "frequency: same picture after the same time at 25 and 150 fps");
    }

    // The capsule in 3D
    {
        const Camera camera;
        const auto front = TunnelScene::project (0.0f, 0.0f, TunnelScene::zAtAge (0.0f), camera);
        const auto back = TunnelScene::project (0.0f, 0.0f, TunnelScene::zAtAge (1.0f), camera);
        check (front.scale > back.scale * 1.3f, "capsule: the front end is nearer and drawn larger than the back end");
        check (std::hypot (front.x - back.x, front.y - back.y) > 0.6f,
               "capsule: new and old shapes sit side by side instead of on top of each other");

        Camera straight;
        straight.yaw = 0.0f;
        straight.pitch = 0.0f;
        const auto onAxis = TunnelScene::project (0.0f, 0.0f, 1.0f, straight);
        check (std::abs (onAxis.x) < 1.0e-5f && std::abs (onAxis.y) < 1.0e-5f, "capsule: looking straight down the axis keeps it centred");

        TunnelScene scene;
        const auto mono = sine (440.0f, 1.0f, 1.0f);
        SliceAnalyzer analyzer;

        auto copies = 0;
        for (int frame = 0; frame < 600; ++frame) // ten seconds at 60 fps
        {
            copies += scene.advance (1.0 / 60.0, 1.0f) ? 1 : 0;
            analyzer.analyze (Mode::phase, mono.left.data(), mono.right.data(), 1.0f, 1.0 / 60.0, scene.liveSlice (Mode::phase));
        }

        check (copies > 300, "capsule: the live shape keeps leaving copies behind");
        check (scene.getNumSlices() > TunnelScene::maxSlices * 2 / 3 && scene.getNumSlices() <= TunnelScene::maxSlices,
               "capsule: history stays filled, never over capacity");

        std::vector<Vertex> vertices;
        std::vector<std::uint32_t> indices;
        constexpr float aspect = 760.0f / 544.0f; // the default window
        scene.build (camera, aspect, 544.0f, vertices, indices);

        const auto valid = std::all_of (indices.begin(), indices.end(), [&] (std::uint32_t i) { return i < vertices.size(); })
                        && std::all_of (vertices.begin(), vertices.end(), [] (const Vertex& v)
                           { return std::isfinite (v.x) && std::isfinite (v.y) && v.a >= 0.0f && v.a <= 1.0f; });
        check (! vertices.empty() && indices.size() % 3 == 0 && valid, "capsule: mesh is well formed");

        check (std::all_of (vertices.begin(), vertices.end(), [] (const Vertex& v) { return std::abs (v.x) <= 1.0f && std::abs (v.y) <= 1.0f; }),
               "capsule: the default view shows the whole capsule");

        // Closest zoom from every side: nothing may end up behind the viewer.
        auto finite = true;
        for (int i = 0; i < 64; ++i)
        {
            Camera close;
            close.distance = Camera::minDistance;
            close.yaw = 0.1f * (float) i;
            close.pitch = Camera::maxPitch * std::sin (0.37f * (float) i);
            scene.build (close, aspect, 544.0f, vertices, indices);

            finite = finite && std::all_of (vertices.begin(), vertices.end(), [] (const Vertex& v)
                                            { return std::isfinite (v.x) && std::isfinite (v.y) && std::abs (v.x) < 20.0f && std::abs (v.y) < 20.0f; });
        }
        check (finite, "capsule: zoomed all the way in, the mesh stays sane from every angle");

        scene.clear();
        check (scene.getNumSlices() == 0, "capsule: clear empties the history");
    }

    std::printf ("\n%s (%d failed)\n", failures == 0 ? "ALL PASSED" : "FAILURES", failures);
    return failures == 0 ? 0 : 1;
}
