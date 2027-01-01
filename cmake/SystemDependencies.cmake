# Dependency resolution without vcpkg (POSEIDON_USE_SYSTEM_DEPS).
#
# The engine's CMakeLists call find_package(<Pkg> CONFIG REQUIRED) with the package and target
# names the vcpkg ports export. This file satisfies those calls from the system instead:
#
#   * packages whose upstream CMake config every distro ships (SDL3, OpenAL, spdlog,
#     Catch2, glslang) are left to their own config files;
#   * packages a distro may ship only as pkg-config / a CMake Find module (CURL, Freetype, Ogg,
#     Opus, Vorbis, zstd, cJSON, stb) get the vcpkg target names here;
#   * packages distros do not ship at the revision the engine needs (box3d at the PHY-040 pin,
#     enkiTS, Dear ImGui with its SDL3/OpenGL3/FreeType backends, mimalloc 2.x, CLI11 2.4) are
#     built from the same pinned sources the vcpkg ports use, through FetchContent. Point
#     FETCHCONTENT_SOURCE_DIR_<NAME> (BOX3D, ENKITS, IMGUI, MIMALLOC, CLI11) at an unpacked
#     copy to build offline.
#
# Each resolved package gets a stub config in CMAKE_FIND_PACKAGE_REDIRECTS_DIR, which every later
# find_package() reads before any Find module or system config, so the call sites stay unchanged.
# CMake empties that directory at the start of each configure run.

include(FetchContent)
find_package(PkgConfig REQUIRED)

# The fetched projects are configured through normal variables; enkiTS's old
# cmake_minimum_required would otherwise let option() discard them.
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)

function(_poseidon_redirect pkg)
    string(TOLOWER "${pkg}" _lower)
    set(_body "set(${pkg}_FOUND TRUE)\n")
    foreach(_line IN LISTS ARGN)
        string(APPEND _body "${_line}\n")
    endforeach()
    file(WRITE "${CMAKE_FIND_PACKAGE_REDIRECTS_DIR}/${_lower}-config.cmake" "${_body}")
    file(WRITE "${CMAKE_FIND_PACKAGE_REDIRECTS_DIR}/${_lower}-config-version.cmake"
        "set(PACKAGE_VERSION_COMPATIBLE TRUE)\n")
endfunction()

# pkg-config fallback: <alias> becomes an ALIAS of a global PkgConfig:: imported target.
function(_poseidon_pkgconfig_target alias module)
    string(MAKE_C_IDENTIFIER "POSEIDON_PC_${module}" _var)
    pkg_check_modules(${_var} REQUIRED IMPORTED_TARGET GLOBAL ${module})
    add_library(${alias} ALIAS PkgConfig::${_var})
endfunction()

# ── Packages that may lack a CMake config ────────────────────────────────────

find_package(CURL MODULE REQUIRED)
_poseidon_redirect(CURL)

find_package(Freetype MODULE REQUIRED)
_poseidon_redirect(freetype)

find_package(ZLIB MODULE REQUIRED)

find_package(Ogg CONFIG QUIET)
if(NOT TARGET Ogg::ogg)
    _poseidon_pkgconfig_target(Ogg::ogg ogg)
endif()
_poseidon_redirect(Ogg)

find_package(Opus CONFIG QUIET)
if(NOT TARGET Opus::opus)
    _poseidon_pkgconfig_target(Opus::opus opus)
endif()
_poseidon_redirect(Opus)

find_package(Vorbis CONFIG QUIET)
if(NOT TARGET Vorbis::vorbisfile)
    _poseidon_pkgconfig_target(Vorbis::vorbis vorbis)
    _poseidon_pkgconfig_target(Vorbis::vorbisfile vorbisfile)
endif()
_poseidon_redirect(Vorbis)

# zstd < 1.5.6 exports only libzstd_shared / libzstd_static.
find_package(zstd CONFIG QUIET)
if(NOT TARGET zstd::libzstd)
    _poseidon_pkgconfig_target(zstd::libzstd libzstd)
endif()
_poseidon_redirect(zstd)

find_package(cJSON CONFIG QUIET)
if(NOT TARGET cjson)
    _poseidon_pkgconfig_target(cjson libcjson)
endif()
_poseidon_redirect(cJSON)

# stb is header-only; the engine includes <stb_image.h> etc. without a prefix, and several
# targets (WgpuRenderer, Tools) rely on finding it the way vcpkg's shared include dir allowed.
find_path(POSEIDON_STB_INCLUDE_DIR stb_image.h PATH_SUFFIXES stb REQUIRED)
include_directories(SYSTEM ${POSEIDON_STB_INCLUDE_DIR})
_poseidon_redirect(Stb "set(Stb_INCLUDE_DIR \"${POSEIDON_STB_INCLUDE_DIR}\")")

find_package(SDL3 CONFIG REQUIRED)

# ── Packages built from pinned sources ───────────────────────────────────────

