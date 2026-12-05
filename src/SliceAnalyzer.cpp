#include "SliceAnalyzer.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace capsule
{

namespace
{
constexpr float pi = 3.14159265358979323846f;
constexpr float invSqrt2 = 0.70710678118654752440f;

// Frequency mode: a peak stays where it is for this long, then sinks at this rate (in levels, 0..1).
constexpr double peakHoldSeconds = 1.5;
constexpr float peakFallPerSecond = 0.5f;

// The smoothing constants below are "per step"; this many steps pass per second.
constexpr double smoothingStepsPerSecond = 25.0;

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

//==============================================================================
FrequencyScale::FrequencyScale (double sampleRate)
    : maxHz (std::clamp (sampleRate * 0.45, 2.0 * minHz, 18000.0))
{
}

float FrequencyScale::yForFrequency (double hz) const
{
    const auto t = std::log (std::max (hz, 1.0) / minHz) / std::log (maxHz / minHz);
    return bottomY + (topY - bottomY) * (float) t;
}

double FrequencyScale::frequencyForY (float y) const
{
    const auto t = (double) (y - bottomY) / (double) (topY - bottomY);
    return minHz * std::pow (maxHz / minHz, t);
}

float FrequencyScale::tiltDb (double hz)
{
    return (float) std::clamp (3.0 * std::log2 (std::max (hz, 1.0) / 1000.0), -12.0, 12.0);
}

float FrequencyScale::levelFor (float db, float sensitivityDb, double hz)
{
    return std::clamp ((db + sensitivityDb + tiltDb (hz) - floorDb) / -floorDb, 0.0f, 1.0f);
}

float FrequencyScale::dbFor (float level, float sensitivityDb, double hz)
{
    return floorDb - level * floorDb - tiltDb (hz) - sensitivityDb;
}

float FrequencyScale::xFor (float level, float y)
{
    const auto halfChord = std::sqrt (std::max (0.0f, 1.0f - y * y));
    return level * halfChord * 0.95f;
}

void FrequencyScale::levelOutline (float db, float sensitivityDb, float intensity, Slice& out) const
{
    constexpr int pointsPerSide = 48;

    out.closed = true;
    out.points.resize ((size_t) pointsPerSide * 2);

    for (int i = 0; i < pointsPerSide; ++i)
    {
        const auto y = bottomY + (topY - bottomY) * (float) i / (float) (pointsPerSide - 1);
        const auto x = xFor (levelFor (db, sensitivityDb, frequencyForY (y)), y);

        out.points[(size_t) i] = { x, y, intensity };
        out.points[(size_t) (2 * pointsPerSide - 1 - i)] = { -x, y, intensity };
    }
}

//==============================================================================
SliceAnalyzer::SliceAnalyzer()
{
    window.resize ((size_t) maxFftSize);
    fftBuffer.resize ((size_t) maxFftSize);
    powerL.resize ((size_t) maxFftSize / 2);
    powerR.resize ((size_t) maxFftSize / 2);

    twiddles.resize ((size_t) maxFftSize / 2);

    for (size_t k = 0; k < twiddles.size(); ++k)
    {
        const auto angle = -2.0 * 3.14159265358979323846 * (double) k / (double) maxFftSize;
        twiddles[k] = { (float) std::cos (angle), (float) std::sin (angle) };
    }

    for (auto* perBand : { &bandLo, &bandHi, &bandHz, &bandY, &levelL, &levelR, &dbL, &dbR, &peakL, &peakR, &peakHeldL, &peakHeldR, &drawnL, &drawnR })
        perBand->assign ((size_t) maxBands, 0.0f);

    runningPower.assign ((size_t) maxBands + 1, 0.0);

    updateWindow();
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

void SliceAnalyzer::setFftSize (int newSize)
{
    auto size = minFftSize;

    while (size * 2 <= std::min (newSize, maxFftSize))
        size *= 2;

    if (size != fftSize)
    {
        fftSize = size;
        updateWindow();
        updateBands();
        reset(); // the bands sit at other frequencies now
    }
}

void SliceAnalyzer::reset()
{
    for (auto* state : { &levelL, &levelR, &peakL, &peakR, &peakHeldL, &peakHeldR })
        std::fill (state->begin(), state->end(), 0.0f);

    for (auto* measured : { &dbL, &dbR })
        std::fill (measured->begin(), measured->end(), measurementFloorDb);

    spikeLevel.fill (0.0f);
}

void SliceAnalyzer::analyze (Mode mode, const float* left, const float* right, float gain, double seconds, Slice& out)
{
    seconds = std::clamp (seconds, 0.0, 0.1);
    const auto steps = (float) (seconds * smoothingStepsPerSecond);

    // Phase and spikes look at the newest stretch of the window only.
    const auto* recentLeft = left + (maxWindowSize - timeWindow);
    const auto* recentRight = right + (maxWindowSize - timeWindow);

    switch (mode)
    {
        case Mode::frequency: analyzeFrequency (left, right, gain, seconds, out); break;
        case Mode::phase:     analyzePhase (recentLeft, recentRight, gain, out); break;
        case Mode::spikes:    analyzeSpikes (recentLeft, recentRight, gain, steps, out); break;
    }
}

//==============================================================================
void SliceAnalyzer::updateWindow()
{
    for (int i = 0; i < fftSize; ++i)
        window[(size_t) i] = 0.5f - 0.5f * std::cos (2.0f * pi * (float) i / (float) fftSize);
}

void SliceAnalyzer::updateBands()
{
    scale = FrequencyScale (sampleRate);
    numBands = std::min (fftSize / 16, maxBands);

    const auto binsPerHz = (double) fftSize / sampleRate;
    const auto edge = [this] (double position)
    {
        return scale.minHz * std::pow (scale.maxHz / scale.minHz, position / numBands);
    };

    for (int b = 0; b < numBands; ++b)
    {
        const auto i = (size_t) b;
        const auto centre = edge (b + 0.5);

        bandLo[i] = (float) (edge (b) * binsPerHz);
        bandHi[i] = (float) (edge (b + 1) * binsPerHz);
        bandHz[i] = (float) centre;
        bandY[i] = scale.yForFrequency (centre);
    }
}

// In-place iterative radix-2 FFT over the first fftSize entries of fftBuffer.
void SliceAnalyzer::fft()
{
    const auto n = (size_t) fftSize;
    auto* data = fftBuffer.data();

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
        const auto half = len / 2;
        const auto stride = (size_t) maxFftSize / len;

        for (size_t i = 0; i < n; i += len)
        {
            for (size_t k = 0; k < half; ++k)
            {
                const auto a = data[i + k];
                const auto b = data[i + k + half] * twiddles[k * stride];
                data[i + k] = a + b;
                data[i + k + half] = a - b;
            }
        }
    }
}

void SliceAnalyzer::powerSpectrum (const float* samples, std::vector<float>& power)
{
    for (int i = 0; i < fftSize; ++i)
        fftBuffer[(size_t) i] = { samples[i] * window[(size_t) i], 0.0f };

    fft();

    // A full-scale sine comes out of a Hann-windowed FFT with magnitude N/4.
    const auto magnitudeScale = 4.0f / (float) fftSize;

    for (int i = 0; i < fftSize / 2; ++i)
        power[(size_t) i] = std::norm (fftBuffer[(size_t) i] * magnitudeScale);
}

float SliceAnalyzer::bandPower (const std::vector<float>& power, int band) const
{
    const auto lo = bandLo[(size_t) band];
    const auto hi = bandHi[(size_t) band];
    const auto lastBin = fftSize / 2 - 1;

    if (hi - lo < 1.0f)
    {
        // Band is narrower than one FFT bin: interpolate at its centre.
        const auto centre = 0.5f * (lo + hi);
        const auto index = std::clamp ((int) centre, 0, lastBin - 1);
        const auto fraction = std::clamp (centre - (float) index, 0.0f, 1.0f);
        return power[(size_t) index] + fraction * (power[(size_t) index + 1] - power[(size_t) index]);
    }

    // From the bin just below the band to the one just above: a tone anywhere in the band
    // then has its nearest bin counted, so its level does not depend on where the band edges fall.
    const auto first = std::clamp ((int) std::floor (lo), 0, lastBin);
    const auto last = std::clamp ((int) std::ceil (hi), first, lastBin);

    auto peak = 0.0f;
    for (int i = first; i <= last; ++i)
        peak = std::max (peak, power[(size_t) i]);

    return peak;
}

void SliceAnalyzer::analyzeFrequency (const float* left, const float* right, float gain, double seconds, Slice& out)
{
    // The spectrum covers the newest fftSize samples.
    powerSpectrum (left + (maxWindowSize - fftSize), powerL);
    powerSpectrum (right + (maxWindowSize - fftSize), powerR);

    const auto sensitivityDb = 20.0f * std::log10 (std::max (gain, 1.0e-6f));
    const auto steps = (float) (seconds * smoothingStepsPerSecond);

    // Rise quickly, fall slowly: steadies the outline without hiding transients.
    const auto rise = 1.0f - std::pow (1.0f - 0.6f, steps);
    const auto fall = 1.0f - std::pow (1.0f - 0.2f, steps);
    const auto peakFall = peakFallPerSecond * (float) seconds;

    const auto follow = [&] (float power, float hz, float& level, float& measuredDb, float& peak, float& held)
    {
        const auto db = 10.0f * std::log10 (power + 1.0e-12f);

        // The readout follows the sound the same way as the picture, but on the measured
        // level, which sensitivity, tilt and the edges of the drawing do not touch.
        measuredDb += (db > measuredDb ? rise : fall) * (db - measuredDb);

        const auto target = FrequencyScale::levelFor (db, sensitivityDb, hz);
        level += (target > level ? rise : fall) * (target - level);

        if (level >= peak)
        {
            peak = level;
            held = 0.0f;
        }
        else if ((held += (float) seconds) > (float) peakHoldSeconds)
        {
            peak = std::max (level, peak - peakFall);
        }
    };

    for (int b = 0; b < numBands; ++b)
    {
        const auto i = (size_t) b;
        follow (bandPower (powerL, b), bandHz[i], levelL[i], dbL[i], peakL[i], peakHeldL[i]);
        follow (bandPower (powerR, b), bandHz[i], levelR[i], dbR[i], peakR[i], peakHeldR[i]);
    }

    outline (levelR, levelL, smoothingOctaves, numBands, out);
    out.filled = true;
}

// Averages each band with its neighbours within the given width. The average is taken on
// the power, as analyzers do, so a single tone keeps a sensible height instead of sinking
// into the silence around it.
void SliceAnalyzer::smoothed (const std::vector<float>& level, float octaves, std::vector<float>& result)
{
    const auto bandsPerOctave = (float) numBands / (float) std::log2 (scale.maxHz / scale.minHz);
    const auto reach = (int) std::lround (0.5f * octaves * bandsPerOctave); // bands to each side

    if (reach < 1)
    {
        std::copy_n (level.begin(), numBands, result.begin());
        return;
    }

    // A level is a position on the dB range, so this is its power relative to the floor.
    constexpr double levelToBels = -FrequencyScale::floorDb / 10.0;

    for (int b = 0; b < numBands; ++b)
        runningPower[(size_t) b + 1] = runningPower[(size_t) b] + std::pow (10.0, (double) level[(size_t) b] * levelToBels);

    for (int b = 0; b < numBands; ++b)
    {
        const auto first = std::max (b - reach, 0);
        const auto last = std::min (b + reach, numBands - 1);
        const auto mean = (runningPower[(size_t) last + 1] - runningPower[(size_t) first]) / (double) (last - first + 1);

        result[(size_t) b] = (float) std::clamp (std::log10 (mean) / levelToBels, 0.0, 1.0);
    }
}

// Up the right-hand side (right channel), then back down the left (left channel).
// bandsToDraw points per side, picked evenly from the bands.
void SliceAnalyzer::outline (const std::vector<float>& right, const std::vector<float>& left,
                             float octaves, int bandsToDraw, Slice& out)
{
    smoothed (right, octaves, drawnR);
    smoothed (left, octaves, drawnL);

    const auto count = std::min (bandsToDraw, numBands);

    out.closed = true;
    out.filled = false;
    out.points.resize ((size_t) count * 2);

    for (int j = 0; j < count; ++j)
    {
        const auto band = (size_t) std::min ((int) (((float) j + 0.5f) * (float) numBands / (float) count), numBands - 1);
        const auto y = bandY[band];

        // The level doubles as brightness, so silent bands are invisible.
        out.points[(size_t) j] = { FrequencyScale::xFor (drawnR[band], y), y, drawnR[band] };
        out.points[(size_t) (2 * count - 1 - j)] = { -FrequencyScale::xFor (drawnL[band], y), y, drawnL[band] };
    }
}

void SliceAnalyzer::peakOutline (Slice& out)
{
    outline (peakR, peakL, smoothingOctaves, numBands, out);
}

void SliceAnalyzer::historyOutline (Slice& out)
{
    outline (levelR, levelL, std::max (smoothingOctaves, historySmoothingOctaves), historyBands, out);
    out.filled = true;
}

bool SliceAnalyzer::readout (float y, double& hz, float& dbLeft, float& dbRight) const
{
    if (y < FrequencyScale::bottomY || y > FrequencyScale::topY)
        return false;

    const auto position = (y - FrequencyScale::bottomY) / (FrequencyScale::topY - FrequencyScale::bottomY);
    const auto band = (size_t) std::clamp ((int) (position * (float) numBands), 0, numBands - 1);

    const auto audible = [] (float db)
    {
        return db >= readoutFloorDb ? db : -std::numeric_limits<float>::infinity();
    };

    hz = scale.frequencyForY (y);
    dbLeft = audible (dbL[band]);
    dbRight = audible (dbR[band]);
    return true;
}

void SliceAnalyzer::analyzePhase (const float* left, const float* right, float gain, Slice& out)
{
    constexpr int stride = 4;
    const auto start = timeWindow - numTracePoints * stride;

    out.closed = false;
    out.filled = false;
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

    for (int i = 0; i < timeWindow; i += 2)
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
    out.filled = false;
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
