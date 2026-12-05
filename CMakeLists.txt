cmake_minimum_required(VERSION 3.22)

project(CapsuleScope VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# Link the MSVC runtime statically so the Windows plugin needs no redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG        8.0.17-security
    GIT_SHALLOW    ON)
FetchContent_MakeAvailable(JUCE)

# JUCE has no CLAP format of its own; this adds one to a JUCE plugin.
FetchContent_Declare(clap-juce-extensions
    GIT_REPOSITORY https://github.com/free-audio/clap-juce-extensions.git
    GIT_TAG        1a1f724153f7fe9960804b045d8d708f3eb29ac3)
FetchContent_MakeAvailable(clap-juce-extensions)

# Pure C++ analysis and geometry: no JUCE, so it can be unit tested on its own.
add_library(CapsuleCore STATIC
    src/Fft.cpp
    src/MonoLossCapture.cpp
    src/SliceAnalyzer.cpp
    src/TunnelScene.cpp)
target_include_directories(CapsuleCore PUBLIC src)
set_target_properties(CapsuleCore PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

# CI publishes an immutable release for each run. Embed the same version in every bundle.
set(CAPSULESCOPE_PATCH_VERSION "${PROJECT_VERSION_PATCH}" CACHE STRING "Release patch number")
set(plugin_version "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}.${CAPSULESCOPE_PATCH_VERSION}")
file(WRITE "${CMAKE_BINARY_DIR}/release-version.txt" "${plugin_version}\n")

# Audio Units exist on macOS only.
set(plugin_formats VST3 Standalone)
if(APPLE)
    list(APPEND plugin_formats AU)
endif()

juce_add_plugin(CapsuleScope
    VERSION "${plugin_version}"
    COMPANY_NAME "CapsuleScope"
    PLUGIN_MANUFACTURER_CODE Cpsc
    PLUGIN_CODE Cps1
    FORMATS ${plugin_formats}
    PRODUCT_NAME "CapsuleScope"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    VST3_CATEGORIES Fx Analyzer
    COPY_PLUGIN_AFTER_BUILD FALSE)

target_sources(CapsuleScope PRIVATE
    src/PluginProcessor.cpp
    src/PluginEditor.cpp
    src/TunnelRenderer.cpp)

target_compile_definitions(CapsuleScope PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0)

clap_juce_extensions_plugin(TARGET CapsuleScope
    CLAP_ID "org.soundplugin.capsulescope"
    CLAP_FEATURES audio-effect analyzer stereo)

# JACK support needs the JACK headers, which only the Linux development machine has.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(CapsuleScope PUBLIC JUCE_JACK=1 JUCE_ALSA=1)
endif()

target_link_libraries(CapsuleScope
    PRIVATE
        CapsuleCore
        juce::juce_audio_utils
        juce::juce_opengl
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

enable_testing()
add_executable(CapsuleCoreTests tests/CapsuleCoreTests.cpp)
target_link_libraries(CapsuleCoreTests PRIVATE CapsuleCore)
add_test(NAME CapsuleCoreTests COMMAND CapsuleCoreTests)

# Loads the built VST3 like a DAW would. Pass --no-editor on machines without a display.
option(CAPSULESCOPE_HOST_TEST_NO_EDITOR "Skip opening the plugin window in HostSmokeTest" OFF)
juce_add_console_app(HostSmokeTest PRODUCT_NAME "HostSmokeTest")
target_sources(HostSmokeTest PRIVATE tests/HostSmokeTest.cpp)
target_compile_definitions(HostSmokeTest PRIVATE
    JUCE_PLUGINHOST_VST3=1
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0)
target_link_libraries(HostSmokeTest PRIVATE
    juce::juce_audio_utils
    juce::juce_recommended_config_flags)
add_dependencies(HostSmokeTest CapsuleScope_VST3)
add_test(NAME HostSmokeTest
    COMMAND HostSmokeTest
        "$<TARGET_GENEX_EVAL:CapsuleScope_VST3,$<TARGET_PROPERTY:CapsuleScope_VST3,JUCE_PLUGIN_ARTEFACT_FILE>>"
        "$<$<BOOL:${CAPSULESCOPE_HOST_TEST_NO_EDITOR}>:--no-editor>")

# Loads the built CLAP and checks what it announces to a host.
add_executable(ClapLoadTest tests/ClapLoadTest.cpp)
target_link_libraries(ClapLoadTest PRIVATE clap ${CMAKE_DL_LIBS})
add_dependencies(ClapLoadTest CapsuleScope_CLAP)
add_test(NAME ClapLoadTest
    COMMAND ClapLoadTest
        "$<TARGET_GENEX_EVAL:CapsuleScope_CLAP,$<TARGET_PROPERTY:CapsuleScope_CLAP,JUCE_PLUGIN_ARTEFACT_FILE>>")
