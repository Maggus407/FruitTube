#pragma once

#include "PluginProcessor.h"
#include "SliceAnalyzer.h"
#include "TunnelScene.h"

#include <juce_opengl/juce_opengl.h>

/** The 3D view: pulls audio from the processor, feeds the scene and draws it with OpenGL.
    In frequency mode it also shows scales and, under the mouse, the frequency and levels. */
class TunnelRenderer final : public juce::Component,
                             private juce::OpenGLRenderer,
                             private juce::Timer
{
public:
    explicit TunnelRenderer (CapsuleScopeProcessor&);
    ~TunnelRenderer() override;

    void paint (juce::Graphics&) override;

    // Drag turns the capsule, the wheel moves closer or away, a double click resets the view.
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

private:
    void newOpenGLContextCreated() override;
    void renderOpenGL() override;
    void openGLContextClosing() override;
    void timerCallback() override;

    int pullAudio();
    void updateGuides (bool frequencyMode, float sensitivityDb);
    void updateReadout (bool frequencyMode, float gain);
    void paintScales (juce::Graphics&);
    void paintReadout (juce::Graphics&);
    bool inFrequencyMode() const;
    capsule::Camera getCamera() const;
    void setCamera (const capsule::Camera&);

    CapsuleScopeProcessor& processor;
    std::atomic<float>* modeParameter = nullptr;
    std::atomic<float>* speedParameter = nullptr;
    std::atomic<float>* sensitivityParameter = nullptr;
    std::atomic<float>* detailParameter = nullptr;
    std::atomic<float>* smoothingParameter = nullptr;

    juce::OpenGLContext context;
    std::unique_ptr<juce::OpenGLShaderProgram> shader;
    juce::String shaderError;
    unsigned int vertexBuffer = 0, indexBuffer = 0;
    int positionAttribute = -1, colourAttribute = -1, edgeAttribute = -1, coverAttribute = -1;

    // Written by the mouse on the message thread, read on the OpenGL thread.
    std::atomic<float> cameraYaw { capsule::Camera().yaw };
    std::atomic<float> cameraPitch { capsule::Camera().pitch };
    std::atomic<float> cameraDistance { capsule::Camera().distance };
    capsule::Camera dragStart;

    // Where the mouse is (message thread) and what the picture shows there (OpenGL thread).
    std::atomic<bool> hovering { false };
    std::atomic<float> hoverX { 0.0f }, hoverY { 0.0f }; // pixels inside this component
    std::atomic<bool> readoutValid { false };
    std::atomic<float> readoutHz { 0.0f }, readoutLeftDb { 0.0f }, readoutRightDb { 0.0f }, readoutY { 0.0f };

    // What the scales were last painted for; a change means they have to be painted again.
    bool paintedFrequencyMode = false;
    float paintedSensitivityDb = 0.0f;
    double paintedSampleRate = 0.0;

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
