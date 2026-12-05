#include "TunnelRenderer.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <utility>

namespace
{
const char* const vertexShaderSource = R"(
attribute vec2 position;
attribute vec4 colour;
attribute float edge;
attribute float cover;

varying vec4 vColour;
varying float vEdge;
varying float vCover;

void main()
{
    vColour = colour;
    vEdge = edge;
    vCover = cover;
    gl_Position = vec4 (position, 0.0, 1.0);
}
)";

const char* const fragmentShaderSource = R"(
varying vec4 vColour;
varying float vEdge;
varying float vCover;

void main()
{
    // Solid core with a narrow soft rim: sharp lines that are still antialiased.
    float e = vEdge * vEdge;
    float softness = 1.0 - e * e;
    float strength = vColour.a * softness;

    // Colour already multiplied by its strength. With cover 0 it is only added to the
    // picture (glow); with cover 1 it also dims what is behind it by the same amount (solid).
    gl_FragColor = vec4 (vColour.rgb * strength, strength * vCover);
}
)";

const juce::Colour backgroundColour { 0xff05060d };

// Frequency mode scales.
constexpr std::array<float, 4> gridDb { -12.0f, -24.0f, -36.0f, -48.0f };
constexpr std::array<float, 8> tickHz { 50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f };
constexpr double dbLabelHz = 1000.0; // the dB lines are labelled where they cross this frequency

// Guide lines handed to the scene: the dB lines, a tick per frequency on each side, the mouse marker.
constexpr size_t firstTickGuide = gridDb.size();
constexpr size_t markerGuide = firstTickGuide + 2 * tickHz.size();
constexpr size_t numGuides = markerGuide + 1;

juce::String frequencyText (double hz)
{
    if (hz >= 1000.0)
        return juce::String (hz / 1000.0, hz >= 10000.0 ? 1 : 2) + " kHz";

    return (hz >= 100.0 ? juce::String (juce::roundToInt (hz)) : juce::String (hz, 1)) + " Hz";
}

juce::String levelText (float db)
{
    return std::isfinite (db) ? juce::String (db, 1) + " dB" : juce::String ("--");
}

// Mono view: room around the picture for the scales and the overview strip (pixels).
constexpr float monoMarginLeft = 46.0f, monoMarginRight = 14.0f, monoMarginTop = 44.0f, monoMarginBottom = 50.0f;
constexpr float monoOverviewHeight = 12.0f, monoOverviewFromBottom = 8.0f;
constexpr float monoMinSeconds = 1.0f, monoMaxSeconds = 600.0f; // how much time the picture can show across

// Distance between the time marks, so that there are at most eight of them.
float monoTimeStep (float secondsAcross)
{
    for (const auto step : { 1.0f, 2.0f, 5.0f, 10.0f, 15.0f, 30.0f, 60.0f })
        if (secondsAcross / step <= 8.0f)
            return step;

    return 120.0f;
}

// Time in the recording as minutes:seconds.
juce::String monoTimeText (double seconds, int decimals)
{
    seconds = juce::jmax (0.0, seconds);
    const auto minutes = (int) (seconds / 60.0);
    const auto rest = seconds - 60.0 * minutes;
    const auto text = decimals > 0 ? juce::String (rest, decimals) : juce::String ((int) rest);

    return juce::String (minutes) + (rest < 10.0 ? ":0" : ":") + text;
}

// Where a frequency sits between the bottom (0) and the top (1) of the Mono view.
float monoPositionForFrequency (const capsule::FrequencyScale& scale, double hz)
{
    return (scale.yForFrequency (hz) - capsule::FrequencyScale::bottomY)
         / (capsule::FrequencyScale::topY - capsule::FrequencyScale::bottomY);
}
} // namespace

TunnelRenderer::TunnelRenderer (CapsuleScopeProcessor& p)
    : processor (p),
      modeParameter (p.apvts.getRawParameterValue ("mode")),
      speedParameter (p.apvts.getRawParameterValue ("speed")),
      sensitivityParameter (p.apvts.getRawParameterValue ("sensitivity")),
      detailParameter (p.apvts.getRawParameterValue ("detail")),
      smoothingParameter (p.apvts.getRawParameterValue ("smoothing"))
{
    const auto windowSize = (size_t) capsule::SliceAnalyzer::maxWindowSize;
    windowLeft.assign (windowSize, 0.0f);
    windowRight.assign (windowSize, 0.0f);
    incomingLeft.assign (4096, 0.0f);
    incomingRight.assign (4096, 0.0f);
    incomingBar.assign (4096, 0.0f);
    incomingBeat.assign (4096, 0.0f);

    // Room for the whole history at the highest detail, so drawing never has to allocate.
    vertices.reserve (1 << 18);
    indices.reserve (1 << 20);

    scene.guides().resize (numGuides);
    for (auto& guide : scene.guides())
        guide.points.reserve (128);

    setOpaque (true);

    context.setRenderer (this);
    context.setContinuousRepainting (true);
    context.setComponentPaintingEnabled (true);
    context.attachTo (*this);

    startTimerHz (15);
}

TunnelRenderer::~TunnelRenderer()
{
    stopTimer();
    context.detach();
}

