#include "PluginEditor.h"

namespace
{
constexpr int controlBarHeight = 56;
constexpr int descriptionHeight = 24;

// How to read the picture in each mode, shown under the view. German like the O/U letters;
// umlauts are spelled as UTF-8 escapes so every compiler reads them the same way.
juce::String modeText (int mode)
{
    switch (mode)
    {
        case 0:  return juce::String::fromUTF8 ("Frequency: Bass unten, H\xc3\xb6hen oben. Breite rechts = rechter Kanal, links = linker Kanal. Maus zeigt Hz und dB.");
        case 1:  return juce::String::fromUTF8 ("Phase: Stereobild. Senkrechte Linie = Mono, je breiter desto mehr Stereo, waagerecht = gegenphasig.");
        case 2:  return juce::String::fromUTF8 ("Spikes: Pegel je Richtung. Zacken nach oben/unten = Mono, zur Seite = Stereo.");
        default: return juce::String::fromUTF8 ("Mono: nimmt alles auf, Bass unten. Rot = fehlt in Mono: Summe (L+R)/2 gegen Mittel aus L und R, 3 dB sind normal. "
                                                "Klick h\xc3\xa4lt an und misst, Mausrad zoomt, die Leiste unten springt durch die Aufnahme.");
    }
}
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

    const juce::StringArray modeNames { "Frequency", "Phase", "Spikes", "Mono" };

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
        button.setTooltip (modeText ((int) i));
        button.onClick = [this, i]
        {
            if (modeButtons[i].getToggleState())
                modeAttachment.setValueAsCompleteGesture ((float) i);
        };
        addAndMakeVisible (button);
    }

    const auto setUpLabel = [this] (juce::Label& label, const juce::String& name)
    {
        label.setText (name, juce::dontSendNotification);
        label.setJustificationType (juce::Justification::centredLeft);
        label.setColour (juce::Label::textColourId, juce::Colours::white.withAlpha (0.65f));
        label.setFont (juce::FontOptions (13.0f));
        addAndMakeVisible (label);
    };

    const auto setUpSlider = [this, &setUpLabel] (juce::Slider& slider, juce::Label& label, const juce::String& name)
    {
        slider.setSliderStyle (juce::Slider::LinearHorizontal);
        slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        slider.setColour (juce::Slider::trackColourId, accentColour.darker (0.35f));
        slider.setColour (juce::Slider::thumbColourId, accentColour);
        slider.setPopupDisplayEnabled (true, true, this);
        addAndMakeVisible (slider);
        setUpLabel (label, name);
    };

    setUpSlider (speedSlider, speedLabel, "Speed");
    setUpSlider (sensitivitySlider, sensitivityLabel, "Sensitivity");

    speedSlider.setTooltip ("Wie schnell der Verlauf nach hinten wandert.");
    sensitivitySlider.setTooltip (juce::String::fromUTF8 ("Macht nur das Bild gr\xc3\xb6\xc3\x9f" "er oder kleiner. Der Ton bleibt gleich."));

    // The choices come from the parameter, so a box always offers what the plugin understands.
    const auto setUpChoice = [this, &p, &setUpLabel] (juce::ComboBox& box, juce::Label& label, const juce::String& name,
                                                       const char* parameterId, const juce::String& tooltip,
                                                       std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment>& attachment)
    {
        if (auto* parameter = p.apvts.getParameter (parameterId))
            box.addItemList (parameter->getAllValueStrings(), 1);

        box.setColour (juce::ComboBox::backgroundColourId, barColour.brighter (0.12f));
        box.setColour (juce::ComboBox::outlineColourId, juce::Colours::transparentBlack);
        box.setColour (juce::ComboBox::textColourId, juce::Colours::white.withAlpha (0.85f));
        box.setTooltip (tooltip);
        addAndMakeVisible (box);
        setUpLabel (label, name);
        attachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment> (p.apvts, parameterId, box);
    };

    setUpChoice (detailBox, detailLabel, "Detail", "detail",
                 juce::String::fromUTF8 ("Frequency: Messwerte pro Spektrum (FFT-Gr\xc3\xb6\xc3\x9f" "e). "
                                         "Mehr = feinere Frequenzen, reagiert aber tr\xc3\xa4ger."),
                 detailAttachment);
    setUpChoice (smoothingBox, smoothingLabel, "Smooth", "smoothing",
                 juce::String::fromUTF8 ("Frequency: gl\xc3\xa4ttet die Kurve \xc3\xbc" "ber Bruchteile einer Oktave. "
                                         "Off = jede Spitze sichtbar. Die Mausanzeige bleibt ungegl\xc3\xa4ttet."),
                 smoothingAttachment);

    freezeButton.setClickingTogglesState (true);
    freezeButton.setColour (juce::TextButton::buttonColourId, barColour.brighter (0.12f));
    freezeButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffffb829));
    freezeButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white.withAlpha (0.85f));
    freezeButton.setColour (juce::TextButton::textColourOnId, juce::Colours::black);
    freezeButton.setTooltip (juce::String::fromUTF8 ("H\xc3\xa4lt das Bild an, damit du eine Stelle anklicken und ablesen kannst. Die Aufnahme l\xc3\xa4uft weiter. "
                                                     "Nochmal dr\xc3\xbc" "cken: zur\xc3\xbc" "ck zum Live-Bild."));
    freezeButton.onClick = [this] { tunnel.setFrozen (freezeButton.getToggleState()); };
    tunnel.onFrozenChanged = [this] { freezeButton.setToggleState (tunnel.isFrozen(), juce::dontSendNotification); };
    addChildComponent (freezeButton);

    clearButton.setColour (juce::TextButton::buttonColourId, barColour.brighter (0.12f));
    clearButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white.withAlpha (0.85f));
    clearButton.setTooltip (juce::String::fromUTF8 ("L\xc3\xb6scht die Aufnahme und f\xc3\xa4ngt eine neue an."));
    clearButton.onClick = [this] { tunnel.clearRecording(); };
    addChildComponent (clearButton);

    modeDescription.setJustificationType (juce::Justification::centred);
    modeDescription.setColour (juce::Label::textColourId, juce::Colours::white.withAlpha (0.8f));
    modeDescription.setFont (juce::FontOptions (13.0f));
    modeDescription.setMinimumHorizontalScale (0.6f);
    addAndMakeVisible (modeDescription);

    modeAttachment.sendInitialUpdate();

    setResizable (true, true);
    setResizeLimits (800, 360, 1920, 1400);
    setSize (880, 620);
}

