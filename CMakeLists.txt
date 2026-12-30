cmake_minimum_required(VERSION 3.15)
project(FrostMod CXX)

# FrostMod injects into a 64-bit process, so it MUST be built x64.
#   cmake -B build -A x64
#   cmake --build build --config Release
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "FrostMod must be built as x64 (the games are 64-bit). Use: cmake -A x64")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- PE version resource (AV false-positive hardening) ------------------------
# An unsigned binary with NO version-info block reads as a "suspicious PE" to AV
# ML heuristics (SentinelOne "Static AI", Symantec "ML.Attribute.HighConfidence",
# etc.). Embedding CompanyName/ProductName/FileDescription/FileVersion gives each
# binary a legitimate identity and removes one packaging red flag. Keep
# FROSTMOD_VERSION in sync with src/version.h. See docs/antivirus-false-positives.md.
set(FROSTMOD_VERSION "0.66.4")
string(REPLACE "." ";" _frostmod_ver_parts "${FROSTMOD_VERSION}")
list(GET _frostmod_ver_parts 0 FROSTMOD_VERSION_MAJOR)
list(GET _frostmod_ver_parts 1 FROSTMOD_VERSION_MINOR)
list(GET _frostmod_ver_parts 2 FROSTMOD_VERSION_PATCH)
# animate.dlo has its own version line, apart from FrostMod's: its releases are tagged
# animate-v<version> on Frostn1/animate, which is where riders' animate.dlo updates itself from.
set(ANIMATE_VERSION "1.2.0")
# mybikeswap.dlo (My Bike Swap, published on mxb-mods) has its own version line too.
set(MYBIKESWAP_VERSION "1.0.5")

# Generate a per-target .rc from version_info.rc.in. MSVC's rc.exe compiles a .rc
# automatically when it is listed among a target's sources. Only meaningful on
# Windows; on other hosts the helper returns "" so configure still succeeds.
# An optional fifth argument is appended to the .rc as is: more resources for that target.
# One .rc per target, since the linker takes a single .res.
function(frostmod_version_rc out_var filetype original_filename description)
    if(NOT WIN32)
        set(${out_var} "" PARENT_SCOPE)
        return()
    endif()
    set(FROSTMOD_RC_EXTRA "")
    if(ARGC GREATER 4)
        set(FROSTMOD_RC_EXTRA "${ARGV4}")
    endif()
    if(NOT DEFINED FROSTMOD_RC_PRODUCT)
        set(FROSTMOD_RC_PRODUCT "FrostMod")
    endif()
    if(original_filename STREQUAL "animate.dlo")
        set(FROSTMOD_RC_PRODUCT "Animate")
        set(FROSTMOD_VERSION "${ANIMATE_VERSION}")
        string(REPLACE "." ";" _parts "${ANIMATE_VERSION}")
        list(GET _parts 0 FROSTMOD_VERSION_MAJOR)
        list(GET _parts 1 FROSTMOD_VERSION_MINOR)
        list(GET _parts 2 FROSTMOD_VERSION_PATCH)
    elseif(original_filename STREQUAL "mybikeswap.dlo")
        set(FROSTMOD_RC_PRODUCT "My Bike Swap")
        set(FROSTMOD_VERSION "${MYBIKESWAP_VERSION}")
        string(REPLACE "." ";" _parts "${MYBIKESWAP_VERSION}")
        list(GET _parts 0 FROSTMOD_VERSION_MAJOR)
        list(GET _parts 1 FROSTMOD_VERSION_MINOR)
        list(GET _parts 2 FROSTMOD_VERSION_PATCH)
    endif()
    set(FROSTMOD_RC_FILETYPE          "${filetype}")
    set(FROSTMOD_RC_ORIGINAL_FILENAME "${original_filename}")
    set(FROSTMOD_RC_FILE_DESCRIPTION  "${description}")
    set(_rc_out "${CMAKE_BINARY_DIR}/generated/${original_filename}.rc")
    configure_file("${CMAKE_SOURCE_DIR}/src/version_info.rc.in" "${_rc_out}" @ONLY)
    set(${out_var} "${_rc_out}" PARENT_SCOPE)
endfunction()

# The on-track panel's font. A plugin's strings index the font table IT registers in DrawInit;
# with none registered every string is dropped and only the panel's empty boxes show (the
# "dark bar" players saw on track). frostmod.dlo embeds Coach's font and writes it out at
# DrawInit (src/frostmod.cpp), like mxbcoach.dlo does.
# Players see this binary as gi.dlo (the mxb-mods download) and MXB App's "Game integration":
# its file properties say so too.
set(FROSTMOD_RC_PRODUCT "Game integration")
frostmod_version_rc(FROSTMOD_DLL_RC VFT_DLL "gi.dlo" "Game integration for MX Bikes"
                    "200 RCDATA \"${CMAKE_SOURCE_DIR}/src/font/coach.fnt\"\n")
unset(FROSTMOD_RC_PRODUCT)
frostmod_version_rc(FROSTMOD_FIXES_DLL_RC VFT_DLL "frostmod_fixes.dlo" "FrostMod Fixes - crash guards only for MX Bikes")
frostmod_version_rc(FROSTMOD_EXE_RC VFT_APP "frostmod.exe" "FrostMod launcher / mod loader for PiBoSo sims")
frostmod_version_rc(FROSTSERVER_DLL_RC VFT_DLL "frostserver.dlo" "FrostServer - dedicated-server map/link API for MX Bikes")
frostmod_version_rc(ANIMATE_DLL_RC VFT_DLL "animate.dlo" "Animate - live screens on MX Bikes models")
frostmod_version_rc(FROSTSERVER_EXE_RC VFT_APP "frostserver.exe" "FrostServer standalone - map/link API for MX Bikes")
frostmod_version_rc(SETUPFIX_DLL_RC VFT_DLL "dinput8.dll" "FrostServer setup fix - FrostServer for MX Bikes dedicated servers")
# mxbcoach.dlo's spoken cues: one clip per spoken cue kind, in each voice the rider can pick.
# The resource id is 100 + voice * 20 + kind, so the female set keeps the ids 101-110 it has
# always had, the male set 121-130, and ROLL (12) takes 112 and 132 - which must agree with
# coachvoice::ResourceId in src/coachvoice.h, pinned by tests/coachvoice_res_test.cpp. Each
# entry is <cue kind>:<clip name>, because the kinds are not contiguous: CUSTOM (11) is drawn
# and never spoken. The stride of 20 leaves room for kinds 1-19; a kind 20 would collide with
# the next voice's base and needs the stride widened. The voice order is the one in
# coachvoice::kVoices. Generated by tools/voice/make_clips.py.
set(MXBCOACH_VOICE_CLIPS 1:brake 2:off_brakes 3:gas 4:shift_up 5:shift_down 6:go_wide
                         7:cut_inside 8:scrub 9:stand_up 10:sit_down 12:roll_off)
set(MXBCOACH_VOICES female male)
set(MXBCOACH_VOICE_RC "")
set(_voice_index 0)
foreach(_voice IN LISTS MXBCOACH_VOICES)
    foreach(_entry IN LISTS MXBCOACH_VOICE_CLIPS)
        string(REPLACE ":" ";" _parts "${_entry}")
        list(GET _parts 0 _kind)
        list(GET _parts 1 _clip)
        math(EXPR _clip_id "100 + ${_voice_index} * 20 + ${_kind}")
        string(APPEND MXBCOACH_VOICE_RC
               "${_clip_id} RCDATA \"${CMAKE_SOURCE_DIR}/src/voice/${_voice}/${_clip}.wav\"\n")
    endforeach()
    math(EXPR _voice_index "${_voice_index} + 1")