int TunnelRenderer::currentMode() const
{
    return juce::jlimit (0, monoModeIndex, juce::roundToInt (modeParameter->load()));
}

bool TunnelRenderer::inFrequencyMode() const
{
    return currentMode() == (int) capsule::Mode::frequency;
}

void TunnelRenderer::timerCallback()
{
    const auto mode = currentMode();
    const auto frequencyMode = mode == (int) capsule::Mode::frequency;
    const auto monoMode = mode == monoModeIndex;
    const auto scalesChanged = mode != paintedMode
                            || (frequencyMode && ! juce::exactlyEqual (sensitivityParameter->load(), paintedSensitivityDb))
                            || ((frequencyMode || monoMode) && ! juce::exactlyEqual (processor.getDisplaySampleRate(), paintedSampleRate));

    // The readouts follow the sound, so they are painted again all the time while they are shown.
    if (scalesChanged
        || (frequencyMode && hovering.load())
        || (monoMode && (hovering.load() || picked.load() || (int) monoView().recordedSeconds() != paintedRecordedSeconds)))
        repaint();
}

TunnelRenderer::MonoView TunnelRenderer::monoView() const
{
    MonoView view;
    view.secondsPerMoment = momentSeconds.load();
    view.first = recordedFirst.load();
    view.recordedEnd = recordedEnd.load();
    view.span = (double) viewSeconds.load() / view.secondsPerMoment;
    view.end = frozen.load() ? juce::jlimit (view.first, view.recordedEnd, viewEnd.load()) : view.recordedEnd;
    return view;
}

void TunnelRenderer::setFrozen (bool shouldBeFrozen)
{
    if (frozen.load() == shouldBeFrozen)
        return;

    if (shouldBeFrozen)
        viewEnd = recordedEnd.load(); // the picture stops where it is
    else
        picked = false;

    frozen = shouldBeFrozen;
    repaint();

    if (onFrozenChanged != nullptr)
        onFrozenChanged();
}

void TunnelRenderer::clearRecording()
{
    restartRecording = true;
    picked = false;
    setFrozen (false);
    repaint();
}

void TunnelRenderer::setViewEnd (double newEnd)
{
    const auto view = monoView();
    viewEnd = juce::jlimit (juce::jmin (view.first + view.span, view.recordedEnd), view.recordedEnd, newEnd);
    repaint();
}

juce::Rectangle<float> TunnelRenderer::monoPlotArea() const
{
    return getLocalBounds().toFloat()
                           .withTrimmedLeft (monoMarginLeft).withTrimmedRight (monoMarginRight)
                           .withTrimmedTop (monoMarginTop).withTrimmedBottom (monoMarginBottom);
}

juce::Rectangle<float> TunnelRenderer::monoOverviewArea() const
{
    return getLocalBounds().toFloat()
                           .withTrimmedLeft (monoMarginLeft).withTrimmedRight (monoMarginRight)
                           .withTrimmedBottom (monoOverviewFromBottom).removeFromBottom (monoOverviewHeight);
}

void TunnelRenderer::pickMonoPoint (juce::Point<float> position)
{
    const auto area = monoPlotArea();

    if (area.isEmpty())
        return;

    const auto view = monoView();
    const auto u = juce::jlimit (0.0f, 1.0f, (position.x - area.getX()) / area.getWidth());

    pickedIndex = view.end - (1.0 - (double) u) * view.span;
    pickedV = juce::jlimit (0.0f, 1.0f, (area.getBottom() - position.y) / area.getHeight());
    picked = true;
    repaint();
}

void TunnelRenderer::scrollMonoTo (float x)
{
    const auto area = monoOverviewArea();

    if (area.isEmpty())
        return;

    // The spot that was clicked in the overview goes to the middle of the picture.
    const auto view = monoView();
    const auto position = (double) juce::jlimit (0.0f, 1.0f, (x - area.getX()) / area.getWidth());
    setViewEnd (view.first + position * (view.recordedEnd - view.first) + 0.5 * view.span);
}

void TunnelRenderer::mouseMove (const juce::MouseEvent& event)
{
    hoverX = event.position.x;
    hoverY = event.position.y;
    hovering = true;
}

void TunnelRenderer::mouseExit (const juce::MouseEvent&)
{
    hovering = false;
    repaint();
}

capsule::Camera TunnelRenderer::getCamera() const
{
    capsule::Camera camera;
    camera.yaw = cameraYaw.load();
    camera.pitch = cameraPitch.load();
    camera.distance = cameraDistance.load();
    return camera;
}

void TunnelRenderer::setCamera (const capsule::Camera& camera)
{
    cameraYaw = camera.yaw;
    cameraPitch = juce::jlimit (-capsule::Camera::maxPitch, capsule::Camera::maxPitch, camera.pitch);
    cameraDistance = juce::jlimit (capsule::Camera::minDistance, capsule::Camera::maxDistance, camera.distance);
    repaint(); // the direction letters move with the capsule
}