void CapsuleScopeEditor::showMode (int index)
{
    for (size_t i = 0; i < modeButtons.size(); ++i)
        modeButtons[i].setToggleState ((int) i == index, juce::dontSendNotification);

    modeDescription.setText (modeText (index), juce::dontSendNotification);

    // Detail and Smooth belong to the capsule; the Mono view has its Freeze button in their place.
    const auto monoMode = index == TunnelRenderer::monoModeIndex;

    for (auto* component : std::initializer_list<juce::Component*> { &detailLabel, &detailBox, &smoothingLabel, &smoothingBox })
        component->setVisible (! monoMode);

    freezeButton.setVisible (monoMode);
    clearButton.setVisible (monoMode);
}

void CapsuleScopeEditor::paint (juce::Graphics& g)
{
    g.fillAll (barColour);
}

void CapsuleScopeEditor::resized()
{
    auto area = getLocalBounds();
    auto bar = area.removeFromBottom (controlBarHeight).reduced (12, 12);
    modeDescription.setBounds (area.removeFromBottom (descriptionHeight).reduced (12, 0));
    tunnel.setBounds (area);

    auto buttons = bar.removeFromLeft (juce::jmin (292, bar.getWidth() / 2));
    const auto buttonWidth = buttons.getWidth() / (int) modeButtons.size();

    for (auto& button : modeButtons)
        button.setBounds (buttons.removeFromLeft (buttonWidth));

    bar.removeFromLeft (14);
    freezeButton.setBounds (bar.withWidth (120));
    clearButton.setBounds (bar.withTrimmedLeft (128).withWidth (80));
    detailLabel.setBounds (bar.removeFromLeft (40));
    detailBox.setBounds (bar.removeFromLeft (76));

    bar.removeFromLeft (12);
    smoothingLabel.setBounds (bar.removeFromLeft (50));
    smoothingBox.setBounds (bar.removeFromLeft (92));

    bar.removeFromLeft (14);
    auto speedArea = bar.removeFromLeft (bar.getWidth() / 2);
    bar.removeFromLeft (8);

    speedLabel.setBounds (speedArea.removeFromLeft (46));
    speedSlider.setBounds (speedArea);
    sensitivityLabel.setBounds (bar.removeFromLeft (74));
    sensitivitySlider.setBounds (bar);
}
