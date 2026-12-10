################################################################################
# CMakeLists.txt — envy-ast-ui
#
# Single source of truth for the GUI build. Generated Visual Studio solution /
# project files are never hand-edited.
#
# A tree of its own, and the decision was taken deliberately. In the analyser's tree the
# viewer would be built and tested with everything else and could not rot; out
# of it, building the analyser stays cheap and needs no window libraries — and,
# more to the point, `envy_ast_core` is not even reachable from here. The GUI
# obtains every analysis result by running envy-ast.exe as a
# separate process and shall not link the analysis library; a separate tree
# turns that from a rule somebody has to obey into a property of the build.
#
# So the absence of find_package(Clang) and of envy_ast_core below is the design,
# not an omission. Nothing in this file may add either.
################################################################################

cmake_minimum_required(VERSION 3.28)

# CMP0091 NEW: the MSVC runtime library is chosen via CMAKE_MSVC_RUNTIME_LIBRARY
# rather than hard-coded /M* flags. Must be set before project() — and it is
# load-bearing for the vendored GLFW subproject too, which calls project() of
# its own.
cmake_policy(SET CMP0091 NEW)

# The product has ONE version, written once: in the analyser's project() line.
# The viewer ships in the same package, so it reads that line instead of
# stating a second number. A second number is how the viewer came to say 0.1.0
# beside an analyser saying 0.0.0.
set(ENVY_AST_CLI_LISTS "${CMAKE_CURRENT_LIST_DIR}/../cli/CMakeLists.txt")
file(STRINGS "${ENVY_AST_CLI_LISTS}" ENVY_AST_VERSION_LINE
     REGEX "^[ \t]*VERSION[ \t]+[0-9]+\\.[0-9]+\\.[0-9]+" LIMIT_COUNT 1)
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" ENVY_AST_PRODUCT_VERSION "${ENVY_AST_VERSION_LINE}")
if(NOT ENVY_AST_PRODUCT_VERSION)
    message(FATAL_ERROR "Cannot read the product version from ${ENVY_AST_CLI_LISTS}: "
                        "the viewer takes its version from the analyser's project() line.")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ENVY_AST_CLI_LISTS}")

project(envy-ast-ui
    VERSION   ${ENVY_AST_PRODUCT_VERSION}
    # C is enabled for the same reason the CLI enables it: volk.c is C, and with
    # CXX alone CMake ignores a .c source **silently** — no warning, no object,
    # and a link error naming volkInitialize whose source is right there in the
    # target. GLFW is C throughout as well.
    LANGUAGES C CXX)

# -----------------------------------------------------------------------------
# Build configuration: Release-family only, as the CLI.
#
# The CLI refuses Debug because the prebuilt Clang libraries are release/static;
# envy-ast-ui links none of them. It refuses Debug anyway, because it ships beside
# envy-ast.exe and is built the same way — and because refusing Debug is what
# makes the plain "MultiThreaded" spelling below sufficient.
# -----------------------------------------------------------------------------
set(ENVY_AST_UI_ALLOWED_CONFIGS Release RelWithDebInfo)

get_property(envy_ast_ui_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(envy_ast_ui_multi_config)
    set(CMAKE_CONFIGURATION_TYPES ${ENVY_AST_UI_ALLOWED_CONFIGS} CACHE STRING
        "envy-ast-ui build configurations" FORCE)
else()
    if(NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING
            "envy-ast-ui build configuration" FORCE)
    endif()
    if(NOT CMAKE_BUILD_TYPE IN_LIST ENVY_AST_UI_ALLOWED_CONFIGS)
        message(FATAL_ERROR
            "envy-ast-ui must be built Release or RelWithDebInfo, not "
            "'${CMAKE_BUILD_TYPE}' (ASM-05).")
    endif()
endif()

# -----------------------------------------------------------------------------
# C runtime: static release (/MT).
#
# Not forced by a prebuilt library the way the CLI is — envy-ast-ui links no
# analysis library at all — but the same product property is wanted: an
# executable that runs on a customer machine with no MSVC Redistributable
# installed. GLFW is compiled into this executable, so it must be /MT with it.
#
# ORDER: this must precede the add_subdirectory() below. The value is read when
# a target is created, and it is inherited by the subdirectory's scope.
# -----------------------------------------------------------------------------
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)