void TunnelRenderer::mouseDown (const juce::MouseEvent& event)
{
    if (currentMode() == monoModeIndex)
    {
        // The overview is a thin strip, so a click a little above or below it counts too.
        monoDrag = monoPlotArea().contains (event.position) ? MonoDrag::pick
                 : monoOverviewArea().expanded (0.0f, 6.0f).contains (event.position) ? MonoDrag::overview
                 : MonoDrag::none;

        if (monoDrag != MonoDrag::none)
            setFrozen (true);

        if (monoDrag == MonoDrag::pick)
            pickMonoPoint (event.position);
        else if (monoDrag == MonoDrag::overview)
            scrollMonoTo (event.position.x);

        return;
    }

    dragStart = getCamera();
}

void TunnelRenderer::mouseDrag (const juce::MouseEvent& event)
{
    constexpr float radiansPerPixel = 0.008f;

    mouseMove (event);

    if (currentMode() == monoModeIndex)
    {
        if (monoDrag == MonoDrag::pick)
            pickMonoPoint (event.position);
        else if (monoDrag == MonoDrag::overview)
            scrollMonoTo (event.position.x);

        return;
    }

    auto camera = dragStart;
    camera.yaw += radiansPerPixel * (float) event.getDistanceFromDragStartX();
    camera.pitch += radiansPerPixel * (float) event.getDistanceFromDragStartY();
    setCamera (camera);
}

void TunnelRenderer::mouseDoubleClick (const juce::MouseEvent&)
{
    if (currentMode() == monoModeIndex)
        setFrozen (false);
    else
        setCamera ({});
}

void TunnelRenderer::mouseWheelMove (const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel)
{
    if (currentMode() == monoModeIndex)
    {
        const auto area = monoPlotArea();

        if (area.isEmpty())
            return;

        // Up and down: more or less time across the picture. The moment under the mouse stays
        // where it is; while the picture runs, that is always the newest one at the right.
        const auto view = monoView();
        const auto fromRight = 1.0 - (double) juce::jlimit (0.0f, 1.0f, (event.position.x - area.getX()) / area.getWidth());
        const auto seconds = juce::jlimit (monoMinSeconds, monoMaxSeconds, viewSeconds.load() * std::exp (-wheel.deltaY));
        const auto span = (double) seconds / view.secondsPerMoment;

        viewSeconds = seconds;

        // Sideways: earlier or later, once the picture stands still.
        if (frozen.load())
            setViewEnd (view.end - fromRight * view.span + fromRight * span - 0.5 * (double) wheel.deltaX * span);

        repaint();
        return;
    }

    auto camera = getCamera();
    camera.distance *= std::exp (-wheel.deltaY);
    setCamera (camera);
}

void TunnelRenderer::paint (juce::Graphics& g)
{
    const auto mode = currentMode();
    paintedMode = mode;

    if (mode == monoModeIndex)
    {
        paintMonoView (g);
        return;
    }

    // Drawn on top of the OpenGL picture: only the direction letters, just outside
    // the front rim of the capsule, where the live shape is.
    const auto bounds = getLocalBounds().toFloat();
    const auto centre = bounds.getCentre();
    const auto halfHeight = bounds.getHeight() * 0.5f;
    const auto camera = getCamera();
    const auto frontZ = capsule::TunnelScene::zAtAge (0.0f);

    g.setColour (juce::Colours::white.withAlpha (0.55f));
    g.setFont (juce::FontOptions (15.0f, juce::Font::bold));

    const auto letter = [&] (const char* text, float x, float y)
    {
        const auto p = capsule::TunnelScene::project (x, y, frontZ, camera);
        const juce::Point<float> position { centre.x + p.x * halfHeight, centre.y - p.y * halfHeight };
        g.drawText (text, juce::Rectangle<float> (24.0f, 24.0f).withCentre (position), juce::Justification::centred);
    };

    // In frequency mode the frequency labels sit next to the rim, so L and R move further out.
    const auto frequencyMode = mode == (int) capsule::Mode::frequency;
    constexpr float reach = 1.14f;
    const auto sideReach = frequencyMode ? 1.42f : reach;

    letter ("L", -sideReach, 0.0f);
    letter ("R", sideReach, 0.0f);
    letter ("O", 0.0f, reach);
    letter ("U", 0.0f, -reach);

    if (frequencyMode)
    {
        paintScales (g);
        paintReadout (g);
    }

    if (shaderError.isNotEmpty())
    {
        g.setColour (juce::Colours::orange);
        g.setFont (juce::FontOptions (13.0f));
        g.drawFittedText ("OpenGL problem: " + shaderError, getLocalBounds().reduced (40), juce::Justification::centred, 6);
    }
}

