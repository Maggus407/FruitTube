// Checks the analysis and capsule geometry with signals whose picture is known in advance.

#include "SliceAnalyzer.h"
#include "TunnelScene.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <random>
#include <utility>
#include <vector>

using namespace capsule;

namespace
{
constexpr double sampleRate = 48000.0;
constexpr int n = SliceAnalyzer::maxWindowSize;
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

float maxOf (const Slice& slice, const std::function<float (const Point&)>& value)
{
    auto result = -1.0e9f;
    for (const auto& p : slice.points)
        result = std::max (result, value (p));
    return result;
}

// Both channels: the sum of the given tones, each with its own peak amplitude.
Stereo tones (std::initializer_list<std::pair<float, float>> hzAndAmplitude)
{
    Stereo s;

    for (const auto& [hz, amplitude] : hzAndAmplitude)
        for (int i = 0; i < n; ++i)
            s.left[(size_t) i] += amplitude * std::sin (twoPi * hz * (float) i / (float) sampleRate);

    s.right = s.left;
    return s;
}

// Feeds the same window again and again for the given time, 25 times per second.
Slice feed (SliceAnalyzer& analyzer, Mode mode, const Stereo& signal, double seconds, float gain = 1.0f)
{
    Slice slice;
    for (int i = 0; i < (int) std::lround (seconds * 25.0); ++i)
        analyzer.analyze (mode, signal.left.data(), signal.right.data(), gain, 1.0 / 25.0, slice);

    return slice;
}

Slice run (Mode mode, const Stereo& signal, float gain = 1.0f, int fftSize = SliceAnalyzer::defaultFftSize)
{
    SliceAnalyzer analyzer;
    analyzer.setSampleRate (sampleRate);
    analyzer.setFftSize (fftSize);

    return feed (analyzer, mode, signal, 0.8, gain); // long enough for the smoothing to settle
}

// How many separate bulges the right-hand side of a frequency outline has.
int countBulges (const Slice& slice)
{
    const auto threshold = 0.75f * maxOf (slice, [] (const Point& p) { return p.x; });
    auto bulges = 0;
    auto inside = false;

    for (size_t i = 0; i < slice.points.size() / 2; ++i)
    {
        const auto above = slice.points[i].x > threshold;
        bulges += above && ! inside ? 1 : 0;
        inside = above;
    }

    return bulges;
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
        check (leftOnly.closed && leftOnly.points.size() % 2 == 0, "frequency: closed outline, the same number of points per side");
    }

