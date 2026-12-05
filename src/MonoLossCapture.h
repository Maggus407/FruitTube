#pragma once

#include "Fft.h"
#include "SliceAnalyzer.h"
#include "TunnelScene.h"

#include <complex>
#include <cstdint>
#include <vector>

namespace capsule
{

/** What was measured at one moment in one frequency band. */
struct MonoLossReading
{
    double secondsAgo = 0.0; // before the newest moment of the capture
    double hz = 0.0;         // centre of the band
    float dbLeft = 0.0f;     // dBFS; a full-scale sine reads 0
    float dbRight = 0.0f;
    float lossDb = 0.0f;     // see MonoLossCapture::lossDb
    bool significant = false; // loud enough, compared with the rest of the capture, for the loss to matter
};

/** Keeps the last few seconds of stereo sound as measurements: per moment and frequency
    band the power of the left channel, of the right channel and of their mono sum.

    A moment is taken every fixed number of samples, so its place in time does not depend
    on how fast the picture is drawn. The values are measured levels: nothing of the
    display (sensitivity, tilt, smoothing) is in them. No allocation after construction. */
class MonoLossCapture
{
public:
    static constexpr int numBands = 96;
    static constexpr double captureSeconds = 5.0;
    static constexpr float maxLossDb = 60.0f;      // a complete cancellation reads this
    static constexpr float ordinaryLossDb = 3.0f;  // one-sided or unrelated left/right lose this much; not a fault
    static constexpr float silenceDb = -90.0f;     // quieter than this there is nothing to read
    static constexpr float gateBelowLoudestDb = 36.0f; // bands this far under the loudest one are not highlighted

    /** Powers, linear; 1 = a full-scale sine. mono is the power of (L + R) / 2. */
    struct Cell
    {
        float left = 0.0f, right = 0.0f, mono = 0.0f;

        float mean() const { return 0.5f * (left + right); }
    };

    MonoLossCapture();

    void setSampleRate (double newSampleRate); // a change empties the capture
    void clear();

    /** Adds audio. Every getSamplesPerMoment() samples one moment is measured. */
    void push (const float* left, const float* right, int numSamples);

    int getNumMoments() const { return count; }   // measured so far, at most getCapacity()
    int getCapacity() const { return capacity; }  // moments in captureSeconds
    int getSamplesPerMoment() const { return hop; }
    int getFftSize() const { return fftSize; }
    double getSecondsPerMoment() const { return (double) hop / sampleRate; }

    /** The numBands cells of a moment. age 0 is the newest, getNumMoments() - 1 the oldest. */
    const Cell* moment (int age) const;

    /** Returns false if there is no such moment or band. */
    bool read (int age, int band, MonoLossReading& out) const;

    double bandFrequency (int band) const { return bandHz[(size_t) band]; }

    /** Where a frequency sits between the lowest (0) and the highest (1) band. */
    float positionForFrequency (double hz) const;

    /** How much quieter the mono sum (L + R) / 2 is than the average of left and right,
        in dB, 0..maxLossDb. Identical channels: 0. One channel only, or two unrelated
        channels of equal level: 3. Equal channels with opposite polarity: maxLossDb. */
    static float lossDb (const Cell&);

    /** Mean power of left and right as dBFS. */
    static float levelDb (const Cell&);

    /** Bands with a mean power under this are too quiet, next to the loudest band of the
        capture, for their loss to be worth pointing out. */
    float gatePower() const;

    /** Colour of a cell: brightness follows the level (sensitivityDb shifts it, for the
        picture only), the hue turns from blue over amber to red as the loss grows past
        ordinaryLossDb. Cells under the gate (a mean power) keep the blue. */
    static void colourFor (const Cell&, float sensitivityDb, float gate, float& r, float& g, float& b);

    /** The capture as a picture: time runs left (oldest) to right (newest) across the
        whole capacity, frequency bottom to top. Appends to the mesh. Positions are in
        normalised device coordinates. */
    void buildMesh (float left, float right, float bottom, float top, float sensitivityDb,
                    std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices) const;

private:
    void configure();
    void measureMoment();

    double sampleRate = 48000.0;
    FrequencyScale scale;
    int fftSize = 0, hop = 0, capacity = 0;

    Fft fft;
    std::vector<float> window;
    std::vector<float> inputL, inputR; // the newest fftSize samples, oldest first
    int inputFill = 0;
    std::vector<std::complex<float>> spectrumL, spectrumR;

    std::vector<int> bandFirstBin, bandLastBin;
    std::vector<double> bandHz;

    std::vector<Cell> cells; // ring of moments, numBands cells each
    int head = 0;            // index of the oldest moment
    int count = 0;

    mutable float loudest = 0.0f;
    mutable bool loudestKnown = false;
};

} // namespace capsule
