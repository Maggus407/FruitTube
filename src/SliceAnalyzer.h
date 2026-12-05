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
};

/** Turns a window of stereo samples into a Slice. No allocation after construction
    as long as the same Slice objects are reused. */
class SliceAnalyzer
{
public:
    static constexpr int windowSize = 2048; // samples expected by analyze()
    static constexpr int numBands = 64;     // frequency mode: bands per side
    static constexpr int numTracePoints = 256;
    static constexpr int numSpikeBins = 72;

    SliceAnalyzer();

    void setSampleRate (double newSampleRate);
    void reset();

    /** left/right must each hold windowSize samples, oldest first.
        gain is a linear factor applied to the display only.
        seconds is the time since the previous call; the smoothing follows real time,
        so the picture behaves the same at any frame rate. */
    void analyze (Mode mode, const float* left, const float* right, float gain, double seconds, Slice& out);

private:
    void analyzeFrequency (const float* left, const float* right, float gain, float steps, Slice& out);
    void analyzePhase (const float* left, const float* right, float gain, Slice& out);
    void analyzeSpikes (const float* left, const float* right, float gain, float steps, Slice& out);

    void updateBands();
    void powerSpectrum (const float* samples, std::vector<float>& power);
    float bandPower (const std::vector<float>& power, int band) const;

    double sampleRate = 48000.0;

    std::vector<float> window;
    std::vector<std::complex<float>> fftBuffer;
    std::vector<float> powerL, powerR;

    std::array<float, numBands> bandLo {}, bandHi {}, bandTiltDb {};
    std::array<float, numBands> levelL {}, levelR {};
    std::array<float, numSpikeBins> spikeLevel {}, spikePeak {};
};

} // namespace capsule
