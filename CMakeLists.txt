cmake_minimum_required(VERSION 3.22)
project(UG404Synth VERSION 1.0.0)

# Положи папку JUCE рядом с этим файлом (git clone https://github.com/juce-framework/JUCE)
add_subdirectory(JUCE)

juce_add_plugin(UG404Synth
    COMPANY_NAME "Underground"
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
    PLUGIN_MANUFACTURER_CODE Ugnd
    PLUGIN_CODE Ug40
    FORMATS VST3
    PRODUCT_NAME "UG-404 Synth")

target_sources(UG404Synth PRIVATE PluginProcessor.cpp)

target_compile_definitions(UG404Synth PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(UG404Synth
    PRIVATE juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags
           juce::juce_recommended_lto_flags)
