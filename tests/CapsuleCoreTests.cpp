// Checks the analysis and tunnel geometry with signals whose picture is known in advance.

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
        analyzer.analyze (mode, signal.left.data(), signal.right.data(), gain, slice);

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

    // Tunnel motion
    {
        TunnelScene scene;
        const auto mono = sine (440.0f, 1.0f, 1.0f);
        SliceAnalyzer analyzer;

        auto spawned = 0;
        for (int frame = 0; frame < 600; ++frame) // ten seconds at 60 fps
        {
            if (scene.advance (1.0 / 60.0, 1.0f))
            {
                analyzer.analyze (Mode::phase, mono.left.data(), mono.right.data(), 1.0f, scene.pushSlice (Mode::phase));
                ++spawned;
            }
        }

        check (spawned > 200, "tunnel: slices keep spawning");
        check (scene.getNumSlices() > TunnelScene::maxSlices * 2 / 3 && scene.getNumSlices() <= TunnelScene::maxSlices, "tunnel: tunnel stays filled, never over capacity");

        std::vector<Vertex> vertices;
        std::vector<std::uint32_t> indices;
        scene.build (1.5f, 600.0f, vertices, indices);

        const auto valid = std::all_of (indices.begin(), indices.end(), [&] (std::uint32_t i) { return i < vertices.size(); })
                        && std::all_of (vertices.begin(), vertices.end(), [] (const Vertex& v)
                           { return std::isfinite (v.x) && std::isfinite (v.y) && v.a >= 0.0f && v.a <= 1.0f; });
        check (! vertices.empty() && indices.size() % 3 == 0 && valid, "tunnel: mesh is well formed");

        // With the audio stopped, everything must fly out of view.
        for (int frame = 0; frame < 120; ++frame)
            scene.advance (1.0 / 60.0, 1.0f);
        check (scene.getNumSlices() == 0, "tunnel: slices leave the view after travelling the tunnel");

        check (TunnelScene::radiusAtDepth (0.0f) < 0.3f && TunnelScene::radiusAtDepth (1.0f) > 2.0f,
               "tunnel: shapes start small and end past the edge of the view");
    }

    std::printf ("\n%s (%d failed)\n", failures == 0 ? "ALL PASSED" : "FAILURES", failures);
    return failures == 0 ? 0 : 1;
}