void TunnelRenderer::paintScales (juce::Graphics& g)
{
    const auto bounds = getLocalBounds().toFloat();
    const auto centre = bounds.getCentre();
    const auto halfHeight = bounds.getHeight() * 0.5f;
    const auto camera = getCamera();
    const auto frontZ = capsule::TunnelScene::zAtAge (0.0f);

    paintedSensitivityDb = sensitivityParameter->load();
    paintedSampleRate = processor.getDisplaySampleRate();
    const capsule::FrequencyScale scale (paintedSampleRate);

    const auto onScreen = [&] (float x, float y)
    {
        const auto p = capsule::TunnelScene::project (x, y, frontZ, camera);
        return juce::Point<float> { centre.x + p.x * halfHeight, centre.y - p.y * halfHeight };
    };

    // Frequencies: next to their ticks on the right-hand rim.
    g.setColour (juce::Colours::white.withAlpha (0.6f));
    g.setFont (juce::FontOptions (11.0f));

    for (const auto hz : tickHz)
    {
        const auto y = scale.yForFrequency (hz);

        if (y < capsule::FrequencyScale::bottomY || y > capsule::FrequencyScale::topY)
            continue;

        constexpr float labelReach = 1.17f;
        const auto text = hz >= 1000.0f ? juce::String (juce::roundToInt (hz / 1000.0f)) + "k" : juce::String (juce::roundToInt (hz));
        const auto position = onScreen (labelReach * std::sqrt (1.0f - y * y), labelReach * y);
        g.drawText (text, juce::Rectangle<float> (34.0f, 14.0f).withCentre (position), juce::Justification::centred);
    }

    // Levels: on each dB line where it crosses 1 kHz, right-hand side.
    g.setColour (juce::Colours::white.withAlpha (0.4f));
    g.setFont (juce::FontOptions (10.0f));

    const auto labelY = scale.yForFrequency (dbLabelHz);

    for (const auto db : gridDb)
    {
        const auto level = capsule::FrequencyScale::levelFor (db, paintedSensitivityDb, dbLabelHz);

        if (level <= 0.03f || level >= 0.999f) // pushed out of the picture by the sensitivity
            continue;

        const auto position = onScreen (capsule::FrequencyScale::xFor (level, labelY), labelY);
        g.drawText (juce::String (juce::roundToInt (db)), juce::Rectangle<float> (30.0f, 12.0f).withCentre (position.translated (0.0f, -8.0f)),
                    juce::Justification::centred);
    }
}

void TunnelRenderer::paintReadout (juce::Graphics& g)
{
    if (! (hovering.load() && readoutValid.load()))
        return;

    const auto text = frequencyText (readoutHz.load())
                    + "     L  " + levelText (readoutLeftDb.load())
                    + "     R  " + levelText (readoutRightDb.load());

    const juce::Rectangle<float> box (10.0f, 10.0f, 250.0f, 24.0f);
    g.setColour (juce::Colours::black.withAlpha (0.55f));
    g.fillRoundedRectangle (box, 4.0f);
    g.setColour (juce::Colours::white.withAlpha (0.9f));
    g.setFont (juce::FontOptions (13.0f));
    g.drawText (text, box, juce::Justification::centred);
}

