cmake_minimum_required(VERSION 3.22)
project(iRigen VERSION 0.6.0)
set(CMAKE_CXX_STANDARD 17)

include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(iRigen COMPANY_NAME "ymMatyy" PLUGIN_MANUFACTURER_CODE Ymmt PLUGIN_CODE Irgn
    FORMATS VST3 PRODUCT_NAME "iRigen")

set(FONT ${CMAKE_BINARY_DIR}/TitanOne-Regular.ttf)
if(EXISTS ${CMAKE_SOURCE_DIR}/TitanOne-Regular.ttf)
  file(COPY ${CMAKE_SOURCE_DIR}/TitanOne-Regular.ttf DESTINATION ${CMAKE_BINARY_DIR})
else()
  file(DOWNLOAD https://cdn.jsdelivr.net/fontsource/fonts/titan-one@latest/latin-400-normal.ttf ${FONT})
endif()

file(SIZE ${FONT} FONT_SIZE)
if(FONT_SIZE LESS 1000)
  message(FATAL_ERROR "Add TitanOne-Regular.ttf to the repository root")
endif()

juce_add_binary_data(Assets SOURCES ${FONT})
juce_generate_juce_header(iRigen)
target_sources(iRigen PRIVATE Source/Plugin.cpp)
target_compile_definitions(iRigen PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(iRigen PRIVATE Assets juce::juce_audio_utils PUBLIC juce::juce_recommended_config_flags)
