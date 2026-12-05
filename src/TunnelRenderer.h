#pragma once

#include "PluginProcessor.h"
#include "SliceAnalyzer.h"
#include "TunnelScene.h"

#include <juce_opengl/juce_opengl.h>

/** The 3D view: pulls audio from the processor, feeds the scene and draws it with OpenGL. */
class TunnelRenderer final : public juce::Component,
                             private juce::OpenGLRenderer
{
public:
    explicit TunnelRenderer (CapsuleScopeProcessor&);
    ~TunnelRenderer() override;

    void paint (juce::Graphics&) override;

private:
    void newOpenGLContextCreated() override;
    void renderOpenGL() override;
    void openGLContextClosing() override;

    int pullAudio();

    CapsuleScopeProcessor& processor;
    std::atomic<float>* modeParameter = nullptr;
    std::atomic<float>* speedParameter = nullptr;
    std::atomic<float>* sensitivityParameter = nullptr;

    juce::OpenGLContext context;
    std::unique_ptr<juce::OpenGLShaderProgram> shader;
    juce::String shaderError;
    unsigned int vertexBuffer = 0, indexBuffer = 0;
    int positionAttribute = -1, colourAttribute = -1, edgeAttribute = -1;

    // Everything below is only touched on the OpenGL thread.
    capsule::SliceAnalyzer analyzer;
    capsule::TunnelScene scene;
    std::vector<capsule::Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<float> windowLeft, windowRight, incomingLeft, incomingRight;
    double lastFrameTime = 0.0;
    double secondsWithoutAudio = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TunnelRenderer)
};