# CLI11 2.4.0 (cmake/vcpkg-overlay-ports/cli11): 2.5 removed CLI::IsMember, which the engine
# uses. Precompiled in the project's C++20 mode, as the overlay port does.
set(CLI11_PRECOMPILED ON)
set(CLI11_BUILD_DOCS OFF)
set(CLI11_BUILD_TESTS OFF)
set(CLI11_BUILD_EXAMPLES OFF)
set(CLI11_INSTALL OFF)
FetchContent_Declare(cli11
    URL https://github.com/CLIUtils/CLI11/archive/refs/tags/v2.4.0.tar.gz
    URL_HASH SHA256=d2ce8d5318d2a7a7d1120e2a18caac49cd65423d5d4158cbbc0267e6768af522
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(cli11)
_poseidon_redirect(CLI11)

# box3d: the exact revision of cmake/vcpkg-overlay-ports/box3d (PHY-040). Do not unpin.
set(BOX3D_SAMPLES OFF)
set(BOX3D_UNIT_TESTS OFF)
set(BOX3D_BENCHMARKS OFF)
set(BOX3D_DOCS OFF)
set(BOX3D_COMPILE_WARNING_AS_ERROR OFF)
FetchContent_Declare(box3d
    URL https://github.com/erincatto/box3d/archive/954cf879e717334eb96da9a5c255788fdc9f5f87.tar.gz
    URL_HASH SHA256=d9f15a080708120d4c9dfcc589bfb629f999646402c604fe27d2d4d1f8266504
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(box3d)
# Same marker the overlay port appends: the backend selects the renamed APIs by it.
target_compile_definitions(box3d INTERFACE POSEIDON_BOX3D_PINNED_954CF87=1)
_poseidon_redirect(box3d)

# enkiTS: the revision of the vcpkg enkits 1.11 port. Consumers include <enkiTS/TaskScheduler.h>.
set(ENKITS_BUILD_C_INTERFACE ON)
set(ENKITS_BUILD_EXAMPLES OFF)
set(ENKITS_BUILD_SHARED OFF)
set(ENKITS_INSTALL OFF)
FetchContent_Declare(enkits
    URL https://github.com/dougbinks/enkiTS/archive/03e6a2c0c97208ade44478d617d2002b0f95faf4.tar.gz
    URL_HASH SHA256=d9dca70700978fe9873c472bb6b6a825255fa87eaddf0d1f9bc9c98efd3b1660
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(enkits)
file(GLOB _poseidon_enkits_headers "${enkits_SOURCE_DIR}/src/*.h")
file(COPY ${_poseidon_enkits_headers} DESTINATION "${enkits_BINARY_DIR}/include/enkiTS")
target_include_directories(enkiTS PUBLIC "$<BUILD_INTERFACE:${enkits_BINARY_DIR}/include>")
add_library(enkiTS::enkiTS ALIAS enkiTS)
_poseidon_redirect(enkiTS)

# mimalloc: the engine uses the 2.x heap API (mi_heap_get_default, mi_heap_check_owned) that
# 3.x removed, so a system 3.x cannot stand in. Options match the vcpkg port (no override).
find_package(mimalloc 2.2 CONFIG QUIET)
if(NOT TARGET mimalloc-static)
    set(MI_OVERRIDE OFF)
    set(MI_USE_CXX ON)
    set(MI_BUILD_SHARED OFF)
    set(MI_BUILD_STATIC ON)
    set(MI_BUILD_OBJECT OFF)
    set(MI_BUILD_TESTS OFF)
    FetchContent_Declare(mimalloc
        URL https://github.com/microsoft/mimalloc/archive/refs/tags/v2.2.4.tar.gz
        URL_HASH SHA256=754a98de5e2912fddbeaf24830f982b4540992f1bab4a0a8796ee118e0752bda
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(mimalloc)
endif()
_poseidon_redirect(mimalloc)

# Dear ImGui with the backends the vcpkg manifest enables (sdl3-binding,
# sdl3-renderer-binding, opengl3-binding, freetype; dx12-binding on Windows). Headers are
# included flat (<imgui_impl_sdl3.h>, <imgui_freetype.h>), as the vcpkg port installs them.
FetchContent_Declare(imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.92.8.tar.gz
    URL_HASH SHA256=fecb33d33930e12ff53a34064e9d3a06c8f7c3e04408f14cd36c80e3faac863b
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(imgui)
add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
    ${imgui_SOURCE_DIR}/misc/freetype/imgui_freetype.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
    $<$<BOOL:${WIN32}>:${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp>
)
target_include_directories(imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    ${imgui_SOURCE_DIR}/misc/cpp
    ${imgui_SOURCE_DIR}/misc/freetype
)
target_compile_definitions(imgui PUBLIC IMGUI_ENABLE_FREETYPE)
target_link_libraries(imgui PUBLIC SDL3::SDL3 Freetype::Freetype ${CMAKE_DL_LIBS})
add_library(imgui::imgui ALIAS imgui)
_poseidon_redirect(imgui)
