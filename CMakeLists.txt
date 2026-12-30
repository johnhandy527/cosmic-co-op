cmake_minimum_required(VERSION 3.24)
project(Galaxy2Coop LANGUAGES C CXX)

# The MSVC runtime is linked into the executable, so players need no Visual C++ redistributable.
# Everything (SDL, imgui, zstd) is built from source here, so all of it follows.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The guest CPU is deliberately buildable without SDL, networking, graphics, or desktop services.
# Two PowerPC block JIT backends: x86-64 (xbyak, runtime/ppc/jit.cpp) and arm64 (the in-tree encoder
# runtime/ppc/a64_emitter.hpp, runtime/ppc/jit_arm64.cpp; Linux, macOS and iOS). Every other target,
# Windows on ARM and universal (multi-architecture) Apple builds use the interpreter-only backend.
set(G2C_PPC_JIT_DEFAULT OFF)
set(G2C_PPC_JIT_BACKEND "")
set(G2C_PPC_JIT_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
# On Apple the host processor does not necessarily describe the target slices.
# A universal binary must use the interpreter in every slice.
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    set(G2C_PPC_JIT_ARCH "${CMAKE_OSX_ARCHITECTURES}")
endif()
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" AND
       (G2C_PPC_JIT_ARCH MATCHES "^(x86_64|AMD64|amd64)$" OR (MSVC AND CMAKE_GENERATOR_PLATFORM STREQUAL "x64")))
        set(G2C_PPC_JIT_BACKEND "x86_64")
    elseif(G2C_PPC_JIT_ARCH MATCHES "^(arm64|aarch64|ARM64)$" AND NOT MSVC AND NOT WIN32 AND
           CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|iOS)$")
        set(G2C_PPC_JIT_BACKEND "arm64")
    endif()
endif()
if(G2C_PPC_JIT_BACKEND)
    set(G2C_PPC_JIT_DEFAULT ON)
endif()
option(G2C_ENABLE_PPC_JIT "Build the PowerPC block JIT (x86-64 or arm64 backend)" ${G2C_PPC_JIT_DEFAULT})
option(G2C_BUILD_GUEST_CPU_ONLY "Configure only the SDL-free guest CPU/interpreter library" OFF)
if(G2C_ENABLE_PPC_JIT AND NOT G2C_PPC_JIT_BACKEND)
    message(FATAL_ERROR "G2C_ENABLE_PPC_JIT requires an x86-64 or arm64 (Linux, macOS, iOS) single-architecture target; use the interpreter backend here")
endif()

include(FetchContent)
if(G2C_ENABLE_PPC_JIT AND G2C_PPC_JIT_BACKEND STREQUAL "x86_64")
    FetchContent_Declare(xbyak
        GIT_REPOSITORY https://github.com/herumi/xbyak.git
        GIT_TAG v7.07
        GIT_SHALLOW TRUE)
    FetchContent_GetProperties(xbyak)
    if(NOT xbyak_POPULATED)
        FetchContent_Populate(xbyak)
    endif()
    set(G2C_PPC_JIT_SOURCE runtime/ppc/jit.cpp runtime/ppc/jit_test.cpp)
elseif(G2C_ENABLE_PPC_JIT)
    set(G2C_PPC_JIT_SOURCE runtime/ppc/jit_arm64.cpp runtime/ppc/jit_memory.cpp runtime/ppc/jit_test.cpp)
else()
    set(G2C_PPC_JIT_SOURCE runtime/ppc/jit_stub.cpp)
endif()
message(STATUS "Galaxy2Coop: PowerPC JIT ${G2C_ENABLE_PPC_JIT} (${G2C_PPC_JIT_BACKEND})")

add_library(g2c_guest_cpu STATIC
    runtime/dispatch.cpp
    runtime/dol.cpp
    runtime/ppc/interpreter.cpp
    runtime/ppc/icube_interpreter.cpp
    runtime/ppc/jit_common.cpp
    ${G2C_PPC_JIT_SOURCE})
target_include_directories(g2c_guest_cpu PUBLIC runtime)
if(G2C_ENABLE_PPC_JIT)
    if(G2C_PPC_JIT_BACKEND STREQUAL "x86_64")
        target_include_directories(g2c_guest_cpu PRIVATE ${xbyak_SOURCE_DIR})
    endif()
    target_compile_definitions(g2c_guest_cpu PUBLIC G2C_HAS_PPC_JIT=1)
