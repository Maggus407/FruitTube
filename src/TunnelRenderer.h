#pragma once

#include "MonoLossCapture.h"
#include "PluginProcessor.h"
#include "SliceAnalyzer.h"
#include "TunnelScene.h"

#include <juce_opengl/juce_opengl.h>

/** The view: pulls audio from the processor and draws it with OpenGL.

    Frequency, Phase and Spikes show the 3D capsule; in frequency mode with scales and,
    under the mouse, the frequency and levels.

    Mono shows the last seconds flat, time against frequency, coloured by how much of each
    band is lost when left and right are summed. It can be frozen, and a point in it
    picked, to read the levels and the loss at that moment and frequency. */
class TunnelRenderer final : public juce::Component,
                             private juce::OpenGLRenderer,
                             private juce::Timer
{
public:
    explicit TunnelRenderer (CapsuleScopeProcessor&);
    ~TunnelRenderer() override;

    void paint (juce::Graphics&) override;

    /** Mono view: stops taking in new sound, so the picture stands still and can be read.
        Unfreezing starts a new capture. Call on the message thread. */
    void setFrozen (bool shouldBeFrozen);
    bool isFrozen() const { return frozen.load(); }
    std::function<void()> onFrozenChanged; // also called when a click in the picture froze it

    static constexpr int monoModeIndex = 3; // value of the "mode" parameter for the Mono view

    // Capsule: drag turns it, the wheel moves closer or away, a double click resets the view.
    // Mono view: a click freezes the picture and picks a point, dragging moves the point,
    // a double click lets the picture run again.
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

    int pullAudio (bool afterSilence);
    void buildMonoView (int width, int height, float sensitivityDb);
    void updateMonoReadout();
    void paintMonoView (juce::Graphics&);
    void pickMonoPoint (juce::Point<float> position);
    juce::Rectangle<float> monoPlotArea() const;
    int currentMode() const;
    void updateGuides (bool frequencyMode, float sensitivityDb);
    void updateReadout (bool frequencyMode);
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

    // Mono view. The picked point is given as a position in the picture: u = 0 (oldest) .. 1 (newest),
    // v = 0 (lowest frequency) .. 1 (highest). Written on the message thread.
    std::atomic<bool> frozen { false }, restartCapture { false };
    std::atomic<bool> picked { false };
    std::atomic<float> pickedU { 0.0f }, pickedV { 0.0f };

    // What the capture holds at the picked point, or under the mouse (OpenGL thread).
    std::atomic<bool> monoMarkerShown { false }, monoReadoutValid { false }, monoSignificant { false };
    std::atomic<float> monoMarkerU { 0.0f }, monoMarkerV { 0.0f };
    std::atomic<float> monoSecondsAgo { 0.0f }, monoHz { 0.0f }, monoLeftDb { 0.0f }, monoRightDb { 0.0f }, monoLossDb { 0.0f };

    // What the scales were last painted for; a change means they have to be painted again.
    int paintedMode = -1;
    float paintedSensitivityDb = 0.0f;
    double paintedSampleRate = 0.0;

    // Everything below is only touched on the OpenGL thread.
    capsule::SliceAnalyzer analyzer;
    capsule::TunnelScene scene;
    capsule::MonoLossCapture capture;
    bool drewMonoView = false;
    std::vector<capsule::Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<float> windowLeft, windowRight, incomingLeft, incomingRight;
    double lastFrameTime = 0.0;
    double secondsWithoutAudio = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TunnelRenderer)
};
