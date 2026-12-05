// Checks the analysis and capsule geometry with signals whose picture is known in advance.

#include "MonoLossCapture.h"
#include "SliceAnalyzer.h"
#include "TunnelScene.h"

#include <algorithm>
#include <array>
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
            levelsReadTrue = levelsReadTrue && analyzer.readout (y, hz, left, right)
                          && std::abs (hz - 1000.0) < 1.0 && std::abs (left) < 2.0f && std::abs (right) < 2.0f;

            // Sensitivity changes the picture but not the level that is read off it.
            analyzer.reset();
            feed (analyzer, Mode::frequency, tones ({ { 1000.0f, 0.1f } }), 0.8, 4.0f);
            levelsReadTrue = levelsReadTrue && analyzer.readout (y, hz, left, right)
                          && std::abs (left + 20.0f) < 2.0f && std::abs (right + 20.0f) < 2.0f;

            pointsFollowDetail = pointsFollowDetail && analyzer.getFftSize() == size
                              && (int) loud.points.size() == 2 * analyzer.getNumBands()
                              && analyzer.getNumBands() == std::min (size / 16, SliceAnalyzer::maxBands);
        }

        check (pointsFollowDetail, "detail: every FFT size from 1024 to 16384 is accepted and sets the number of bands");
        check (levelsReadTrue, "readout: a full-scale 1 kHz tone reads 0 dB and one at a tenth reads -20 dB, at every detail");

        // The readout is the measured level, whatever the picture does with it.
        const auto readAt = [] (float hz, float amplitude, float sensitivityDb)
        {
            SliceAnalyzer analyzer;
            analyzer.setSampleRate (sampleRate);
            feed (analyzer, Mode::frequency, tones ({ { hz, amplitude } }), 2.0, std::pow (10.0f, sensitivityDb / 20.0f));

            auto readHz = 0.0;
            auto left = 0.0f, right = 0.0f;
            analyzer.readout (analyzer.getScale().yForFrequency (hz), readHz, left, right);
            return left;
        };

        // At +24 dB a full-scale tone is drawn far past the rim.
        const auto unclipped = readAt (1000.0f, 1.0f, 0.0f);
        check (std::abs (readAt (1000.0f, 1.0f, 24.0f) - unclipped) < 0.1f && std::abs (readAt (1000.0f, 1.0f, -12.0f) - unclipped) < 0.1f,
               "readout: a tone drawn past the rim reads the same at every sensitivity");

        // The tilt alone pushes loud treble past the rim, even at 0 dB sensitivity.
        auto tiltedReadsTrue = true;
        for (const auto hz : { 60.0f, 8000.0f })
            for (const auto sensitivityDb : { 0.0f, 24.0f })
                tiltedReadsTrue = tiltedReadsTrue && std::abs (readAt (hz, 1.0f, sensitivityDb)) < 1.5f;

        check (tiltedReadsTrue, "readout: full-scale bass and treble read 0 dB, at 0 and +24 dB sensitivity");

        // At -12 dB sensitivity a tone at -60 dB is below the quietest level that is drawn.
        check (std::abs (readAt (1000.0f, 0.001f, -12.0f) + 60.0f) < 1.5f, "readout: a tone too quiet to be drawn still reads its level");
        check (std::isinf (readAt (1000.0f, 0.0f, 0.0f)), "readout: silence reads -infinity");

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

    // Frequency mode: smoothing and detail in the history
    {
        std::mt19937 rng (99);
        std::uniform_real_distribution<float> random (-0.25f, 0.25f);
        Stereo noise;
        for (int i = 0; i < n; ++i)
            noise.left[(size_t) i] = noise.right[(size_t) i] = random (rng);

        // How much the right-hand side of the outline zigzags.
        const auto zigzag = [] (const Slice& slice)
        {
            auto total = 0.0f;
            for (size_t i = 1; i < slice.points.size() / 2; ++i)
                total += std::abs (slice.points[i].x - slice.points[i - 1].x);
            return total;
        };

        const auto tone = tones ({ { 1000.0f, 0.5f } });
        auto calmer = true;
        auto oneBulge = true;
        auto sameReadout = true;
        auto previous = 1.0e9f;
        auto plainDb = 0.0f;

        for (const auto octaves : { 0.0f, 1.0f / 12.0f, 1.0f / 6.0f, 1.0f / 3.0f })
        {
            SliceAnalyzer analyzer;
            analyzer.setSampleRate (sampleRate);
            analyzer.setSmoothing (octaves);

            const auto roughness = zigzag (feed (analyzer, Mode::frequency, noise, 0.8));
            calmer = calmer && roughness < previous * 0.8f;
            previous = roughness;

            analyzer.reset();
            const auto shape = feed (analyzer, Mode::frequency, tone, 0.8);
            oneBulge = oneBulge && countBulges (shape) == 1 && maxOf (shape, [] (const Point& p) { return p.x; }) > 0.3f;

            auto hz = 0.0;
            auto left = 0.0f, right = 0.0f;
            analyzer.readout (analyzer.getScale().yForFrequency (1000.0), hz, left, right);
            plainDb = octaves > 0.0f ? plainDb : left;
            sameReadout = sameReadout && std::abs (left - plainDb) < 1.0e-4f;
        }

        check (calmer, "smoothing: each step from Off to 1/3 octave makes a noisy outline clearly calmer");
        check (oneBulge, "smoothing: a single tone stays a single clear bulge at every setting");
        check (sameReadout, "smoothing: the level read at 1 kHz is the same at every setting");

        SliceAnalyzer analyzer;
        analyzer.setSampleRate (sampleRate);
        analyzer.setFftSize (SliceAnalyzer::maxFftSize);
        const auto live = feed (analyzer, Mode::frequency, noise, 0.8);

        Slice peak;
        analyzer.peakOutline (peak);
        check (live.closed && live.filled && ! peak.filled, "frequency: solid live shape with a separate peak line");

        TunnelScene scene;
        scene.liveSlice (Mode::frequency) = live;
        scene.advance (0.0, 1.0f);
        scene.liveSlice (Mode::frequency).points.clear();
        std::vector<Vertex> vertices;
        std::vector<std::uint32_t> indices;
        const Camera camera;
        scene.build (camera, 1.0f, 544.0f, vertices, indices);

        // Only the captured slice has a solid sheet. Compare each projected point with the original.
        const auto z = TunnelScene::zAtAge (1.0f / TunnelScene::maxSlices);
        size_t points = 0;
        bool matches = true;
        for (const auto& vertex : vertices)
        {
            if (vertex.cover == 0.0f)
                continue;
            if (points >= live.points.size())
            {
                matches = false;
                break;
            }
            const auto& p = live.points[points++];
            const auto expected = TunnelScene::project (p.x, p.y, z, camera);
            matches = matches && std::abs (vertex.x - expected.x) < 1.0e-5f && std::abs (vertex.y - expected.y) < 1.0e-5f;
        }
        check (matches && points == live.points.size(), "history: every point of the detailed live outline survives capture");

        const auto trace = run (Mode::phase, tone);
        const auto spikes = run (Mode::spikes, tone);
        check (! trace.filled && ! spikes.filled, "phase and spikes: outlines only, nothing solid");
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

        check (copies > TunnelScene::maxSlices * 5, "capsule: the live shape keeps leaving copies behind");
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
        check (std::none_of (vertices.begin(), vertices.end(), [] (const Vertex& v) { return v.cover > 0.0f; }),
               "capsule: a phase trace is all glow, nothing solid");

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

        // Highest detail with scales, peak line and solid history: the most there is to draw.
        analyzer.setFftSize (SliceAnalyzer::maxFftSize);
        scene.guides().resize (2);
        analyzer.getScale().levelOutline (-12.0f, 0.0f, 0.2f, scene.guides()[0]);

        for (int frame = 0; frame < 300; ++frame)
        {
            scene.advance (1.0 / 60.0, 1.0f);
            analyzer.analyze (Mode::frequency, mono.left.data(), mono.right.data(), 1.0f, 1.0 / 60.0, scene.liveSlice (Mode::frequency));
            analyzer.peakOutline (scene.peakSlice());
        }

        const auto wellFormed = [&]
        {
            return indices.size() % 3 == 0
                && std::all_of (indices.begin(), indices.end(), [&] (std::uint32_t i) { return i < vertices.size(); })
                && std::all_of (vertices.begin(), vertices.end(), [] (const Vertex& v)
                   { return std::isfinite (v.x) && std::isfinite (v.y) && v.a >= 0.0f && v.a <= 1.0f; });
        };
        const auto insideView = [&]
        {
            return std::all_of (vertices.begin(), vertices.end(), [] (const Vertex& v) { return std::abs (v.x) <= 1.0f && std::abs (v.y) <= 1.0f; });
        };

        // Every point of a solid shape gives one sheet vertex and two line vertices.
        const auto solidVertices = [&] { return (size_t) std::count_if (vertices.begin(), vertices.end(), [] (const Vertex& v) { return v.cover > 0.0f; }); };
        const auto historyPoints = (size_t) scene.getNumSlices() * SliceAnalyzer::maxBands * 2;
        const auto livePoints = (size_t) SliceAnalyzer::maxBands * 2;

        scene.build (camera, aspect, 544.0f, vertices, indices);
        const auto fromFront = vertices.size();
        check (scene.getNumSlices() > TunnelScene::maxSlices * 2 / 3 && wellFormed() && insideView()
                   && solidVertices() > (historyPoints + livePoints) * 9 / 10 && solidVertices() <= historyPoints + livePoints
                   && vertices.size() > (historyPoints + livePoints) * 3 * 9 / 10,
               "capsule: at the highest detail the mesh is complete, well formed and inside the view, with solid history");

        // From the front the live shape is nearest and so comes last; from behind it comes first.
        const auto liveSheetStartsAt = [&] (const Camera& viewpoint)
        {
            const auto& p = scene.liveSlice (Mode::frequency).points.front();
            const auto expected = TunnelScene::project (p.x, p.y, TunnelScene::zAtAge (0.0f), viewpoint);
            for (size_t i = 0; i < vertices.size(); ++i)
                if (vertices[i].cover > 0.0f && std::abs (vertices[i].x - expected.x / aspect) < 1.0e-5f
                    && std::abs (vertices[i].y - expected.y) < 1.0e-5f)
                    return i;

            return vertices.size();
        };
        const auto liveFromFront = liveSheetStartsAt (camera);

        Camera behind = camera;
        behind.yaw = 3.0f;
        scene.build (behind, aspect, 544.0f, vertices, indices);
        check (wellFormed() && vertices.size() == fromFront && liveFromFront < fromFront && liveSheetStartsAt (behind) < liveFromFront,
               "capsule: seen from behind, the same shapes are drawn in the opposite order");
    }

    // ---- Mono loss capture ----
    {
        // Seconds of a stereo signal given by a function of the sample index.
        const auto render = [] (double rate, double seconds, const std::function<std::pair<float, float> (int)>& sample)
        {
            std::pair<std::vector<float>, std::vector<float>> result;
            const auto count = (int) std::lround (rate * seconds);

            for (int i = 0; i < count; ++i)
            {
                const auto [l, r] = sample (i);
                result.first.push_back (l);
                result.second.push_back (r);
            }

            return result;
        };

        const auto capture = [&] (double rate, double seconds, const std::function<std::pair<float, float> (int)>& sample,
                                  double maxSeconds = MonoLossCapture::defaultMaxSeconds)
        {
            MonoLossCapture c;
            c.setSampleRate (rate);
            c.setMaxSeconds (maxSeconds);
            const auto signal = render (rate, seconds, sample);
            c.push (signal.first.data(), signal.second.data(), (int) signal.first.size());
            return c;
        };

        const auto bandNear = [] (const MonoLossCapture& c, double hz)
        {
            auto best = 0;
            for (int b = 1; b < MonoLossCapture::numBands; ++b)
                if (std::abs (std::log (c.bandFrequency (b) / hz)) < std::abs (std::log (c.bandFrequency (best) / hz)))
                    best = b;
            return best;
        };

        const auto tone = [] (double rate, double hz, float leftGain, float rightGain)
        {
            return [=] (int i)
            {
                const auto v = (float) std::sin (6.283185307179586 * hz * (double) i / rate);
                return std::pair<float, float> { v * leftGain, v * rightGain };
            };
        };

        const auto readAt = [&] (const MonoLossCapture& c, double hz, int age = 0)
        {
            MonoLossReading reading;
            check (c.read (age, bandNear (c, hz), reading), "mono loss: the moment can be read");
            return reading;
        };

        // Levels: a full-scale sine reads 0 dBFS wherever it sits, also between two FFT bins and in the bass.
        auto levelsRight = true, noLoss = true;
        for (const auto hz : { 41.2, 55.0, 73.3, 220.0, 1000.0, 1003.0, 9000.0 })
        {
            const auto r = readAt (capture (sampleRate, 1.0, tone (sampleRate, hz, 1.0f, 1.0f)), hz);
            levelsRight = levelsRight && std::abs (r.dbLeft) < 0.3f && std::abs (r.dbRight) < 0.3f;
            noLoss = noLoss && r.lossDb < 0.01f && r.significant;
        }
        check (levelsRight, "mono loss: a full-scale sine reads 0 dBFS at any frequency");
        check (noLoss, "mono loss: identical left and right lose nothing in mono");

        const auto bassPair = capture (sampleRate, 1.0, [] (int i)
        {
            const auto t = 6.283185307179586 * (double) i / sampleRate;
            const auto sample = (float) (0.4 * (std::sin (60.0 * t) + std::sin (84.0 * t)));
            return std::pair<float, float> { sample, sample };
        });
        const auto weakerPeak = std::min (readAt (bassPair, 60.0).dbLeft, readAt (bassPair, 84.0).dbLeft);
        check (readAt (bassPair, 72.0).dbLeft < weakerPeak - 10.0f,
               "mono loss: simultaneous 60 and 84 Hz notes have a distinct valley between them");

        const auto quiet = readAt (capture (sampleRate, 1.0, tone (sampleRate, 1000.0, 0.01f, 0.001f)), 1000.0);
        check (std::abs (quiet.dbLeft + 40.0f) < 0.3f && std::abs (quiet.dbRight + 60.0f) < 0.3f,
               "mono loss: -40 and -60 dBFS read as that");

        const auto inverted = readAt (capture (sampleRate, 1.0, tone (sampleRate, 60.0, 1.0f, -1.0f)), 60.0);
        check (inverted.lossDb > 50.0f && std::abs (inverted.dbLeft) < 0.3f,
               "mono loss: opposite polarity cancels, while left and right still read full level");

        const auto oneSided = readAt (capture (sampleRate, 1.0, tone (sampleRate, 1000.0, 1.0f, 0.0f)), 1000.0);
        check (std::abs (oneSided.lossDb - 3.01f) < 0.05f, "mono loss: one channel only loses 3 dB");

        const auto partly = readAt (capture (sampleRate, 1.0, tone (sampleRate, 1000.0, 1.0f, -0.5f)), 1000.0);
        check (std::abs (partly.lossDb - 10.0f) < 0.1f, "mono loss: right at half level and inverted loses 10 dB");

        // Unrelated noise on both sides: about 3 dB on average.
        {
            std::mt19937 generator (7);
            std::uniform_real_distribution<float> noise (-0.5f, 0.5f);
            const auto c = capture (sampleRate, 3.0, [&] (int) { return std::pair<float, float> { noise (generator), noise (generator) }; });

            auto mean = 0.0, mono = 0.0;
            for (int age = 0; age < c.getNumMoments(); ++age)
                for (int b = 0; b < MonoLossCapture::numBands; ++b)
                {
                    mean += c.moment (age)[b].mean();
                    mono += c.moment (age)[b].mono;
                }

            check (std::abs (10.0 * std::log10 (mean / mono) - 3.01) < 0.3, "mono loss: unrelated noise left and right loses about 3 dB");
        }

        // Time: a recording limited to five seconds holds five seconds, and a fault shows up at the moment it happened.
        {
            const auto bassWithFault = [&] (double rate)
            {
                return [=] (int i)
                {
                    const auto t = (double) i / rate;
                    const auto v = (float) std::sin (6.283185307179586 * 60.0 * t);
                    return std::pair<float, float> { v, t >= 2.0 && t < 2.4 ? -v : v }; // right flips for 0.4 s
                };
            };

            auto allRates = true;

            for (const auto rate : { 44100.0, 48000.0, 96000.0 })
            {
                const auto c = capture (rate, 4.0, bassWithFault (rate), 5.0);
                const auto span = c.getCapacity() * c.getSecondsPerMoment();

                // The moment whose window is centred on the given time.
                const auto ageAt = [&] (double seconds)
                {
                    const auto centreOfNewest = c.getNumMoments() * c.getSamplesPerMoment() - c.getWindowSize() / 2;
                    return (int) std::lround ((centreOfNewest - seconds * rate) / c.getSamplesPerMoment());
                };

                allRates = allRates
                        && span >= 5.0 && span < 5.05
                        && c.getSecondsPerMoment() > 0.015 && c.getSecondsPerMoment() < 0.03
                        && readAt (c, 60.0, ageAt (2.2)).lossDb > 30.0f
                        && readAt (c, 60.0, ageAt (1.7)).lossDb < 0.5f
                        && readAt (c, 60.0, ageAt (2.7)).lossDb < 0.5f
                        && std::abs (readAt (c, 60.0, ageAt (2.2)).secondsAgo - (4.0 - 2.2 - 0.5 * c.getWindowSize() / rate)) < 0.03;
            }

            check (allRates, "mono loss: at 44.1, 48 and 96 kHz the capture spans 5 s and a 0.4 s fault is found at its time");

            const auto full = capture (sampleRate, 7.0, bassWithFault (sampleRate), 5.0);
            MonoLossReading reading;
            check (full.getNumMoments() == full.getCapacity() && full.getFirstIndex() > 0
                       && ! full.readAt (full.getFirstIndex() - 1, 0, reading) && ! full.readAt (full.getEndIndex(), 0, reading)
                       && full.readAt (full.getFirstIndex(), 0, reading) && std::abs (reading.seconds + 5.0 - 7.0) < 0.05,
                   "mono loss: a full recording lets go of its oldest moments and keeps counting time");
        }

        // A long recording: a moment keeps its index, and zoomed out the fault is still there.
        {
            const auto signal = render (sampleRate, 20.0, [] (int i)
            {
                const auto t = (double) i / sampleRate;
                const auto v = (float) (0.5 * std::sin (6.283185307179586 * 60.0 * t));
                return std::pair<float, float> { v, t >= 10.0 && t < 10.2 ? -v : v }; // right flips for 0.2 s
            });

            MonoLossCapture c;
            const auto half = (int) signal.first.size() / 2 + 20000;
            c.push (signal.first.data(), signal.second.data(), half);

            const auto band = bandNear (c, 60.0);
            const auto fault = c.worstBetween (c.getFirstIndex(), c.getEndIndex(), band);
            MonoLossReading before, after;
            check (c.readAt (fault, band, before) && before.lossDb > 30.0f && std::abs (before.seconds - 10.2) < 0.1,
                   "mono loss: the worst moment of a stretch is the cancelled one, at its time in the recording");

            c.push (signal.first.data() + half, signal.second.data() + half, (int) signal.first.size() - half);
            check (c.readAt (fault, band, after) && after.lossDb == before.lossDb && after.seconds == before.seconds
                       && after.secondsAgo > before.secondsAgo + 9.0 && c.getFirstIndex() == 0,
                   "mono loss: a moment keeps its index and its time while the recording goes on");

            const auto isRed = [] (const Vertex& v) { return v.r > 0.3f && v.r > 3.0f * v.g && v.r > 3.0f * v.b; };
            std::vector<Vertex> vertices;
            std::vector<std::uint32_t> indices;

            // The whole 20 s in one picture: three moments share a point.
            const auto span = (double) c.getNumMoments();
            c.buildMesh (-1.0f, 1.0f, -1.0f, 1.0f, (double) c.getEndIndex(), span, 320, 0.0f, vertices, indices);
            const auto reds = std::count_if (vertices.begin(), vertices.end(), isRed);
            check (MonoLossCapture::momentsPerColumn (span, 320) == 3 && vertices.size() <= (size_t) 320 * MonoLossCapture::numBands
                       && vertices.size() > (size_t) 300 * MonoLossCapture::numBands && reds > 0
                       && std::all_of (vertices.begin(), vertices.end(), [&] (const Vertex& v) { return ! isRed (v) || std::abs (v.x - 0.02f) < 0.06f; })
                       && std::all_of (indices.begin(), indices.end(), [&] (std::uint32_t i) { return i < vertices.size(); }),
                   "mono loss: zoomed out to 20 s, a 0.2 s fault is still red, in the middle of the picture");

            vertices.clear();
            indices.clear();
            c.buildMesh (-1.0f, 1.0f, -1.0f, 1.0f, (double) c.getEndIndex(), span, 1280, 0.0f, vertices, indices);
            check (vertices.size() == (size_t) c.getNumMoments() * MonoLossCapture::numBands,
                   "mono loss: a wider plot resolves every captured moment of the same 20 seconds");

            // One second somewhere before the fault: nothing red, and nothing outside the picture.
            vertices.clear();
            indices.clear();
            c.buildMesh (-1.0f, 1.0f, -1.0f, 1.0f, 5.0 / c.getSecondsPerMoment(), 1.0 / c.getSecondsPerMoment(), 1280, 0.0f, vertices, indices);
            check (std::none_of (vertices.begin(), vertices.end(), isRed) && vertices.size() >= (size_t) 45 * MonoLossCapture::numBands
                       && std::all_of (vertices.begin(), vertices.end(), [] (const Vertex& v) { return std::abs (v.x) <= 1.0f; }),
                   "mono loss: a stretch before the fault shows no red and stays inside its area");

            vertices.clear();
            indices.clear();
            c.buildOverview (-1.0f, 1.0f, -1.0f, 1.0f, 0.0f, vertices, indices);
            check (vertices.size() == (size_t) MonoLossCapture::overviewColumns * 4 && indices.size() == (size_t) MonoLossCapture::overviewColumns * 6
                       && std::any_of (vertices.begin(), vertices.end(), isRed)
                       && std::all_of (vertices.begin(), vertices.end(), [&] (const Vertex& v) { return ! isRed (v) || std::abs (v.x - 0.02f) < 0.06f; }),
                   "mono loss: the overview of the whole recording marks the fault at its place");

            c.clear();
            check (c.getNumMoments() == 0 && c.getEndIndex() == 0 && ! c.readAt (0, 0, after), "mono loss: clear starts a new recording");
        }

        // Place in the song: at 120 bpm in 4/4 the fault from 2.0 to 2.4 s starts on bar 2, beat 1.
        {
            const auto signal = render (sampleRate, 4.0, [] (int i)
            {
                const auto t = (double) i / sampleRate;
                const auto v = (float) std::sin (6.283185307179586 * 60.0 * t);
                return std::pair<float, float> { v, t >= 2.0 && t < 2.4 ? -v : v };
            });

            std::vector<float> bar, beat;
            for (size_t i = 0; i < signal.first.size(); ++i)
            {
                const auto beats = 2.0 * (double) i / sampleRate;
                bar.push_back ((float) (std::floor (beats / 4.0) + 1.0));
                beat.push_back ((float) (std::fmod (beats, 4.0) + 1.0));
            }

            MonoLossCapture placed, unplaced;
            placed.push (signal.first.data(), signal.second.data(), (int) signal.first.size(), bar.data(), beat.data());
            unplaced.push (signal.first.data(), signal.second.data(), (int) signal.first.size());

            // The cancelled moment nearest to the middle of the fault.
            auto found = MonoLossReading();
            for (int age = 0; age < placed.getNumMoments(); ++age)
                if (const auto r = readAt (placed, 60.0, age); r.lossDb > 30.0f && std::abs (r.beat - 1.4f) < std::abs (found.beat - 1.4f))
                    found = r;

            check (found.bar == 2 && std::abs (found.beat - 1.4f) < 0.03f, "mono loss: a fault is reported with the bar and beat it was played at");
            check (readAt (placed, 60.0, placed.getNumMoments() - 1).bar == 0 || readAt (placed, 60.0, placed.getNumMoments() - 1).bar == 1,
                   "mono loss: the oldest moment lies in bar 1 or before the song started");
            check (readAt (unplaced, 60.0).bar == 0, "mono loss: without a host position no bar is reported");
        }

        // The moments do not depend on the size of the blocks the audio arrives in.
        {
            std::mt19937 generator (11);
            std::uniform_real_distribution<float> noise (-0.5f, 0.5f);
            const auto signal = render (sampleRate, 1.5, [&] (int) { return std::pair<float, float> { noise (generator), noise (generator) }; });

            MonoLossCapture whole, pieces;
            whole.push (signal.first.data(), signal.second.data(), (int) signal.first.size());

            for (int i = 0; i < (int) signal.first.size(); i += 337)
                pieces.push (signal.first.data() + i, signal.second.data() + i, std::min (337, (int) signal.first.size() - i));

            auto same = whole.getNumMoments() == pieces.getNumMoments() && whole.getNumMoments() > 60;
            for (int age = 0; same && age < whole.getNumMoments(); ++age)
                for (int b = 0; b < MonoLossCapture::numBands; ++b)
                    same = same && whole.moment (age)[b].mono == pieces.moment (age)[b].mono && whole.moment (age)[b].left == pieces.moment (age)[b].left;

            check (same, "mono loss: the block size does not change what is measured");
        }

        // The picture: cancelled is red, healthy is blue, and quiet leftovers are not flagged.
        {
            // Loud identical bass, a loud cancelled tone, and a cancelled tone 50 dB under them.
            const auto c = capture (sampleRate, 1.0, [] (int i)
            {
                const auto t = 6.283185307179586 * (double) i / sampleRate;
                const auto bass = (float) (0.5 * std::sin (60.0 * t));
                const auto mid = (float) (0.5 * std::sin (1000.0 * t));
                const auto faint = (float) (0.0015 * std::sin (6000.0 * t));
                return std::pair<float, float> { bass + mid + faint, bass - mid - faint };
            });

            const auto colour = [&] (double hz, float sensitivityDb = 0.0f)
            {
                std::array<float, 3> rgb {};
                MonoLossCapture::colourFor (c.moment (0)[bandNear (c, hz)], sensitivityDb, c.gatePower(), rgb[0], rgb[1], rgb[2]);
                return rgb;
            };

            const auto healthy = colour (60.0), cancelled = colour (1000.0), faint = colour (6000.0, 40.0f);
            check (healthy[2] > 2.0f * healthy[0] && healthy[2] > 0.3f, "mono loss: a healthy band is drawn blue");
            check (cancelled[0] > 3.0f * cancelled[1] && cancelled[0] > 3.0f * cancelled[2] && cancelled[0] > 0.3f, "mono loss: a cancelled band is drawn red");
            check (faint[2] > 2.0f * faint[0] && faint[2] > 0.1f && readAt (c, 6000.0).lossDb > 30.0f && ! readAt (c, 6000.0).significant,
                   "mono loss: a cancelled band far under the loudest one is not flagged");

            std::vector<Vertex> vertices;
            std::vector<std::uint32_t> indices;
            c.buildMesh (-0.8f, 0.9f, -0.7f, 0.6f, (double) c.getEndIndex(), (double) c.getNumMoments(), 1280, 0.0f, vertices, indices);

            const auto inside = std::all_of (vertices.begin(), vertices.end(), [] (const Vertex& v)
            {
                return v.x >= -0.8f && v.x <= 0.9f && v.y >= -0.7f && v.y <= 0.6f;
            });
            const auto newestAtTheRight = std::max_element (vertices.begin(), vertices.end(), [] (const Vertex& a, const Vertex& b) { return a.x < b.x; })->x > 0.87f;

            check (vertices.size() == (size_t) c.getNumMoments() * MonoLossCapture::numBands && inside && newestAtTheRight
                       && indices.size() % 3 == 0 && ! indices.empty()
                       && std::all_of (indices.begin(), indices.end(), [&] (std::uint32_t i) { return i < vertices.size(); }),
                   "mono loss: the picture has one point per moment and band, inside its area, newest at the right");
        }
    }

    std::printf ("\n%s (%d failed)\n", failures == 0 ? "ALL PASSED" : "FAILURES", failures);
    return failures == 0 ? 0 : 1;
}