endforeach()
# The HUD's font. SPluginString_t::m_iFont is a 1-based index into the font table the PLUGIN
# registers in DrawInit, so a plugin that registers none can draw no text at all. mxbcoach.dlo
# embeds one font here and writes it out beside itself at DrawInit (src/mxbcoach.cpp).
set(MXBCOACH_FONT_RESOURCE_ID 200)
string(APPEND MXBCOACH_VOICE_RC
       "${MXBCOACH_FONT_RESOURCE_ID} RCDATA \"${CMAKE_SOURCE_DIR}/src/font/coach.fnt\"\n")
frostmod_version_rc(MXBCOACH_DLL_RC VFT_DLL "mxbcoach.dlo" "MXB Coach lap recorder - telemetry plugin for MX Bikes"
                    "${MXBCOACH_VOICE_RC}")

# --- MinHook (function hooking) ------------------------------------------------
include(FetchContent)
FetchContent_Declare(
    minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG        1e2fe868bfae031db0013b4a51b73bd294ec23d6   # master on 2026-11-30
)
FetchContent_MakeAvailable(minhook)

# --- Dear ImGui (MIT): animate.dlo's in-game menu, the same release the Spectra menu vendors -----
FetchContent_Declare(
    imgui
    URL      https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9b.tar.gz
    URL_HASH SHA256=8e1bbc76c71d74fef2fb85db7e7ca8eba13d6a86623c54992b60162db554ffdb
)
FetchContent_Populate(imgui)

# --- ThorVG (MIT): Lottie player for Animate's effect=lottie paints --------------------------
# ThorVG builds with meson only, so its CPU engine + Lottie loader are compiled here from the
# release tarball, with the config.h its meson writes for `-Dengines=cpu -Dloaders=lottie
# -Dextra=`. No AVX: meson builds one raster file with /arch:AVX2, which would crash on CPUs
# without it.
FetchContent_Declare(
    thorvg
    URL      https://github.com/thorvg/thorvg/releases/download/v1.1.4/thorvg-1.1.4.tar.xz
    URL_HASH SHA256=b448d88a005173e56d668d7baa08925b65569589226f73f2146775b0f796ce6c
)
FetchContent_Populate(thorvg)
# animate.dlo has no TLS section, so mxbsecure's plugin can open a copy locked to one rider
# (src/flsvar.h): ThorVG's three thread_locals move to fiber-local slots.
function(thorvg_patch file from to)
    set(_path "${thorvg_SOURCE_DIR}/src/${file}")
    file(READ "${_path}" _text)
    string(FIND "${_text}" "${to}" _done)
    string(FIND "${_text}" "${from}" _at)
    if(_done EQUAL -1)
        if(_at EQUAL -1)
            message(FATAL_ERROR "thorvg ${file}: '${from}' is gone, look at the TLS patch again")
        endif()
        string(REPLACE "${from}" "${to}" _text "${_text}")
        file(WRITE "${_path}" "${_text}")
    endif()
endfunction()
thorvg_patch(renderer/cpu_engine/tvgSwMemPool.cpp "static thread_local SwMpool* _pool = nullptr;"
    "#include \"flsvar.h\"\nstatic FlsVar<SwMpool*> _poolVar;\n#define _pool _poolVar.get()")
