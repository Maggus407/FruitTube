#include "TunnelRenderer.h"

#include <cmath>
#include <cstddef>

namespace
{
const char* const vertexShaderSource = R"(
attribute vec2 position;
attribute vec4 colour;
attribute float edge;

varying vec4 vColour;
varying float vEdge;

void main()
{
    vColour = colour;
    vEdge = edge;
    gl_Position = vec4 (position, 0.0, 1.0);
}
)";

const char* const fragmentShaderSource = R"(
varying vec4 vColour;
varying float vEdge;

void main()
{
    // Solid core with a narrow soft rim: sharp lines that are still antialiased.
    float e = vEdge * vEdge;
    float softness = 1.0 - e * e;
    gl_FragColor = vec4 (vColour.rgb, vColour.a * softness);
}
)";

const juce::Colour backgroundColour { 0xff05060d };
} // namespace

TunnelRenderer::TunnelRenderer (CapsuleScopeProcessor& p)
    : processor (p),
      modeParameter (p.apvts.getRawParameterValue ("mode")),
      speedParameter (p.apvts.getRawParameterValue ("speed")),
      sensitivityParameter (p.apvts.getRawParameterValue ("sensitivity"))
{
    const auto windowSize = (size_t) capsule::SliceAnalyzer::windowSize;
    windowLeft.assign (windowSize, 0.0f);
    windowRight.assign (windowSize, 0.0f);
    incomingLeft.assign (4096, 0.0f);
    incomingRight.assign (4096, 0.0f);

    vertices.reserve (1 << 16);
    indices.reserve (1 << 18);

    setOpaque (true);

    context.setRenderer (this);
    context.setContinuousRepainting (true);
    context.setComponentPaintingEnabled (true);
    context.attachTo (*this);
}

TunnelRenderer::~TunnelRenderer()
{
    context.detach();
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

    constexpr float reach = 1.14f;
    letter ("L", -reach, 0.0f);
    letter ("R", reach, 0.0f);
    letter ("O", 0.0f, reach);
    letter ("U", 0.0f, -reach);

    if (shaderError.isNotEmpty())
    {
        g.setColour (juce::Colours::orange);
        g.setFont (juce::FontOptions (13.0f));
        g.drawFittedText ("OpenGL problem: " + shaderError, getLocalBounds().reduced (40), juce::Justification::centred, 6);
    }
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
    const auto gain = juce::Decibels::decibelsToGain (sensitivityParameter->load());

    // The history moves on first, so the copy it takes is the shape of the previous frame;
    // then the live shape is worked out afresh, every frame.
    scene.advance (elapsed, speed);
    analyzer.setSampleRate (processor.getDisplaySampleRate());
    analyzer.analyze (mode, windowLeft.data(), windowRight.data(), gain, elapsed, scene.liveSlice (mode));

    scene.build (getCamera(), (float) width / (float) height, (float) height, vertices, indices);

    if (indices.empty())
        return;

    glViewport (0, 0, width, height);
    glDisable (GL_DEPTH_TEST);
    glDisable (GL_CULL_FACE);
    glEnable (GL_BLEND);
    glBlendFunc (GL_SRC_ALPHA, GL_ONE); // additive: overlapping lines glow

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

    glDrawElements (GL_TRIANGLES, (GLsizei) indices.size(), GL_UNSIGNED_INT, nullptr);

    for (const auto attribute : { positionAttribute, colourAttribute, edgeAttribute })
        if (attribute >= 0)
            glDisableVertexAttribArray ((GLuint) attribute);

    glBindBuffer (GL_ARRAY_BUFFER, 0);
    glBindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);
}