void TunnelRenderer::paintMonoView (juce::Graphics& g)
{
    const auto area = monoPlotArea();
    const auto view = monoView();
    const auto isFrozen = frozen.load();

    paintedSampleRate = processor.getDisplaySampleRate();
    paintedRecordedSeconds = (int) view.recordedSeconds();
    const capsule::FrequencyScale scale (paintedSampleRate);

    g.setColour (juce::Colours::white.withAlpha (0.6f));
    g.setFont (juce::FontOptions (11.0f));

    // Frequencies down the left-hand side.
    for (const auto hz : tickHz)
    {
        const auto position = monoPositionForFrequency (scale, hz);

        if (position < 0.0f || position > 1.0f)
            continue;

        const auto text = hz >= 1000.0f ? juce::String (juce::roundToInt (hz / 1000.0f)) + "k" : juce::String (juce::roundToInt (hz));
        const auto y = area.getBottom() - position * area.getHeight();
        g.drawText (text, juce::Rectangle<float> (0.0f, y - 7.0f, monoMarginLeft - 6.0f, 14.0f), juce::Justification::centredRight);
    }

    // Time along the bottom. While the picture runs: how long ago. Once it stands still:
    // the time in the recording, which the spot keeps however long the recording goes on.
    const auto seconds = viewSeconds.load();
    const auto step = monoTimeStep (seconds);
    const auto timeLabel = [&] (float secondsFromRight, const juce::String& text)
    {
        const auto x = area.getRight() - area.getWidth() * secondsFromRight / seconds;
        const auto box = juce::Rectangle<float> (44.0f, 14.0f).withCentre ({ x, area.getBottom() + 12.0f });
        g.drawText (text, box.withX (juce::jmin (box.getX(), (float) getWidth() - 46.0f)), juce::Justification::centred);
    };

    if (isFrozen)
    {
        const auto endSeconds = view.end * view.secondsPerMoment;

        for (auto time = std::floor (endSeconds / step) * step; time >= endSeconds - seconds && time >= 0.0; time -= step)
            timeLabel ((float) (endSeconds - time), monoTimeText (time, 0));
    }
    else
    {
        for (auto ago = 0.0f; ago <= seconds; ago += step)
            timeLabel (ago, juce::exactlyEqual (ago, 0.0f) ? juce::String ("0 s") : "-" + juce::String (juce::roundToInt (ago)) + " s");
    }

    // Top right: how much has been recorded, and whether the picture stands still.
    const juce::Rectangle<float> badge ((float) getWidth() - monoMarginRight - 70.0f, 10.0f, 70.0f, 24.0f);
    g.setFont (juce::FontOptions (12.0f));
    g.drawText ("Rec " + monoTimeText (view.recordedSeconds(), 0), badge.translated (-80.0f, 0.0f), juce::Justification::centredRight);

    if (isFrozen)
    {
        g.setColour (juce::Colour (0xffffb829).withAlpha (0.9f));
        g.fillRoundedRectangle (badge, 4.0f);
        g.setColour (juce::Colours::black);
        g.setFont (juce::FontOptions (12.0f, juce::Font::bold));
        g.drawText ("FROZEN", badge, juce::Justification::centred);
    }

    if (! monoReadoutValid.load())
        return;

    // Quieter than this on both sides there is nothing to compare.
    const auto left = monoLeftDb.load(), right = monoRightDb.load();
    const auto silent = juce::jmax (left, right) < capsule::MonoLossCapture::silenceDb;
    const auto level = [silent] (float db)
    {
        return silent || db < capsule::MonoLossCapture::silenceDb ? juce::String ("--") : juce::String (db, 1) + " dB";
    };

    // The loss is written as the change of level: -6 dB = 6 dB quieter in mono.
    const auto loss = monoLossDb.load();
    const auto lossText = silent ? juce::String ("--")
                        : loss >= capsule::MonoLossCapture::maxLossDb - 0.05f ? "< -" + juce::String (juce::roundToInt (loss)) + " dB"
                        : loss < 0.05f ? juce::String ("0.0 dB")
                        : "-" + juce::String (loss, 1) + " dB";

    // Where in the song it was, so the spot can be found again in the host.
    const auto bar = monoBar.load();
    const auto place = bar > 0 ? "     Bar " + juce::String (bar) + "  Beat " + juce::String (monoBeat.load(), 1) : juce::String();

    // In a word, which of the different problems this is: a sound that sits to one side
    // reads very differently from one that goes missing in mono, though both lose level.
    const auto lean = left - right;
    const auto loud = monoSignificant.load();
    const auto verdict = silent ? juce::String()
                       : loud && loss >= 15.0f ? juce::String ("cancels in mono")
                       : loud && loss >= capsule::MonoLossCapture::ordinaryLossDb + 3.0f ? juce::String ("weaker in mono")
                       : std::abs (lean) >= 20.0f ? juce::String (lean > 0.0f ? "left only" : "right only")
                       : std::abs (lean) >= 3.0f ? juce::String (lean > 0.0f ? "leans left" : "leans right")
                       : loss < 1.0f ? juce::String ("centred")
                       : juce::String ("wide");

    const auto text = monoTimeText (monoAtSeconds.load(), 2) + place
                    + "     " + frequencyText (monoHz.load())
                    + "     L  " + level (left)
                    + "     R  " + level (right)
                    + "     in Mono  " + lossText
                    + (verdict.isEmpty() ? juce::String() : "     " + verdict);

    const juce::Rectangle<float> box (10.0f, 10.0f, (bar > 0 ? 570.0f : 440.0f) + (verdict.isEmpty() ? 0.0f : 120.0f), 24.0f);
    g.setColour (juce::Colours::black.withAlpha (0.55f));
    g.fillRoundedRectangle (box, 4.0f);

    // Amber when this band loses more than the ordinary 3 dB and is loud enough to matter.
    const auto flagged = ! silent && monoSignificant.load() && loss > capsule::MonoLossCapture::ordinaryLossDb + 3.0f;
    g.setColour (flagged ? juce::Colour (0xffffb829) : juce::Colours::white.withAlpha (0.9f));
    g.setFont (juce::FontOptions (13.0f));
    g.drawText (text, box, juce::Justification::centred);
}

void TunnelRenderer::updateMonoReadout (int plotWidth)
{
    const auto view = monoView();
    auto index = 0.0;
    auto v = 0.0f;
    auto shown = false;

    if (picked.load())
    {
        index = pickedIndex.load();
        v = pickedV.load();
        shown = true;
    }
    else if (hovering.load())
    {
        const auto area = monoPlotArea();
        const juce::Point<float> position { hoverX.load(), hoverY.load() };

        if (area.contains (position))
        {
            index = view.end - (double) (area.getRight() - position.x) / (double) area.getWidth() * view.span;
            v = (area.getBottom() - position.y) / area.getHeight();
            shown = true;
        }
    }

    auto valid = false;

    if (shown)
    {
        using Index = capsule::MonoLossCapture::Index;

        // Zoomed out, a point of the picture stands for several moments and shows the worst
        // of them; the readout is of that same moment, so it says what the colour says.
        const auto perColumn = capsule::MonoLossCapture::momentsPerColumn (view.span, plotWidth);
        const auto from = (Index) std::floor (index / (double) perColumn) * perColumn;
        const auto band = juce::jlimit (0, capsule::MonoLossCapture::numBands - 1, (int) (v * (float) capsule::MonoLossCapture::numBands));

        capsule::MonoLossReading reading;

        if (capture.readAt (capture.worstBetween (from, from + perColumn, band), band, reading))
        {
            monoAtSeconds = reading.seconds;
            monoHz = (float) reading.hz;
            monoLeftDb = reading.dbLeft;
            monoRightDb = reading.dbRight;
            monoLossDb = reading.lossDb;
            monoSignificant = reading.significant;
            monoBar = reading.bar;
            monoBeat = reading.beat;
            valid = true;
        }
    }

    // The picked spot may have been moved out of the picture; its reading stays.
    const auto u = 1.0 - (view.end - index) / view.span;

    monoMarkerU = (float) u;
    monoMarkerV = v;
    monoMarkerShown = shown && u >= 0.0 && u <= 1.0;
    monoReadoutValid = valid;
}

