cmake_minimum_required(VERSION 3.22)
project(GenieLamp VERSION 1.0.0)
set(CMAKE_CXX_STANDARD 17)
include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW ON)
FetchContent_MakeAvailable(JUCE)
juce_add_plugin(GenieLamp
  PRODUCT_NAME "Genie Lamp"
  COMPANY_NAME "Genie Audio"
  PLUGIN_MANUFACTURER_CODE Geni
  PLUGIN_CODE Lamp
  FORMATS VST3 Standalone
  IS_SYNTH TRUE
  NEEDS_MIDI_INPUT TRUE
  VST3_CATEGORIES Instrument Synth)
target_sources(GenieLamp PRIVATE Source/Plugin.cpp)
target_compile_definitions(GenieLamp PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(GenieLamp PRIVATE juce::juce_audio_utils juce::juce_dsp
  PUBLIC juce::juce_recommended_config_flags)
