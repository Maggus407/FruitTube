#pragma once

#include <juce_audio_utils/juce_audio_utils.h>

#include <array>
#include <atomic>
#include <vector>

/** Passes audio through unchanged and hands a copy of it to the display. */
class CapsuleScopeProcessor final : public juce::AudioProcessor
{
public:
    CapsuleScopeProcessor();
    ~CapsuleScopeProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    /** Called by the display (one reader only). Copies up to maxSamples of the audio
        that arrived since the last call; returns how many were copied.
        bar and beat receive, per sample, where in the song it was played: bar 1 is the
        first bar, beat 1 the start of a bar; bar 0 = the host is not playing or did not say. */
    int readSamples (float* left, float* right, float* bar, float* beat, int maxSamples);

    double getDisplaySampleRate() const { return displaySampleRate.load(); }

    juce::AudioProcessorValueTreeState apvts;

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameters();

    static constexpr int fifoSize = 1 << 15;
    juce::AbstractFifo fifo { fifoSize };
    std::array<std::vector<float>, 4> fifoData; // left, right, bar, beat
    std::atomic<double> displaySampleRate { 48000.0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CapsuleScopeProcessor)
};
