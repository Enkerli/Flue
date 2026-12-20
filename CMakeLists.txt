cmake_minimum_required(VERSION 3.22)
project(Flue VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED YES)
set(CMAKE_C_STANDARD 99)

# enkerli-juce is a git submodule: a plain `git clone` leaves it empty. Initialize it so fresh clones just work.
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/enkerli-juce/cmake/EnkerliPlugin.cmake")
    find_package(Git QUIET)
    if(GIT_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
        execute_process(COMMAND "${GIT_EXECUTABLE}" submodule update --init enkerli-juce
                        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/enkerli-juce/cmake/EnkerliPlugin.cmake")
        message(FATAL_ERROR "enkerli-juce submodule missing. Run: git submodule update --init")
    endif()
endif()

# ── The core and its checks: plain C/C++, no JUCE (cmake --build build --target flue_check) ──
add_library(flue_core STATIC core/wind.c)
target_include_directories(flue_core PUBLIC core)
set_target_properties(flue_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(wind_test EXCLUDE_FROM_ALL core/wind.c core/wind_test.c)
if(NOT WIN32)
    target_link_libraries(wind_test PRIVATE m)
endif()
add_executable(engine_test EXCLUDE_FROM_ALL tests/engine_test.cpp)
target_link_libraries(engine_test PRIVATE flue_core)
add_custom_target(flue_check
    COMMAND wind_test
    COMMAND engine_test
    DEPENDS wind_test engine_test
    COMMENT "core tests (the Breath Router's, in C) and the engine's block/order checks")

# ── The plugin ──
include("${CMAKE_CURRENT_SOURCE_DIR}/enkerli-juce/cmake/EnkerliPlugin.cmake")
enkerli_resolve_juce()

enkerli_add_midi_effect_plugin(Flue
    PRODUCT_NAME "Flue"
    PLUGIN_CODE  Flue
    VERSION      "${PROJECT_VERSION}"
    DESCRIPTION  "Breath controller MIDI, cleaned up: smoothed 14-bit breath, key delay, bite and lip bend"
    # The app icon (standalone on Mac, the app on iPad): Assets/icon.svg, from mtilt-suite
    # packages/ui/tools/make-icons.mjs, rendered with packages/ui/tools/render-icon.py.
    ICON_BIG     "${CMAKE_CURRENT_SOURCE_DIR}/Assets/icon_1024.png"
)

target_sources(Flue PRIVATE Source/Plugin.cpp)
if(APPLE)
    # The native save dialog for captures (ObjC++; the share sheet on iPadOS).
    target_sources(Flue PRIVATE enkerli-juce/src/FileExport.mm)
endif()

# The panel: the MTILT Suite Breath Router page, bundled to one classic-script file by WebUI/build.mjs. The file is
# committed so the plugin builds without node; rebuild it after the page changes.
juce_add_binary_data(FlueWebUI
    HEADER_NAME BinaryDataWebUI.h
    NAMESPACE   BinaryData
    SOURCES     WebUI/index.html)

target_link_libraries(Flue PRIVATE
    flue_core
    FlueWebUI
    juce::juce_audio_utils
    juce::juce_gui_extra
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)
