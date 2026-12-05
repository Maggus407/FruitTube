#include "SliceAnalyzer.h"

#include <algorithm>
#include <cmath>

namespace capsule
{

namespace
{
constexpr float pi = 3.14159265358979323846f;
constexpr float invSqrt2 = 0.70710678118654752440f;
constexpr float floorDb = -66.0f; // frequency mode: quietest level that is still drawn

// The smoothing constants below are "per step"; this many steps pass per second.
constexpr double smoothingStepsPerSecond = 25.0;

// In-place iterative radix-2 FFT. data.size() must be a power of two.
void fft (std::vector<std::complex<float>>& data)
{
    const auto n = data.size();

    for (size_t i = 1, j = 0; i < n; ++i)
    {
        auto bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;

        if (i < j)
            std::swap (data[i], data[j]);
    }

    for (size_t len = 2; len <= n; len <<= 1)
    {
        const auto angle = -2.0f * pi / (float) len;
        const std::complex<float> step (std::cos (angle), std::sin (angle));

        for (size_t i = 0; i < n; i += len)
        {
            std::complex<float> w (1.0f, 0.0f);

            for (size_t k = 0; k < len / 2; ++k)
            {
                const auto a = data[i + k];
                const auto b = data[i + k + len / 2] * w;
                data[i + k] = a + b;
                data[i + k + len / 2] = a - b;
                w *= step;
            }
        }
    }
}

// Keeps a point inside the unit circle without changing its direction.
void clampToUnitCircle (float& x, float& y)
{
    const auto radius = std::sqrt (x * x + y * y);

    if (radius > 1.0f)
    {
        x /= radius;
        y /= radius;
    }
}
} // namespace

SliceAnalyzer::SliceAnalyzer()
{
    window.resize ((size_t) windowSize);

    for (int i = 0; i < windowSize; ++i)
        window[(size_t) i] = 0.5f - 0.5f * std::cos (2.0f * pi * (float) i / (float) windowSize);

    fftBuffer.resize ((size_t) windowSize);
    powerL.resize ((size_t) windowSize / 2);
    powerR.resize ((size_t) windowSize / 2);

    updateBands();
    reset();
}

void SliceAnalyzer::setSampleRate (double newSampleRate)
{
    if (newSampleRate > 0.0 && std::abs (newSampleRate - sampleRate) > 0.5)
    {
        sampleRate = newSampleRate;
        updateBands();
    }
}

void SliceAnalyzer::reset()
{
    levelL.fill (0.0f);
    levelR.fill (0.0f);
    spikeLevel.fill (0.0f);
}

void SliceAnalyzer::analyze (Mode mode, const float* left, const float* right, float gain, double seconds, Slice& out)
{
    const auto steps = (float) (std::clamp (seconds, 0.0, 0.1) * smoothingStepsPerSecond);

    switch (mode)
    {
        case Mode::frequency: analyzeFrequency (left, right, gain, steps, out); break;
        case Mode::phase:     analyzePhase (left, right, gain, out); break;
        case Mode::spikes:    analyzeSpikes (left, right, gain, steps, out); break;
    }
}

//==============================================================================
void SliceAnalyzer::updateBands()
{
    const auto minHz = 30.0;
    const auto maxHz = std::min (18000.0, sampleRate * 0.45);
    const auto binsPerHz = (double) windowSize / sampleRate;

    for (int b = 0; b < numBands; ++b)
    {
        const auto lo = minHz * std::pow (maxHz / minHz, (double) b / numBands);
        const auto hi = minHz * std::pow (maxHz / minHz, (double) (b + 1) / numBands);
        const auto centre = std::sqrt (lo * hi);

        bandLo[(size_t) b] = (float) (lo * binsPerHz);
        bandHi[(size_t) b] = (float) (hi * binsPerHz);

        // Music carries less energy in the treble; tilt by 3 dB per octave around 1 kHz
        // so the top of the shape is not permanently thinner than the bottom.
        bandTiltDb[(size_t) b] = (float) std::clamp (3.0 * std::log2 (centre / 1000.0), -12.0, 12.0);
    }
}

void SliceAnalyzer::powerSpectrum (const float* samples, std::vector<float>& power)
{
    for (int i = 0; i < windowSize; ++i)
        fftBuffer[(size_t) i] = { samples[i] * window[(size_t) i], 0.0f };

    fft (fftBuffer);

    // A full-scale sine comes out of a Hann-windowed FFT with magnitude N/4.
    const auto scale = 4.0f / (float) windowSize;

    for (size_t i = 0; i < power.size(); ++i)
        power[i] = std::norm (fftBuffer[i] * scale);
}

float SliceAnalyzer::bandPower (const std::vector<float>& power, int band) const
{
    const auto lo = bandLo[(size_t) band];
    const auto hi = bandHi[(size_t) band];
    const auto lastBin = (int) power.size() - 1;

    if (hi - lo < 1.0f)
    {
        // Band is narrower than one FFT bin: interpolate at its centre.
        const auto centre = 0.5f * (lo + hi);
        const auto index = std::clamp ((int) centre, 0, lastBin - 1);
        const auto fraction = std::clamp (centre - (float) index, 0.0f, 1.0f);
        return power[(size_t) index] + fraction * (power[(size_t) index + 1] - power[(size_t) index]);
    }

    const auto first = std::clamp ((int) std::ceil (lo), 0, lastBin);
    const auto last = std::clamp ((int) std::floor (hi), first, lastBin);

    auto peak = 0.0f;
    for (int i = first; i <= last; ++i)
        peak = std::max (peak, power[(size_t) i]);

    return peak;
}

void SliceAnalyzer::analyzeFrequency (const float* left, const float* right, float gain, float steps, Slice& out)
{
    powerSpectrum (left, powerL);
    powerSpectrum (right, powerR);

    const auto toLevel = [gain] (float power, float tiltDb)
    {
        const auto db = 10.0f * std::log10 (power * gain * gain + 1.0e-12f) + tiltDb;
        return std::clamp ((db - floorDb) / -floorDb, 0.0f, 1.0f);
    };

    // Rise quickly, fall slowly: steadies the outline without hiding transients.
    const auto rise = 1.0f - std::pow (1.0f - 0.6f, steps);
    const auto fall = 1.0f - std::pow (1.0f - 0.2f, steps);

    const auto smooth = [rise, fall] (float& state, float target)
    {
        state += (target > state ? rise : fall) * (target - state);
    };

    for (int b = 0; b < numBands; ++b)
    {
        const auto i = (size_t) b;
        smooth (levelL[i], toLevel (bandPower (powerL, b), bandTiltDb[i]));
        smooth (levelR[i], toLevel (bandPower (powerR, b), bandTiltDb[i]));
    }

    // Neighbouring bands of noisy material jump around independently; blending each band
    // with its neighbours turns the jagged outline into a clean curve.
    const auto blurred = [] (const std::array<float, numBands>& level, int band)
    {
        const auto at = [&level] (int b) { return level[(size_t) std::clamp (b, 0, numBands - 1)]; };
        return 0.1f * at (band - 2) + 0.2f * at (band - 1) + 0.4f * at (band) + 0.2f * at (band + 1) + 0.1f * at (band + 2);
    };

    out.closed = true;
    out.points.resize ((size_t) numBands * 2);

    const auto place = [] (int band, float level, float side) -> Point
    {
        const auto y = -0.92f + 1.84f * (float) band / (float) (numBands - 1);
        const auto halfChord = std::sqrt (1.0f - y * y);
        return { side * level * halfChord * 0.95f, y, level }; // silent bands are invisible
    };

    // Up the right-hand side (right channel), then back down the left (left channel).
    for (int b = 0; b < numBands; ++b)
    {
        out.points[(size_t) b] = place (b, blurred (levelR, b), 1.0f);
        out.points[(size_t) (2 * numBands - 1 - b)] = place (b, blurred (levelL, b), -1.0f);
    }
}

void SliceAnalyzer::analyzePhase (const float* left, const float* right, float gain, Slice& out)
{
    constexpr int stride = 4;
    const auto start = windowSize - numTracePoints * stride;

    out.closed = false;
    out.points.resize ((size_t) numTracePoints);

    for (int i = 0; i < numTracePoints; ++i)
    {
        const auto l = left[start + i * stride] * gain;
        const auto r = right[start + i * stride] * gain;

        auto x = (r - l) * invSqrt2;
        auto y = (l + r) * invSqrt2;
        clampToUnitCircle (x, y);

        const auto radius = std::sqrt (x * x + y * y);
        out.points[(size_t) i] = { x, y, 0.3f + 0.7f * radius };
    }
}

void SliceAnalyzer::analyzeSpikes (const float* left, const float* right, float gain, float steps, Slice& out)
{
    spikePeak.fill (0.0f);

    for (int i = 0; i < windowSize; i += 2)
    {
        const auto x = (right[i] - left[i]) * invSqrt2;
        const auto y = (left[i] + right[i]) * invSqrt2;
        const auto radius = std::sqrt (x * x + y * y);

        if (radius < 1.0e-6f)
            continue;

        // Bins are centred on the axes, so mono lands exactly on straight up / down.
        const auto position = (std::atan2 (y, x) + pi) / (2.0f * pi) * (float) numSpikeBins;
        const auto bin = (size_t) (((int) std::lround (position)) % numSpikeBins);
        spikePeak[bin] = std::max (spikePeak[bin], radius);
    }

    const auto decay = std::pow (0.82f, steps);

    for (size_t b = 0; b < (size_t) numSpikeBins; ++b)
        spikeLevel[b] = std::max (spikePeak[b], spikeLevel[b] * decay);

    out.closed = true;
    out.points.resize ((size_t) numSpikeBins);

    for (int b = 0; b < numSpikeBins; ++b)
    {
        const auto previous = spikeLevel[(size_t) ((b + numSpikeBins - 1) % numSpikeBins)];
        const auto next = spikeLevel[(size_t) ((b + 1) % numSpikeBins)];
        const auto blurred = 0.2f * previous + 0.6f * spikeLevel[(size_t) b] + 0.2f * next;

        const auto reach = std::min (1.0f, std::pow (blurred * gain, 0.75f));
        const auto radius = 0.04f + 0.96f * reach;
        const auto angle = -pi + 2.0f * pi * (float) b / (float) numSpikeBins;

        out.points[(size_t) b] = { radius * std::cos (angle), radius * std::sin (angle), 0.1f + 0.9f * reach };
    }
}

} // namespace capsule
