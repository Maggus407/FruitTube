#include "TunnelRenderer.h"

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

void TunnelRenderer::paint (juce::Graphics& g)
{
    // Drawn on top of the OpenGL picture: only the direction letters.
    const auto bounds = getLocalBounds().toFloat();
    const auto centre = bounds.getCentre();
    const auto reachY = bounds.getHeight() * 0.5f - 16.0f;
    const auto reachX = juce::jmin (bounds.getHeight() * 0.5f * 0.9f, bounds.getWidth() * 0.5f - 16.0f);

    g.setColour (juce::Colours::white.withAlpha (0.55f));
    g.setFont (juce::FontOptions (15.0f, juce::Font::bold));

    const auto letter = [&] (const char* text, float x, float y)
    {
        g.drawText (text, juce::Rectangle<float> (24.0f, 24.0f).withCentre ({ x, y }), juce::Justification::centred);
    };

    letter ("L", centre.x - reachX, centre.y);
    letter ("R", centre.x + reachX, centre.y);
    letter ("O", centre.x, centre.y - reachY);
    letter ("U", centre.x, centre.y + reachY);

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

    if (scene.advance (elapsed, speed))
    {
        analyzer.setSampleRate (processor.getDisplaySampleRate());
        analyzer.analyze (mode, windowLeft.data(), windowRight.data(), gain, scene.pushSlice (mode));
    }

    scene.build ((float) width / (float) height, (float) height, vertices, indices);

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
