cmake_minimum_required(VERSION 3.21)

# Default to Release (-O3 -DNDEBUG) on single-config generators (Makefiles/Ninja)
# so local plugin builds never accidentally compile unoptimized (-O0).
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type (Release, Debug, RelWithDebInfo, MinSizeRel)" FORCE)
endif()

if(APPLE)
    set(CELLULAR48_OSX_ARCH "x86_64" CACHE STRING "macOS target architecture (x86_64, arm64, or x86_64;arm64)")
    # arm64 macOS requires macOS 11.0+; pure x86_64 retains macOS 10.13 High Sierra compatibility
    if(CELLULAR48_OSX_ARCH MATCHES "arm64")
        set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS deployment target" FORCE)
    else()
        set(CMAKE_OSX_DEPLOYMENT_TARGET "10.13" CACHE STRING "Minimum macOS deployment target" FORCE)
    endif()
    set(CMAKE_OSX_ARCHITECTURES "${CELLULAR48_OSX_ARCH}" CACHE STRING "" FORCE)
endif()

project(Cellular48 VERSION 2.2.0 LANGUAGES C CXX)

if(APPLE)
    enable_language(OBJC)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

option(BUILD_TESTING "Build headless unit tests (cellular48_tests)" ON)
option(BUILD_STANDALONE "Build standalone application" ON)
option(BUILD_VST3 "Build VST3 plugin via clap-wrapper" ON)

if(UNIX AND NOT APPLE)
    set(CELLULAR48_EMBED_DEFAULT ON)
else()
    set(CELLULAR48_EMBED_DEFAULT OFF)
endif()
option(CELLULAR48_EMBED_ASSETS "Embed Daum_Regular.ttf and assets/*.png directly into binaries" ${CELLULAR48_EMBED_DEFAULT})