void TunnelRenderer::buildMonoView (int width, int height, int plotWidth, float sensitivityDb)
{
    vertices.clear();
    indices.clear();

    const auto area = monoPlotArea();
    const auto overview = monoOverviewArea();

    if (area.isEmpty())
        return;

    // Component pixels to normalised device coordinates.
    const auto toX = [this] (float x) { return 2.0f * x / (float) getWidth() - 1.0f; };
    const auto toY = [this] (float y) { return 1.0f - 2.0f * y / (float) getHeight(); };

    const auto view = monoView();
    const auto left = toX (area.getX()), right = toX (area.getRight());
    const auto bottom = toY (area.getBottom()), top = toY (area.getY());
    const auto stripBottom = toY (overview.getBottom()), stripTop = toY (overview.getY());

    capture.buildMesh (left, right, bottom, top, view.end, view.span, plotWidth, sensitivityDb, vertices, indices);
    capture.buildOverview (left, right, stripBottom, stripTop, sensitivityDb, vertices, indices);

    // A straight line across or down the picture, about one and a half screen pixels wide.
    const auto line = [&] (float x0, float y0, float x1, float y1, float alpha)
    {
        const auto halfX = juce::exactlyEqual (x0, x1) ? 1.5f / (float) width : 0.0f;
        const auto halfY = juce::exactlyEqual (y0, y1) ? 1.5f / (float) height : 0.0f;
        const auto base = (std::uint32_t) vertices.size();

        for (const auto& corner : { std::pair { x0 - halfX, y0 - halfY }, std::pair { x1 + halfX, y0 - halfY },
                                    std::pair { x1 + halfX, y1 + halfY }, std::pair { x0 - halfX, y1 + halfY } })
            vertices.push_back ({ corner.first, corner.second, 1.0f, 1.0f, 1.0f, alpha, 0.0f, 0.0f });

        for (const auto index : { 0u, 1u, 2u, 0u, 2u, 3u })
            indices.push_back (base + index);
    };

    const auto& scale = analyzer.getScale();

    for (const auto hz : tickHz)
        if (const auto position = monoPositionForFrequency (scale, hz); position >= 0.0f && position <= 1.0f)
            line (left, bottom + position * (top - bottom), right, bottom + position * (top - bottom), 0.09f);

    // Time marks, at the same places as their labels (see paintMonoView).
    const auto seconds = viewSeconds.load();
    const auto step = monoTimeStep (seconds);
    const auto timeMark = [&] (float secondsFromRight)
    {
        const auto x = right - (right - left) * secondsFromRight / seconds;
        line (x, bottom, x, top, 0.09f);
    };

    if (frozen.load())
    {
        const auto endSeconds = view.end * view.secondsPerMoment;

        for (auto time = std::floor (endSeconds / step) * step; time >= endSeconds - seconds && time >= 0.0; time -= step)
            timeMark ((float) (endSeconds - time));
    }
    else
    {
        for (auto ago = 0.0f; ago <= seconds; ago += step)
            timeMark (ago);
    }

    if (monoMarkerShown.load())
    {
        const auto x = left + monoMarkerU.load() * (right - left);
        const auto y = bottom + monoMarkerV.load() * (top - bottom);
        const auto alpha = picked.load() ? 0.75f : 0.35f;

        line (x, bottom, x, top, alpha);
        line (left, y, right, y, alpha);
    }

    // A frame on the overview around the stretch that the picture shows.
    if (const auto recorded = view.recordedEnd - view.first; recorded > 0.0)
    {
        const auto place = [&] (double index)
        {
            return left + (right - left) * (float) juce::jlimit (0.0, 1.0, (index - view.first) / recorded);
        };

        const auto from = place (view.end - view.span), to = place (view.end);
        const auto over = 3.0f / (float) height; // the frame stands a little taller than the strip

        line (from, stripBottom - over, from, stripTop + over, 0.9f);
        line (to, stripBottom - over, to, stripTop + over, 0.9f);
        line (from, stripTop + over, to, stripTop + over, 0.9f);
        line (from, stripBottom - over, to, stripBottom - over, 0.9f);
    }
}