set(CMAKE_CXX_STANDARD          23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS        OFF)

# Source files carry a UTF-8 banner (© ...); tell MSVC the source is UTF-8.
# Directory scope, so the vendored subdirectory inherits it — harmless for C.
# Anything stricter (/W4) belongs on target_compile_options(envy-ast-ui ...) and
# never here, or it lands on GLFW's sources, which are not ours to fix.
add_compile_options($<$<C_COMPILER_ID:MSVC>:/utf-8> $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)

# -----------------------------------------------------------------------------
# Systems: Windows and Linux, one platform file and one window-frame file each
# (see the source list). Anywhere else there is nothing to compile them from,
# and the link would fail naming Platform.hpp's functions; said here instead.
# GCC 12's libstdc++ lacks C++23 parts the sources use (Ubuntu 22.04 ships 12).
# -----------------------------------------------------------------------------
if(NOT CMAKE_SYSTEM_NAME MATCHES "^(Windows|Linux)$")
    message(FATAL_ERROR "envy-ast-ui builds on Windows and Linux; ${CMAKE_SYSTEM_NAME} has no "
                        "platform implementation.")
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 13)
    message(FATAL_ERROR "envy-ast-ui needs GCC 13 or later (found ${CMAKE_CXX_COMPILER_VERSION}).")
endif()

# On Linux the toolchain's runtime is linked in, as the analyser's is. X11 and
# the Vulkan loader are not linked at all: GLFW and volk open them at run time.
add_link_options($<$<PLATFORM_ID:Linux>:-static-libstdc++> $<$<PLATFORM_ID:Linux>:-static-libgcc>)

# -----------------------------------------------------------------------------
# Where the repository is, from where this file is.
#
# One component per directory under Development/, so this CMakeLists owns
# Development/gui/ and nothing above it. Everything it needs from outside is
# reached through this one variable, so that moving the tree again is one edit.
# -----------------------------------------------------------------------------
get_filename_component(ENVY_AST_REPO_ROOT "${CMAKE_SOURCE_DIR}/../.." ABSOLUTE)

if(NOT EXISTS "${ENVY_AST_REPO_ROOT}/LICENSE")
    message(FATAL_ERROR
        "Expected the repository root two levels above this file, but "
        "${ENVY_AST_REPO_ROOT} does not look like one. If Development/gui/ has "
        "moved, this is the line to fix.")
endif()

# The vendored dependencies, unpacked from Release/third_party.zip.
include("${ENVY_AST_REPO_ROOT}/Development/unpack_third_party.cmake")

set(ENVY_AST_UI_THIRD_PARTY "${ENVY_AST_REPO_ROOT}/Development/third_party")

foreach(dependency glfw volk vulkan imgui glaze)
    if(NOT IS_DIRECTORY "${ENVY_AST_UI_THIRD_PARTY}/${dependency}")
        message(FATAL_ERROR
            "Vendored dependency '${dependency}' not found under\n"
            "  ${ENVY_AST_UI_THIRD_PARTY}/\n"
            "envy-ast-ui is built from GLFW, volk, the Vulkan headers, Dear ImGui and glaze, "
            "all vendored in the repository. None of them is downloaded at build time.")
    endif()
endforeach()

# glaze is header-only, and is used for one thing: reading the reports
# envy-ast.exe writes. Its own INTERFACE target is deliberately not used -- the
# CLI does not use it either -- because that target adds /Zc:preprocessor,
# /permissive- and /Zc:lambda to whoever links it, which is a change to how OUR
# code compiles made by a dependency's build file rather than by this one.
set(ENVY_AST_UI_GLAZE_INCLUDE "${ENVY_AST_UI_THIRD_PARTY}/glaze/include")

