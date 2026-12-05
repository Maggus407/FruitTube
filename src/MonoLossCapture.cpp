#include "MonoLossCapture.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace capsule
{

namespace
{
constexpr int baseFftSize = 16384;   // bins about 3 Hz apart at 48 kHz
constexpr int largestFftSize = 65536; // higher sample rates get a longer FFT, so the time it covers stays the same
constexpr int hopsPerFft = 16;       // a moment about every 21 ms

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
    inputBar.resize ((size_t) largestFftSize);
    inputBeat.resize ((size_t) largestFftSize);
    spectrumL.resize ((size_t) largestFftSize);
    spectrumR.resize ((size_t) largestFftSize);
    bandFirstBin.resize ((size_t) numBands);
    bandLastBin.resize ((size_t) numBands);
    bandHz.resize ((size_t) numBands);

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

void MonoLossCapture::setMaxSeconds (double seconds)
{
    maxSeconds = std::max (1.0, seconds);
    configure();
}

void MonoLossCapture::configure()
{
    fftSize = baseFftSize;

    while (fftSize < largestFftSize && sampleRate * (double) baseFftSize > 50000.0 * (double) fftSize)
        fftSize *= 2;

    hop = fftSize / hopsPerFft;
    // A longer Hann window separates bass notes. Pad its final quarter with zeros
    // to use a radix-2 FFT while retaining brief cancellation events.
    windowSize = fftSize * 3 / 4;
    capacity = (int) std::ceil (maxSeconds * sampleRate / (double) hop);
    blocks.clear();
    blocks.resize ((size_t) (capacity / momentsPerBlock + 1));

    for (int i = 0; i < windowSize; ++i)
        window[(size_t) i] = 0.5f - 0.5f * std::cos (2.0f * 3.14159265358979323846f * (float) i / (float) windowSize);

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
    std::fill (inputBar.begin(), inputBar.end(), 0.0f);
    std::fill (inputBeat.begin(), inputBeat.end(), 0.0f);
    inputFill = windowSize - hop;
    first = 0;
    count = 0;
    loudest = 0.0f;

    for (auto& block : blocks) // hands the memory back
        block.reset();
}

MonoLossCapture::Moment& MonoLossCapture::slot (Index index) const
{
    const auto place = (size_t) (index % capacity);
    return blocks[place / momentsPerBlock][place % momentsPerBlock];
}

bool MonoLossCapture::worse (const Cell& candidate, const Cell& than)
{
    const auto a = candidate.excessLoss(), b = than.excessLoss();
    return a > b || (! (a < b) && candidate.mean() > than.mean());
}

void MonoLossCapture::push (const float* left, const float* right, int numSamples, const float* bar, const float* beat)
{
    const auto placeKnown = bar != nullptr && beat != nullptr;

    while (numSamples > 0)
    {
        const auto take = std::min (numSamples, windowSize - inputFill);

        std::copy_n (left, take, inputL.begin() + inputFill);
        std::copy_n (right, take, inputR.begin() + inputFill);

        if (placeKnown)
        {
            std::copy_n (bar, take, inputBar.begin() + inputFill);
            std::copy_n (beat, take, inputBeat.begin() + inputFill);
            bar += take;
            beat += take;
        }
        else
        {
            std::fill_n (inputBar.begin() + inputFill, take, 0.0f);
        }

        inputFill += take;
        left += take;
        right += take;
        numSamples -= take;

        if (inputFill == windowSize)
        {
            measureMoment();

            std::copy (inputL.begin() + hop, inputL.begin() + windowSize, inputL.begin());
            std::copy (inputR.begin() + hop, inputR.begin() + windowSize, inputR.begin());
            std::copy (inputBar.begin() + hop, inputBar.begin() + windowSize, inputBar.begin());
            std::copy (inputBeat.begin() + hop, inputBeat.begin() + windowSize, inputBeat.begin());
            inputFill = windowSize - hop;
        }
    }
}

void MonoLossCapture::measureMoment()
{
    for (int i = 0; i < windowSize; ++i)
    {
        spectrumL[(size_t) i] = { inputL[(size_t) i] * window[(size_t) i], 0.0f };
        spectrumR[(size_t) i] = { inputR[(size_t) i] * window[(size_t) i], 0.0f };
    }

    std::fill (spectrumL.begin() + windowSize, spectrumL.begin() + fftSize, 0.0f);
    std::fill (spectrumR.begin() + windowSize, spectrumR.begin() + fftSize, 0.0f);

    fft.transform (spectrumL.data(), fftSize);
    fft.transform (spectrumR.data(), fftSize);

    // Integrated one-sided Hann power, accounting for the zero padding.
    const auto powerScale = 16.0f / ((float) windowSize * (float) fftSize * hannPowerSum);

    // A full recording lets go of its oldest moment.
    if (count == capacity)
    {
        ++first;
        --count;
    }

    const auto index = getEndIndex();
    const auto place = (size_t) (index % capacity);

    if (auto& block = blocks[place / momentsPerBlock]; block == nullptr)
        block = std::make_unique<Moment[]> ((size_t) momentsPerBlock);

    auto& moment = slot (index);

    // The window weighs its middle most, so that is the place in the song the moment stands for.
    moment.bar = inputBar[(size_t) windowSize / 2];
    moment.beat = inputBeat[(size_t) windowSize / 2];
    moment.worst = {};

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

        const Cell cell { left * powerScale, right * powerScale, mono * powerScale };
        moment.cells[(size_t) b] = cell;
        loudest = std::max (loudest, cell.mean());

        if (worse (cell, moment.worst))
            moment.worst = cell;
    }

    ++count;
}

MonoLossCapture::Index MonoLossCapture::momentsPerColumn (double spanMoments, int plotWidth)
{
    return std::max ((Index) 1, (Index) std::ceil (spanMoments / (double) std::max (1, plotWidth)));
}

MonoLossCapture::Index MonoLossCapture::worstBetween (Index from, Index to, int band) const
{
    from = std::max (from, getFirstIndex());
    to = std::min (to, getEndIndex());

    if (from >= to)
        return -1;

    auto best = from;

    for (auto i = from + 1; i < to; ++i)
        if (worse (momentAt (i).cells[(size_t) band], momentAt (best).cells[(size_t) band]))
            best = i;

    return best;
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
    const auto silence = std::pow (10.0f, silenceDb / 10.0f);
    return std::max (silence, loudest * std::pow (10.0f, -gateBelowLoudestDb / 10.0f));
}

bool MonoLossCapture::readAt (Index index, int band, MonoLossReading& out) const
{
    if (index < getFirstIndex() || index >= getEndIndex() || band < 0 || band >= numBands)
        return false;

    const auto& moment = momentAt (index);
    const auto& cell = moment.cells[(size_t) band];

    out.secondsAgo = (double) (getEndIndex() - 1 - index) * getSecondsPerMoment();
    out.seconds = (double) index * getSecondsPerMoment();
    out.hz = bandHz[(size_t) band];
    out.dbLeft = 10.0f * std::log10 (cell.left + tiny);
    out.dbRight = 10.0f * std::log10 (cell.right + tiny);
    out.lossDb = lossDb (cell);
    out.significant = cell.mean() >= gatePower();
    out.bar = (int) std::lround (moment.bar);
    out.beat = out.bar > 0 ? moment.beat : 0.0f;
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

void MonoLossCapture::buildMesh (float left, float right, float bottom, float top, double endIndex, double spanMoments,
                                 int plotWidth, float sensitivityDb, std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices) const
{
    if (count < 1 || spanMoments <= 0.0)
        return;

    const auto gate = gatePower();
    const auto base = (std::uint32_t) vertices.size();
    const auto perColumn = momentsPerColumn (spanMoments, plotWidth);

    // Columns are counted from the start of the recording, so while the picture moves
    // the same moments stay together. One point sits in the middle of every column and
    // band; the colours blend from one to the next.
    // Those whose middle lies inside the picture, and that hold at least one moment.
    const auto per = (double) perColumn;
    const auto firstColumn = std::max ((Index) std::ceil ((endIndex - spanMoments) / per - 0.5), getFirstIndex() / perColumn);
    const auto lastColumn = std::min ((Index) std::floor (endIndex / per - 0.5), (getEndIndex() - 1) / perColumn);

    auto columns = 0;
    std::array<Cell, numBands> grouped;

    for (auto column = firstColumn; column <= lastColumn; ++column)
    {
        const auto from = column * perColumn;
        const auto middle = (double) from + 0.5 * (double) perColumn;
        const auto x = right - (right - left) * (float) ((endIndex - middle) / spanMoments);

        const auto firstMoment = std::max (from, getFirstIndex());
        const auto endMoment = std::min (from + perColumn, getEndIndex());
        const auto* cells = &momentAt (firstMoment).cells;
        if (endMoment - firstMoment > 1)
        {
            // Read each moment once, keeping the worst event independently for each band.
            grouped = *cells;
            for (auto i = firstMoment + 1; i < endMoment; ++i)
            {
                const auto& next = momentAt (i).cells;
                for (size_t b = 0; b < grouped.size(); ++b)
                    if (worse (next[b], grouped[b]))
                        grouped[b] = next[b];
            }
            cells = &grouped;
        }

        for (int b = 0; b < numBands; ++b)
        {
            const auto y = bottom + (top - bottom) * ((float) b + 0.5f) / (float) numBands;
            Vertex v { x, y, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f };
            colourFor ((*cells)[(size_t) b], sensitivityDb, gate, v.r, v.g, v.b);
            vertices.push_back (v);
        }

        ++columns;
    }

    for (int column = 0; column + 1 < columns; ++column)
    {
        for (int b = 0; b + 1 < numBands; ++b)
        {
            const auto a = base + (std::uint32_t) (column * numBands + b);
            const auto next = a + (std::uint32_t) numBands;

            for (const auto index : { a, a + 1, next, next, a + 1, next + 1 })
                indices.push_back (index);
        }
    }
}

void MonoLossCapture::buildOverview (float left, float right, float bottom, float top, float sensitivityDb,
                                     std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices) const
{
    if (count < 1)
        return;

    const auto gate = gatePower();
    const auto columns = std::min (count, overviewColumns);

    for (int column = 0; column < columns; ++column)
    {
        const auto from = getFirstIndex() + (Index) column * count / columns;
        const auto to = getFirstIndex() + (Index) (column + 1) * count / columns;

        auto worst = momentAt (from).worst;

        for (auto i = from + 1; i < to; ++i)
            if (worse (momentAt (i).worst, worst))
                worst = momentAt (i).worst;

        auto r = 0.0f, g = 0.0f, b = 0.0f;
        colourFor (worst, sensitivityDb, gate, r, g, b);

        const auto x0 = left + (right - left) * (float) column / (float) columns;
        const auto x1 = left + (right - left) * (float) (column + 1) / (float) columns;
        const auto base = (std::uint32_t) vertices.size();

        for (const auto& corner : { std::pair { x0, bottom }, std::pair { x1, bottom }, std::pair { x1, top }, std::pair { x0, top } })
            vertices.push_back ({ corner.first, corner.second, r, g, b, 1.0f, 0.0f, 1.0f });

        for (const auto index : { 0u, 1u, 2u, 0u, 2u, 3u })
            indices.push_back (base + index);
    }
}

} // namespace capsule