void TunnelRenderer::updateGuides (bool frequencyMode, float sensitivityDb)
{
    auto& guides = scene.guides();

    for (auto& guide : guides)
        guide.points.clear();

    if (! frequencyMode)
        return;

    const auto& scale = analyzer.getScale();

    for (size_t i = 0; i < gridDb.size(); ++i)
        scale.levelOutline (gridDb[i], sensitivityDb, 0.2f, guides[i]);

    for (size_t i = 0; i < tickHz.size(); ++i)
    {
        const auto y = scale.yForFrequency (tickHz[i]);

        if (y < capsule::FrequencyScale::bottomY || y > capsule::FrequencyScale::topY)
            continue;

        // Short ticks pointing outward from the rim, one on each side.
        const auto rim = std::sqrt (1.0f - y * y);

        for (const auto side : { 1.0f, -1.0f })
        {
            auto& tick = guides[firstTickGuide + 2 * i + (side > 0.0f ? 0 : 1)];
            tick.closed = false;
            tick.points.push_back ({ side * rim, y, 0.5f });
            tick.points.push_back ({ side * rim * 1.07f, y * 1.07f, 0.5f });
        }
    }

    // A line across the circle at the frequency under the mouse.
    if (hovering.load() && readoutValid.load())
    {
        const auto y = readoutY.load();
        const auto rim = std::sqrt (std::max (0.0f, 1.0f - y * y));

        auto& marker = guides[markerGuide];
        marker.closed = false;
        marker.points.push_back ({ -rim, y, 0.4f });
        marker.points.push_back ({ rim, y, 0.4f });
    }
}

void TunnelRenderer::updateReadout (bool frequencyMode)
{
    auto valid = false;

    if (frequencyMode && hovering.load() && getHeight() > 0)
    {
        const auto halfHeight = 0.5f * (float) getHeight();
        const auto screenX = (hoverX.load() - 0.5f * (float) getWidth()) / halfHeight;
        const auto screenY = (halfHeight - hoverY.load()) / halfHeight;

        auto x = 0.0f, y = 0.0f;
        auto hz = 0.0;
        auto left = 0.0f, right = 0.0f;

        // Only inside the front circle; next to the capsule there is nothing to read.
        if (capsule::TunnelScene::unproject (screenX, screenY, capsule::TunnelScene::zAtAge (0.0f), getCamera(), x, y)
            && x * x + y * y <= 1.0f
            && analyzer.readout (y, hz, left, right))
        {
            readoutHz = (float) hz;
            readoutLeftDb = left;
            readoutRightDb = right;
            readoutY = y;
            valid = true;
        }
    }

    readoutValid = valid;
}

void TunnelRenderer::newOpenGLContextCreated()
{
    using namespace juce::gl;

    auto program = std::make_unique<juce::OpenGLShaderProgram> (context);

    if (program->addVertexShader (juce::OpenGLHelpers::translateVertexShaderToV3 (vertexShaderSource))
        && program->addFragmentShader (juce::OpenGLHelpers::translateFragmentShaderToV3 (fragmentShaderSource))
        && program->link())
    {
        shader = std::move (program);

        const auto id = shader->getProgramID();
        positionAttribute = glGetAttribLocation (id, "position");
        colourAttribute = glGetAttribLocation (id, "colour");
        edgeAttribute = glGetAttribLocation (id, "edge");
        coverAttribute = glGetAttribLocation (id, "cover");

        glGenBuffers (1, &vertexBuffer);
        glGenBuffers (1, &indexBuffer);
    }
    else
    {
        juce::MessageManager::callAsync ([safeThis = juce::Component::SafePointer<TunnelRenderer> (this),
                                          error = program->getLastError()]
        {
            if (safeThis != nullptr)
            {
                safeThis->shaderError = error;
                safeThis->repaint();
            }
        });
    }

    scene.clear();
    analyzer.reset();
    lastFrameTime = juce::Time::getMillisecondCounterHiRes() * 0.001;
}

void TunnelRenderer::openGLContextClosing()
{
    using namespace juce::gl;

    if (vertexBuffer != 0)
        glDeleteBuffers (1, &vertexBuffer);

    if (indexBuffer != 0)
        glDeleteBuffers (1, &indexBuffer);

    vertexBuffer = indexBuffer = 0;
    shader.reset();
}

int TunnelRenderer::pullAudio()
{
    const auto windowSize = (int) windowLeft.size();
    auto total = 0;

    if (restartRecording.exchange (false))
        capture.clear();

    for (;;)
    {
        const auto count = processor.readSamples (incomingLeft.data(), incomingRight.data(), incomingBar.data(), incomingBeat.data(), (int) incomingLeft.size());

        if (count <= 0)
            break;

        // The recording goes on whether or not the picture is frozen.
        capture.push (incomingLeft.data(), incomingRight.data(), count, incomingBar.data(), incomingBeat.data());

        total += count;

        const auto append = [windowSize, count] (std::vector<float>& window, const std::vector<float>& incoming)
        {
            const auto used = juce::jmin (count, windowSize);
            std::copy (window.begin() + used, window.end(), window.begin());
            std::copy (incoming.begin() + (count - used), incoming.begin() + count, window.end() - used);
        };

        append (windowLeft, incomingLeft);
        append (windowRight, incomingRight);
    }

    // For the mouse and the labels on the message thread.
    recordedFirst = (double) capture.getFirstIndex();
    recordedEnd = (double) capture.getEndIndex();
    momentSeconds = capture.getSecondsPerMoment();

    return total;
}

