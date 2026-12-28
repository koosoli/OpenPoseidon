cmake_minimum_required(VERSION 3.25 FATAL_ERROR)

project(CWR
    VERSION 1.0.0
    LANGUAGES CXX C
    DESCRIPTION "Arma: Cold War Assault - Remastered"
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Version tag embedded in release builds (e.g. rc1, release). Kept as a cache
# variable for script compatibility, but the actual binary metadata is generated
# at build time from OFPR_BUILD_VERSION_TAG so raw `cmake --build` with no env
# clears stale tags instead of reusing this sticky cache value.
set(BUILD_VERSION_TAG "" CACHE STRING "Version tag (rc1 / release / ...); empty = git sha")

add_compile_definitions(
    $<$<CONFIG:Debug>:_DEBUG>  # Standard debug define (Debug only — avoids _ITERATOR_DEBUG_LEVEL mismatch in Release)
)

if(WIN32)
    add_compile_definitions(
        # Architecture
        x86
        WIN32

        _LIB
        _ALLOW_KEYWORD_MACROS # C++ language features

        # Minimal Windows.h — exclude rarely-used APIs, prevent min/max macro pollution
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        NOSERVICE
        NOMCX
        NOIME
    )

    # Function- and data-level COMDAT so each function lands in its own
    # section.  Executable targets opt into /OPT:REF /OPT:ICF to dead-strip
    # functions no reachable code calls — see apps/tetris/Tetris/CMakeLists.txt.
    add_compile_options(/Gy /Gw)
else()
    add_compile_definitions(
        HAS_CLOCK_GETTIME   # Linux: use clock_gettime in potime.cpp
    )

    # Equivalent of MSVC /Gy /Gw — per-function/per-data sections so the
    # linker (--gc-sections) can dead-strip unused symbols.
    add_compile_options(-ffunction-sections -fdata-sections)
endif()

if(UNIX AND NOT APPLE)
    # Upstream 73302d1d / 718ab3c9: Windows already enables /GS.
    add_compile_options(-fstack-protector-strong)
    if(NOT "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_DEBUG}" MATCHES "-fsanitize")
        set(CWR_FORTIFY_SOURCE "2" CACHE STRING "_FORTIFY_SOURCE level for optimized builds; 0 disables")
        if(NOT CWR_FORTIFY_SOURCE STREQUAL "0")
            add_compile_options(
                $<$<NOT:$<CONFIG:Debug>>:-U_FORTIFY_SOURCE>
                $<$<NOT:$<CONFIG:Debug>>:-D_FORTIFY_SOURCE=${CWR_FORTIFY_SOURCE}>
            )
        endif()
    endif()
endif()

# Make __FILE__ repo-root-relative so log/assert lines (Fail(), DoAssert(), LOG_*)
# read "engine/Poseidon/...:NN" instead of an absolute build-machine path. Affects only
# the __FILE__ macro string, not debug info.
#
# GNU-driver clang only. clang-cl silently ignores GCC-style -f flags on its own command
# line (a per-TU -Wunknown-argument warning), and forwarding via /clang: would rewrite
# __FILE__ to a repo-relative string — which breaks the __FILE__-based repo-root resolution
# several test helpers depend on (e.g. RepoPath() walks __FILE__'s parents expecting an
# absolute path). So leave clang-cl's default absolute __FILE__ alone.
if(NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    add_compile_options(-fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=)
endif()

# CPU instruction level. `baseline` is plain x86-64 (SSE2) and runs on every 64-bit CPU.
# `x86-64-v3` adds AVX2, FMA, BMI1/2, F16C, LZCNT and MOVBE (Intel Haswell 2013+, AMD Excavator
# 2015 / Zen 2017+); a binary built with it does not start on older CPUs. Applies to the C++ code
# and the Rust renderer (engine/WgpuRenderer/CMakeLists.txt).
set(POSEIDON_CPU_LEVEL "baseline" CACHE STRING "CPU instruction level: baseline | x86-64-v3")
set_property(CACHE POSEIDON_CPU_LEVEL PROPERTY STRINGS baseline x86-64-v3)
if(POSEIDON_CPU_LEVEL STREQUAL "x86-64-v3")
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        add_compile_options(/clang:-march=x86-64-v3)
    else()
        add_compile_options(-march=x86-64-v3)
    endif()
    message(STATUS "POSEIDON_CPU_LEVEL=x86-64-v3 (AVX2/FMA/BMI2): binaries require a 2013+ Intel / 2015+ AMD CPU")
elseif(NOT POSEIDON_CPU_LEVEL STREQUAL "baseline")
    message(FATAL_ERROR "POSEIDON_CPU_LEVEL must be baseline or x86-64-v3, not '${POSEIDON_CPU_LEVEL}'")
endif()

if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    add_compile_options($<$<CONFIG:Release>:/Zi>)
    add_link_options($<$<CONFIG:Release>:/DEBUG>)
else()
    add_compile_options($<$<CONFIG:Release>:-g>)
endif()

# Global warning suppressions for legacy codebase and intentional patterns
# These are all actually needed - verified 11,624 warnings without them (Dec 2025)
add_compile_options(
    # Most critical suppressions (cover 80% of warnings)
    -Wno-microsoft-enum-forward-reference # 1,987 instances - Forward enum declarations (MSVC extension)
    -Wno-nontrivial-memcall               # 4,000+ instances - Intentional memcpy/memmove on bitwise-movable types (ClassIsMovableZeroed)
    -Wno-microsoft-extra-qualification    # 324 instances - Extra qualifications on members (MSVC quirk)
    
    # Test/development suppressions
    -Wno-varargs                          # Suppress until EvalError enum in va_start (UB but works)
    
    # Other MSVC compatibility
    -Wno-microsoft-include                # MSVC-specific include behavior
    -Wno-microsoft-cast                   # MSVC-style casts
    -Wno-nonportable-include-path         # Case mismatches in includes (Windows filesystem)
    -Wno-inconsistent-dllimport           # DLL import inconsistencies
    -Wno-ignored-pragmas                  # Unrecognized pragmas (MSVC-specific)
    "-Wno-#pragma-messages"               # #pragma message directives (build config info)
    -Wno-pragma-pack                      # #pragma pack warnings
    
    # Intentional legacy patterns
    -Wno-switch                           # Incomplete switch statements (intentional in AI logic)
    -Wno-reorder-ctor                     # Constructor init order (legacy code, low risk)
    -Wno-reorder                          # Field initialization order (legacy code, low risk)
    -Wno-logical-op-parentheses           # Operator precedence (intentional boolean logic)
    -Wno-writable-strings                 # String literals to char* (legacy API contracts)
    -Wno-vexing-parse                     # Most vexing parse (legacy declarations)
    -Wno-dynamic-class-memaccess          # memset on classes (legacy pattern, works)
    -Wno-deprecated-non-prototype         # Old C-style function declarations
    -Wno-parentheses                      # Parentheses warnings
    -Wno-enum-compare                     # Enum comparisons (intentional)
    -Wno-bitwise-op-parentheses           # Bitwise operator precedence
    -Wno-delete-non-abstract-non-virtual-dtor        # Non-virtual dtors (legacy class design)
    -Wno-delete-non-virtual-dtor          # Delete on non-final classes with virtual functions but non-virtual dtor
    -Wno-implicit-const-int-float-conversion         # Implicit conversions (legacy code)
    -Wno-invalid-offsetof                 # offsetof on non-standard-layout types
    -Wno-non-pod-varargs                  # Non-POD types in varargs (legacy pattern)
    -Wno-pointer-sign                     # Pointer sign mismatches
    -Wno-pointer-bool-conversion          # Pointer to bool conversions
    -Wno-tautological-compare             # Tautological comparisons (defensive checks for invalid enum values)
    -Wno-tautological-bitwise-compare     # Bitwise comparisons (defensive programming)
    -Wno-bitwise-instead-of-logical       # Bitwise operators used for side effects
    
    # Debug/unused suppressions (may be used in other configs)
    -Wno-unused-function                  # Static helper functions
    -Wno-unused-private-field             # Private fields (may be used in debug builds)
    -Wno-unused-variable                  # Unused vars (may be used in debug builds)
    -Wno-unused-but-set-variable          # Variables set but not used
    -Wno-unused-const-variable            # Unused constants
    -Wno-unused-value                     # Unused expression values
    -Wno-unneeded-internal-declaration    # Static declarations not emitted
    
    # Defensive programming patterns
    -Wno-null-dereference                 # Intentional crash triggers in error paths
    -Wno-tautological-constant-out-of-range-compare # Range checks
    
    # Other
    -Wno-comment                          # Comment warnings (legacy formatting)
    -Wno-deprecated-declarations          # Deprecated functions (platform-specific)
    -Wno-undefined-bool-conversion        # Undefined bool conversions
    -Wno-unknown-warning-option           # Warning options not recognized by all clang versions
    -Wno-format                           # Format string mismatches (MSVC vs clang differences)
)

enable_testing()

# Backend availability — driven by platform, overridable
option(CWR_HAS_OPENGL    "OpenGL 4.5 graphics backend"  ON)
option(CWR_HAS_OPENAL    "OpenAL audio backend"          ON)

# Disable precompiled headers — for include self-containment audits. With PCH off
# the prelude is no longer force-included, so every TU must pull what it uses;
# building this way surfaces files that silently lean on the prelude. Off in CI.
option(POSEIDON_DISABLE_PCH "Disable precompiled headers (include self-containment audit)" OFF)

# libFuzzer harnesses (network decoder). Off by default; the win-x64-clang-fuzz
# preset turns it on. Requires a clang toolchain built with -fsanitize=fuzzer.
option(POSEIDON_BUILD_FUZZERS "Build libFuzzer network harnesses" OFF)

# Modern Rust/wgpu graphics backend (interop infrastructure).
# Auto-disabled with a warning if cargo is not found, so a missing Rust
# toolchain never breaks the C++ build.
option(POSEIDON_ENABLE_WGPU "Build the Rust/wgpu graphics backend" ON)
# Steam Audio backend (--audio steam): Valve's air absorption + binaural HRTF over an SDL3 device and
# an in-engine mixer, next to OpenAL (the default). Windows only: never built elsewhere yet.
if(WIN32)
    option(POSEIDON_ENABLE_STEAMAUDIO "Build the Steam Audio backend (--audio steam)" ON)
else()
    option(POSEIDON_ENABLE_STEAMAUDIO "Build the Steam Audio backend (--audio steam)" OFF)
endif()
if(POSEIDON_ENABLE_WGPU)
    find_program(CARGO_EXECUTABLE cargo)
    if(NOT CARGO_EXECUTABLE)
        message(WARNING "POSEIDON_ENABLE_WGPU is ON but 'cargo' was not found; "
                        "disabling the wgpu backend. Install a Rust toolchain to enable it.")
        set(POSEIDON_ENABLE_WGPU OFF)
    endif()
endif()

# DIAG-001: the diagnostics layer ported from Malprave (engine/Poseidon/Dev/Diag/OpDiag*):
# the --diag event log (events.jsonl + summary.json) and the diag_* harness commands.
# Compiled in like the rest of Dev/ (the dev panel and the harness are in every build and
# gated at run time); default ON except for the Release build type. The flags are never
# registered in a release-tagged binary (BuildInfo::ReleaseBuild), and the harness commands
# exist only when --harness is given. OFF removes the module and every hook (POSEIDON_DIAG=0).
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    set(_poseidon_diag_default OFF)
else()
    set(_poseidon_diag_default ON)
endif()
option(POSEIDON_ENABLE_DIAG "Build the --diag event log and the diag_* harness commands (DIAG-001)"
       ${_poseidon_diag_default})
message(STATUS "POSEIDON_ENABLE_DIAG: ${POSEIDON_ENABLE_DIAG}")

configure_file(
    ${CMAKE_SOURCE_DIR}/cmake/BuildConfig.h.in
    ${CMAKE_BINARY_DIR}/generated/BuildConfig.h
)
include_directories(${CMAKE_BINARY_DIR}/generated)

# Without the vcpkg toolchain, take dependencies from the system and build the few that
# distros don't ship at the pinned revisions (see cmake/SystemDependencies.cmake).
if(VCPKG_TOOLCHAIN)
    set(_poseidon_system_deps_default OFF)
else()
    set(_poseidon_system_deps_default ON)
endif()
option(POSEIDON_USE_SYSTEM_DEPS "Resolve dependencies from the system instead of vcpkg"
       ${_poseidon_system_deps_default})
if(POSEIDON_USE_SYSTEM_DEPS)
    include(${CMAKE_SOURCE_DIR}/cmake/SystemDependencies.cmake)
endif()

find_package(Catch2 CONFIG REQUIRED)
find_package(enkiTS CONFIG REQUIRED)

# dist/<preset>/{game,viewer,tools} - auto-create on build
get_filename_component(PRESET_NAME "${CMAKE_BINARY_DIR}" NAME)
set(DIST_PRESET_NAME "${PRESET_NAME}")
if(DIST_PRESET_NAME MATCHES "^(win|macos|linux)-([^-]+)(-(.*))?$")
    set(_dist_platform "${CMAKE_MATCH_1}")
    set(_dist_arch "${CMAKE_MATCH_2}")
    set(_dist_suffix "${CMAKE_MATCH_4}")
    if(_dist_suffix MATCHES "^clang-(.+)$")
        set(_dist_suffix "${CMAKE_MATCH_1}")
    elseif(_dist_suffix STREQUAL "clang")
        set(_dist_suffix "")
    endif()
    if(_dist_suffix)
        set(DIST_PRESET_NAME "${_dist_arch}-${_dist_platform}-${_dist_suffix}")
    else()
        set(DIST_PRESET_NAME "${_dist_arch}-${_dist_platform}")
    endif()
elseif(DIST_PRESET_NAME MATCHES "^steamrt4-([^-]+)-clang(-(.*))?$")
    set(_dist_arch "${CMAKE_MATCH_1}")
    set(_dist_suffix "${CMAKE_MATCH_3}")
    if(_dist_suffix)
        set(DIST_PRESET_NAME "${_dist_arch}-steamrt4-${_dist_suffix}")
    else()
        set(DIST_PRESET_NAME "${_dist_arch}-steamrt4")
    endif()
endif()
set(DIST_DIR "${CMAKE_SOURCE_DIR}/dist/${DIST_PRESET_NAME}")

add_subdirectory(engine/Poseidon)
add_subdirectory(engine/PoseidonGL33)
add_subdirectory(engine/PoseidonOpenAL)
if(POSEIDON_ENABLE_STEAMAUDIO)
    add_subdirectory(engine/PoseidonSteamAudio)
endif()
add_subdirectory(engine/PoseidonFormats)
add_subdirectory(engine/MeshletLod)
add_subdirectory(tests/unit/engine/MeshletLod)
if(POSEIDON_ENABLE_WGPU)
    add_subdirectory(engine/WgpuRenderer)
endif()
add_subdirectory(tests/unit/engine/Poseidon/Foundation)
add_subdirectory(apps/tools/Evaluator)
add_subdirectory(tests/unit/apps/Evaluator)
add_subdirectory(tests/unit/engine/Poseidon)
add_subdirectory(apps/cwr/GameBase)
add_subdirectory(apps/cwr/Server)
add_subdirectory(tests/unit/apps/Server)

if(POSEIDON_BUILD_FUZZERS)
    add_subdirectory(apps/fuzzers/Fuzzer)
endif()

add_subdirectory(apps/cwr/Game)
add_subdirectory(apps/cwr/GameDemo)
add_subdirectory(apps/tools/Tools)
add_subdirectory(apps/tools/TcPbo)
add_subdirectory(apps/tools/TcLister)
add_subdirectory(apps/tools/Studio)
# Island Editor (from Open Malprave): draws with Direct3D 12, so Windows only
if(WIN32)
    add_subdirectory(apps/tools/IslandEditor)
endif()
add_subdirectory(tests/unit/apps/Studio)
add_subdirectory(apps/tetris/Tetris)
add_subdirectory(tests/unit/apps/Tetris)

include(${CMAKE_SOURCE_DIR}/cmake/TridentCTest.cmake)
register_trident_integration_ctests()

# ── Precompiled header ───────────────────────────────────────────────────────
# The Poseidon static lib precompiles PoseidonPCH.hpp (see engine/Poseidon).
# Apply the same prelude as a precompiled header to the other substantial,
# prelude-consuming targets so their TUs build against a precompiled blob instead
# of re-parsing the prelude per file. Per-target PRIVATE rather than REUSE_FROM:
# targets carry differing compile definitions (e.g. _WINDOWS) that clang bakes
# into the PCH, so a shared blob would be rejected. Trivial 1-2 TU targets
# (TcPbo, TcLister) and the standalone PoseidonFormats C-API are excluded.
set(POSEIDON_PCH_TARGETS
    PoseidonGL33 PoseidonOpenAL GameBase
    PoseidonGame PoseidonGameDemo PoseidonServer PoseidonTools
    PoseidonStudio PoseidonEvaluator PoseidonTetris
    PoseidonTests PoseidonCoreTests PoseidonFoundationTests
    PoseidonServerTests PoseidonTetrisTests PoseidonEvaluatorTests
)
if(NOT POSEIDON_DISABLE_PCH)
    foreach(pch_target ${POSEIDON_PCH_TARGETS})
        if(TARGET ${pch_target})
            # Restrict to C++ TUs: some targets (e.g. PoseidonGL33's glad.c) carry C
            # sources, and the prelude is C++ (operator new, namespaces).
            target_precompile_headers(${pch_target} PRIVATE
                $<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/engine/Poseidon/Foundation/PoseidonPCH.hpp>)
        endif()
    endforeach()

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        foreach(pch_target Poseidon ${POSEIDON_PCH_TARGETS})
            if(TARGET ${pch_target})
                target_compile_options(${pch_target} PRIVATE
                    $<$<COMPILE_LANGUAGE:CXX>:-Xclang>
                    $<$<COMPILE_LANGUAGE:CXX>:-fno-pch-timestamp>)
            endif()
        endforeach()
    endif()
endif()

# Collect sources for static analysis and formatting
set(ANALYSIS_TARGETS
    PoseidonFoundationTests
    PoseidonCoreTests
    PoseidonTests
    PoseidonGame
    PoseidonServer
    PoseidonTools
    PoseidonStudio
    PoseidonEvaluator
    PoseidonEvaluatorTests
    PoseidonTetris
    PoseidonTetrisTests
    TcPbo
    TcLister
)

foreach(target ${ANALYSIS_TARGETS})
    get_target_property(target_sources ${target} SOURCES)
    get_target_property(target_source_dir ${target} SOURCE_DIR)
    
    foreach(source ${target_sources})
        # Convert relative paths to absolute
        if(NOT IS_ABSOLUTE ${source})
            set(source "${target_source_dir}/${source}")
        endif()
        
        # Skip PCH files
        if(source MATCHES "pch\\.(cpp|hpp)$")
            continue()
        endif()
        
        # Collect .cpp files for clang-tidy (analyzes headers transitively)
        if(source MATCHES "\\.cpp$")
            list(APPEND ALL_CPP_SOURCES ${source})
        endif()
        
        # Collect .cpp and .hpp files for clang-format
        if(source MATCHES "\\.(cpp|hpp)$")
            list(APPEND ALL_FORMAT_SOURCES ${source})
        endif()
    endforeach()
endforeach()

# Add Poseidon sources to formatting
foreach(source ${POSEIDON_MODERN_SOURCES})
    # Convert relative paths to absolute
    if(NOT IS_ABSOLUTE ${source})
        set(source "${CMAKE_SOURCE_DIR}/engine/Poseidon/${source}")
    endif()
    
    # Collect .cpp files for clang-tidy
    if(source MATCHES "\\.cpp$")
        list(APPEND ALL_CPP_SOURCES ${source})
    endif()
    
    # Collect .cpp and .hpp files for clang-format
    if(source MATCHES "\\.(cpp|hpp)$")
        list(APPEND ALL_FORMAT_SOURCES ${source})
    endif()
endforeach()

list(REMOVE_DUPLICATES ALL_CPP_SOURCES)
list(REMOVE_DUPLICATES ALL_FORMAT_SOURCES)

# Write source lists to files (avoid Windows command line length limit)
file(WRITE ${CMAKE_BINARY_DIR}/format_sources.txt "")
foreach(source ${ALL_FORMAT_SOURCES})
    file(APPEND ${CMAKE_BINARY_DIR}/format_sources.txt "${source}\n")
endforeach()

file(WRITE ${CMAKE_BINARY_DIR}/tidy_sources.txt "")
foreach(source ${ALL_CPP_SOURCES})
    file(APPEND ${CMAKE_BINARY_DIR}/tidy_sources.txt "${source}\n")
endforeach()

# clang-format targets
find_program(CLANG_FORMAT_EXE NAMES clang-format REQUIRED)

if(WIN32)
    add_custom_target(Format
        COMMAND powershell -NoProfile -Command "Get-Content ${CMAKE_BINARY_DIR}/format_sources.txt | ForEach-Object { & '${CLANG_FORMAT_EXE}' --dry-run --Werror $_ }"
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "Checking C++ formatting (fails if changes needed)"
        VERBATIM
    )
    add_custom_target(FormatFix
        COMMAND powershell -NoProfile -Command "Get-Content ${CMAKE_BINARY_DIR}/format_sources.txt | ForEach-Object { & '${CLANG_FORMAT_EXE}' -i $_ }"
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "Formatting C++ sources with clang-format"
        VERBATIM
    )
else()
    add_custom_target(Format
        COMMAND xargs -a ${CMAKE_BINARY_DIR}/format_sources.txt ${CLANG_FORMAT_EXE} --dry-run --Werror
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "Checking C++ formatting (fails if changes needed)"
        VERBATIM
    )
    add_custom_target(FormatFix
        COMMAND xargs -a ${CMAKE_BINARY_DIR}/format_sources.txt ${CLANG_FORMAT_EXE} -i
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "Formatting C++ sources with clang-format"
        VERBATIM
    )
endif()

# Python lint targets (ruff via uv, optional)
find_program(UV_EXE NAMES uv)
set(BLENDER_ADDON_DIR ${CMAKE_SOURCE_DIR}/apps/tools/BlenderAddon)
set(BLENDER_PYTHON_LINT_PATHS ${BLENDER_ADDON_DIR}/io_import_p3d)
if(EXISTS ${CMAKE_SOURCE_DIR}/tests/BlenderAddon)
    list(APPEND BLENDER_PYTHON_LINT_PATHS ${CMAKE_SOURCE_DIR}/tests/BlenderAddon)
endif()

if(UV_EXE AND EXISTS ${BLENDER_ADDON_DIR}/pyproject.toml)
    add_custom_target(PythonLint
        COMMAND ${UV_EXE} run ruff check ${BLENDER_PYTHON_LINT_PATHS}
        COMMAND ${UV_EXE} run ruff format --check ${BLENDER_PYTHON_LINT_PATHS}
        WORKING_DIRECTORY ${BLENDER_ADDON_DIR}
        COMMENT "Checking Python formatting and lint (ruff)"
        VERBATIM
    )
    add_custom_target(PythonLintFix
        COMMAND ${UV_EXE} run ruff format ${BLENDER_PYTHON_LINT_PATHS}
        COMMAND ${UV_EXE} run ruff check --fix ${BLENDER_PYTHON_LINT_PATHS}
        WORKING_DIRECTORY ${BLENDER_ADDON_DIR}
        COMMENT "Formatting Python sources with ruff"
        VERBATIM
    )

    # Combined targets: C++ + Python
    add_custom_target(Lint DEPENDS Format PythonLint)
    add_custom_target(LintFix DEPENDS FormatFix PythonLintFix)
else()
    # No Python tooling — Lint just runs C++ format
    add_custom_target(Lint DEPENDS Format)
    add_custom_target(LintFix DEPENDS FormatFix)
endif()

# clang-tidy targets
find_program(CLANG_TIDY_EXE NAMES clang-tidy)

if(CLANG_TIDY_EXE)
    if(WIN32)
        add_custom_target(Tidy
            COMMAND powershell -NoProfile -Command "Get-Content ${CMAKE_BINARY_DIR}/tidy_sources.txt | ForEach-Object { & '${CLANG_TIDY_EXE}' -p ${CMAKE_BINARY_DIR} --allow-no-checks $_ }"
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            COMMENT "Running clang-tidy on all sources"
            VERBATIM
        )
        add_custom_target(TidyFix
            COMMAND powershell -NoProfile -Command "Get-Content ${CMAKE_BINARY_DIR}/tidy_sources.txt | ForEach-Object { & '${CLANG_TIDY_EXE}' -p ${CMAKE_BINARY_DIR} --allow-no-checks --fix-errors --fix $_ }"
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            COMMENT "Running clang-tidy with automatic fixes (including compilation errors)"
            VERBATIM
        )
    else()
        add_custom_target(Tidy
            COMMAND xargs -a ${CMAKE_BINARY_DIR}/tidy_sources.txt ${CLANG_TIDY_EXE} -p ${CMAKE_BINARY_DIR} --allow-no-checks
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            COMMENT "Running clang-tidy on all sources"
            VERBATIM
        )
        add_custom_target(TidyFix
            COMMAND xargs -a ${CMAKE_BINARY_DIR}/tidy_sources.txt ${CLANG_TIDY_EXE} -p ${CMAKE_BINARY_DIR} --allow-no-checks --fix-errors --fix
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            COMMENT "Running clang-tidy with automatic fixes (including compilation errors)"
            VERBATIM
        )
    endif()
endif()

# File size check target (warn > 3000 lines, error > 5000 lines)
add_custom_target(FileSize
    COMMAND ${CMAKE_COMMAND} -DSOURCE_LIST=${CMAKE_BINARY_DIR}/format_sources.txt -P ${CMAKE_SOURCE_DIR}/cmake/CheckFileSize.cmake
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    COMMENT "Checking source file sizes (warn > 3000, error > 5000)"
    VERBATIM
)

# Simulation/renderer boundary check (ARCH-001). Simulation must reach rendering
# only through the Engine interface, and the dedicated server must link no backend.
# Both already hold; this is what stops them being lost one #include at a time.
add_custom_target(ArchBoundary
    COMMAND ${CMAKE_COMMAND} -DREPO=${CMAKE_SOURCE_DIR} -P ${CMAKE_SOURCE_DIR}/cmake/CheckSimRenderBoundary.cmake
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    COMMENT "Checking the simulation/renderer boundary (ARCH-001)"
    VERBATIM
)
# Part of the normal lint run: it is a file glob and a string search, so it costs
# nothing, and a boundary check nobody runs protects nothing.
add_dependencies(Lint ArchBoundary)