set(THIRD_PARTY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party")

set(CELLULAR48_SKIN_ASSETS
    pad_silicone.png
    chassis_2x.png
    lcd_bg.png
    pad_idle.png
    pad_active.png
    btn_normal.png
    btn_pressed.png
)

# ==============================================================================
# cellular48_core (100% Pure C++17 Static Library — No OS GUI/Audio Headers)
# ==============================================================================
set(CORE_SOURCES
    src/engine/CoreInfo.cpp
    src/engine/SampleLoader.cpp
    src/engine/AugmentDsp.cpp
    src/engine/MasterSection.cpp
    src/engine/Voice.cpp
    src/engine/DrumEngine.cpp
    src/preset/KitSerializer.cpp
)

add_library(cellular48_core STATIC ${CORE_SOURCES})
target_include_directories(cellular48_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${THIRD_PARTY_DIR}"
    "${THIRD_PARTY_DIR}/dr_libs"
    "${THIRD_PARTY_DIR}/nlohmann"
)
target_compile_features(cellular48_core PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(cellular48_core PRIVATE /W4)
else()
    target_compile_options(cellular48_core PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# ==============================================================================
# cellular48_ui (Dear ImGui + Platform Window Abstraction)
# ==============================================================================
set(IMGUI_SOURCES
    "${THIRD_PARTY_DIR}/imgui/imgui.cpp"
    "${THIRD_PARTY_DIR}/imgui/imgui_draw.cpp"
    "${THIRD_PARTY_DIR}/imgui/imgui_tables.cpp"
    "${THIRD_PARTY_DIR}/imgui/imgui_widgets.cpp"
    "${THIRD_PARTY_DIR}/imgui/backends/imgui_impl_opengl3.cpp"
)

set(UI_SOURCES
    ${IMGUI_SOURCES}
    src/ui/Theme.cpp
    src/ui/UserPrefs.cpp
    src/ui/HardwareWidgets.cpp
    src/ui/MasterPanel.cpp
    src/ui/MainEditor.cpp
    src/ui/WaveformView.cpp
    src/ui/SampleFinder.cpp
)

if(APPLE)
    list(APPEND UI_SOURCES
        "${THIRD_PARTY_DIR}/imgui/backends/imgui_impl_metal.mm"
        src/platform/PlatformWindow_Mac.mm
    )
elseif(WIN32)
    list(APPEND UI_SOURCES
        "${THIRD_PARTY_DIR}/imgui/backends/imgui_impl_win32.cpp"
        src/platform/PlatformWindow_Win.cpp
    )
else()
    list(APPEND UI_SOURCES
        src/platform/PlatformWindow_Linux.cpp
    )
endif()

add_library(cellular48_ui STATIC ${UI_SOURCES})
target_link_libraries(cellular48_ui PUBLIC cellular48_core)
target_include_directories(cellular48_ui PUBLIC
    "${THIRD_PARTY_DIR}/imgui"
    "${THIRD_PARTY_DIR}/imgui/backends"
    "${THIRD_PARTY_DIR}/stb"
)
target_compile_definitions(cellular48_ui PUBLIC
    IMGUI_DISABLE_OBSOLETE_FUNCTIONS
)

set(CELLULAR48_ASSETS_EMBEDDED OFF)
if(CELLULAR48_EMBED_ASSETS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        set(EMBED_INPUTS)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf")
            list(APPEND EMBED_INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf")
        endif()
        foreach(_asset IN LISTS CELLULAR48_SKIN_ASSETS)
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}")
                list(APPEND EMBED_INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}")
            endif()
        endforeach()
        if(EMBED_INPUTS)
            set(EMBED_OUT_DIR "${CMAKE_BINARY_DIR}/generated")
            set(EMBED_HPP "${EMBED_OUT_DIR}/EmbeddedAssets.hpp")
            set(EMBED_CPP "${EMBED_OUT_DIR}/EmbeddedAssets.cpp")
            add_custom_command(
                OUTPUT "${EMBED_HPP}" "${EMBED_CPP}"
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_assets.py"
                        "${EMBED_OUT_DIR}" ${EMBED_INPUTS}
                DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_assets.py" ${EMBED_INPUTS}
                COMMENT "Embedding font and PNG skin assets into binary"
                VERBATIM
            )
            target_sources(cellular48_ui PRIVATE "${EMBED_CPP}" "${EMBED_HPP}")
            target_include_directories(cellular48_ui PRIVATE "${EMBED_OUT_DIR}")
            target_compile_definitions(cellular48_ui PRIVATE CELLULAR48_HAS_EMBEDDED_ASSETS=1)
            set(CELLULAR48_ASSETS_EMBEDDED ON)
        endif()
    else()
        message(STATUS "Python3 not found; falling back to copying assets beside Linux binaries.")
    endif()
endif()

if(APPLE)
    target_compile_definitions(cellular48_ui PRIVATE GL_SILENCE_DEPRECATION)
    set_source_files_properties(
        "${THIRD_PARTY_DIR}/imgui/backends/imgui_impl_metal.mm"
        src/platform/PlatformWindow_Mac.mm
        PROPERTIES COMPILE_FLAGS "-fobjc-arc"
    )
    target_link_libraries(cellular48_ui PUBLIC
        "-framework Cocoa"
        "-framework Metal"
        "-framework QuartzCore"
        "-framework OpenGL"
    )
elseif(WIN32)
    target_link_libraries(cellular48_ui PUBLIC opengl32 comdlg32 shell32 ole32)
else()
    find_package(X11 REQUIRED)
    find_package(OpenGL REQUIRED)
    target_include_directories(cellular48_ui PUBLIC ${X11_INCLUDE_DIR})
    target_link_libraries(cellular48_ui PUBLIC ${X11_LIBRARIES} OpenGL::GL dl pthread)
endif()

# ==============================================================================
# Cellular48 CLAP Plugin
# ==============================================================================
set(CLAP_PLUGIN_SOURCES
    src/plugin_entry.cpp
    src/CellularPlugin.cpp
)

add_library(Cellular48 MODULE ${CLAP_PLUGIN_SOURCES})
target_link_libraries(Cellular48 PRIVATE cellular48_core cellular48_ui)
target_include_directories(Cellular48 PRIVATE
    "${THIRD_PARTY_DIR}/clap/include"
    "${THIRD_PARTY_DIR}/clap-helpers/include"
)

if(APPLE)
    set_target_properties(Cellular48 PROPERTIES
        BUNDLE TRUE
        BUNDLE_EXTENSION "clap"
        OUTPUT_NAME "Cellular48"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Info.plist.in"
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.seokju.cellular48"
    )
    target_link_options(Cellular48 PRIVATE
        -Wl,-exported_symbol,_clap_entry
    )
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf")
        add_custom_command(TARGET Cellular48 POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:Cellular48>/Resources"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf"
                "$<TARGET_BUNDLE_CONTENT_DIR:Cellular48>/Resources/Daum_Regular.ttf"
            COMMENT "Bundling Daum_Regular.ttf into Cellular48.clap"
        )
    endif()
    foreach(_asset IN LISTS CELLULAR48_SKIN_ASSETS)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}")
            add_custom_command(TARGET Cellular48 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:Cellular48>/Resources"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}"
                    "$<TARGET_BUNDLE_CONTENT_DIR:Cellular48>/Resources/${_asset}"
                COMMENT "Bundling ${_asset} into Cellular48.clap"
            )
        endif()
    endforeach()
    find_program(MACOS_SETFILE_EXECUTABLE SetFile)
    if(MACOS_SETFILE_EXECUTABLE)
        add_custom_command(TARGET Cellular48 POST_BUILD
            COMMAND "${MACOS_SETFILE_EXECUTABLE}" -a B "$<TARGET_BUNDLE_DIR:Cellular48>"
            COMMENT "Setting macOS Finder bundle bit on Cellular48.clap"
        )
    endif()
elseif(UNIX)
    set_target_properties(Cellular48 PROPERTIES
        PREFIX ""
        OUTPUT_NAME "cellular48"
        SUFFIX ".clap"
    )
    if(NOT CELLULAR48_ASSETS_EMBEDDED)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf")
            add_custom_command(TARGET Cellular48 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf"
                    "$<TARGET_FILE_DIR:Cellular48>/Daum_Regular.ttf"
                COMMENT "Copying Daum_Regular.ttf beside cellular48.clap"
            )
        endif()
        foreach(_asset IN LISTS CELLULAR48_SKIN_ASSETS)
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}")
                add_custom_command(TARGET Cellular48 POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:Cellular48>/assets"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}"
                        "$<TARGET_FILE_DIR:Cellular48>/assets/${_asset}"
                    COMMENT "Copying ${_asset} beside cellular48.clap"
                )
            endif()
        endforeach()
    endif()
elseif(WIN32)
    set_target_properties(Cellular48 PROPERTIES
        PREFIX ""
        OUTPUT_NAME "cellular48"
        SUFFIX ".clap"
    )
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf")
        add_custom_command(TARGET Cellular48 POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf"
                "$<TARGET_FILE_DIR:Cellular48>/Daum_Regular.ttf"
            COMMENT "Copying Daum_Regular.ttf beside cellular48.clap"
        )
    endif()
endif()

# ==============================================================================
# Cellular48 VST3 Plugin (wrapped via free-audio/clap-wrapper)
# ==============================================================================
if(BUILD_VST3
   AND EXISTS "${THIRD_PARTY_DIR}/clap-wrapper/CMakeLists.txt"
   AND EXISTS "${THIRD_PARTY_DIR}/vst3sdk/CMakeLists.txt")
    set(CLAP_SDK_ROOT "${THIRD_PARTY_DIR}/clap" CACHE PATH "" FORCE)
    set(VST3_SDK_ROOT "${THIRD_PARTY_DIR}/vst3sdk" CACHE PATH "" FORCE)
    set(CLAP_WRAPPER_DOWNLOAD_DEPENDENCIES OFF CACHE BOOL "" FORCE)
    set(CLAP_WRAPPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    if(NOT TARGET ghc_filesystem)
        add_library(ghc_filesystem INTERFACE)
        target_include_directories(ghc_filesystem INTERFACE "${THIRD_PARTY_DIR}")
    endif()
    add_subdirectory("${THIRD_PARTY_DIR}/clap-wrapper" "${CMAKE_BINARY_DIR}/clap-wrapper" EXCLUDE_FROM_ALL)

    add_library(Cellular48_vst3 MODULE ${CLAP_PLUGIN_SOURCES})
    target_link_libraries(Cellular48_vst3 PRIVATE cellular48_core cellular48_ui)
    target_include_directories(Cellular48_vst3 PRIVATE
        "${THIRD_PARTY_DIR}/clap/include"
        "${THIRD_PARTY_DIR}/clap-helpers/include"
    )
    target_add_vst3_wrapper(
        TARGET Cellular48_vst3
        OUTPUT_NAME "Cellular48"
        BUNDLE_IDENTIFIER "com.seokju.cellular48.vst3"
        BUNDLE_VERSION "${PROJECT_VERSION}"
        SUPPORTS_ALL_NOTE_EXPRESSIONS FALSE
    )

    if(APPLE)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf")
            add_custom_command(TARGET Cellular48_vst3 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:Cellular48_vst3>/Resources"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf"
                    "$<TARGET_BUNDLE_CONTENT_DIR:Cellular48_vst3>/Resources/Daum_Regular.ttf"
                COMMENT "Bundling Daum_Regular.ttf into Cellular48.vst3"
            )
        endif()
        foreach(_asset IN LISTS CELLULAR48_SKIN_ASSETS)
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}")
                add_custom_command(TARGET Cellular48_vst3 POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:Cellular48_vst3>/Resources"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}"
                        "$<TARGET_BUNDLE_CONTENT_DIR:Cellular48_vst3>/Resources/${_asset}"
                    COMMENT "Bundling ${_asset} into Cellular48.vst3"
                )
            endif()
        endforeach()
    elseif(UNIX AND NOT CELLULAR48_ASSETS_EMBEDDED)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf")
            add_custom_command(TARGET Cellular48_vst3 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf"
                    "$<TARGET_FILE_DIR:Cellular48_vst3>/Daum_Regular.ttf"
                COMMENT "Copying Daum_Regular.ttf into Cellular48.vst3"
            )
        endif()
        foreach(_asset IN LISTS CELLULAR48_SKIN_ASSETS)
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}")
                add_custom_command(TARGET Cellular48_vst3 POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:Cellular48_vst3>/assets"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}"
                        "$<TARGET_FILE_DIR:Cellular48_vst3>/assets/${_asset}"
                    COMMENT "Copying ${_asset} into Cellular48.vst3"
                )
            endif()
        endforeach()
    endif()
endif()

# ==============================================================================
# Standalone Application (Cellular48.app on macOS)
# ==============================================================================
if(BUILD_STANDALONE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/standalone/StandaloneMain.cpp")
    set(STANDALONE_SOURCES
        src/standalone/AudioMidiHost.cpp
        src/standalone/StandaloneMain.cpp
    )
    if(APPLE)
        list(APPEND STANDALONE_SOURCES src/standalone/MidiInput_Mac.mm)
        add_executable(Cellular48Standalone MACOSX_BUNDLE ${STANDALONE_SOURCES})
        set_target_properties(Cellular48Standalone PROPERTIES
            OUTPUT_NAME "Cellular48"
            MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/cmake/StandaloneInfo.plist.in"
            XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.seokju.cellular48.standalone"
        )
        set_source_files_properties(src/standalone/MidiInput_Mac.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
        target_link_libraries(Cellular48Standalone PRIVATE
            cellular48_core
            cellular48_ui
            "-framework CoreAudio"
            "-framework AudioToolbox"
            "-framework CoreMIDI"
            "-framework CoreFoundation"
        )
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf")
            add_custom_command(TARGET Cellular48Standalone POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:Cellular48Standalone>/Resources"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf"
                    "$<TARGET_BUNDLE_CONTENT_DIR:Cellular48Standalone>/Resources/Daum_Regular.ttf"
                COMMENT "Bundling Daum_Regular.ttf into Cellular48.app"
            )
        endif()
        foreach(_asset IN LISTS CELLULAR48_SKIN_ASSETS)
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}")
                add_custom_command(TARGET Cellular48Standalone POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:Cellular48Standalone>/Resources"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}"
                        "$<TARGET_BUNDLE_CONTENT_DIR:Cellular48Standalone>/Resources/${_asset}"
                    COMMENT "Bundling ${_asset} into Cellular48.app"
                )
            endif()
        endforeach()
    elseif(WIN32)
        list(APPEND STANDALONE_SOURCES src/standalone/MidiInput_Win.cpp)
        add_executable(Cellular48Standalone WIN32 ${STANDALONE_SOURCES})
        set_target_properties(Cellular48Standalone PROPERTIES OUTPUT_NAME "Cellular48")
        target_link_libraries(Cellular48Standalone PRIVATE cellular48_core cellular48_ui winmm)
    else()
        list(APPEND STANDALONE_SOURCES src/standalone/MidiInput_Linux.cpp)
        add_executable(Cellular48Standalone ${STANDALONE_SOURCES})
        set_target_properties(Cellular48Standalone PROPERTIES OUTPUT_NAME "cellular48")
        target_link_libraries(Cellular48Standalone PRIVATE cellular48_core cellular48_ui pthread dl m)
        find_package(ALSA QUIET)
        if(ALSA_FOUND)
            target_compile_definitions(Cellular48Standalone PRIVATE CELLULAR48_HAVE_ALSA=1)
            target_link_libraries(Cellular48Standalone PRIVATE ALSA::ALSA)
        else()
            message(STATUS "ALSA development library not found; Linux standalone MIDI input disabled (install alsa-lib-devel / libasound2-dev to enable).")
        endif()
        if(NOT CELLULAR48_ASSETS_EMBEDDED)
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf")
                add_custom_command(TARGET Cellular48Standalone POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${CMAKE_CURRENT_SOURCE_DIR}/Daum_Regular.ttf"
                        "$<TARGET_FILE_DIR:Cellular48Standalone>/Daum_Regular.ttf"
                    COMMENT "Copying Daum_Regular.ttf beside cellular48 standalone"
                )
            endif()
            foreach(_asset IN LISTS CELLULAR48_SKIN_ASSETS)
                if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}")
                    add_custom_command(TARGET Cellular48Standalone POST_BUILD
                        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:Cellular48Standalone>/assets"
                        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                            "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_asset}"
                            "$<TARGET_FILE_DIR:Cellular48Standalone>/assets/${_asset}"
                        COMMENT "Copying ${_asset} beside cellular48 standalone"
                    )
                endif()
            endforeach()
        endif()
    endif()
    target_include_directories(Cellular48Standalone PRIVATE "${THIRD_PARTY_DIR}/miniaudio")
endif()

# ==============================================================================
# Headless Unit Tests (cellular48_tests)
# ==============================================================================
if(BUILD_TESTING AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_engine.cpp")
    add_executable(cellular48_tests tests/test_engine.cpp)
    target_link_libraries(cellular48_tests PRIVATE cellular48_core cellular48_ui)
    target_include_directories(cellular48_tests PRIVATE
        "${THIRD_PARTY_DIR}/clap/include"
        "${THIRD_PARTY_DIR}/clap-helpers/include"
    )
endif()
