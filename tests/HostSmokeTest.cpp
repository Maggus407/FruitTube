// Loads the built VST3 the way a DAW does and checks the basics a host relies on:
// audio passes through untouched, settings survive save/restore, the window opens and closes.
//
// usage: HostSmokeTest <path to CapsuleScope.vst3> [--no-editor]

#include <juce_audio_utils/juce_audio_utils.h>

#include <cstdio>

namespace
{
int failures = 0;

void check (bool condition, const juce::String& what)
{
    std::printf ("%s  %s\n", condition ? "ok  " : "FAIL", what.toRawUTF8());
    std::fflush (stdout);

    if (! condition)
        ++failures;
}

// A host that is playing: 120 bpm in 4/4, wherever the test has moved it to.
struct PlayingHost final : juce::AudioPlayHead
{
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying (true);
        info.setBpm (120.0);
        info.setTimeSignature (TimeSignature { 4, 4 });
        info.setPpqPosition (quarters);
        info.setPpqPositionOfLastBarStart (std::floor (quarters / 4.0) * 4.0);
        return info;
    }

    void advance (int numSamples, double sampleRate) { quarters += 2.0 * numSamples / sampleRate; }

    double quarters = 64.0; // bar 17
};

juce::AudioProcessorParameter* findParameter (juce::AudioPluginInstance& plugin, const juce::String& name)
{
    for (auto* parameter : plugin.getParameters())
        if (parameter->getName (64) == name)
            return parameter;

    return nullptr;
}

bool passesAudioThrough (juce::AudioPluginInstance& plugin, double sampleRate, int blockSize)
{
    plugin.releaseResources();
    plugin.setRateAndBufferSizeDetails (sampleRate, blockSize);
    plugin.prepareToPlay (sampleRate, blockSize);

    juce::Random random (42);
    juce::AudioBuffer<float> buffer (2, blockSize), reference (2, blockSize);
    juce::MidiBuffer midi;
    auto identical = true;

    for (int block = 0; block < 50; ++block)
    {
        for (int channel = 0; channel < 2; ++channel)
            for (int i = 0; i < blockSize; ++i)
                buffer.setSample (channel, i, random.nextFloat() * 2.0f - 1.0f);

        reference.makeCopyOf (buffer);
        plugin.processBlock (buffer, midi);

        for (int channel = 0; channel < 2; ++channel)
            for (int i = 0; i < blockSize; ++i)
                identical = identical && juce::exactlyEqual (buffer.getSample (channel, i), reference.getSample (channel, i));
    }

    return identical;
}
} // namespace

int main (int argc, char* argv[])
{
    if (argc < 2)
    {
        std::printf ("usage: HostSmokeTest <path to .vst3> [--no-editor]\n");
        return 2;
    }

    const auto pluginPath = juce::String::fromUTF8 (argv[1]);
    const auto testEditor = ! (argc > 2 && juce::String (argv[2]) == "--no-editor");

    juce::ScopedJuceInitialiser_GUI juceInitialiser;

    {
        juce::VST3PluginFormat format;
        juce::OwnedArray<juce::PluginDescription> descriptions;
        format.findAllTypesForFile (descriptions, pluginPath);
        check (descriptions.size() == 1, "host finds exactly one plugin in " + pluginPath);

        if (descriptions.isEmpty())
            return 1;

        check (! descriptions[0]->isInstrument, "plugin is reported as an effect, not an instrument");

        juce::String error;
        auto plugin = format.createInstanceFromDescription (*descriptions[0], 48000.0, 512, error);
        check (plugin != nullptr, "plugin loads" + (error.isEmpty() ? juce::String() : " (" + error + ")"));

        if (plugin == nullptr)
            return 1;

        check (plugin->getTotalNumInputChannels() == 2 && plugin->getTotalNumOutputChannels() == 2, "stereo in, stereo out");

        for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
            for (const auto blockSize : { 16, 512, 4096 })
                check (passesAudioThrough (*plugin, sampleRate, blockSize),
                       "audio unchanged at " + juce::String (sampleRate) + " Hz, block " + juce::String (blockSize));

        auto* mode = findParameter (*plugin, "Mode");
        auto* speed = findParameter (*plugin, "Speed");
        check (mode != nullptr && speed != nullptr && findParameter (*plugin, "Sensitivity") != nullptr,
               "host sees Mode, Speed and Sensitivity");

        if (mode != nullptr && speed != nullptr)
        {
            check (mode->getNumSteps() == 4, "Mode has exactly four choices");

            mode->setValue (1.0f); // Mono
            speed->setValue (0.8f);

            juce::MemoryBlock saved;
            plugin->getStateInformation (saved);

            mode->setValue (0.0f);
            speed->setValue (0.1f);
            plugin->setStateInformation (saved.getData(), (int) saved.getSize());
            juce::MessageManager::getInstance()->runDispatchLoopUntil (200);

            check (std::abs (mode->getValue() - 1.0f) < 0.01f && std::abs (speed->getValue() - 0.8f) < 0.01f,
                   "settings come back after save and restore");
        }

        if (testEditor)
        {
            check (plugin->hasEditor(), "plugin has a window");

            plugin->releaseResources();
            plugin->setRateAndBufferSizeDetails (48000.0, 512);
            plugin->prepareToPlay (48000.0, 512);

            // One round per mode, so every view gets drawn: Frequency, Phase, Spikes, Mono.
            for (int round = 1; round <= 4; ++round)
            {
                const auto holdSteps = 20;
                if (mode != nullptr)
                    mode->setValue ((float) (round - 1) / 3.0f);

                std::unique_ptr<juce::AudioProcessorEditor> editor (plugin->createEditorIfNeeded());
                const auto created = editor != nullptr;

                if (created)
                {
                    editor->addToDesktop (juce::ComponentPeer::windowHasTitleBar);
                    editor->setVisible (true);

                    // Keep audio flowing while the window is up, as a DAW that is playing would.
                    juce::AudioBuffer<float> buffer (2, 512);
                    juce::MidiBuffer midi;
                    juce::Random random;
                    PlayingHost host;
                    plugin->setPlayHead (&host);

                    for (int i = 0; i < holdSteps; ++i)
                    {
                        for (int block = 0; block < 4; ++block) // about as much audio as passes in 40 ms
                        {
                            for (int channel = 0; channel < 2; ++channel)
                                for (int s = 0; s < 512; ++s)
                                    buffer.setSample (channel, s, random.nextFloat() - 0.5f);

                            plugin->processBlock (buffer, midi);
                            host.advance (512, 48000.0);
                        }

                        juce::MessageManager::getInstance()->runDispatchLoopUntil (40);
                    }

                    plugin->setPlayHead (nullptr);
                }

                check (created && editor->getWidth() >= 480 && editor->getHeight() >= 360,
                       "window opens and closes, round " + juce::String (round));
            }
        }

        plugin->releaseResources();
    }

    std::printf ("\n%s (%d failed)\n", failures == 0 ? "ALL PASSED" : "FAILURES", failures);
    return failures == 0 ? 0 : 1;
}