else()
    target_compile_definitions(g2c_guest_cpu PUBLIC G2C_HAS_PPC_JIT=0)
endif()
# Disc-free self-tests that need neither SDL nor game data: the PowerPC interpreter's known answers,
# random-instruction digest and micro-benchmark (tools/interp_selftest.cpp), and the audio time-stretch
# (tools/audio_stretch_test.cpp). CTests interp-selftest and audio-stretch; they build in the
# guest-CPU-only configuration too.
option(G2C_SELF_TESTS "Build the disc-free interpreter and audio self-tests" OFF)
if(G2C_SELF_TESTS AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
    enable_testing()
    add_executable(g2c_interp_selftest tools/interp_selftest.cpp)
    target_link_libraries(g2c_interp_selftest PRIVATE g2c_guest_cpu)
    add_test(NAME interp-selftest COMMAND g2c_interp_selftest --cases 50000)
    add_test(NAME interp-selftest-icube COMMAND g2c_interp_selftest --cases 50000)
    set_tests_properties(interp-selftest-icube PROPERTIES ENVIRONMENT "G2C_ICUBE_INTERPRETER=1")
    # The arm64 JIT's encoder against the assembler's words (pure encoding: any host).
    add_executable(g2c_a64_emitter_test tools/a64_emitter_test.cpp)
    target_include_directories(g2c_a64_emitter_test PRIVATE runtime)
    add_test(NAME a64-emitter COMMAND g2c_a64_emitter_test)
    # JIT builds: the differential tests (single instructions, compare + branch pairs, whole blocks
    # through the dispatcher) against the interpreter, which must agree bit for bit.
    if(G2C_ENABLE_PPC_JIT)
        add_test(NAME jit-differential COMMAND g2c_interp_selftest --cases 1000 --with-jit --jit 20000 --jit-blocks 20000)
        if(G2C_PPC_JIT_BACKEND STREQUAL "arm64" AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # the same with separate write and execute mappings of the code, as on iOS
            add_test(NAME jit-differential-dual-map COMMAND g2c_interp_selftest --cases 1000 --with-jit --jit 5000 --jit-blocks 5000)
            set_tests_properties(jit-differential-dual-map PROPERTIES ENVIRONMENT "G2C_JIT_DUAL_MAP=1")
        endif()
    endif()
    add_executable(g2c_audio_stretch_test tools/audio_stretch_test.cpp runtime/audio_stretch.cpp)
    target_include_directories(g2c_audio_stretch_test PRIVATE runtime)
    add_test(NAME audio-stretch COMMAND g2c_audio_stretch_test)
endif()
if(G2C_BUILD_GUEST_CPU_ONLY)
    message(STATUS "Galaxy2Coop: configuring the SDL-free guest CPU/interpreter target only")
    return()
endif()
set(G2C_IOS OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(G2C_IOS ON)
endif()
option(G2C_LIFT_GAME_CODE "Lift the local game executable when present" ON)


# ---------------------------------------------------------------- options
set(G2C_DOL "${CMAKE_CURRENT_SOURCE_DIR}/bin/game_data/sys/main.dol" CACHE FILEPATH
    "Path to YOUR OWN SMG2 (SB4E01) main.dol; lifted at build time, never committed")
set(G2C_LIFT_UNITS "MSL_C,Runtime" CACHE STRING
    "Unit prefixes (from config/SB4E01/splits.txt) to lift, or ALL for the whole executable")
set(G2C_LIFT_ALSO "strlen" CACHE STRING "Extra function names to lift (comma-separated)")
set(G2C_SHARDS 8 CACHE STRING "Number of generated C++ shards")

# The decomp's symbol and split lists (copied from garigari's config/SB4E01), for the lifter only.
set(G2C_SYMBOLS "${CMAKE_CURRENT_SOURCE_DIR}/data/decomp/symbols.txt")
set(G2C_SPLITS "${CMAKE_CURRENT_SOURCE_DIR}/data/decomp/splits.txt")

# ---------------------------------------------------------------- dependencies
include(FetchContent)
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
FetchContent_Declare(SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG release-3.2.10
    GIT_SHALLOW TRUE)
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.9
    GIT_SHALLOW TRUE)
FetchContent_Declare(zstd
    GIT_REPOSITORY https://github.com/facebook/zstd.git
    GIT_TAG v1.5.6
    GIT_SHALLOW TRUE)
# ENet (UDP with reliable and unreliable channels) for online co-op, built from its sources.
FetchContent_Declare(enet
    GIT_REPOSITORY https://github.com/lsalzman/enet.git
    GIT_TAG v1.3.18
    GIT_SHALLOW TRUE)
FetchContent_GetProperties(enet)
if(NOT enet_POPULATED)
    FetchContent_Populate(enet)
endif()
add_library(g2c_enet STATIC
    ${enet_SOURCE_DIR}/callbacks.c ${enet_SOURCE_DIR}/compress.c ${enet_SOURCE_DIR}/host.c ${enet_SOURCE_DIR}/list.c
    ${enet_SOURCE_DIR}/packet.c ${enet_SOURCE_DIR}/peer.c ${enet_SOURCE_DIR}/protocol.c ${enet_SOURCE_DIR}/unix.c ${enet_SOURCE_DIR}/win32.c
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime/enet_send_hook.c)
# ENet's one send of its datagrams (protocol.c) goes through runtime/enet_send_hook.c: online co-op
# sends the datagrams of guests that came through the room server to it instead (coop_net.cpp).
set_source_files_properties(${enet_SOURCE_DIR}/protocol.c PROPERTIES COMPILE_DEFINITIONS "enet_socket_send=g2c_enet_socket_send")
target_include_directories(g2c_enet PUBLIC "${enet_SOURCE_DIR}/include")
if(WIN32)
    target_link_libraries(g2c_enet PUBLIC ws2_32 winmm)
    target_compile_definitions(g2c_enet PRIVATE _WINSOCK_DEPRECATED_NO_WARNINGS _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_definitions(g2c_enet PRIVATE HAS_SOCKLEN_T=1 HAS_FCNTL=1 HAS_POLL=1 HAS_GETADDRINFO=1 HAS_GETNAMEINFO=1 HAS_INET_PTON=1 HAS_INET_NTOP=1 HAS_MSGHDR_FLAGS=1)
endif()
FetchContent_GetProperties(zstd)
if(NOT zstd_POPULATED)
    FetchContent_Populate(zstd)
endif()
# (compress too: Time Attack's ghosts, runtime/time_attack.cpp)
file(GLOB G2C_ZSTD_SRCS "${zstd_SOURCE_DIR}/lib/common/*.c" "${zstd_SOURCE_DIR}/lib/compress/*.c" "${zstd_SOURCE_DIR}/lib/decompress/*.c")
add_library(g2c_zstd STATIC ${G2C_ZSTD_SRCS})
target_include_directories(g2c_zstd PUBLIC "${zstd_SOURCE_DIR}/lib")
target_compile_definitions(g2c_zstd PRIVATE ZSTD_DISABLE_ASM=1 ZSTD_LEGACY_SUPPORT=0)
FetchContent_GetProperties(SDL3)
if(NOT sdl3_POPULATED)
    FetchContent_Populate(SDL3)
endif()
# SDL 3.2.10's D3D12 backend loses descriptor tables when a descriptor heap overflows mid-bind;
# patch it (idempotent) before it is built. See tools/patch_sdl_d3d12.py.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
execute_process(COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/patch_sdl_d3d12.py" "${sdl3_SOURCE_DIR}"
                RESULT_VARIABLE G2C_SDL_PATCH_RESULT)
if(NOT G2C_SDL_PATCH_RESULT EQUAL 0)
    message(FATAL_ERROR "patching SDL failed")
endif()
# And its Vulkan backend: present semaphores per swapchain image, no defragmentation, waiting for
# the GPU under the submit lock (found with the Khronos validation layer). See tools/patch_sdl_vulkan.py.
execute_process(COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/patch_sdl_vulkan.py" "${sdl3_SOURCE_DIR}"
                RESULT_VARIABLE G2C_SDL_VK_PATCH_RESULT)
if(NOT G2C_SDL_VK_PATCH_RESULT EQUAL 0)
    message(FATAL_ERROR "patching SDL's Vulkan backend failed")
endif()
# And its Metal backend: an optional minimum time on screen per picture, which iOS uses to present a
# steady 60 FPS on 120 Hz (ProMotion) displays. See tools/patch_sdl_metal.py.
execute_process(COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/patch_sdl_metal.py" "${sdl3_SOURCE_DIR}"
                RESULT_VARIABLE G2C_SDL_MTL_PATCH_RESULT)
if(NOT G2C_SDL_MTL_PATCH_RESULT EQUAL 0)
    message(FATAL_ERROR "patching SDL's Metal backend failed")
endif()
# iOS 18+ needs a GCEventInteraction for gamepad events; SDL 3.2.10 predates it.
# This is a small, idempotent compatibility patch, not an SDL upgrade.
execute_process(COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/patch_sdl_gamepad.py" "${sdl3_SOURCE_DIR}"
                RESULT_VARIABLE G2C_SDL_GAMEPAD_PATCH_RESULT)
if(NOT G2C_SDL_GAMEPAD_PATCH_RESULT EQUAL 0)
    message(FATAL_ERROR "patching SDL's gamepad event delivery failed")
endif()
add_subdirectory(${sdl3_SOURCE_DIR} ${sdl3_BINARY_DIR})
FetchContent_MakeAvailable(imgui)

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui/imgui_impl_sdlgpu3.cpp)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui PUBLIC SDL3::SDL3-static)
if(APPLE)
    # ImGui 1.91.9 tests TARGET_OS_MAC, which is also true on iOS.
    # Select its existing iPhone device metallib using the macOS-specific macro.
    set(G2C_IMGUI_SHADERS "${imgui_SOURCE_DIR}/backends/imgui_impl_sdlgpu3_shaders.h")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${G2C_IMGUI_SHADERS}")
    file(READ "${G2C_IMGUI_SHADERS}" G2C_IMGUI_SHADER_SOURCE)
    string(REPLACE "#if TARGET_OS_MAC" "#if TARGET_OS_OSX" G2C_IMGUI_SHADER_SOURCE "${G2C_IMGUI_SHADER_SOURCE}")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/imgui_impl_sdlgpu3_shaders.h"
        CONTENT "@G2C_IMGUI_SHADER_SOURCE@" @ONLY)
    target_include_directories(imgui BEFORE PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
endif()

# ---------------------------------------------------------------- runtime
add_library(g2c_runtime STATIC
    runtime/machine.cpp
    runtime/qol_hooks.cpp
    runtime/characters.cpp
    runtime/coop_net.cpp
    runtime/coop_router.cpp
    tools/coop_relay/coop_relay.cpp
    runtime/coop_players.cpp
    runtime/coop_interact.cpp
    runtime/coop_bubble.cpp
    runtime/coop_party.cpp
    runtime/coop_world.cpp
    runtime/time_attack.cpp
    runtime/character_looks.cpp
    runtime/character_yoshi.cpp
    runtime/yoshi_probe.cpp
    runtime/character_icons.cpp
    runtime/png_read.cpp
    runtime/recolor.cpp
    runtime/voice_pack.cpp
    runtime/mods.cpp
    runtime/host_perf.cpp
    runtime/audio_stretch.cpp
    runtime/critical.cpp
    runtime/sampler.cpp
    runtime/hle/ios.cpp
    runtime/hle/disc_patch.cpp
    runtime/hle/dsp_mixer.cpp
    runtime/gx/worker.cpp
    runtime/gx/common.cpp
    runtime/gx/fifo.cpp
    runtime/gx/gpu_renderer.cpp
    runtime/gx/tev_specializer.cpp
    runtime/gx/soft_renderer.cpp
    runtime/gx/texture.cpp
    runtime/mmio.cpp
    runtime/symbols.cpp)
target_include_directories(g2c_runtime PUBLIC runtime)
target_link_libraries(g2c_runtime PUBLIC g2c_guest_cpu SDL3::SDL3-static g2c_enet g2c_zstd)
if(APPLE)
    include(cmake/metal.cmake)
endif()
# the room server built into the game (the standalone tool leaves this undefined)
set_source_files_properties(tools/coop_relay/coop_relay.cpp PROPERTIES COMPILE_DEFINITIONS COOP_RELAY_EMBED)
if(WIN32)
    target_link_libraries(g2c_runtime PUBLIC ole32 oleaut32)
endif()
if(MSVC)
    target_compile_options(g2c_guest_cpu PUBLIC /utf-8 /permissive- /W3)
    target_compile_options(g2c_runtime PUBLIC /utf-8 /permissive- /W3)
endif()

# ---------------------------------------------------------------- lifted code
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(G2C_RECOMP_DIR "${CMAKE_BINARY_DIR}/recomp")
if(G2C_LIFT_GAME_CODE AND NOT G2C_IOS AND EXISTS "${G2C_DOL}")
    set(G2C_RECOMP_OUT "${G2C_RECOMP_DIR}/recomp_decls.hpp" "${G2C_RECOMP_DIR}/recomp_register.cpp")
    set(G2C_RECOMP_SRCS "${G2C_RECOMP_DIR}/recomp_register.cpp")
    math(EXPR _last "${G2C_SHARDS} - 1")
    foreach(i RANGE 0 ${_last})
        if(i LESS 10)
            set(_n "0${i}")
        else()
            set(_n "${i}")
        endif()
        list(APPEND G2C_RECOMP_OUT "${G2C_RECOMP_DIR}/recomp_funcs_${_n}.cpp")
        list(APPEND G2C_RECOMP_SRCS "${G2C_RECOMP_DIR}/recomp_funcs_${_n}.cpp")
    endforeach()
    add_custom_command(
        OUTPUT ${G2C_RECOMP_OUT}
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/dol2cpp.py"
            --dol "${G2C_DOL}" --symbols "${G2C_SYMBOLS}" --splits "${G2C_SPLITS}"
            --units "${G2C_LIFT_UNITS}" --also "${G2C_LIFT_ALSO}"
            --out "${G2C_RECOMP_DIR}" --shards ${G2C_SHARDS}
        DEPENDS "${G2C_DOL}" "${G2C_SYMBOLS}" "${G2C_SPLITS}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/dol2cpp.py"
        COMMENT "Lifting main.dol (${G2C_LIFT_UNITS}) to C++"
        VERBATIM)
    if(MSVC)
        set_source_files_properties(${G2C_RECOMP_SRCS} PROPERTIES COMPILE_OPTIONS "/O1;/bigobj")
    endif()
    message(STATUS "Galaxy2Coop: lifting ${G2C_DOL} (units: ${G2C_LIFT_UNITS})")
else()
    set(G2C_RECOMP_SRCS src/recomp_stub.cpp)
    message(STATUS "Galaxy2Coop: building without lifted code")
endif()

# ---------------------------------------------------------------- executable
add_executable(Galaxy2Coop
    src/main.cpp
    src/launcher.cpp
    src/launcher_settings.cpp
    src/save_manager.cpp
    src/save_profiles.cpp
    src/save_picker.cpp
    src/button_prompts.cpp
    src/startup.cpp
    src/first_run.cpp
    src/coop_panel.cpp
    src/powerup_bar.cpp
    src/item_icons.cpp
    src/discord_presence.cpp
    src/galaxy_names.cpp
    src/join_screen.cpp
    src/coop_yoshi_patch.cpp
    src/crash_report.cpp
    src/title_menu.cpp
    src/party_clock.cpp
    src/party_result.cpp
    src/party_board.cpp
    src/gpu_canvas.cpp
    src/logo_resource.cpp
    src/disc_archive.cpp
    src/disc_image.cpp
    src/updater.cpp
    src/wii_remote.cpp
    src/input_binds.cpp
    src/layout/nw4r_layout.cpp
    src/smoke_test.cpp
    ${G2C_RECOMP_SRCS})
# The executable and its data go in bin/ next to the sources, not inside the build folder
# ($<0:> keeps Visual Studio from adding a Release subfolder). G2C_BIN_DIR moves them, so a second
# build tree can build while bin/Galaxy2Coop.exe is running.
set(G2C_BIN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/bin" CACHE PATH "Folder for Galaxy2Coop.exe and its data")
set_target_properties(Galaxy2Coop PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${G2C_BIN_DIR}/$<0:>")
if(G2C_IOS)
    set(G2C_IOS_BUNDLE_ID "org.cosmiccoop.galaxy2coop" CACHE STRING "iOS app bundle identifier")
    set_target_properties(Galaxy2Coop PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ios/Info.plist.in"
        MACOSX_BUNDLE_GUI_IDENTIFIER "${G2C_IOS_BUNDLE_ID}"
        XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2")
endif()
target_include_directories(Galaxy2Coop PRIVATE src "${G2C_RECOMP_DIR}" "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(Galaxy2Coop PRIVATE g2c_runtime imgui SDL3::SDL3-static g2c_zstd)
if(WIN32)
    target_link_libraries(Galaxy2Coop PRIVATE dwmapi dbghelp dxgi winhttp bcrypt)
endif()
# The release version (the GitHub tag is v<this>), and the repository the game looks in for newer ones.
set(G2C_VERSION "0.9.0" CACHE STRING "Release version; the GitHub tag is v<this>")
if(G2C_IOS)
    set_target_properties(Galaxy2Coop PROPERTIES MACOSX_BUNDLE_SHORT_VERSION_STRING "${G2C_VERSION}")
endif()
set(G2C_UPDATE_REPO "" CACHE STRING "GitHub owner/repo for auto-update (empty: updates off)")
if(G2C_UPDATE_REPO AND NOT G2C_IOS)
    target_compile_definitions(Galaxy2Coop PRIVATE G2C_UPDATE_REPO="${G2C_UPDATE_REPO}")
endif()
# The build's identity (build_info.hpp: G2C_BUILD_HASH, G2C_BUILD_LABEL "Early Beta (<hash>)"), its
# git commit at build time: log.txt and crash reports name the exact build
add_custom_target(g2c_build_info ALL
    COMMAND "${CMAKE_COMMAND}" "-DOUT=${CMAKE_BINARY_DIR}/generated/build_info.hpp" "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}" "-DRELEASE=${G2C_RELEASE}" "-DVERSION=${G2C_VERSION}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_info.cmake"
    BYPRODUCTS "${CMAKE_BINARY_DIR}/generated/build_info.hpp"
    COMMENT "build identity")
add_dependencies(Galaxy2Coop g2c_build_info)
# Developer tools (the F1 panel, Debug Warp) are off in a player build; G2C_DEV=1 in the environment turns them on anyway.
option(G2C_DEV_TOOLS "Developer panel, Debug Warp" OFF)
if(G2C_DEV_TOOLS)
    target_compile_definitions(Galaxy2Coop PRIVATE G2C_DEV_TOOLS=1)
endif()
# The power-up switcher (Settings > Gameplay; buttons 1 and 2 change power-ups) is for test builds only,
# not official releases: off, it has no row and does nothing, even when a host has it on.
option(G2C_POWERUP_SWITCHER "Power-up switcher in Settings > Gameplay (solo play only; off while hosting or joined)" ON)
if(G2C_POWERUP_SWITCHER)
    target_compile_definitions(g2c_runtime PUBLIC G2C_POWERUP_SWITCHER=1)  # the game and its runtime
endif()
# A release build: the build label is "Beta (<hash>)", with no "-dirty" check.
option(G2C_RELEASE "Release build label (Beta, no -dirty)" OFF)
# The room server (tools/coop_relay) players use unless their settings.ini names another:
# "host:port", a DNS name works (e.g. rooms.example.org:27016).
# Empty: 127.0.0.1:27016, a room server on the same PC.
set(G2C_DEFAULT_RELAY_SERVER "" CACHE STRING "Default room server (host:port) for room codes and public sessions")
if(G2C_DEFAULT_RELAY_SERVER)
    target_compile_definitions(Galaxy2Coop PRIVATE G2C_DEFAULT_RELAY_SERVER="${G2C_DEFAULT_RELAY_SERVER}")
endif()
# The Discord application (Developer Portal) the game shows as on players' profiles, with its
# "logo" art asset: Cosmic Co-op's. Empty: no Discord status (G2C_DISCORD_APP_ID in the environment still works).
set(G2C_DISCORD_APP_ID "1578054287156715651" CACHE STRING "Discord application id for Rich Presence and joins")
if(G2C_DISCORD_APP_ID)
    target_compile_definitions(Galaxy2Coop PRIVATE G2C_DISCORD_APP_ID="${G2C_DISCORD_APP_ID}")
endif()
if(MSVC)
    # A map of the executable's functions, for naming the offsets in a crash report
    # (src/crash_report.cpp, tools/symbolize_crash.py).
    target_link_options(Galaxy2Coop PRIVATE "/MAP:${CMAKE_BINARY_DIR}/Galaxy2Coop.map")
endif()
if(MSVC)
    set_target_properties(g2c_guest_cpu g2c_runtime PROPERTIES INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    target_link_options(Galaxy2Coop PRIVATE $<$<CONFIG:Release>:/LTCG>)
endif()
# Optional executable icon, kept out of the repository (see tools/make_icon.py).
set(G2C_ICON "${CMAKE_CURRENT_SOURCE_DIR}/local/galaxy2coop.ico")
if(WIN32 AND EXISTS "${G2C_ICON}")
    enable_language(RC)
    set(G2C_ICON_RC "${CMAKE_CURRENT_BINARY_DIR}/galaxy2coop_icon.rc")
    file(WRITE "${G2C_ICON_RC}" "1 ICON \"${G2C_ICON}\"\n")
    target_sources(Galaxy2Coop PRIVATE "${G2C_ICON_RC}")
    set_property(SOURCE "${G2C_ICON_RC}" APPEND PROPERTY OBJECT_DEPENDS "${G2C_ICON}")
endif()
if(MSVC)
    set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT Galaxy2Coop)
endif()
# Package only the shipped metadata. Disc data is imported at runtime.
set(G2C_DATA_FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/data/sb4e01_symbols.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/data/coop_sync_actors.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/data/coop_sync_bosses.txt")
if(G2C_IOS)
    target_sources(Galaxy2Coop PRIVATE ${G2C_DATA_FILES})
    set_source_files_properties(${G2C_DATA_FILES} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/data")
else()
    add_custom_command(TARGET Galaxy2Coop POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:Galaxy2Coop>/data"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${G2C_DATA_FILES} "$<TARGET_FILE_DIR:Galaxy2Coop>/data")
endif()
# the checkpoint flags' emblem pictures (not in the code-only copy of the repository)
if(NOT G2C_IOS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/flags")
    add_custom_command(TARGET Galaxy2Coop POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/flags"
                "$<TARGET_FILE_DIR:Galaxy2Coop>/data/flags")
endif()
# the power-up bar's Red Star picture (SMG2's disc has no model of it; not in the code-only copy)
if(NOT G2C_IOS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/icons")
    add_custom_command(TARGET Galaxy2Coop POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/icons"
                "$<TARGET_FILE_DIR:Galaxy2Coop>/data/icons")
endif()
# the join screen's sky and character pictures (not in the code-only copy either)
if(NOT G2C_IOS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/loading")
    add_custom_command(TARGET Galaxy2Coop POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/loading"
                "$<TARGET_FILE_DIR:Galaxy2Coop>/data/loading")
endif()
# The costume characters' models, HUD icons and voice clips (costumes/ObjectData, icons, voices) go into the
# mods folder, where the game looks for them (runtime/characters.hpp). The character pack is
# separate from the code: without a costumes folder those characters show as Mario.
if(NOT G2C_IOS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/costumes")
    add_custom_command(TARGET Galaxy2Coop POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/costumes"
                "$<TARGET_FILE_DIR:Galaxy2Coop>/mods")
endif()
# Vulkan compiles its specialised TEV shaders at run time with DXC's dxcompiler.dll (LLVM/MIT
# licensed; see runtime/gx/tev_specializer.hpp). When tools/dxc holds Microsoft's release, ship the
# library and its licences next to the executable; without it Vulkan keeps the ubershader.
set(G2C_DXC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tools/dxc")
if(WIN32 AND EXISTS "${G2C_DXC_DIR}/bin/x64/dxcompiler.dll")
    add_custom_command(TARGET Galaxy2Coop POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${G2C_DXC_DIR}/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:Galaxy2Coop>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${G2C_DXC_DIR}/LICENSE-LLVM.txt" "$<TARGET_FILE_DIR:Galaxy2Coop>/dxcompiler-LICENSE-LLVM.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${G2C_DXC_DIR}/LICENCE-MIT.txt" "$<TARGET_FILE_DIR:Galaxy2Coop>/dxcompiler-LICENSE-MIT.txt")
endif()

option(G2C_NETWORK_TESTS "Build the disc-free ENet and room relay smoke test" OFF)
if(G2C_NETWORK_TESTS AND NOT G2C_IOS)
    enable_testing()
    add_executable(g2c_coop_net_test tools/coop_net_test.cpp)
    target_link_libraries(g2c_coop_net_test PRIVATE g2c_runtime)
    add_test(NAME coop-network COMMAND g2c_coop_net_test)
    set_tests_properties(coop-network PROPERTIES
        ENVIRONMENT "G2C_NO_UPNP=1"
        TIMEOUT 40)
endif()