void TunnelRenderer::renderOpenGL()
{
    using namespace juce::gl;

    juce::OpenGLHelpers::clear (backgroundColour);

    const auto scale = (float) context.getRenderingScale();
    const auto width = juce::roundToInt (scale * (float) getWidth());
    const auto height = juce::roundToInt (scale * (float) getHeight());

    if (shader == nullptr || width <= 0 || height <= 0)
        return;

    const auto now = juce::Time::getMillisecondCounterHiRes() * 0.001;
    const auto elapsed = now - lastFrameTime;
    lastFrameTime = now;

    // A stopped host stops sending audio. Without this the last sound would be drawn forever.
    capture.setSampleRate (processor.getDisplaySampleRate());
    secondsWithoutAudio = pullAudio() > 0 ? 0.0 : secondsWithoutAudio + elapsed;

    if (secondsWithoutAudio > 0.15)
    {
        std::fill (windowLeft.begin(), windowLeft.end(), 0.0f);
        std::fill (windowRight.begin(), windowRight.end(), 0.0f);
    }

    const auto modeIndex = currentMode();
    const auto monoMode = modeIndex == monoModeIndex;
    const auto mode = (capsule::Mode) juce::jmin (modeIndex, 2);
    const auto speed = speedParameter->load();
    const auto sensitivityDb = sensitivityParameter->load();
    const auto gain = juce::Decibels::decibelsToGain (sensitivityDb);
    const auto frequencyMode = mode == capsule::Mode::frequency;

    // The detail choices are 1024, 2048, ... in order.
    analyzer.setFftSize (capsule::SliceAnalyzer::minFftSize << juce::jlimit (0, 4, juce::roundToInt (detailParameter->load())));

    // The smoothing choices are off, then 1/12, 1/6 and 1/3 octave.
    constexpr std::array<float, 4> smoothingOctaves { 0.0f, 1.0f / 12.0f, 1.0f / 6.0f, 1.0f / 3.0f };
    analyzer.setSmoothing (smoothingOctaves[(size_t) juce::jlimit (0, 3, juce::roundToInt (smoothingParameter->load()))]);

    analyzer.setSampleRate (processor.getDisplaySampleRate());

    if (monoMode)
    {
        const auto plotWidth = juce::roundToInt (monoPlotArea().getWidth() * scale);
        updateMonoReadout (plotWidth);
        buildMonoView (width, height, plotWidth, sensitivityDb);
        drewMonoView = true;
    }
    else
    {
        if (std::exchange (drewMonoView, false))
        {
            // The capsule starts empty rather than with shapes from before the Mono view.
            scene.clear();
            analyzer.reset();
        }

        // The history moves on first, so the copy it takes is the shape of the previous frame;
        // then the live shape is worked out afresh, every frame.
        scene.advance (elapsed, speed);
        analyzer.analyze (mode, windowLeft.data(), windowRight.data(), gain, elapsed, scene.liveSlice (mode));

        if (frequencyMode)
            analyzer.peakOutline (scene.peakSlice());
        else
            scene.peakSlice().points.clear();

        updateReadout (frequencyMode);
        updateGuides (frequencyMode, sensitivityDb);

        scene.build (getCamera(), (float) width / (float) height, (float) height, vertices, indices);
    }

    if (indices.empty())
        return;

    glViewport (0, 0, width, height);
    glDisable (GL_DEPTH_TEST);
    glDisable (GL_CULL_FACE);
    glEnable (GL_BLEND);
    glBlendFunc (GL_ONE, GL_ONE_MINUS_SRC_ALPHA); // see the fragment shader: glow and solid in one pass

    shader->use();

    glBindBuffer (GL_ARRAY_BUFFER, vertexBuffer);
    glBufferData (GL_ARRAY_BUFFER, (GLsizeiptr) (vertices.size() * sizeof (capsule::Vertex)), vertices.data(), GL_STREAM_DRAW);
    glBindBuffer (GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
    glBufferData (GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr) (indices.size() * sizeof (std::uint32_t)), indices.data(), GL_STREAM_DRAW);

    const auto stride = (GLsizei) sizeof (capsule::Vertex);

    const auto enable = [stride] (int attribute, int size, size_t offset)
    {
        if (attribute >= 0)
        {
            glVertexAttribPointer ((GLuint) attribute, size, GL_FLOAT, GL_FALSE, stride, (const void*) offset);
            glEnableVertexAttribArray ((GLuint) attribute);
        }
    };

    enable (positionAttribute, 2, offsetof (capsule::Vertex, x));
    enable (colourAttribute, 4, offsetof (capsule::Vertex, r));
    enable (edgeAttribute, 1, offsetof (capsule::Vertex, edge));
    enable (coverAttribute, 1, offsetof (capsule::Vertex, cover));

    glDrawElements (GL_TRIANGLES, (GLsizei) indices.size(), GL_UNSIGNED_INT, nullptr);

    for (const auto attribute : { positionAttribute, colourAttribute, edgeAttribute, coverAttribute })
        if (attribute >= 0)
            glDisableVertexAttribArray ((GLuint) attribute);

    glBindBuffer (GL_ARRAY_BUFFER, 0);
    glBindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);
}