# -----------------------------------------------------------------------------
# Generated from the project version and CMake's own detection.
#
# Platform.hpp then needs no #ifdef: CLAUDE.md confines conditional compilation
# to Platform/, and the cleanest way to honour that in a header is for the facts
# to arrive as text the build already knows.
# -----------------------------------------------------------------------------
if(WIN32)
    set(ENVY_AST_UI_PLATFORM "windows")
    set(ENVY_AST_UI_PLATFORM_NAME "Windows")
else()
    set(ENVY_AST_UI_PLATFORM "linux")
    set(ENVY_AST_UI_PLATFORM_NAME "Linux")
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(ENVY_AST_UI_ARCH_NAME "x64")
else()
    set(ENVY_AST_UI_ARCH_NAME "x86")
endif()

set(ENVY_AST_UI_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")

configure_file("${CMAKE_SOURCE_DIR}/Source/Platform/Version.hpp.in"
               "${ENVY_AST_UI_GENERATED_DIR}/Version.hpp" @ONLY)

# -----------------------------------------------------------------------------
# The viewer's own build date and commit, stamped by every build.
#
# Its own, and not the analyser's: the two executables are built separately and
# may differ, and the settings page shows each one's facts apart. A configure-time
# value would go on naming the day of the last configure through every
# incremental build after it, so Source/Platform/BuildStamp.cmake runs once here,
# for the header to exist before anything compiles, and again as a step the
# executable waits for. It rewrites the header only when the day or the commit
# has changed, and only the platform file includes it, so that is all it ever
# recompiles. No git, or no repository, is "unknown", never an error.
# -----------------------------------------------------------------------------
find_package(Git QUIET)

set(ENVY_AST_UI_STAMP_HEADER "${ENVY_AST_UI_GENERATED_DIR}/BuildStamp.hpp")
set(ENVY_AST_UI_STAMP_GIT    "${GIT_EXECUTABLE}")
set(ENVY_AST_UI_STAMP_REPO   "${ENVY_AST_REPO_ROOT}")
include("${CMAKE_SOURCE_DIR}/Source/Platform/BuildStamp.cmake")

add_custom_target(envy_ast_ui_build_stamp
    COMMAND "${CMAKE_COMMAND}"
            "-DENVY_AST_UI_STAMP_HEADER=${ENVY_AST_UI_STAMP_HEADER}"
            "-DENVY_AST_UI_STAMP_GIT=${ENVY_AST_UI_STAMP_GIT}"
            "-DENVY_AST_UI_STAMP_REPO=${ENVY_AST_UI_STAMP_REPO}"
            -P "${CMAKE_SOURCE_DIR}/Source/Platform/BuildStamp.cmake"
    BYPRODUCTS "${ENVY_AST_UI_STAMP_HEADER}"
    COMMENT "Stamping envy-ast-ui's build date and commit"
    VERBATIM)

# -----------------------------------------------------------------------------
# The version resource, which is what Windows shows in the file's properties:
# description, product, versions, copyright and licence. Generated from
# Platform/Platform_win32.rc.in with the version read above from the analyser's
# project() line, so it is never typed a second time, and compiled in on Windows
# only.
# -----------------------------------------------------------------------------
if(WIN32)
    configure_file("${CMAKE_SOURCE_DIR}/Source/Platform/Platform_win32.rc.in"
                   "${ENVY_AST_UI_GENERATED_DIR}/Platform_win32.rc" @ONLY)
endif()

# -----------------------------------------------------------------------------
# GLFW 3.4, vendored and built from source.
#
# Four things about this subdirectory, in the order they bite:
#
# 1. GLFW_BUILD_DOCS defaults ON and GLFW's CMakeLists does add_subdirectory(docs)
#    for it — but the vendored copy carries only CMake/, include/ and src/. So
#    leaving it ON is a hard configure error, not a slow build. This is the line
#    that actually has to be set; the rest below is intent and insurance.
#
# 2. CMP0077 is NEW inside GLFW twice over — its version range (3.4...3.28) sets
#    every policy through 3.28 NEW, and it sets the policy again explicitly — so
#    plain (non-cache) variables set here are honoured by its option() calls. A
#    normal variable is preferred to CACHE ... FORCE because it beats a stale
#    cache entry and leaves nothing behind for a later configure to disagree with.
#
# 3. CMAKE_POLICY_VERSION_MINIMUM is deliberately NOT set, although the reference
#    project this window was modelled on sets it. CMake 4.x checks the *policy*
#    version, which GLFW's `3.4...3.28` range puts at 3.28 — far above the 3.5
#    floor. Setting it to 3.5 would do nothing here (it applies only when higher
#    than the range maximum) and would mask a real policy error from the next
#    dependency somebody vendors.
#
# 4. CMP0069 (IPO) is inert as long as nothing sets CMAKE_INTERPROCEDURAL_OPTIMIZATION
#    at directory scope. Keep any /GL /LTCG per target, as the CLI does.
# -----------------------------------------------------------------------------
set(GLFW_BUILD_DOCS     OFF)     # mandatory: docs/ is not vendored
set(GLFW_BUILD_EXAMPLES OFF)     # already off when not standalone; stated anyway
set(GLFW_BUILD_TESTS    OFF)     # ditto, and tests/ is not vendored either
set(GLFW_BUILD_WAYLAND   OFF)    # the Wayland protocol XML is not vendored; X11/XWayland is used
set(GLFW_INSTALL        OFF)     # no install(EXPORT), no global uninstall target
set(GLFW_LIBRARY_TYPE   STATIC)  # pin it; do not route this through BUILD_SHARED_LIBS

# A cmake_dependent_option that defaults ON under MSVC, which means GLFW's own
# runtime block does not run and glfw inherits the /MT set above. Setting it OFF
# makes that block run instead and set the static runtime in GLFW's own scope.
# Either value gives /MT here; OFF is set so that losing the line above in an
# edit still cannot produce a /MD glfw inside a /MT executable.
set(USE_MSVC_RUNTIME_LIBRARY_DLL OFF)

# The two-argument form is mandatory: the source directory is outside this
# project's tree, and the one-argument form is a hard configure error for an
# out-of-tree directory. SYSTEM marks glfw's include directory external, so
# diagnostics raised inside <GLFW/glfw3.h> are not ours to fix.
add_subdirectory("${ENVY_AST_UI_THIRD_PARTY}/glfw"
                 "${CMAKE_BINARY_DIR}/third_party/glfw"
                 SYSTEM)

# -----------------------------------------------------------------------------
# Dear ImGui (core + the GLFW and Vulkan backends) and the volk loader.
#
# Compiled into envy-ast-ui rather than made a library of their own, because the
# compile definitions below have to reach imgui_impl_vulkan.cpp itself — not
# only its consumers. Built as a separate target with the definitions PRIVATE to
# envy-ast-ui, that translation unit would compile against <vulkan/vulkan.h> while
# Window.cpp compiled against <volk.h>: mismatched declarations, and a link
# failure against static Vulkan symbols that volk deliberately does not provide.
#
# The backends are listed by name and never globbed. The vendored ImGui is the
# full upstream drop, and backends/ holds 46 entries — DirectX, Metal, SDL,
# OpenGL and more. A glob would compile all of them.
# -----------------------------------------------------------------------------
set(ENVY_AST_UI_IMGUI "${ENVY_AST_UI_THIRD_PARTY}/imgui")

set(ENVY_AST_UI_THIRD_PARTY_SOURCES
    "${ENVY_AST_UI_IMGUI}/imgui.cpp"
    "${ENVY_AST_UI_IMGUI}/imgui_draw.cpp"
    "${ENVY_AST_UI_IMGUI}/imgui_tables.cpp"
    "${ENVY_AST_UI_IMGUI}/imgui_widgets.cpp"
    "${ENVY_AST_UI_IMGUI}/backends/imgui_impl_glfw.cpp"
    "${ENVY_AST_UI_IMGUI}/backends/imgui_impl_vulkan.cpp"
    # The std::string overloads of InputText. Upstream ships it under misc/
    # rather than in the core, and it is the difference between a form built
    # from std::string and one built from hand-sized char buffers.
    "${ENVY_AST_UI_IMGUI}/misc/cpp/imgui_stdlib.cpp"
    "${ENVY_AST_UI_THIRD_PARTY}/volk/volk.c")

# -----------------------------------------------------------------------------
# envy-ast-ui.exe — the viewer. One directory per module.
#
# One platform implementation, chosen by CMake rather than by #ifdef: the rule
# in CLAUDE.md is that conditional compilation on the OS lives only inside a
# Platform module, and the cleanest way to keep it there is to let the build
# decide which file exists at all.
# -----------------------------------------------------------------------------
set(ENVY_AST_UI_SOURCES
    Source/main.cpp
    Source/App/App.cpp
    Source/Window/Window.cpp
    # The window's native frame and the platform module: one file per system,
    # chosen here rather than by #ifdef, as the analyser chooses its own.
    $<$<PLATFORM_ID:Windows>:Source/Window/Window_win32.cpp>
    $<$<PLATFORM_ID:Linux>:Source/Window/Window_x11.cpp>
    Source/Ui/Ui.cpp
    Source/Welcome/Welcome.cpp
    Source/Options/Options.cpp
    Source/Analysis/Analysis.cpp
    Source/Survey/Survey.cpp
    Source/Project/Project.cpp
    Source/Report/Report.cpp
    Source/Tree/Tree.cpp
    Source/Results/Results.cpp
    Source/Extract/Extract.cpp
    Source/Document/Document.cpp
    Source/Deviations/Deviations.cpp
    Source/Plan/Plan.cpp
    Source/Standard/Standard.cpp
    Source/Settings/Settings.cpp
    Source/Editor/Editor.cpp
    Source/Detail/Detail.cpp
    Source/Evidence/Evidence.cpp
    Source/Palette/Palette.cpp
    $<$<PLATFORM_ID:Windows>:Source/Platform/Platform_win32.cpp>
    $<$<PLATFORM_ID:Linux>:Source/Platform/Platform_linux.cpp>
    $<$<PLATFORM_ID:Windows>:${ENVY_AST_UI_GENERATED_DIR}/Platform_win32.rc>)

add_executable(envy-ast-ui ${ENVY_AST_UI_SOURCES} ${ENVY_AST_UI_THIRD_PARTY_SOURCES})

add_dependencies(envy-ast-ui envy_ast_ui_build_stamp)

# Each module directory is on the include path, so headers are referenced by
# short unqualified names (#include <Window.hpp>) and a file in its own module
# uses "" with no path, exactly as the CLI does.
target_include_directories(envy-ast-ui PRIVATE
    "${ENVY_AST_UI_GENERATED_DIR}"
    "${CMAKE_SOURCE_DIR}/Source"
    "${CMAKE_SOURCE_DIR}/Source/App"
    "${CMAKE_SOURCE_DIR}/Source/Window"
    "${CMAKE_SOURCE_DIR}/Source/Ui"
    "${CMAKE_SOURCE_DIR}/Source/Welcome"
    "${CMAKE_SOURCE_DIR}/Source/Options"
    "${CMAKE_SOURCE_DIR}/Source/Analysis"
    "${CMAKE_SOURCE_DIR}/Source/Survey"
    "${CMAKE_SOURCE_DIR}/Source/Project"
    "${CMAKE_SOURCE_DIR}/Source/Report"
    "${CMAKE_SOURCE_DIR}/Source/Tree"
    "${CMAKE_SOURCE_DIR}/Source/Results"
    "${CMAKE_SOURCE_DIR}/Source/Extract"
    "${CMAKE_SOURCE_DIR}/Source/Document"
    "${CMAKE_SOURCE_DIR}/Source/Deviations"
    "${CMAKE_SOURCE_DIR}/Source/Plan"
    "${CMAKE_SOURCE_DIR}/Source/Standard"
    "${CMAKE_SOURCE_DIR}/Source/Settings"
    "${CMAKE_SOURCE_DIR}/Source/Editor"
    "${CMAKE_SOURCE_DIR}/Source/Detail"
    "${CMAKE_SOURCE_DIR}/Source/Evidence"
    "${CMAKE_SOURCE_DIR}/Source/Palette"
    "${CMAKE_SOURCE_DIR}/Source/Platform")

target_include_directories(envy-ast-ui SYSTEM PRIVATE
    "${ENVY_AST_UI_IMGUI}"
    "${ENVY_AST_UI_IMGUI}/backends"
    "${ENVY_AST_UI_THIRD_PARTY}/volk"
    "${ENVY_AST_UI_THIRD_PARTY}/vulkan/include"
    "${ENVY_AST_UI_GLAZE_INCLUDE}")

# Window_x11.cpp includes the X11 headers GLFW is built against, so it is given
# the directory GLFW's find_package(X11) found them in: /usr/include when they
# came from the distribution's packages, but wherever CMAKE_PREFIX_PATH put
# them otherwise. Nothing of X11 is linked; libX11 is the copy GLFW opens at
# run time.
target_include_directories(envy-ast-ui SYSTEM PRIVATE
    $<$<PLATFORM_ID:Linux>:${X11_X11_INCLUDE_PATH}>)

# IMGUI_IMPL_VULKAN_USE_VOLK  -> the ImGui backend includes <volk.h> and calls
#                                through volk's function pointers rather than
#                                loading Vulkan itself.
# VK_NO_PROTOTYPES            -> no static Vulkan symbols anywhere; volk supplies
#                                them all at run time, which is what removes the
#                                Vulkan SDK from the build requirements.
# GLFW_INCLUDE_NONE           -> glfw3.h must not drag in any GL headers.
# _WIN32_WINNT 0x0601         -> the shell item API behind the folder dialog.
target_compile_definitions(envy-ast-ui PRIVATE
    IMGUI_IMPL_VULKAN_USE_VOLK
    VK_NO_PROTOTYPES
    GLFW_INCLUDE_NONE
    $<$<PLATFORM_ID:Windows>:NOMINMAX>
    $<$<PLATFORM_ID:Windows>:WIN32_LEAN_AND_MEAN>
    $<$<PLATFORM_ID:Windows>:_WIN32_WINNT=0x0601>
    "ENVY_AST_UI_BUILD_NAME=\"$<CONFIG>\"")

# -----------------------------------------------------------------------------
# Where envy-ast.exe is, for a development tree only.
#
# The viewer looks beside itself first and at this path second — the same order,
# and for the same two reasons, as the CLI's own install module: a delivered
# package is self-contained and never reaches back to a machine that does not
# exist, and a development tree keeps working because nothing is beside its exe.
# The two components ship into the same directory, so in a package the first
# lookup is the one that answers.
# -----------------------------------------------------------------------------
if(WIN32)
    set(ENVY_AST_UI_ANALYSER_NAME "envy-ast.exe")
else()
    set(ENVY_AST_UI_ANALYSER_NAME "envy-ast")
endif()
set(ENVY_AST_UI_ANALYSER_PATH
    "${ENVY_AST_REPO_ROOT}/Development/cli/build/${ENVY_AST_UI_PLATFORM}/${ENVY_AST_UI_ANALYSER_NAME}")

# The shipped guideline re-categorization plans, found the same way and for the
# same reason. In a package they sit in "profiles" beside the executables and
# the first lookup answers; in a development tree nothing is beside either exe,
# and this is where they actually are. The CLI records the identical fallback as
# ENVY_AST_PROFILES_DIR -- the viewer cannot read that one, because it is compiled
# into envy_ast_core, which this build does not link.
set(ENVY_AST_UI_PROFILES_DIR "${ENVY_AST_REPO_ROOT}/Docs/Profiles")

set_source_files_properties("${CMAKE_SOURCE_DIR}/Source/Platform/Platform_win32.cpp"
                            "${CMAKE_SOURCE_DIR}/Source/Platform/Platform_linux.cpp"
    PROPERTIES COMPILE_DEFINITIONS
    "ENVY_AST_UI_ANALYSER_PATH=\"${ENVY_AST_UI_ANALYSER_PATH}\"")

set_source_files_properties("${CMAKE_SOURCE_DIR}/Source/Plan/Plan.cpp"
    PROPERTIES COMPILE_DEFINITIONS
    "ENVY_AST_UI_PROFILES_DIR=\"${ENVY_AST_UI_PROFILES_DIR}\"")

find_package(Threads REQUIRED)

# dwmapi         -> the drop shadow behind the custom frame
# ole32 / uuid   -> the shell folder dialog
# shell32        -> SHGetKnownFolderPath, for the system font directory
target_link_libraries(envy-ast-ui PRIVATE
    glfw
    Threads::Threads
    $<$<PLATFORM_ID:Windows>:dwmapi>
    $<$<PLATFORM_ID:Windows>:ole32>
    $<$<PLATFORM_ID:Windows>:uuid>
    $<$<PLATFORM_ID:Windows>:shell32>)

# Warnings on our own code only. GLFW and ImGui are compiled as they were
# written; the ImGui and volk translation units are part of this target, so the
# suppressions below are what keep a third-party warning from reading as ours.
target_compile_options(envy-ast-ui PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/W4>
    # /bigobj: glaze instantiates enough template code to exceed the default
    # COFF section limit in one object file. The CLI needs it for the same
    # reason and says so in its own CMakeLists.
    $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)

set_source_files_properties(${ENVY_AST_UI_THIRD_PARTY_SOURCES}
    PROPERTIES COMPILE_OPTIONS "$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CXX_COMPILER_ID:MSVC>>:/W0>")

# -----------------------------------------------------------------------------
# Windowed, with an ordinary main().
#
# WIN32_EXECUTABLE asks for /SUBSYSTEM:WINDOWS, which is what removes the
# console — and with it the last place a diagnostic could hide. MSVC's default
# entry point for that subsystem
# is WinMainCRTStartup, which needs a WinMain; /ENTRY:mainCRTStartup keeps the
# ordinary int main(int, char**) that CLAUDE.md names and that a Linux build
# will want. The flag looks removable and is NOT: without it the link fails
# with an unresolved WinMain.
#
# Set as a TARGET property and never as the CMAKE_WIN32_EXECUTABLE variable —
# if this component were ever merged into the analyser's tree, the variable
# would quietly make envy-ast.exe a windowed program with no stdout, which would
# break every CI consumer of its SARIF.
# -----------------------------------------------------------------------------
set_target_properties(envy-ast-ui PROPERTIES WIN32_EXECUTABLE TRUE)

if(MSVC)
    target_link_options(envy-ast-ui PRIVATE "/ENTRY:mainCRTStartup")
endif()

# -----------------------------------------------------------------------------
# Ship location: build/<platform>/envy-ast-ui.exe, so that build/ holds the
# deliverable and nothing else — the CMake tree itself is generated elsewhere
# (configure with `-B out`). The .pdb stays in the build tree.
# -----------------------------------------------------------------------------
set(ENVY_AST_UI_SHIP_DIR "${CMAKE_SOURCE_DIR}/build/${ENVY_AST_UI_PLATFORM}")

set_target_properties(envy-ast-ui PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY                "${ENVY_AST_UI_SHIP_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE        "${ENVY_AST_UI_SHIP_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${ENVY_AST_UI_SHIP_DIR}"
    PDB_OUTPUT_DIRECTORY                    "${CMAKE_BINARY_DIR}/pdb")

message(STATUS "envy-ast-ui: ${ENVY_AST_UI_PLATFORM_NAME} ${ENVY_AST_UI_ARCH_NAME}, "
               "static CRT, no analysis library linked")
