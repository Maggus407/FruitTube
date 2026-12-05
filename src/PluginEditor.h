#pragma once

#include "PluginProcessor.h"
#include "TunnelRenderer.h"

/** Plugin window: the 3D view on top, then one line saying how to read the active mode,
    then mode buttons, the detail and smoothing choices (in the Mono view: the Freeze
    and Clear buttons instead) and two sliders. */
class CapsuleScopeEditor final : public juce::AudioProcessorEditor
{
public:
    explicit CapsuleScopeEditor (CapsuleScopeProcessor&);
    ~CapsuleScopeEditor() override = default;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void showMode (int index);

    TunnelRenderer tunnel;

    std::array<juce::TextButton, 4> modeButtons;
    juce::TextButton freezeButton { "Freeze" }, clearButton { "Clear" };
    juce::Slider speedSlider, sensitivitySlider;
    juce::ComboBox detailBox, smoothingBox;
    juce::Label speedLabel, sensitivityLabel, detailLabel, smoothingLabel;
    juce::Label modeDescription;
    juce::TooltipWindow tooltips { this };

    // Attachments are declared last so they are destroyed before the controls they drive.
    juce::ParameterAttachment modeAttachment;
    juce::AudioProcessorValueTreeState::SliderAttachment speedAttachment, sensitivityAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> detailAttachment, smoothingAttachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CapsuleScopeEditor)
};