thorvg_patch(renderer/tvgRender.cpp "#include \"tvgRender.h\"" "#include \"tvgRender.h\"
#include \"flsvar.h\"
struct Scratch { tvg::RenderPath paths[3]; int idx = 0; };
static FlsVar<Scratch> _scratch;")
thorvg_patch(renderer/tvgRender.cpp "static thread_local RenderPath dbuffers[3];" "auto& dbuffers = _scratch.get().paths;")
thorvg_patch(renderer/tvgRender.cpp "static thread_local int idx = 0;" "int& idx = _scratch.get().idx;")
thorvg_patch(modules/lottie/rapidjson/document.h "thread_local static char buffer" "static char buffer")   # only ever an empty value
file(WRITE "${CMAKE_BINARY_DIR}/thorvg-config/config.h"
    "#pragma once\n#define THORVG_CPU_ENGINE_SUPPORT 1\n#define THORVG_FILE_IO_SUPPORT 1\n"
    "#define THORVG_LOTTIE_LOADER_SUPPORT 1\n#define THORVG_PARTIAL_RENDER_SUPPORT 1\n"
    "#define THORVG_THREAD_SUPPORT 1\n#define THORVG_VERSION_STRING \"1.1.4\"\n#define WIN32_LEAN_AND_MEAN 1\n")
file(GLOB THORVG_SRC
    "${thorvg_SOURCE_DIR}/src/common/*.cpp" "${thorvg_SOURCE_DIR}/src/renderer/*.cpp"
    "${thorvg_SOURCE_DIR}/src/renderer/cpu_engine/*.cpp" "${thorvg_SOURCE_DIR}/src/modules/lottie/*.cpp"
    "${thorvg_SOURCE_DIR}/src/modules/raw/*.cpp")
add_library(thorvg STATIC ${THORVG_SRC})
set_property(TARGET thorvg PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_compile_definitions(thorvg PUBLIC TVG_STATIC PRIVATE NOMINMAX)
target_compile_options(thorvg PRIVATE /utf-8 /permissive- /W2 /Zc:threadSafeInit-)
target_include_directories(thorvg PUBLIC "${thorvg_SOURCE_DIR}/inc" "${thorvg_SOURCE_DIR}/src/modules/lottie"
    PRIVATE "${CMAKE_BINARY_DIR}/thorvg-config" "${thorvg_SOURCE_DIR}/src/common" "${thorvg_SOURCE_DIR}/src/renderer"
    "${thorvg_SOURCE_DIR}/src/renderer/cpu_engine" "${thorvg_SOURCE_DIR}/src/modules/raw" "${CMAKE_SOURCE_DIR}/src")

# --- the mod DLL ---------------------------------------------------------------
add_library(frostmod SHARED src/frostmod.cpp src/guards.cpp src/hookutil.cpp src/serverfilter.cpp src/crashreport.cpp src/nantrap.cpp ${FROSTMOD_DLL_RC})
target_link_libraries(frostmod PRIVATE minhook gdi32 user32 opengl32 winhttp dxguid)
# Be explicit about MinHook's headers in case the target doesn't export them.
target_include_directories(frostmod PRIVATE "${minhook_SOURCE_DIR}/include")
set_target_properties(frostmod PROPERTIES OUTPUT_NAME "frostmod" PREFIX "")

# The F8 menu: Dear ImGui (MIT, third_party/imgui, 1.91.9b), the same version, backends and look
# as Spectra's F11 menu (fxmenu.dlo), drawn from the swap hook with the GL3 backend.
set(IMGUI third_party/imgui)
target_sources(frostmod PRIVATE
    ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
    ${IMGUI}/backends/imgui_impl_opengl3.cpp ${IMGUI}/backends/imgui_impl_win32.cpp)
target_include_directories(frostmod PRIVATE ${IMGUI})
target_link_libraries(frostmod PRIVATE dwmapi imm32)

option(FROSTMOD_FIXES "Build frostmod_fixes.dlo (crash guards only)" ON)
if(FROSTMOD_FIXES)
    add_library(frostmod_fixes SHARED
        src/fixes.cpp src/guards.cpp src/hookutil.cpp src/crashreport.cpp
        ${FROSTMOD_FIXES_DLL_RC})
    target_link_libraries(frostmod_fixes PRIVATE minhook user32 opengl32)
    target_include_directories(frostmod_fixes PRIVATE "${minhook_SOURCE_DIR}/include")
    set_target_properties(frostmod_fixes PROPERTIES OUTPUT_NAME "frostmod_fixes" PREFIX "")
endif()

# --- the frostmod launcher / monitor exe --------------------------------------
# This is the app you actually run. It injects frostmod.dll, then STAYS OPEN as a
# console: it lists the .pkz mods it found, streams frostmod.log live, and lets
# you trigger a reload (R). The CMake target is named frostmod_app to avoid a
# clash with the DLL target, but its OUTPUT_NAME makes it build as frostmod.exe.
add_executable(frostmod_app src/launcher.cpp ${FROSTMOD_EXE_RC})
# shell32: SHGetFolderPath; advapi32: the HKCU Run-key (auto-start); user32: ShowWindow;
# winhttp: the GitHub update check/download.
target_link_libraries(frostmod_app PRIVATE shell32 advapi32 user32 winhttp wintrust crypt32)
set_target_properties(frostmod_app PROPERTIES OUTPUT_NAME "frostmod")

# --- frostserver (dedicated-server companion) ---------------------------------
# frostserver.dlo is a PiBoSo plugin loaded INTO the MX Bikes dedicated server:
# it learns the running track (RaceEvent callback) and serves a tiny read-only
# HTTP API (track name + configured mxb-mods link) that FrostMod clients query.
# The same source also builds a standalone frostserver.exe (FROSTSERVER_EXE) that
# serves the API with no game attached, for testing the client / MXB App flow.
add_library(frostserver SHARED src/frostserver.cpp src/hookutil.cpp ${FROSTSERVER_DLL_RC})
# MinHook for the fair-send hook (fairsend.h). The plugin is loaded INTO the dedicated
# server, so it can hook the game's own code without an injector. The standalone exe below
# links neither, because it has no game to hook.
target_link_libraries(frostserver PRIVATE ws2_32 minhook)
target_include_directories(frostserver PRIVATE "${minhook_SOURCE_DIR}/include")
set_target_properties(frostserver PROPERTIES OUTPUT_NAME "frostserver" PREFIX "")

# --- setupfix: dinput8.dll for a stock dedicated server --------------------------
# A dedicated server never loads plugins\*.dlo, but mxbikes.exe imports DINPUT8.dll, so a
# dinput8.dll beside the server's exe is loaded on every start. It forwards DirectInput8Create
# and, in a -dedicated process only, runs all of FrostServer (src/frostserver.cpp built with
# FROSTSERVER_SHIM, started from src/setupfix.cpp). The name and the "FrostServer setup fix"
# description stay: mxb-agent recognises the file by them.
# Static CRT and MinHook compiled in: this DLL is a load-time import of the game, so it must
# not depend on a VC++ redistributable the server box may not have.
add_library(setupfix SHARED src/setupfix.cpp src/frostserver.cpp src/hookutil.cpp
    "${minhook_SOURCE_DIR}/src/buffer.c" "${minhook_SOURCE_DIR}/src/hook.c"
    "${minhook_SOURCE_DIR}/src/trampoline.c" "${minhook_SOURCE_DIR}/src/hde/hde64.c"
    ${SETUPFIX_DLL_RC})
set_property(TARGET setupfix PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_compile_definitions(setupfix PRIVATE FROSTSERVER_SHIM)
target_link_libraries(setupfix PRIVATE ws2_32)
target_include_directories(setupfix PRIVATE "${minhook_SOURCE_DIR}/include")
set_target_properties(setupfix PROPERTIES OUTPUT_NAME "dinput8" PREFIX "")

add_executable(frostserver_app src/frostserver.cpp ${FROSTSERVER_EXE_RC})
target_compile_definitions(frostserver_app PRIVATE FROSTSERVER_EXE)
target_link_libraries(frostserver_app PRIVATE ws2_32)
set_target_properties(frostserver_app PROPERTIES OUTPUT_NAME "frostserver")

# --- mxbcoach (MXB Coach lap recorder) ------------------------------------------
# mxbcoach.dlo is a PiBoSo plugin the MXB Coach app installs into <MX Bikes>\plugins\. It
# records the rider's own telemetry to <save path>\mxbcoach\sessions\*.mxbc for the app to
# analyse, and shows the app's live cues in practice. Hooks nothing unless the
# line on the track is on (hud.ini ground=1, or trail=1 with no ground key): then it watches the
# game's GL matrix calls, read-only, to draw it (src/coachline.h). The file rules live in
# src/coachrec.h and the cue rules in src/coachcue.h.
add_library(mxbcoach SHARED src/mxbcoach.cpp src/coachterrain.cpp ${MXBCOACH_DLL_RC})
# dinput8/dxguid: reading the rider's Sit bind on the controller the game reads it from.
# winmm: speaking the cues through waveOut.
target_link_libraries(mxbcoach PRIVATE user32 dinput8 dxguid winmm minhook opengl32)
target_include_directories(mxbcoach PRIVATE "${minhook_SOURCE_DIR}/include")
set_target_properties(mxbcoach PROPERTIES OUTPUT_NAME "mxbcoach" PREFIX "")

# --- animate (live model screens, no MXB App) ----------------------------------
# animate.dlo goes into <MX Bikes>\plugins\: it draws the live screens creators put on their
# models from the game's telemetry (src/animate.cpp, docs/ANIMATE.md).
# Static CRT and MinHook compiled in, like setupfix: one file, no redistributable to install.
add_library(animate SHARED src/animate.cpp src/animate_lottie.cpp src/animate_menu.cpp
    "${imgui_SOURCE_DIR}/imgui.cpp" "${imgui_SOURCE_DIR}/imgui_draw.cpp" "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp" "${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
    "${minhook_SOURCE_DIR}/src/buffer.c" "${minhook_SOURCE_DIR}/src/hook.c"
    "${minhook_SOURCE_DIR}/src/trampoline.c" "${minhook_SOURCE_DIR}/src/hde/hde64.c"
    ${ANIMATE_DLL_RC})
set_property(TARGET animate PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_link_libraries(animate PRIVATE opengl32 ole32 windowscodecs dxguid thorvg user32 gdi32 dwmapi imm32 comdlg32 shell32)
target_include_directories(animate PRIVATE "${minhook_SOURCE_DIR}/include" "${imgui_SOURCE_DIR}")
target_compile_definitions(animate PRIVATE ANIMATE_VERSION="${ANIMATE_VERSION}")
set_target_properties(animate PROPERTIES OUTPUT_NAME "animate" PREFIX "")
target_compile_options(animate PRIVATE /Zc:threadSafeInit-)   # its guards live in a TLS section

# --- mybikeswap (My Bike Swap: a modelswap on your own bike only) -------------
# mybikeswap.dlo goes into <MX Bikes>\plugins\. It finds the swaps in mods\bikes, builds a bike-list entry per
# swap from the game's own bikes.pkz (read with miniz) and hands it to the own rider's gfx builders
# only (src/mybikeswap.cpp). Static CRT and MinHook compiled in: one file, nothing to install.
FetchContent_Declare(
    miniz
    URL      https://github.com/richgel999/miniz/releases/download/3.0.2/miniz-3.0.2.zip
    URL_HASH SHA256=ada38db0b703a56d3dd6d57bf84a9c5d664921d870d8fea4db153979fb5332c5
)
FetchContent_Populate(miniz)
FetchContent_Declare(
    monocypher
    URL      https://monocypher.org/download/monocypher-4.0.2.tar.gz
    URL_HASH SHA256=38d07179738c0c90677dba3ceb7a7b8496bcfea758ba1a53e803fed30ae0879c
)
FetchContent_Populate(monocypher)
set(MONOCYPHER_SRC "${monocypher_SOURCE_DIR}/src/monocypher.c" "${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c")
set(MONOCYPHER_INC "${monocypher_SOURCE_DIR}/src" "${monocypher_SOURCE_DIR}/src/optional")
enable_language(C)   # miniz.c is C (tentative definitions)
frostmod_version_rc(MYBIKESWAP_DLL_RC VFT_DLL "mybikeswap.dlo" "My Bike Swap - your modelswap on your bike only, for MX Bikes")
add_library(mybikeswap SHARED src/mybikeswap.cpp "${miniz_SOURCE_DIR}/miniz.c" ${MONOCYPHER_SRC}
    "${minhook_SOURCE_DIR}/src/buffer.c" "${minhook_SOURCE_DIR}/src/hook.c"
    "${minhook_SOURCE_DIR}/src/trampoline.c" "${minhook_SOURCE_DIR}/src/hde/hde64.c"
    ${MYBIKESWAP_DLL_RC})
set_property(TARGET mybikeswap PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_include_directories(mybikeswap PRIVATE "${minhook_SOURCE_DIR}/include" "${miniz_SOURCE_DIR}" ${MONOCYPHER_INC})
target_compile_definitions(mybikeswap PRIVATE MYBIKESWAP_VERSION="${MYBIKESWAP_VERSION}"
    MINIZ_NO_ARCHIVE_WRITING_APIS MINIZ_NO_ZLIB_COMPATIBLE_NAMES MINIZ_NO_TIME)
set_target_properties(mybikeswap PROPERTIES OUTPUT_NAME "mybikeswap" PREFIX "")

# --- offsets invariants test --------------------------------------------------
# Asserts that each title's offset tables belong to that title (see
# tests/offsets_test.cpp for why). Pure constants - no Win32, no game - so unlike
# every other target here it builds and runs anywhere, which makes it the only
# part of FrostMod that CI can actually execute rather than just compile.
enable_testing()
add_executable(mybikeswap_licence_test tests/mybikeswap_licence_test.cpp ${MONOCYPHER_SRC})
target_include_directories(mybikeswap_licence_test PRIVATE ${MONOCYPHER_INC})
add_test(NAME mybikeswap_licence COMMAND mybikeswap_licence_test)
add_executable(mybikeswap_shadow_test tests/mybikeswap_shadow_test.cpp)
add_test(NAME mybikeswap_shadow COMMAND mybikeswap_shadow_test)
add_executable(offsets_test tests/offsets_test.cpp)
add_test(NAME offsets COMMAND offsets_test)
add_executable(aob_test tests/aob_test.cpp)
add_test(NAME aob COMMAND aob_test)

# --- plugin ABI test -----------------------------------------------------------
# The three titles hand the same callbacks different structs (KRP's track position has no
# crashed flag, its classification header an extra field, its event a different shape).
# Reading one title's payload with another's layout produces plausible garbage rather than
# an error, so the layouts are pinned against PiBoSo's published examples here. Pure
# constants, same as above.
add_executable(pluginsdk_test tests/pluginsdk_test.cpp)
add_test(NAME pluginsdk COMMAND pluginsdk_test)

# FrostMod Fixes' load/overlap decisions are deliberately pure so CI can prove them
# without loading a plugin or touching a game install.
add_executable(fixesguard_test tests/fixesguard_test.cpp)
add_test(NAME fixesguard COMMAND fixesguard_test)

if(WIN32 AND FROSTMOD_FIXES)
    add_executable(fixesexports_test tests/fixesexports_test.cpp)
    add_dependencies(fixesexports_test frostmod_fixes)
    add_test(NAME fixesexports COMMAND fixesexports_test
             "$<TARGET_FILE_DIR:frostmod_fixes>/frostmod_fixes.dlo")
endif()

# A locked copy of animate.dlo is mapped from memory by mxbsecure's plugin, which refuses an image
# with a TLS section or delayed imports.
if(WIN32)
    add_executable(animate_lockable_test tests/animate_lockable_test.cpp)
    add_dependencies(animate_lockable_test animate)
    add_test(NAME animate_lockable COMMAND animate_lockable_test "$<TARGET_FILE:animate>")
    # The Lottie paints' player on ThorVG itself: a broken file is skipped, the next one plays.
    add_executable(animate_lottie_test tests/animate_lottie_test.cpp src/animate_lottie.cpp)
    set_property(TARGET animate_lottie_test PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")   # ThorVG's
    target_link_libraries(animate_lottie_test PRIVATE thorvg)
    add_test(NAME animate_lottie COMMAND animate_lottie_test)
endif()

# --- command channel test ------------------------------------------------------
# The MXB App command channel is read on an event *and* on a poll — the poll being all
# a Linux MXB App, outside the Wine prefix, can reach us through. That makes "is this
# document new?" a rule rather than an obvious fact, and a wrong answer is a reload
# that fires twice or never. src/cmdchannel.h holds those rules apart from Win32 for
# exactly this reason, so they run here too.
add_executable(command_channel_test tests/command_channel_test.cpp)
add_test(NAME command_channel COMMAND command_channel_test)

# --- session block test --------------------------------------------------------
# The block MXB App reads the server name and rider positions out of. Written by a game
# thread that cannot block and read by another process that can be killed mid-read, so
# the seqlock is the whole safety story — and its layout is a wire contract with a Rust
# reader that is compiled separately. src/session.h keeps both apart from Win32 so this
# runs in CI rather than only on a machine with the game on it.
add_executable(session_test tests/session_test.cpp)
add_test(NAME session COMMAND session_test)
add_executable(standalone_test tests/standalone_test.cpp)
add_test(NAME standalone COMMAND standalone_test)
add_executable(sessionlog_test tests/sessionlog_test.cpp)
add_test(NAME sessionlog COMMAND sessionlog_test)

# --- Game SDK feed for MXB App (src/gamefeed.h) --------------------------------
# Raw plugin payloads in a seqlocked block written from two game threads; the layout is a
# wire contract with the app's Rust reader, so the offsets are pinned here.
add_executable(gamefeed_test tests/gamefeed_test.cpp)
find_package(Threads REQUIRED)
target_link_libraries(gamefeed_test PRIVATE Threads::Threads)
add_test(NAME gamefeed COMMAND gamefeed_test)

# --- model lap timer (src/laptimer.h) -------------------------------------------
# Which uploads are the frost_laptimer template, which way up, the lap clock and the face.
add_executable(laptimer_test tests/laptimer_test.cpp)
add_test(NAME laptimer COMMAND laptimer_test)
add_executable(animate_test tests/animate_test.cpp)
add_test(NAME animate COMMAND animate_test)
if(WIN32)
    add_executable(animate_update_test tests/animate_update_test.cpp)
    add_test(NAME animate_update COMMAND animate_update_test)
    # The leader light's glow with the plugin's own shader, on whatever OpenGL is there (skipped without one).
    add_executable(animate_glow_test tests/animate_glow_test.cpp)
    target_link_libraries(animate_glow_test PRIVATE opengl32 gdi32 user32)
    add_test(NAME animate_glow COMMAND animate_glow_test)
    # The built plugin in a stand-in for the game: whose leader light is lit, frame by frame (skipped without OpenGL).
    add_executable(animate_race_test tests/animate_race_test.cpp)
    target_link_libraries(animate_race_test PRIVATE opengl32 gdi32 user32)
    add_dependencies(animate_race_test animate)
    add_test(NAME animate_race COMMAND animate_race_test "$<TARGET_FILE:animate>")
    # My Bike Swap's entries on disk: the plugin's own source on a stand-in for the game's memory.
    add_executable(mybikeswap_files_test tests/mybikeswap_files_test.cpp "${miniz_SOURCE_DIR}/miniz.c" ${MONOCYPHER_SRC}
        "${minhook_SOURCE_DIR}/src/buffer.c" "${minhook_SOURCE_DIR}/src/hook.c"
        "${minhook_SOURCE_DIR}/src/trampoline.c" "${minhook_SOURCE_DIR}/src/hde/hde64.c")
    target_include_directories(mybikeswap_files_test PRIVATE "${minhook_SOURCE_DIR}/include" "${miniz_SOURCE_DIR}" ${MONOCYPHER_INC})
    target_compile_definitions(mybikeswap_files_test PRIVATE MYBIKESWAP_VERSION="${MYBIKESWAP_VERSION}"
        MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
    add_test(NAME mybikeswap_files COMMAND mybikeswap_files_test)
endif()
# The display channels MXB App writes for frost_custom faces (src/displayfeed.h): a wire contract.
add_executable(displayfeed_test tests/displayfeed_test.cpp)
add_test(NAME displayfeed COMMAND displayfeed_test)
add_executable(displayinput_test tests/displayinput_test.cpp)
add_test(NAME displayinput COMMAND displayinput_test)

# --- per-rider bike model sync -------------------------------------------------
# Pure naming, hashing and remap rules shared by disk setup and the render-thread hooks.
add_executable(bikesync_test tests/bikesync_test.cpp)
add_test(NAME bikesync COMMAND bikesync_test)

# --- rider model sync rules (src/ridersync.h) ---------------------------------
add_executable(ridersync_test tests/ridersync_test.cpp)
add_test(NAME ridersync COMMAND ridersync_test)

# --- MXB App rider-look command format (src/riderlooks.h) ----------------------
add_executable(riderlooks_test tests/riderlooks_test.cpp)
add_test(NAME riderlooks COMMAND riderlooks_test)

# --- master list handed to MXB App (src/masterlist.h) -------------------------
# The addresses the game's browser received, so the app finds servers during a session.
add_executable(masterlist_test tests/masterlist_test.cpp)
add_test(NAME masterlist COMMAND masterlist_test)

# --- race mode mod list --------------------------------------------------------
# Which tracks and bikes the game is shown in MXB App's Auto race mode
# (src/racefilter.h). A wrong answer hides a track the race needs, so it runs in CI.
add_executable(racefilter_test tests/racefilter_test.cpp)
add_test(NAME racefilter COMMAND racefilter_test)

# --- bike change: which old vehicle record to free (src/changefree.h) -----------
# Freeing the wrong record takes a live rider out of the game.
add_executable(changefree_test tests/changefree_test.cpp)
add_test(NAME changefree COMMAND changefree_test)

# --- content refresh: which kind, and when it may start (src/refreshgate.h) -------
# Starting a reload under a bike chooser crashed a player's game three times.
add_executable(refreshgate_test tests/refreshgate_test.cpp)
add_test(NAME refreshgate COMMAND refreshgate_test)

# --- the menu key (src/hotkey.h) ------------------------------------------------
# menukey= in frostmod_radar.cfg: the names read and written, and which keys may open the
# menu. A key that cannot be bound back again would strand the player without a menu.
add_executable(hotkey_test tests/hotkey_test.cpp)
add_test(NAME hotkey COMMAND hotkey_test)

# --- the overlay font (src/fontbuild.h) -------------------------------------------
# A GL error the game left pending must not cost the F8 menu its letters for the session.
add_executable(fontbuild_test tests/fontbuild_test.cpp)
add_test(NAME fontbuild COMMAND fontbuild_test)

# --- riding vs paused, and Pip riding along (src/petride.h) ---------------------
add_executable(petride_test tests/petride_test.cpp)
add_test(NAME petride COMMAND petride_test)
add_executable(pip3d_test tests/pip3d_test.cpp)
add_test(NAME pip3d COMMAND pip3d_test)
# The floating screen on any bike (src/floatscreen.h): where it sits and faces, its settings.
add_executable(floatscreen_test tests/floatscreen_test.cpp)
add_test(NAME floatscreen COMMAND floatscreen_test)
add_executable(dyncam_test tests/dyncam_test.cpp)
add_test(NAME dyncam COMMAND dyncam_test)
add_executable(roost_test tests/roost_test.cpp)
add_test(NAME roost COMMAND roost_test)
# --- a stack in the log when the game stops presenting frames (src/hangwatch.h) ---
add_executable(hangwatch_test tests/hangwatch_test.cpp)
add_test(NAME hangwatch COMMAND hangwatch_test)

# What a crash report says - the trail's ring and the report layout, both pure (the
# Win32 half of crashreport.h is behind _WIN32), so this runs anywhere too.
# memdiag=1's accounting (src/memdiag.h): texture sizes per format, live totals across
# respecification and delete, and the log lines. Pure, so it runs anywhere.
add_executable(memdiag_test tests/memdiag_test.cpp)
add_test(NAME memdiag COMMAND memdiag_test)
# texcompress=1's decision (src/texcompress.h): which uploads become DXT, one format per
# mip chain, and sub-image updates undoing a swap. Pure, so it runs anywhere.
add_executable(texcompress_test tests/texcompress_test.cpp)
add_test(NAME texcompress COMMAND texcompress_test)
# nantrap=1 (src/nantrap.h): the MXCSR arithmetic, the cfg keys, the sim-step signature, the
# opcode hint and the report layout. Pure, so it runs anywhere.
add_executable(nantrap_test tests/nantrap_test.cpp)
add_test(NAME nantrap COMMAND nantrap_test)
add_executable(nvthread_test tests/nvthread_test.cpp)
add_test(NAME nvthread COMMAND nvthread_test)
# And the live trap on a real 0/0: it fires, resumes with the stock NaN, restores MXCSR exactly,
# disarms, leaves other threads' faults alone and writes the sidecar. Prints the per-step cost.
if(WIN32)
    # animate.dlo and frostmod.exe --update swapping a new file in over a running one.
    add_executable(selfupdate_test tests/selfupdate_test.cpp)
    add_test(NAME selfupdate COMMAND selfupdate_test)
    # A creator's PNG or GIF, read by the plugin's own source.
    add_executable(animate_picture_test tests/animate_picture_test.cpp src/animate_lottie.cpp src/animate_menu.cpp
        "${imgui_SOURCE_DIR}/imgui.cpp" "${imgui_SOURCE_DIR}/imgui_draw.cpp" "${imgui_SOURCE_DIR}/imgui_tables.cpp"
        "${imgui_SOURCE_DIR}/imgui_widgets.cpp" "${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp"
        "${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
        "${minhook_SOURCE_DIR}/src/buffer.c" "${minhook_SOURCE_DIR}/src/hook.c"
        "${minhook_SOURCE_DIR}/src/trampoline.c" "${minhook_SOURCE_DIR}/src/hde/hde64.c")
    set_property(TARGET animate_picture_test PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
    target_link_libraries(animate_picture_test PRIVATE opengl32 ole32 windowscodecs dxguid thorvg user32 gdi32 dwmapi imm32 comdlg32 shell32)
    target_include_directories(animate_picture_test PRIVATE "${minhook_SOURCE_DIR}/include" "${imgui_SOURCE_DIR}")
    target_compile_definitions(animate_picture_test PRIVATE ANIMATE_VERSION="${ANIMATE_VERSION}")
    add_test(NAME animate_picture COMMAND animate_picture_test)
    add_executable(nantrap_harness tests/nantrap_harness.cpp src/nantrap.cpp src/crashreport.cpp)
    add_test(NAME nantrap_harness COMMAND nantrap_harness)
endif()

# tyrelog (src/tyrelog.h), nantrap=1's tyre ring: the cfg key, the copy out of a bike laid out
# like the game's, the ring, the CSV, the byte checks vs the layout and the "nanRing" key. Pure.
# Prints the per-step sampling cost.
add_executable(tyrelog_test tests/tyrelog_test.cpp)
add_test(NAME tyrelog COMMAND tyrelog_test)

add_executable(crashreport_test tests/crashreport_test.cpp)
add_test(NAME crashreport COMMAND crashreport_test)

# --- coach recorder test -------------------------------------------------------
# The .mxbc file is a wire contract with MXB Coach's Rust reader. src/coachrec.h keeps the
# rules for it apart from Win32, so they run here.
add_executable(coachrec_test tests/coachrec_test.cpp)
add_test(NAME coachrec COMMAND coachrec_test)

# --- coach live cues test ------------------------------------------------------
# The .cue file is a wire contract with MXB Coach's Rust writer; src/coachcue.h holds it and
# the rules for when a cue shows.
add_executable(coachcue_test tests/coachcue_test.cpp)
add_test(NAME coachcue COMMAND coachcue_test)

# --- coach sit/stand test ------------------------------------------------------
# Reading the Sit bind from the rider's profile, turning polls into stance, and the two
# records it adds to the .mxbc file. src/stance.h keeps that apart from Win32.
add_executable(stance_test tests/stance_test.cpp)
add_test(NAME stance COMMAND stance_test)

add_executable(lean_test tests/lean_test.cpp)
add_test(NAME lean COMMAND lean_test)

# The rider's skeleton (src/riderbones.h): the walk over the game's objects, the build check
# that keeps it off on any other build, and the RIDER_SKELETON / RIDER_BONES bytes.
add_executable(riderbones_test tests/riderbones_test.cpp)
add_test(NAME riderbones COMMAND riderbones_test)

# --- rider-visibility patch test -----------------------------------------------
# The displacement arithmetic behind the antifreeze patch. A wrong number there is a wild
# read on every frame inside remote-rider playback, so it is proved rather than trusted.
# Pure constants, so it runs on any host.
add_executable(antifreeze_test tests/antifreeze_test.cpp)
add_test(NAME antifreeze COMMAND antifreeze_test)

# --- Aussie-mode patch test ------------------------------------------------------
# Same shape as antifreeze: one rip-relative load repointed at a cell we own (src/aussie.h).
add_executable(aussie_test tests/aussie_test.cpp)
add_test(NAME aussie COMMAND aussie_test)

# --- tyre fallback patch test --------------------------------------------------
# The guarded span, the three not-found sites in it, and the jump/stub bytes written over
# them (src/tyrefallback.h). Pure, so it runs on any host.
add_executable(tyrefallback_test tests/tyrefallback_test.cpp)
add_test(NAME tyrefallback COMMAND tyrefallback_test)

# --- lookup guard test ----------------------------------------------------------
# The 46 clamped "nothing found" exits, the animation and NULL stubs (src/lookupguard.h); on
# Windows the clamp and animation stubs run on an executable page.
add_executable(lookupguard_test tests/lookupguard_test.cpp)
add_test(NAME lookupguard COMMAND lookupguard_test)

# --- replay seek guard test ---------------------------------------------------
# The seek's bytes and the fields it rewinds (src/replayguard.h); on Windows a seek that reads
# past its buffer answers 1 under the guard, and a fault outside the range is not caught.
add_executable(replayguard_test tests/replayguard_test.cpp)
add_test(NAME replayguard COMMAND replayguard_test)

# --- crash guards test --------------------------------------------------------
# The beta21g crashes that had no guard (src/crashguards.h): the byte windows, the texture chain
# rules, and each stub run register by register on an executable page.
add_executable(crashguards_test tests/crashguards_test.cpp)
add_test(NAME crashguards COMMAND crashguards_test)

# --- out of memory test -------------------------------------------------------
# The game's allocator asking Windows again when it had no memory (src/memwait.h), on a fake heap:
# when it asks again, what a failed realloc leaves, and how long it waits.
add_executable(memwait_test tests/memwait_test.cpp)
add_test(NAME memwait COMMAND memwait_test)

# --- quad-batch map guard test -------------------------------------------------
# The two call sites rewritten, the map/unmap functions they reach, the GL pointers and flags
# those read, and the "is this pointer writable" rule (src/mapguard.h). Pure, so it runs on
# any host.
add_executable(mapguard_test tests/mapguard_test.cpp)
add_test(NAME mapguard COMMAND mapguard_test)

# --- rear-shock NaN guard test -------------------------------------------------
# The call repointed, the curve lookup it reaches, and the stub in front of it
# (src/shockguard.h). On Windows the stub also runs in front of a copy of the game's own
# function bytes against a fake bike: a NaN gets curve[0], a finite x is untouched.
add_executable(shockguard_test tests/shockguard_test.cpp)
add_test(NAME shockguard COMMAND shockguard_test)

# --- session guards test ------------------------------------------------------
# The four end-of-session / ASLR guards (src/sessionguards.h): the bytes each install checks,
# the tables and counts they decode, and the two machine-code stubs. On Windows the stubs also
# run for real: a good list-box line or pointer comes out as the game would make it, a bad one
# takes the skip path and is counted.
add_executable(sessionguards_test tests/sessionguards_test.cpp)
add_test(NAME sessionguards COMMAND sessionguards_test)

# What counts as one caught crash for MXB App, and the line format it reads.
add_executable(protection_test tests/protection_test.cpp)
add_test(NAME protection COMMAND protection_test)

# FrostServer's rejoin fix: the departure code's bytes and the owner rule.
add_executable(serverrejoin_test tests/serverrejoin_test.cpp)
add_test(NAME serverrejoin COMMAND serverrejoin_test)
add_executable(setupguard_test tests/setupguard_test.cpp)
add_test(NAME setupguard COMMAND setupguard_test)

# --- NaN bike reset test ---------------------------------------------------------
# The offsets the per-step check reads and the place-bike call it makes, proved against the
# install's byte checks (src/nanrecover.h). The check runs against a fake bike: every finite
# state passes (random, extreme, and the last calm step of four real crashes), every non-finite
# value in every covered field is caught and named. On Windows the game's own ODE body setters
# run against the fake bike's bodies.
add_executable(nanrecover_test tests/nanrecover_test.cpp)
add_test(NAME nanrecover COMMAND nanrecover_test)
# --- upgraded material shaders test --------------------------------------------
# The hash table, the source rewrite, the config keys and the "does a relink keep the game's
# uniform locations" rule behind shaders=1 (src/shaderup.h). Pure, so it runs on any host.
add_executable(shaderup_test tests/shaderup_test.cpp)
add_test(NAME shaderup COMMAND shaderup_test)

# --- shaderlab (offline, opt-in) -------------------------------------------------
# Compiles and links every game shader, original and upgraded, in a hidden legacy GL context,
# replays the live A/B relink and renders comparison sheets (tools/shaderlab). Needs a GPU and
# the game's exe, so it is not built by default and never runs in CI.
option(FROSTMOD_SHADERLAB "Build tools/shaderlab (needs a GPU to run)" OFF)
if(FROSTMOD_SHADERLAB AND WIN32)
    add_executable(shaderlab tools/shaderlab/shaderlab.cpp)
    target_link_libraries(shaderlab PRIVATE opengl32 gdi32 user32)
endif()

# --- unload teardown test ------------------------------------------------------
# The game FreeLibrary()s the plugin after Shutdown(); nothing may point into it after that.
# Proves src/unload.h's order (threads, hooks, patches, handlers; once), and reads
# src/frostmod.cpp to check every hook, code patch, thread and handler still has a way out.
add_executable(unload_test tests/unload_test.cpp)
target_compile_definitions(unload_test PRIVATE FROSTMOD_SRC="${CMAKE_SOURCE_DIR}/src")
add_test(NAME unload COMMAND unload_test)

# The Game Integration download: every guard in it, and the release that ships it. Reads sources.
add_executable(gi_release_test tests/gi_release_test.cpp)
target_compile_definitions(gi_release_test PRIVATE FROSTMOD_ROOT="${CMAKE_SOURCE_DIR}")
add_test(NAME gi_release COMMAND gi_release_test)

# --- live bike gfx.cfg test ----------------------------------------------------
# The cfg parser, the key -> descriptor offsets, and the instruction bytes each offset was
# read from (src/gfxcfg.h). A wrong offset is a float in the wrong field of a live vehicle on
# every save, so each one is proved. Pure, so it runs on any host.
add_executable(gfxcfg_test tests/gfxcfg_test.cpp)
add_test(NAME gfxcfg COMMAND gfxcfg_test)

# --- world watch test ----------------------------------------------------------
# When a timed-out master login is the half-open session we can clear and when it is an
# outage we must not churn at. Neither state is reproducible on demand - it wants a licensed
# copy and an already-stuck browser - so src/worldwatch.h keeps the deciding out of the
# process and it is proved here. Pure arithmetic, so it runs on any host.
add_executable(worldwatch_test tests/worldwatch_test.cpp)
add_test(NAME worldwatch COMMAND worldwatch_test)

# --- fair send test ------------------------------------------------------------
# The promotion rule FrostServer runs on the game's own candidate list. Getting it wrong
# does not crash anything, it just sends the wrong riders, so the ordering is proved here.
# Pure logic, so it runs on any host.
add_executable(fairsend_test tests/fairsend_test.cpp)
add_test(NAME fairsend COMMAND fairsend_test)

# FrostServer's rider check: mxbserver's rider_check.rs rule, and the CLIENT_DATA bytes it reads.
add_executable(ridercheck_test tests/ridercheck_test.cpp)
add_test(NAME ridercheck COMMAND ridercheck_test)
add_executable(inputguards_test tests/inputguards_test.cpp)
add_test(NAME inputguards COMMAND inputguards_test)

# servermsg.h is spoken by BOTH halves - FrostServer publishes the feed and FrostMod parses
# it - in two processes that never compile together, so the round trip is proved here.
add_executable(servermsg_test tests/servermsg_test.cpp)
add_test(NAME servermsg COMMAND servermsg_test)

# --- FrostServer HTTP front and announce token (security report A10, A13) -------
# httpmux.h serves every connection from one select() set with a deadline each, so an idle
# client cannot freeze the API or the schedule; the test drives it over loopback sockets.
# announceauth.h is the token's minimum length, constant-time compare and per-address backoff.
if(WIN32)
    add_executable(httpmux_test tests/httpmux_test.cpp)
    target_link_libraries(httpmux_test PRIVATE ws2_32)
    add_test(NAME httpmux COMMAND httpmux_test)
endif()
add_executable(announceauth_test tests/announceauth_test.cpp)
add_test(NAME announceauth COMMAND announceauth_test)
# serverconfig.h: an admin's frostserver.yaml is rewritten only when it names an older version.
add_executable(serverconfig_test tests/serverconfig_test.cpp)
add_test(NAME serverconfig COMMAND serverconfig_test)

# --- frostmod.exe --update trust (security report A13) ----------------------------
# https on GitHub's release hosts only, and a Creste LLC Authenticode signature before the swap.
if(WIN32)
    add_executable(updatetrust_test tests/updatetrust_test.cpp)
    target_link_libraries(updatetrust_test PRIVATE wintrust crypt32)
    add_test(NAME updatetrust COMMAND updatetrust_test)
endif()

# --- coach other riders test ---------------------------------------------------
# Who else is in the event, where their bikes are and their lap times, as the recorder
# writes them. src/others.h keeps that apart from Win32.
add_executable(others_test tests/others_test.cpp)
add_test(NAME others COMMAND others_test)

# --- coach spoken cues test ----------------------------------------------------
# voice.ini, which clip a cue speaks, when one may cut off another, the volume, and the
# committed clips the DLL embeds. src/coachvoice.h keeps that apart from Win32.
add_executable(coachvoice_test tests/coachvoice_test.cpp)
target_compile_definitions(coachvoice_test PRIVATE COACHVOICE_CLIP_DIR="${CMAKE_SOURCE_DIR}/src/voice")
add_test(NAME coachvoice COMMAND coachvoice_test)
# And that the built plugin carries every clip where it looks for them.
if(WIN32)
    add_executable(coachvoice_res_test tests/coachvoice_res_test.cpp)
    add_dependencies(coachvoice_res_test mxbcoach)
    add_test(NAME coachvoice_res COMMAND coachvoice_res_test "$<TARGET_FILE:mxbcoach>")
endif()

# --- coach plugin exports test -------------------------------------------------
# That the game can actually find every callback it looks for. A missing or mangled export is
# silent - the game calls what it finds and says nothing about the rest - and for Draw/DrawInit
# there is no other symptom, since a callback that is never called cannot log that it wasn't.
if(WIN32)
    add_executable(coachexports_test tests/coachexports_test.cpp)
    add_dependencies(coachexports_test mxbcoach)
    add_test(NAME coachexports COMMAND coachexports_test "$<TARGET_FILE:mxbcoach>")
endif()

# --- coach diagnostic log test -------------------------------------------------
# The log is what a rider sends us when the HUD or the voice does not work, so what each line
# SAYS is the thing that has to hold: a line that still reads plausibly but no longer records
# which way a decision went would cost us the one report we get. src/coachlog.h keeps the
# wording apart from Win32 so it is pinned here.
add_executable(coachlog_test tests/coachlog_test.cpp)
add_test(NAME coachlog COMMAND coachlog_test)

# --- trainer record test ---------------------------------------------------------
# The biggest crash in the game comes from two fields a saver never writes, and the guard that
# corrects them decides what counts as a name. Get that judgement wrong in either direction and
# you either leave the crash in place or blank a rider's real settings, so it is pinned here
# rather than only reasoned about. src/trainer.h keeps it apart from Win32.
add_executable(trainer_test tests/trainer_test.cpp)
add_test(NAME trainer COMMAND trainer_test)

# --- coach in-game HUD test ----------------------------------------------------
# The .hud file is a wire contract with MXB Coach's Rust writer; src/coachhud.h holds it, hud.ini,
# the gap to Coach's lap, the track map and where every part goes on screen.
add_executable(coachhud_test tests/coachhud_test.cpp)
add_test(NAME coachhud COMMAND coachhud_test)
# Cut markers: which centreline marker a cut is on, the live watch, the game's penalty.
add_executable(coachcuts_test tests/coachcuts_test.cpp)
add_test(NAME coachcuts COMMAND coachcuts_test)
# Whether MXB Coach is open: the recorder clears what it draws once Coach is closed or gone.
add_executable(coachlink_test tests/coachlink_test.cpp)
add_test(NAME coachlink COMMAND coachlink_test)
# The ground line: camera capture, projection, height and the ribbon, against known camera poses
# and Coach's real 755 Compound sheet (tests/data).
add_executable(coachline_test tests/coachline_test.cpp)
target_compile_definitions(coachline_test PRIVATE COACHLINE_DATA="${CMAKE_SOURCE_DIR}/tests/data")
add_test(NAME coachline COMMAND coachline_test)
# Jump calls on the ground line: rhythm sections counted on synthetic terrain (single, double,
# triple, quad, on and off a table, rolled), the bars and labels they draw, and the AIRH chunk.
add_executable(coachjump_test tests/coachjump_test.cpp)
add_test(NAME coachjump COMMAND coachjump_test)
# The offline previews of the calls on a real sheet (not a test): built so it can't rot.
add_executable(coachjump_preview tests/coachjump_preview.cpp)
# Pace hints over the ground line: too fast / too slow against Coach's lap, the braking-distance
# model, jump lips, and the hysteresis that keeps them from flickering on noisy speed.
add_executable(coachpace_test tests/coachpace_test.cpp)
add_test(NAME coachpace COMMAND coachpace_test)
# Gear hints over the ground line: the sheet's GEAR chunk, Coach's shifts, up/down detection and the
# target gear, the hysteresis, the glyph on the line and the badge beside the cue box.
add_executable(coachgear_test tests/coachgear_test.cpp)
add_test(NAME coachgear COMMAND coachgear_test)
# The game's own ground under the line (src/coachterrain.h): the signatures and the slot decode
# on synthetic code bytes, the heightfield header, the sampling plan, and the grid made a slice
# at a time from a fake height query - answers, misses, a fault. Pure C++; nothing of the game.
add_executable(coachterrain_test tests/coachterrain_test.cpp)
add_test(NAME coachterrain COMMAND coachterrain_test)
# What the plugin costs the frame (src/coachperf.h): the frame-time histogram and its percentiles,
# the per-hook counters, the frames-over-50-ms ring, the gate that makes the GL hooks passthroughs
# outside the world pass of a riding frame, the bounded camera search and hud.ini's safe_mode.
add_executable(coachperf_test tests/coachperf_test.cpp)
add_test(NAME coachperf COMMAND coachperf_test)
# The GL matrix hooks' cost per frame, 0.49.0 against now, under a synthetic 20k-primitive HUD (not
# a test: timings are the machine's; run it and read the table).
if(WIN32)
    add_executable(glhook_bench tests/glhook_bench.cpp)
    # How long the game waits in RunTelemetry, against a built .dlo (not a test either).
    add_executable(telemetry_bench tests/telemetry_bench.cpp)
endif()


# put the exe and dll next to each other so frostmod.exe finds frostmod.dll by
# default. frostmod.exe + frostmod.dll coexist fine (different extensions).
set_target_properties(frostmod frostmod_app frostserver frostserver_app mxbcoach setupfix animate mybikeswap PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
if(FROSTMOD_FIXES)
    set_target_properties(frostmod_fixes PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()

# --- optional Authenticode signing (AV false-positive hardening) --------------
# Unsigned binaries are the single biggest AV-ML red flag; a signed binary that
# accrues reputation is the strongest benign signal. This is OFF by default and
# needs a certificate you supply. With an OV/PFX cert:
#   cmake -B build -A x64 -DFROSTMOD_SIGN=ON \
#         -DFROSTMOD_SIGN_PFX="C:/keys/frostmod.pfx" -DFROSTMOD_SIGN_PASSWORD="****"
# With an EV cert on a hardware token, leave PFX empty and pass the thumbprint:
#   -DFROSTMOD_SIGN=ON -DFROSTMOD_SIGN_SHA1=<cert-thumbprint>
# Each output binary is then signed + RFC3161-timestamped as a post-build step.
option(FROSTMOD_SIGN "Authenticode-sign the output binaries after build" OFF)
set(FROSTMOD_SIGNTOOL "signtool" CACHE STRING "signtool.exe (name on PATH or full path)")
set(FROSTMOD_SIGN_PFX "" CACHE FILEPATH "Path to code-signing .pfx (OV/PFX cert)")
set(FROSTMOD_SIGN_PASSWORD "" CACHE STRING "Password for FROSTMOD_SIGN_PFX")
set(FROSTMOD_SIGN_SHA1 "" CACHE STRING "Cert SHA1 thumbprint (EV/token cert; alternative to PFX)")
set(FROSTMOD_SIGN_TIMESTAMP_URL "http://timestamp.digicert.com" CACHE STRING "RFC3161 timestamp URL")

if(FROSTMOD_SIGN)
    if(FROSTMOD_SIGN_PFX)
        set(_frostmod_sign_id /f "${FROSTMOD_SIGN_PFX}")
        if(FROSTMOD_SIGN_PASSWORD)
            list(APPEND _frostmod_sign_id /p "${FROSTMOD_SIGN_PASSWORD}")
        endif()
    elseif(FROSTMOD_SIGN_SHA1)
        set(_frostmod_sign_id /sha1 "${FROSTMOD_SIGN_SHA1}")
    else()
        message(FATAL_ERROR "FROSTMOD_SIGN=ON but neither FROSTMOD_SIGN_PFX nor FROSTMOD_SIGN_SHA1 is set.")
    endif()
    set(_frostmod_sign_targets frostmod frostmod_app frostserver frostserver_app mxbcoach setupfix)
    if(FROSTMOD_FIXES)
        list(APPEND _frostmod_sign_targets frostmod_fixes)
    endif()
    foreach(_frostmod_target IN LISTS _frostmod_sign_targets)
        add_custom_command(TARGET ${_frostmod_target} POST_BUILD
            COMMAND "${FROSTMOD_SIGNTOOL}" sign /fd SHA256 ${_frostmod_sign_id}
                    /tr "${FROSTMOD_SIGN_TIMESTAMP_URL}" /td SHA256
                    "$<TARGET_FILE:${_frostmod_target}>"
            VERBATIM
            COMMENT "Authenticode-signing $<TARGET_FILE:${_frostmod_target}>")
    endforeach()
endif()

# --- frostmod.dlo (PiBoSo plugin artifact) ------------------------------------
# MX Bikes auto-loads plugins named *.dlo from its plugins\ folder, so plugin mode
# needs a frostmod.dlo. It is a byte-for-byte copy of frostmod.dll (identical PE, so
# any Authenticode signature carries over verbatim): injected mode loads the .dll,
# plugin mode the .dlo. This runs LAST so it copies the FINAL binary - after the
# signing step above when FROSTMOD_SIGN=ON, so the .dlo is signed too.
add_custom_command(TARGET frostmod POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:frostmod>" "$<TARGET_FILE_DIR:frostmod>/frostmod.dlo"
    VERBATIM
    COMMENT "Copying frostmod.dll -> frostmod.dlo (PiBoSo plugin)")
# gi.dlo: the same bytes again, under the name that runs the game integration on its own
# (src/standalone.h). This is what the mxb-mods download ships; MXB App keeps frostmod.dlo.
add_custom_command(TARGET frostmod POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:frostmod>" "$<TARGET_FILE_DIR:frostmod>/gi.dlo"
    VERBATIM
    COMMENT "Copying frostmod.dll -> gi.dlo (standalone game integration)")

if(FROSTMOD_FIXES)
    add_custom_command(TARGET frostmod_fixes POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:frostmod_fixes>"
                "$<TARGET_FILE_DIR:frostmod_fixes>/frostmod_fixes.dlo"
        VERBATIM
        COMMENT "Copying frostmod_fixes.dll -> frostmod_fixes.dlo (PiBoSo plugin)")
endif()

# frostserver.dlo - the server-side plugin artifact (byte-for-byte copy of the
# frostserver.dll, same as frostmod.dlo). Runs LAST so it inherits any signature.
add_custom_command(TARGET frostserver POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:frostserver>" "$<TARGET_FILE_DIR:frostserver>/frostserver.dlo"
    VERBATIM
    COMMENT "Copying frostserver.dll -> frostserver.dlo (PiBoSo server plugin)")

# mxbcoach.dlo - same again for the coach recorder. Runs LAST so it inherits any signature.
add_custom_command(TARGET mxbcoach POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:mxbcoach>" "$<TARGET_FILE_DIR:mxbcoach>/mxbcoach.dlo"
    VERBATIM
    COMMENT "Copying mxbcoach.dll -> mxbcoach.dlo (MXB Coach recorder plugin)")

add_custom_command(TARGET animate POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:animate>" "$<TARGET_FILE_DIR:animate>/animate.dlo"
    VERBATIM
    COMMENT "Copying animate.dll -> animate.dlo (PiBoSo plugin)")

add_custom_command(TARGET mybikeswap POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:mybikeswap>" "$<TARGET_FILE_DIR:mybikeswap>/mybikeswap.dlo"
    VERBATIM
    COMMENT "Copying mybikeswap.dll -> mybikeswap.dlo (PiBoSo plugin)")
