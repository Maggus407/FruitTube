#pragma once

#include "Fft.h"
#include "SliceAnalyzer.h"
#include "TunnelScene.h"

#include <complex>
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace capsule
{

/** What was measured at one moment in one frequency band. */
struct MonoLossReading
{
    double secondsAgo = 0.0; // before the newest moment of the capture
    double seconds = 0.0;    // since the recording started
    double hz = 0.0;         // centre of the band
    float dbLeft = 0.0f;     // dBFS; a full-scale sine reads 0
    float dbRight = 0.0f;
    float lossDb = 0.0f;     // see MonoLossCapture::lossDb
    bool significant = false; // loud enough, compared with the rest of the capture, for the loss to matter
    int bar = 0;             // place in the song, if the host told us: bar 1 is the first; 0 = not known
    float beat = 0.0f;       // beat within that bar, 1 = its start; 2.5 = halfway through the second beat
};

/** Records stereo sound as measurements: per moment and frequency band the power of the
    left channel, of the right channel and of their mono sum. It keeps up to
    getMaxSeconds() of it; after that the oldest moments make room for new ones.

    A moment is taken every fixed number of samples, so its place in time does not depend
    on how fast the picture is drawn. The values are measured levels: nothing of the
    display (sensitivity, tilt, smoothing) is in them.

    Every moment has an index that counts up from 0 at the start of the recording and
    never changes, however much is recorded after it.

    The memory for the moments is taken in blocks as the recording grows (about 6.5 MB
    per minute), inside push(); so push() is not for the audio thread. */
class MonoLossCapture
{
public:
    using Index = long long;

    static constexpr int numBands = 192;
    static constexpr double defaultMaxSeconds = 900.0;
    static constexpr float maxLossDb = 60.0f;      // a complete cancellation reads this
    static constexpr float ordinaryLossDb = 3.0f;  // one-sided or unrelated left/right lose this much; not a fault
    static constexpr float silenceDb = -90.0f;     // quieter than this there is nothing to read
    static constexpr float gateBelowLoudestDb = 36.0f; // bands this far under the loudest one ever recorded are not highlighted
    static constexpr int overviewColumns = 320;    // the overview has at most this many points across

    /** Powers, linear; 1 = a full-scale sine. mono is the power of (L + R) / 2. */
    struct Cell
    {
        float left = 0.0f, right = 0.0f, mono = 0.0f;

        float mean() const { return 0.5f * (left + right); }

        /** The power that goes missing in mono beyond the ordinary 3 dB; 0 if none does. */
        float excessLoss() const { return std::max (0.0f, mean() - 2.0f * mono); }
    };

    MonoLossCapture();

    void setSampleRate (double newSampleRate); // a change empties the recording
    void setMaxSeconds (double seconds);       // empties the recording
    double getMaxSeconds() const { return maxSeconds; }
    void clear();

    /** Adds audio. Every getSamplesPerMoment() samples one moment is measured.
        bar and beat, if given, say for every sample where in the song it was played
        (see MonoLossReading); a moment remembers the place of the middle of its window. */
    void push (const float* left, const float* right, int numSamples,
               const float* bar = nullptr, const float* beat = nullptr);

    int getNumMoments() const { return count; }   // held right now, at most getCapacity()
    int getCapacity() const { return capacity; }  // moments in getMaxSeconds()
    Index getFirstIndex() const { return first; } // the oldest moment still held
    Index getEndIndex() const { return first + count; } // one past the newest
    int getSamplesPerMoment() const { return hop; }
    int getWindowSize() const { return windowSize; }
    double getSecondsPerMoment() const { return (double) hop / sampleRate; }

    /** The numBands cells of a moment. age 0 is the newest, getNumMoments() - 1 the oldest. */
    const Cell* moment (int age) const { return momentAt (getEndIndex() - 1 - age).cells.data(); }

    /** Returns false if there is no such moment or band. */
    bool read (int age, int band, MonoLossReading& out) const { return readAt (getEndIndex() - 1 - age, band, out); }
    bool readAt (Index index, int band, MonoLossReading& out) const;

    /** Of the moments from..to (to not included) that are held, the one where this band
        loses the most in mono; if none loses anything, the loudest. -1 if none is held. */
    Index worstBetween (Index from, Index to, int band) const;

    /** When the picture shows spanMoments across, one point of it stands for this many moments. */
    static Index momentsPerColumn (double spanMoments, int plotWidth);

    double bandFrequency (int band) const { return bandHz[(size_t) band]; }

    /** How much quieter the mono sum (L + R) / 2 is than the average of left and right,
        in dB, 0..maxLossDb. Identical channels: 0. One channel only, or two unrelated
        channels of equal level: 3. Equal channels with opposite polarity: maxLossDb. */
    static float lossDb (const Cell&);

    /** Mean power of left and right as dBFS. */
    static float levelDb (const Cell&);

    /** Bands with a mean power under this are too quiet, next to the loudest band of the
        recording, for their loss to be worth pointing out. */
    float gatePower() const;

    /** Colour of a cell: brightness follows the level (sensitivityDb shifts it, for the
        picture only), the hue turns from blue over amber to red as the loss grows past
        ordinaryLossDb. Cells under the gate (a mean power) keep the blue. */
    static void colourFor (const Cell&, float sensitivityDb, float gate, float& r, float& g, float& b);

    /** A stretch of the recording as a picture: time runs to the right, frequency bottom
        to top. The right edge is the start of moment endIndex, the picture is spanMoments
        wide. If that is more than plotWidth, neighbouring moments share a point, which
        shows the worst of them (see worstBetween). Appends to the mesh. Positions are in
        normalised device coordinates. */
    void buildMesh (float left, float right, float bottom, float top, double endIndex, double spanMoments,
                    int plotWidth, float sensitivityDb, std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices) const;

    /** Everything that is held as one narrow strip, oldest at the left: per stretch of time
        the colour of the band that loses the most in mono. Appends to the mesh. */
    void buildOverview (float left, float right, float bottom, float top, float sensitivityDb,
                        std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices) const;

private:
    struct Moment
    {
        std::array<Cell, numBands> cells;
        Cell worst;                    // the cell that stands for the whole moment in the overview
        float bar = 0.0f, beat = 0.0f; // place in the song
    };

    static constexpr int momentsPerBlock = 512;

    void configure();
    void measureMoment();
    Moment& slot (Index index) const;
    const Moment& momentAt (Index index) const { return slot (index); }
    static bool worse (const Cell& candidate, const Cell& than);

    double sampleRate = 48000.0;
    double maxSeconds = defaultMaxSeconds;
    FrequencyScale scale;
    int fftSize = 0, windowSize = 0, hop = 0, capacity = 0;

    Fft fft;
    std::vector<float> window;
    std::vector<float> inputL, inputR; // the newest windowSize samples, oldest first
    std::vector<float> inputBar, inputBeat; // where in the song each of them was played
    int inputFill = 0;
    std::vector<std::complex<float>> spectrumL, spectrumR;

    std::vector<int> bandFirstBin, bandLastBin;
    std::vector<double> bandHz;

    // A ring of capacity moments: moment i lives in place i % capacity.
    std::vector<std::unique_ptr<Moment[]>> blocks;
    Index first = 0;
    int count = 0;

    float loudest = 0.0f; // the highest mean band power since the recording started
};

} // namespace capsule
