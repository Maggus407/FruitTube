#include "MonoLossCapture.h"

#include <algorithm>
#include <cmath>

namespace capsule
{

namespace
{
constexpr int baseFftSize = 8192;    // at 44.1 and 48 kHz: 0.17 s, bins 6 Hz apart, enough to tell bass notes apart
constexpr int largestFftSize = 32768; // higher sample rates get a longer FFT, so the time it covers stays the same
constexpr int momentsPerWindow = 8;  // a moment about every 21 ms
constexpr int maxMoments = 256;

// A Hann-windowed sine spreads over neighbouring bins; their powers add up to 1.5 times the peak.
constexpr float hannPowerSum = 1.5f;

constexpr float tiny = 1.0e-12f;

// Level range of the picture: black at the bottom of it, full brightness at the top.
constexpr float darkDb = -72.0f;
constexpr float brightDb = -12.0f;

// Loss at which the hue has turned fully red.
constexpr float redLossDb = 15.0f;
constexpr float gateFadeDb = 6.0f;
} // namespace

MonoLossCapture::MonoLossCapture()
    : fft (largestFftSize)
{
    window.resize ((size_t) largestFftSize);
    inputL.resize ((size_t) largestFftSize);
    inputR.resize ((size_t) largestFftSize);
    spectrumL.resize ((size_t) largestFftSize);
    spectrumR.resize ((size_t) largestFftSize);
    bandFirstBin.resize ((size_t) numBands);
    bandLastBin.resize ((size_t) numBands);
    bandHz.resize ((size_t) numBands);
    cells.resize ((size_t) maxMoments * numBands);

    configure();
}

void MonoLossCapture::setSampleRate (double newSampleRate)
{
    if (newSampleRate > 0.0 && std::abs (newSampleRate - sampleRate) > 0.5)
    {
        sampleRate = newSampleRate;
        configure();
    }
}

void MonoLossCapture::configure()
{
    fftSize = baseFftSize;

    while (fftSize < largestFftSize && sampleRate * (double) baseFftSize > 50000.0 * (double) fftSize)
        fftSize *= 2;

    hop = fftSize / momentsPerWindow;
    capacity = std::min (maxMoments, (int) std::ceil (captureSeconds * sampleRate / (double) hop));

    for (int i = 0; i < fftSize; ++i)
        window[(size_t) i] = 0.5f - 0.5f * std::cos (2.0f * 3.14159265358979323846f * (float) i / (float) fftSize);

    scale = FrequencyScale (sampleRate);

    const auto binsPerHz = (double) fftSize / sampleRate;
    const auto lastBin = fftSize / 2 - 1;
    const auto edge = [this] (double position)
    {
        return scale.minHz * std::pow (scale.maxHz / scale.minHz, position / numBands);
    };

    for (int b = 0; b < numBands; ++b)
    {
        // One bin more on each side: wherever a tone sits inside the band, the bins that
        // carry it are all counted, so its level does not depend on its exact frequency.
        // In the bass, where a band is narrower than a bin, neighbouring bands overlap.
        const auto first = std::clamp ((int) std::floor (edge (b) * binsPerHz) - 1, 1, lastBin);

        bandFirstBin[(size_t) b] = first;
        bandLastBin[(size_t) b] = std::clamp ((int) std::ceil (edge (b + 1) * binsPerHz) + 1, first, lastBin);
        bandHz[(size_t) b] = edge (b + 0.5);
    }

    clear();
}

void MonoLossCapture::clear()
{
    std::fill (inputL.begin(), inputL.end(), 0.0f);
    std::fill (inputR.begin(), inputR.end(), 0.0f);
    inputFill = fftSize - hop;
    head = 0;
    count = 0;
    loudestKnown = false;
}

void MonoLossCapture::push (const float* left, const float* right, int numSamples)
{
    while (numSamples > 0)
    {
        const auto take = std::min (numSamples, fftSize - inputFill);

        std::copy_n (left, take, inputL.begin() + inputFill);
        std::copy_n (right, take, inputR.begin() + inputFill);

        inputFill += take;
        left += take;
        right += take;
        numSamples -= take;

        if (inputFill == fftSize)
        {
            measureMoment();

            std::copy (inputL.begin() + hop, inputL.begin() + fftSize, inputL.begin());
            std::copy (inputR.begin() + hop, inputR.begin() + fftSize, inputR.begin());
            inputFill = fftSize - hop;
        }
    }
}

void MonoLossCapture::measureMoment()
{
    for (int i = 0; i < fftSize; ++i)
    {
        spectrumL[(size_t) i] = { inputL[(size_t) i] * window[(size_t) i], 0.0f };
        spectrumR[(size_t) i] = { inputR[(size_t) i] * window[(size_t) i], 0.0f };
    }

    fft.transform (spectrumL.data(), fftSize);
    fft.transform (spectrumR.data(), fftSize);

    // A full-scale sine comes out of a Hann-windowed FFT with magnitude N/4.
    const auto magnitudeScale = 4.0f / (float) fftSize;
    const auto powerScale = magnitudeScale * magnitudeScale / hannPowerSum;

    auto* cell = cells.data() + (size_t) ((head + count) % capacity) * numBands;

    for (int b = 0; b < numBands; ++b)
    {
        auto left = 0.0f, right = 0.0f, mono = 0.0f;

        for (int i = bandFirstBin[(size_t) b]; i <= bandLastBin[(size_t) b]; ++i)
        {
            const auto l = spectrumL[(size_t) i];
            const auto r = spectrumR[(size_t) i];

            left += std::norm (l);
            right += std::norm (r);
            mono += std::norm (0.5f * (l + r)); // the spectrum of the mono sum (L + R) / 2
        }

        cell[b] = { left * powerScale, right * powerScale, mono * powerScale };
    }

    if (count < capacity)
        ++count;
    else
        head = (head + 1) % capacity;

    loudestKnown = false;
}

const MonoLossCapture::Cell* MonoLossCapture::moment (int age) const
{
    return cells.data() + (size_t) ((head + count - 1 - age) % capacity) * numBands;
}

float MonoLossCapture::positionForFrequency (double hz) const
{
    return (float) (std::log (std::max (hz, 1.0) / scale.minHz) / std::log (scale.maxHz / scale.minHz));
}

float MonoLossCapture::lossDb (const Cell& cell)
{
    const auto db = 10.0f * std::log10 ((cell.mean() + tiny) / (cell.mono + tiny));
    return std::clamp (db, 0.0f, maxLossDb);
}

float MonoLossCapture::levelDb (const Cell& cell)
{
    return 10.0f * std::log10 (cell.mean() + tiny);
}

float MonoLossCapture::gatePower() const
{
    if (! loudestKnown)
    {
        loudest = 0.0f;

        for (int age = 0; age < count; ++age)
        {
            const auto* cell = moment (age);

            for (int b = 0; b < numBands; ++b)
                loudest = std::max (loudest, cell[b].mean());
        }

        loudestKnown = true;
    }

    const auto silence = std::pow (10.0f, silenceDb / 10.0f);
    return std::max (silence, loudest * std::pow (10.0f, -gateBelowLoudestDb / 10.0f));
}

bool MonoLossCapture::read (int age, int band, MonoLossReading& out) const
{
    if (age < 0 || age >= count || band < 0 || band >= numBands)
        return false;

    const auto& cell = moment (age)[band];

    out.secondsAgo = (double) age * getSecondsPerMoment();
    out.hz = bandHz[(size_t) band];
    out.dbLeft = 10.0f * std::log10 (cell.left + tiny);
    out.dbRight = 10.0f * std::log10 (cell.right + tiny);
    out.lossDb = lossDb (cell);
    out.significant = cell.mean() >= gatePower();
    return true;
}

void MonoLossCapture::colourFor (const Cell& cell, float sensitivityDb, float gate, float& r, float& g, float& b)
{
    const auto level = std::clamp ((levelDb (cell) + sensitivityDb - darkDb) / (brightDb - darkDb), 0.0f, 1.0f);
    const auto brightness = level * std::sqrt (level);

    // 0 = no more loss than ordinary, 1 = (nearly) cancelled. Fades in over the first
    // few dB above the gate, so a flagged area has no hard edge.
    const auto aboveGate = std::clamp (10.0f * std::log10 ((cell.mean() + tiny) / (gate + tiny)) / gateFadeDb, 0.0f, 1.0f);
    const auto fault = aboveGate * std::clamp ((lossDb (cell) - ordinaryLossDb) / (redLossDb - ordinaryLossDb), 0.0f, 1.0f);

    constexpr float blue[] { 0.20f, 0.66f, 1.00f };
    constexpr float amber[] { 1.00f, 0.72f, 0.16f };
    constexpr float red[] { 1.00f, 0.16f, 0.22f };

    const auto* from = fault < 0.5f ? blue : amber;
    const auto* to = fault < 0.5f ? amber : red;
    const auto t = fault < 0.5f ? fault * 2.0f : fault * 2.0f - 1.0f;

    r = brightness * (from[0] + t * (to[0] - from[0]));
    g = brightness * (from[1] + t * (to[1] - from[1]));
    b = brightness * (from[2] + t * (to[2] - from[2]));
}

void MonoLossCapture::buildMesh (float left, float right, float bottom, float top, float sensitivityDb,
                                 std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices) const
{
    if (count < 2)
        return;

    const auto gate = gatePower();
    const auto base = (std::uint32_t) vertices.size();

    // One vertex in the middle of every cell; the colours blend from one to the next.
    for (int age = 0; age < count; ++age)
    {
        const auto* cell = moment (age);
        const auto x = right - (right - left) * ((float) age + 0.5f) / (float) capacity;

        for (int b = 0; b < numBands; ++b)
        {
            const auto y = bottom + (top - bottom) * ((float) b + 0.5f) / (float) numBands;

            Vertex v { x, y, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f };
            colourFor (cell[b], sensitivityDb, gate, v.r, v.g, v.b);
            vertices.push_back (v);
        }
    }

    for (int age = 0; age + 1 < count; ++age)
    {
        for (int b = 0; b + 1 < numBands; ++b)
        {
            const auto a = base + (std::uint32_t) (age * numBands + b);
            const auto next = a + (std::uint32_t) numBands;

            for (const auto index : { a, a + 1, next, next, a + 1, next + 1 })
                indices.push_back (index);
        }
    }
}

} // namespace capsule
