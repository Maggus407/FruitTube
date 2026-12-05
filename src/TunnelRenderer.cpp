#include "TunnelRenderer.h"

#include <array>
#include <cmath>
#include <cstddef>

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

bool TunnelRenderer::inFrequencyMode() const
{
    return juce::roundToInt (modeParameter->load()) == (int) capsule::Mode::frequency;
}

void TunnelRenderer::timerCallback()
{
    const auto frequencyMode = inFrequencyMode();
    const auto scalesChanged = frequencyMode != paintedFrequencyMode
                            || (frequencyMode && ! (juce::exactlyEqual (sensitivityParameter->load(), paintedSensitivityDb)
                                                     && juce::exactlyEqual (processor.getDisplaySampleRate(), paintedSampleRate)));

    // The readout follows the sound, so it is painted again all the time while it is shown.
    if (scalesChanged || (frequencyMode && hovering.load()))
        repaint();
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

void TunnelRenderer::mouseDown (const juce::MouseEvent&)
{
    dragStart = getCamera();
}

void TunnelRenderer::mouseDrag (const juce::MouseEvent& event)
{
    constexpr float radiansPerPixel = 0.008f;

    mouseMove (event);

    auto camera = dragStart;
    camera.yaw += radiansPerPixel * (float) event.getDistanceFromDragStartX();
    camera.pitch += radiansPerPixel * (float) event.getDistanceFromDragStartY();
    setCamera (camera);
}

void TunnelRenderer::mouseDoubleClick (const juce::MouseEvent&)
{
    setCamera ({});
}

void TunnelRenderer::mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    auto camera = getCamera();
    camera.distance *= std::exp (-wheel.deltaY);
    setCamera (camera);
}

void TunnelRenderer::paint (juce::Graphics& g)
{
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
    const auto frequencyMode = inFrequencyMode();
    constexpr float reach = 1.14f;
    const auto sideReach = frequencyMode ? 1.42f : reach;

    letter ("L", -sideReach, 0.0f);
    letter ("R", sideReach, 0.0f);
    letter ("O", 0.0f, reach);
    letter ("U", 0.0f, -reach);

    paintedFrequencyMode = frequencyMode;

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

void TunnelRenderer::updateReadout (bool frequencyMode, float gain)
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
            && analyzer.readout (y, gain, hz, left, right))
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

    for (;;)
    {
        const auto count = processor.readSamples (incomingLeft.data(), incomingRight.data(), (int) incomingLeft.size());

        if (count <= 0)
            break;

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
    secondsWithoutAudio = pullAudio() > 0 ? 0.0 : secondsWithoutAudio + elapsed;

    if (secondsWithoutAudio > 0.15)
    {
        std::fill (windowLeft.begin(), windowLeft.end(), 0.0f);
        std::fill (windowRight.begin(), windowRight.end(), 0.0f);
    }

    const auto mode = (capsule::Mode) juce::jlimit (0, 2, juce::roundToInt (modeParameter->load()));
    const auto speed = speedParameter->load();
    const auto sensitivityDb = sensitivityParameter->load();
    const auto gain = juce::Decibels::decibelsToGain (sensitivityDb);
    const auto frequencyMode = mode == capsule::Mode::frequency;

    // The detail choices are 1024, 2048, ... in order.
    analyzer.setFftSize (capsule::SliceAnalyzer::minFftSize << juce::jlimit (0, 4, juce::roundToInt (detailParameter->load())));

    // The smoothing choices are off, then 1/12, 1/6 and 1/3 octave.
    constexpr std::array<float, 4> smoothingOctaves { 0.0f, 1.0f / 12.0f, 1.0f / 6.0f, 1.0f / 3.0f };
    analyzer.setSmoothing (smoothingOctaves[(size_t) juce::jlimit (0, 3, juce::roundToInt (smoothingParameter->load()))]);

    // The history moves on first, so the copy it takes is the shape of the previous frame;
    // then the live shape is worked out afresh, every frame.
    scene.advance (elapsed, speed);
    analyzer.setSampleRate (processor.getDisplaySampleRate());
    analyzer.analyze (mode, windowLeft.data(), windowRight.data(), gain, elapsed, scene.liveSlice (mode));

    if (frequencyMode)
    {
        analyzer.peakOutline (scene.peakSlice());
        analyzer.historyOutline (scene.historySlice());
    }
    else
    {
        scene.peakSlice().points.clear();
        scene.historySlice().points.clear();
    }

    updateReadout (frequencyMode, gain);
    updateGuides (frequencyMode, sensitivityDb);

    scene.build (getCamera(), (float) width / (float) height, (float) height, vertices, indices);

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
