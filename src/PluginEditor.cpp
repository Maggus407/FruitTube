#include "PluginEditor.h"

namespace
{
constexpr int controlBarHeight = 56;
const juce::Colour barColour { 0xff0d0f1a };
const juce::Colour accentColour { 0xff3ec8ff };
} // namespace

CapsuleScopeEditor::CapsuleScopeEditor (CapsuleScopeProcessor& p)
    : AudioProcessorEditor (p),
      tunnel (p),
      modeAttachment (*p.apvts.getParameter ("mode"), [this] (float value) { showMode (juce::roundToInt (value)); }),
      speedAttachment (p.apvts, "speed", speedSlider),
      sensitivityAttachment (p.apvts, "sensitivity", sensitivitySlider)
{
    addAndMakeVisible (tunnel);

    const juce::StringArray modeNames { "Frequency", "Phase", "Spikes" };

    for (size_t i = 0; i < modeButtons.size(); ++i)
    {
        auto& button = modeButtons[i];
        button.setButtonText (modeNames[(int) i]);
        button.setClickingTogglesState (true);
        button.setRadioGroupId (1); // only one mode can be on at a time
        button.setColour (juce::TextButton::buttonColourId, barColour.brighter (0.12f));
        button.setColour (juce::TextButton::buttonOnColourId, accentColour.darker (0.35f));
        button.setColour (juce::TextButton::textColourOffId, juce::Colours::white.withAlpha (0.65f));
        button.setColour (juce::TextButton::textColourOnId, juce::Colours::white);
        button.setConnectedEdges ((i > 0 ? juce::Button::ConnectedOnLeft : 0)
                                  | (i + 1 < modeButtons.size() ? juce::Button::ConnectedOnRight : 0));
        button.onClick = [this, i]
        {
            if (modeButtons[i].getToggleState())
                modeAttachment.setValueAsCompleteGesture ((float) i);
        };
        addAndMakeVisible (button);
    }

    const auto setUpSlider = [this] (juce::Slider& slider, juce::Label& label, const juce::String& name)
    {
        slider.setSliderStyle (juce::Slider::LinearHorizontal);
        slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        slider.setColour (juce::Slider::trackColourId, accentColour.darker (0.35f));
        slider.setColour (juce::Slider::thumbColourId, accentColour);
        slider.setPopupDisplayEnabled (true, true, this);
        addAndMakeVisible (slider);

        label.setText (name, juce::dontSendNotification);
        label.setJustificationType (juce::Justification::centredLeft);
        label.setColour (juce::Label::textColourId, juce::Colours::white.withAlpha (0.65f));
        label.setFont (juce::FontOptions (13.0f));
        addAndMakeVisible (label);
    };

    setUpSlider (speedSlider, speedLabel, "Speed");
    setUpSlider (sensitivitySlider, sensitivityLabel, "Sensitivity");

    modeAttachment.sendInitialUpdate();

    setResizable (true, true);
    setResizeLimits (480, 360, 1920, 1400);
    setSize (760, 600);
}

void CapsuleScopeEditor::showMode (int index)
{
    for (size_t i = 0; i < modeButtons.size(); ++i)
        modeButtons[i].setToggleState ((int) i == index, juce::dontSendNotification);
}

void CapsuleScopeEditor::paint (juce::Graphics& g)
{
    g.fillAll (barColour);
}

void CapsuleScopeEditor::resized()
{
    auto area = getLocalBounds();
    auto bar = area.removeFromBottom (controlBarHeight).reduced (12, 12);
    tunnel.setBounds (area);

    auto buttons = bar.removeFromLeft (juce::jmin (300, bar.getWidth() / 2));
    const auto buttonWidth = buttons.getWidth() / (int) modeButtons.size();

    for (auto& button : modeButtons)
        button.setBounds (buttons.removeFromLeft (buttonWidth));

    bar.removeFromLeft (16);
    auto speedArea = bar.removeFromLeft (bar.getWidth() / 2);
    bar.removeFromLeft (8);

    speedLabel.setBounds (speedArea.removeFromLeft (46));
    speedSlider.setBounds (speedArea);
    sensitivityLabel.setBounds (bar.removeFromLeft (74));
    sensitivitySlider.setBounds (bar);
}