    // Frequency mode: detail, scales and readout
    {
        auto pointsFollowDetail = true;
        auto levelsReadTrue = true;

        for (auto size = SliceAnalyzer::minFftSize; size <= SliceAnalyzer::maxFftSize; size *= 2)
        {
            SliceAnalyzer analyzer;
            analyzer.setSampleRate (sampleRate);
            analyzer.setFftSize (size);

            const auto y = analyzer.getScale().yForFrequency (1000.0);
            auto hz = 0.0;
            auto left = 0.0f, right = 0.0f;

            const auto loud = feed (analyzer, Mode::frequency, tones ({ { 1000.0f, 1.0f } }), 0.8);
            levelsReadTrue = levelsReadTrue && analyzer.readout (y, 1.0f, hz, left, right)
                          && std::abs (hz - 1000.0) < 1.0 && std::abs (left) < 2.0f && std::abs (right) < 2.0f;

            // Sensitivity changes the picture but not the level that is read off it.
            analyzer.reset();
            feed (analyzer, Mode::frequency, tones ({ { 1000.0f, 0.1f } }), 0.8, 4.0f);
            levelsReadTrue = levelsReadTrue && analyzer.readout (y, 4.0f, hz, left, right)
                          && std::abs (left + 20.0f) < 2.0f && std::abs (right + 20.0f) < 2.0f;

            pointsFollowDetail = pointsFollowDetail && analyzer.getFftSize() == size
                              && (int) loud.points.size() == 2 * analyzer.getNumBands()
                              && analyzer.getNumBands() == std::min (size / 16, SliceAnalyzer::maxBands);
        }

        check (pointsFollowDetail, "detail: every FFT size from 1024 to 16384 is accepted and sets the number of bands");
        check (levelsReadTrue, "readout: a full-scale 1 kHz tone reads 0 dB and one at a tenth reads -20 dB, at every detail");

        const auto pair = tones ({ { 1000.0f, 0.25f }, { 1060.0f, 0.25f } });
        check (countBulges (run (Mode::frequency, pair, 1.0f, 1024)) == 1, "detail: at 1024, tones 60 Hz apart melt into one bulge");
        check (countBulges (run (Mode::frequency, pair, 1.0f, 16384)) == 2, "detail: at 16384, tones 60 Hz apart are two bulges");

        const FrequencyScale scale (sampleRate);
        auto roundTrip = std::abs (scale.yForFrequency (scale.minHz) - FrequencyScale::bottomY) < 1.0e-4f
                      && std::abs (scale.yForFrequency (scale.maxHz) - FrequencyScale::topY) < 1.0e-4f;

        for (const auto hz : { 50.0, 440.0, 1000.0, 10000.0 })
            roundTrip = roundTrip && std::abs (scale.frequencyForY (scale.yForFrequency (hz)) - hz) < hz * 1.0e-3
                     && std::abs (FrequencyScale::dbFor (FrequencyScale::levelFor (-30.0f, 6.0f, hz), 6.0f, hz) + 30.0f) < 1.0e-3f;

        check (roundTrip, "scale: frequency <-> height and level <-> width agree in both directions");

        Slice line;
        scale.levelOutline (-24.0f, 0.0f, 0.2f, line);
        check (line.closed && insideUnitCircle (line)
                   && std::abs (maxOf (line, [] (const Point& p) { return p.x; }) - maxOf (line, [] (const Point& p) { return -p.x; })) < 1.0e-5f,
               "scale: a dB line is a closed, symmetric outline inside the circle");

        // Peak hold: the peak line stays when the sound stops, then sinks.
        SliceAnalyzer analyzer;
        analyzer.setSampleRate (sampleRate);
        feed (analyzer, Mode::frequency, tones ({ { 1000.0f, 0.5f } }), 0.8);

        const Stereo quiet;
        const auto width = [] (const Slice& slice) { return maxOf (slice, [] (const Point& p) { return p.x; }); };
        Slice peak;

        const auto liveAfterStop = feed (analyzer, Mode::frequency, quiet, 1.0);
        analyzer.peakOutline (peak);
        check (width (liveAfterStop) < 0.05f && width (peak) > 0.5f && peak.points.size() == liveAfterStop.points.size(),
               "peak hold: one second after the sound stops the peak line is still there");

        feed (analyzer, Mode::frequency, quiet, 4.0);
        analyzer.peakOutline (peak);
        check (width (peak) < 0.05f, "peak hold: a few seconds later it has sunk away");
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

        // The mouse readout needs the way back from the screen to the front end.
        auto backAgain = true;
        for (int i = 0; i < 64; ++i)
        {
            Camera turned;
            turned.distance = Camera::minDistance + 0.15f * (float) i;
            turned.yaw = 0.1f * (float) i;
            turned.pitch = Camera::maxPitch * std::sin (0.37f * (float) i);

            const auto x = 0.9f * std::cos (0.7f * (float) i);
            const auto y = 0.9f * std::sin (1.3f * (float) i);
            const auto z = TunnelScene::zAtAge (0.0f);
            const auto onScreen = TunnelScene::project (x, y, z, turned);

            auto foundX = 0.0f, foundY = 0.0f;
            backAgain = backAgain && TunnelScene::unproject (onScreen.x, onScreen.y, z, turned, foundX, foundY)
                     && std::abs (foundX - x) < 1.0e-3f && std::abs (foundY - y) < 1.0e-3f;
        }
        check (backAgain, "capsule: a screen position leads back to the point on the front end that was drawn there");

        scene.clear();
        check (scene.getNumSlices() == 0, "capsule: clear empties the history");

        // Highest detail with scales and peak line: the most there is to draw.
        analyzer.setFftSize (SliceAnalyzer::maxFftSize);
        scene.guides().resize (2);
        analyzer.getScale().levelOutline (-12.0f, 0.0f, 0.2f, scene.guides()[0]);

        for (int frame = 0; frame < 300; ++frame)
        {
            scene.advance (1.0 / 60.0, 1.0f);
            analyzer.analyze (Mode::frequency, mono.left.data(), mono.right.data(), 1.0f, 1.0 / 60.0, scene.liveSlice (Mode::frequency));
            analyzer.peakOutline (scene.peakSlice());
        }

        scene.build (camera, aspect, 544.0f, vertices, indices);
        check (scene.getNumSlices() > TunnelScene::maxSlices * 2 / 3
                   && vertices.size() > (size_t) scene.getNumSlices() * SliceAnalyzer::maxBands * 4
                   && indices.size() % 3 == 0
                   && std::all_of (indices.begin(), indices.end(), [&] (std::uint32_t i) { return i < vertices.size(); })
                   && std::all_of (vertices.begin(), vertices.end(), [] (const Vertex& v)
                      { return std::isfinite (v.x) && std::isfinite (v.y) && std::abs (v.x) <= 1.0f && std::abs (v.y) <= 1.0f && v.a >= 0.0f && v.a <= 1.0f; }),
               "capsule: at the highest detail the mesh is complete, well formed and inside the view");
    }

    std::printf ("\n%s (%d failed)\n", failures == 0 ? "ALL PASSED" : "FAILURES", failures);
    return failures == 0 ? 0 : 1;
}
