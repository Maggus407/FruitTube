#pragma once

#include <array>
#include <complex>
#include <vector>

namespace capsule
{

enum class Mode
{
    frequency = 0, // bass at the bottom, treble at the top, width per side = level of that channel
    phase = 1,     // vectorscope trace: sideways = stereo difference, up/down = mono sum
    spikes = 2     // peak level per direction around the full circle
};

/** One point of a slice, inside the unit circle. x < 0 is left, y > 0 is up. */
struct Point
{
    float x = 0.0f;
    float y = 0.0f;
    float intensity = 1.0f; // 0..1, drives brightness
};

/** The shape drawn for one moment of sound. */
struct Slice
{
    std::vector<Point> points;
    bool closed = false; // true: the last point connects back to the first
    bool filled = false; // true: point i and point size-1-i face each other and the area between them is solid
};

/** Where frequencies and levels land in the frequency-mode picture. The drawing, the
    scales and the mouse readout all go through this, so they cannot disagree. */
struct FrequencyScale
{
    static constexpr float floorDb = -66.0f; // quietest level that is still drawn
    static constexpr float bottomY = -0.92f; // height of the lowest frequency
    static constexpr float topY = 0.92f;     // height of the highest frequency

    explicit FrequencyScale (double sampleRate = 48000.0);

    float yForFrequency (double hz) const; // outside minHz..maxHz the result leaves bottomY..topY
    double frequencyForY (float y) const;

    /** Music carries less energy in the treble; the picture is tilted by 3 dB per octave
        around 1 kHz so its top is not permanently thinner than its bottom. */
    static float tiltDb (double hz);

    /** How far out (0..1) a level of db dBFS is drawn at that frequency. */
    static float levelFor (float db, float sensitivityDb, double hz);

    /** The level in dBFS that is drawn that far out; the inverse of levelFor. */
    static float dbFor (float level, float sensitivityDb, double hz);

    /** Sideways position of a level at height y (right-hand side; negate for the left). */
    static float xFor (float level, float y);

    /** The closed line on which a level of db dBFS lies at every frequency. */
    void levelOutline (float db, float sensitivityDb, float intensity, Slice& out) const;

    double minHz = 30.0;
    double maxHz = 18000.0;
};

/** Turns a window of stereo samples into a Slice. No allocation after construction
    as long as the same Slice objects are reused. */
class SliceAnalyzer
{
public:
    static constexpr int maxWindowSize = 16384; // samples expected by analyze()
    static constexpr int minFftSize = 1024;
    static constexpr int maxFftSize = maxWindowSize;
    static constexpr int defaultFftSize = 4096;
    static constexpr int timeWindow = 2048; // phase and spikes look at this many samples
    static constexpr int maxBands = 512;    // frequency mode: bands per side at most
    static constexpr int historyBands = 96; // frequency mode: bands per side of the calmer outline for the history
    static constexpr float historySmoothingOctaves = 1.0f / 6.0f;
    static constexpr int numTracePoints = 256;
    static constexpr int numSpikeBins = 72;

    SliceAnalyzer();

    void setSampleRate (double newSampleRate);

    /** Frequency mode: how many samples one spectrum covers. A power of two between
        minFftSize and maxFftSize; larger separates neighbouring frequencies better
        but follows changes more slowly. */
    void setFftSize (int newSize);
    int getFftSize() const { return fftSize; }
    int getNumBands() const { return numBands; } // per side

    /** Frequency mode: the drawn outline is averaged over this width (in octaves) around
        each frequency, which calms a spiky spectrum. 0 = off. The readout is not affected. */
    void setSmoothing (float octaves) { smoothingOctaves = octaves > 0.0f ? octaves : 0.0f; }

    void reset();

    /** left/right must each hold maxWindowSize samples, oldest first.
        gain is a linear factor applied to the display only.
        seconds is the time since the previous call; the smoothing follows real time,
        so the picture behaves the same at any frame rate. */
    void analyze (Mode mode, const float* left, const float* right, float gain, double seconds, Slice& out);

    /** Frequency mode: the highest level each band reached lately, in the same layout
        as the slice from analyze(). */
    void peakOutline (Slice& out);

    /** Frequency mode: the slice from analyze() again, but with fewer points and smoothed
        more, for the copies that travel down the capsule. */
    void historyOutline (Slice& out);

    static constexpr float measurementFloorDb = -120.0f; // what silence measures as
    static constexpr float readoutFloorDb = -90.0f;      // quieter than this reads as -infinity

    /** Frequency mode: the measured level at height y. Returns false outside the picture.
        The levels are in dBFS (a full-scale sine reads 0). They are kept apart from the
        picture, so sensitivity, tilt and the edges of the drawing do not change them;
        a band below readoutFloorDb reads -infinity. */
    bool readout (float y, double& hz, float& dbLeft, float& dbRight) const;

    const FrequencyScale& getScale() const { return scale; }

private:
    void analyzeFrequency (const float* left, const float* right, float gain, double seconds, Slice& out);
    void analyzePhase (const float* left, const float* right, float gain, Slice& out);
    void analyzeSpikes (const float* left, const float* right, float gain, float steps, Slice& out);

    void updateWindow();
    void updateBands();
    void fft();
    void powerSpectrum (const float* samples, std::vector<float>& power);
    float bandPower (const std::vector<float>& power, int band) const;
    void smoothed (const std::vector<float>& level, float octaves, std::vector<float>& result);
    void outline (const std::vector<float>& right, const std::vector<float>& left, float octaves, int bandsToDraw, Slice& out);

    double sampleRate = 48000.0;
    FrequencyScale scale;
    int fftSize = defaultFftSize;
    int numBands = 0;
    float smoothingOctaves = 0.0f;

    std::vector<float> window;
    std::vector<std::complex<float>> twiddles; // for maxFftSize; smaller sizes skip entries
    std::vector<std::complex<float>> fftBuffer;
    std::vector<float> powerL, powerR;

    // One entry per band; only the first numBands are in use.
    std::vector<float> bandLo, bandHi, bandHz, bandY;
    std::vector<float> levelL, levelR; // as drawn: 0..1, with sensitivity and tilt
    std::vector<float> dbL, dbR;       // as measured: dBFS, for the readout
    std::vector<float> peakL, peakR, peakHeldL, peakHeldR;
    std::vector<float> drawnL, drawnR; // scratch: the levels after smoothing
    std::vector<double> runningPower;  // scratch for smoothed()

    std::array<float, numSpikeBins> spikeLevel {}, spikePeak {};
};

} // namespace capsule
