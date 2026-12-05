# PoseidonStudioTests — Studio asset-editor UI suite driven by the Dear ImGui
# Test Engine. Runs StudioApp::render() in a headless SDL+ImGui loop against the
# synthetic fixtures under tests/fixtures/studio. Requires the imgui "test-engine"
# feature (see vcpkg.json).
project(PoseidonStudioTests)

# The "test-engine" feature left vcpkg.json on 2026-10-08 (7b1044715, publishing). Without it there is
# no imgui_te_engine.h and this target cannot compile -- which stopped every full build before ctest.
# Build the suite only where the Test Engine is installed; otherwise say so and skip it.
find_package(imgui CONFIG REQUIRED)
get_target_property(_poseidon_imgui_includes imgui::imgui INTERFACE_INCLUDE_DIRECTORIES)
find_path(POSEIDON_IMGUI_TEST_ENGINE_INCLUDE imgui_te_engine.h
    HINTS ${_poseidon_imgui_includes}
    PATH_SUFFIXES imgui
    NO_CACHE)
if(NOT POSEIDON_IMGUI_TEST_ENGINE_INCLUDE)
    message(STATUS "PoseidonStudioTests skipped: imgui is built without the test-engine feature")
    return()
endif()

set(STUDIO_TEST_SOURCES
    studio_ui_tests.cpp
    ${CMAKE_SOURCE_DIR}/apps/tools/Studio/StudioApp.cpp
    ${CMAKE_SOURCE_DIR}/apps/tools/Studio/StudioConfig.cpp
)

add_executable(PoseidonStudioTests ${STUDIO_TEST_SOURCES})

target_compile_definitions(PoseidonStudioTests PRIVATE
    IMGUI_ENABLE_TEST_ENGINE
    IMGUI_ENABLE_FREETYPE
    $<$<CONFIG:Debug>:_DEBUG>
)

find_package(SDL3 CONFIG REQUIRED)
find_package(freetype CONFIG REQUIRED)
find_package(CLI11 CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)

target_link_libraries(PoseidonStudioTests PRIVATE
    Poseidon
    PoseidonOpenAL
    SDL3::SDL3
    Freetype::Freetype
    CLI11::CLI11
    imgui::imgui
)

if(WIN32)
    target_link_libraries(PoseidonStudioTests PRIVATE
        ws2_32 winmm version comctl32 ole32 shell32
        legacy_stdio_definitions.lib
    )
elseif(APPLE)
    target_link_libraries(PoseidonStudioTests PRIVATE
        Poseidon PoseidonOpenAL
        pthread dl
    )
else()
    target_link_libraries(PoseidonStudioTests PRIVATE
        -Wl,--start-group
        Poseidon PoseidonOpenAL
        -Wl,--end-group
        pthread dl
    )
endif()

target_include_directories(PoseidonStudioTests PRIVATE
    ${CMAKE_SOURCE_DIR}/engine
    ${CMAKE_SOURCE_DIR}/apps/tools/Studio
)

# Copy fixture files next to the binary so the suite can run from its build dir.
set(FIXTURES_SRC ${CMAKE_SOURCE_DIR}/tests/fixtures/studio)
set(FIXTURES_DST ${CMAKE_CURRENT_BINARY_DIR}/fixtures)
add_custom_command(TARGET PoseidonStudioTests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${FIXTURES_SRC} ${FIXTURES_DST}
)

# Discover individual ImGui Test Engine test cases for CTest.
include(${CMAKE_SOURCE_DIR}/cmake/ImGuiTestDiscovery.cmake)
imgui_discover_tests(PoseidonStudioTests
    EXTRA_ARGS "${FIXTURES_DST}"
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
