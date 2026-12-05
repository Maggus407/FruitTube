#include "PluginProcessor.h"
#include "PluginEditor.h"

CapsuleScopeProcessor::CapsuleScopeProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "state", createParameters())
{
    for (auto& channel : fifoData)
        channel.assign ((size_t) fifoSize, 0.0f);

    // Development aid for the standalone app only: CAPSULESCOPE_START_MODE=0|1|2|3 picks the
    // mode at launch, so each mode can be checked without clicking.
    if (wrapperType == wrapperType_Standalone)
        if (const auto startMode = juce::SystemStats::getEnvironmentVariable ("CAPSULESCOPE_START_MODE", {}); startMode.isNotEmpty())
            if (auto* mode = apvts.getParameter ("mode"))
                mode->setValueNotifyingHost (mode->convertTo0to1 ((float) juce::jlimit (0, 3, startMode.getIntValue())));
}

juce::AudioProcessorValueTreeState::ParameterLayout CapsuleScopeProcessor::createParameters()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    layout.add (std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID { "mode", 1 }, "Mode",
        juce::StringArray { "Frequency", "Phase", "Spikes", "Mono" }, 0));

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "speed", 1 }, "Speed",
        juce::NormalisableRange<float> (0.25f, 3.0f, 0.01f, 0.6f), 1.0f));

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "sensitivity", 1 }, "Sensitivity",
        juce::NormalisableRange<float> (-12.0f, 24.0f, 0.1f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel ("dB")));

    // Frequency mode: samples per spectrum. More = finer frequency detail, slower reaction.
    layout.add (std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID { "detail", 1 }, "Detail",
        juce::StringArray { "1024", "2048", "4096", "8192", "16384" }, 2));

    // Frequency mode: how wide a stretch of neighbouring frequencies the drawn outline is averaged over.
    layout.add (std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID { "smoothing", 1 }, "Smoothing",
        juce::StringArray { "Off", "1/12 oct", "1/6 oct", "1/3 oct" }, 0));

    return layout;
}

void CapsuleScopeProcessor::prepareToPlay (double sampleRate, int)
{
    displaySampleRate.store (sampleRate);
}

bool CapsuleScopeProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto& output = layouts.getMainOutputChannelSet();

    return layouts.getMainInputChannelSet() == output
        && (output == juce::AudioChannelSet::mono() || output == juce::AudioChannelSet::stereo());
}

void CapsuleScopeProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const auto numInputs = getTotalNumInputChannels();
    const auto numSamples = buffer.getNumSamples();

    for (auto channel = numInputs; channel < getTotalNumOutputChannels(); ++channel)
        buffer.clear (channel, 0, numSamples);

    if (numInputs > 0 && numSamples > 0)
    {
        const auto* left = buffer.getReadPointer (0);
        const auto* right = buffer.getReadPointer (numInputs > 1 ? 1 : 0);

        // If the display is closed or slow the FIFO fills up and newer audio is dropped,
        // which only affects the picture.
        const auto scope = fifo.write (juce::jmin (numSamples, fifo.getFreeSpace()));

        std::copy_n (left, scope.blockSize1, fifoData[0].begin() + scope.startIndex1);
        std::copy_n (right, scope.blockSize1, fifoData[1].begin() + scope.startIndex1);
        std::copy_n (left + scope.blockSize1, scope.blockSize2, fifoData[0].begin() + scope.startIndex2);
        std::copy_n (right + scope.blockSize1, scope.blockSize2, fifoData[1].begin() + scope.startIndex2);

        // Where in the song this block is played, so a moment in the Mono view can be found again.
        auto known = false;
        auto firstBar = 0.0, beatInBar = 0.0, beatsPerSample = 0.0, beatsPerBar = 4.0;

        if (auto* head = getPlayHead())
        {
            if (const auto position = head->getPosition(); position.hasValue() && position->getIsPlaying())
            {
                const auto quarters = position->getPpqPosition();
                const auto tempo = position->getBpm();

                if (quarters.hasValue() && tempo.hasValue() && getSampleRate() > 0.0)
                {
                    const auto signature = position->getTimeSignature().orFallback (juce::AudioPlayHead::TimeSignature { 4, 4 });
                    const auto quartersPerBeat = 4.0 / (double) juce::jmax (1, signature.denominator);
                    beatsPerBar = (double) juce::jmax (1, signature.numerator);

                    // Bars are counted as if the whole song had this time signature.
                    const auto quartersPerBar = beatsPerBar * quartersPerBeat;
                    const auto barStart = position->getPpqPositionOfLastBarStart()
                                              .orFallback (std::floor (*quarters / quartersPerBar) * quartersPerBar);

                    firstBar = std::round (barStart / quartersPerBar) + 1.0;
                    beatInBar = (*quarters - barStart) / quartersPerBeat;
                    beatsPerSample = *tempo / 60.0 / getSampleRate() / quartersPerBeat;
                    known = true;
                }
            }
        }

        const auto place = [&] (int start, int count, int offset)
        {
            for (int i = 0; i < count; ++i)
            {
                const auto beats = beatInBar + beatsPerSample * (double) (offset + i);
                const auto bars = std::floor (beats / beatsPerBar);

                fifoData[2][(size_t) (start + i)] = known ? (float) juce::jmax (1.0, firstBar + bars) : 0.0f;
                fifoData[3][(size_t) (start + i)] = (float) (beats - bars * beatsPerBar + 1.0);
            }
        };

        place (scope.startIndex1, scope.blockSize1, 0);
        place (scope.startIndex2, scope.blockSize2, scope.blockSize1);
    }

    // The standalone app listens to an input device; playing that back out would feed back.
    if (wrapperType == wrapperType_Standalone)
        buffer.clear();
}

int CapsuleScopeProcessor::readSamples (float* left, float* right, float* bar, float* beat, int maxSamples)
{
    const auto scope = fifo.read (juce::jmin (maxSamples, fifo.getNumReady()));
    const std::array<float*, 4> destinations { left, right, bar, beat };

    for (size_t i = 0; i < destinations.size(); ++i)
    {
        std::copy_n (fifoData[i].begin() + scope.startIndex1, scope.blockSize1, destinations[i]);
        std::copy_n (fifoData[i].begin() + scope.startIndex2, scope.blockSize2, destinations[i] + scope.blockSize1);
    }

    return scope.blockSize1 + scope.blockSize2;
}

void CapsuleScopeProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    if (const auto xml = apvts.copyState().createXml())
        copyXmlToBinary (*xml, destData);
}

void CapsuleScopeProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (const auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

juce::AudioProcessorEditor* CapsuleScopeProcessor::createEditor()
{
    return new CapsuleScopeEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new CapsuleScopeProcessor();
}
