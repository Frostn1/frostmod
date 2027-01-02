// ============================================================================
//  FrostMod - on-demand mods-folder reloader for MX Bikes.
//
//  MX Bikes scans its content folders once at startup; .pkz files added later
//  are ignored until a restart. FrostMod re-triggers the game's own content
//  scan (in-game F8 menu, or 'R' in frostmod.exe) so new tracks/skins/bikes
//  register live, with no loading screen.
//
//  The reload replays the content-load section of the game's boot routine one
//  step per frame on the render thread (see kReloadSteps / AdvanceReload), so
//  the VFS is never mutated while the game reads it and the overlay can show a
//  progress bar. See README + offsets.h for the RE details.
// ============================================================================

#include <winsock2.h>   // must precede <windows.h> so it doesn't pull in winsock1
#include <ws2tcpip.h>   // addrinfo (master-capture: --capture-master)
#include <windows.h>
#include <sddl.h>       // the blocks' descriptor (UserOnly)
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <string>
#include <deque>
#include <vector>
#include <chrono>
#include <functional>
#include <mutex>
#include <atomic>
#include <set>
#include <map>        // command files -> what we last acted on (see the command channel)
#include <cstring>
#include <climits>
#include <algorithm>
#include <intrin.h>   // _ReturnAddress
#include <cmath>      // radar/ESP geometry (sinf/cosf/sqrtf/atan2f)
#include <ctime>      // _time64: protection log timestamps
#include <GL/gl.h>    // immediate-mode GL overlay
#include <winhttp.h>  // the announcement feed (the launcher already uses WinHTTP)
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>   // the game's keyboard, held back while the screen is used
#include <imgui.h>    // the F8 menu (third_party/imgui, as in Spectra's fxmenu.dlo)
#include <backends/imgui_impl_opengl3.h>
#include <backends/imgui_impl_win32.h>
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// The Windows SDK ships an OpenGL 1.1 gl.h, so GL 2.0+ tokens aren't declared and
// glext.h isn't available. We only need this one as a glGetString() key (the
// [esp/diag] line that tells us fixed-function vs core-profile), so define the
// value rather than take on a new header dependency.
#ifndef GL_SHADING_LANGUAGE_VERSION
#define GL_SHADING_LANGUAGE_VERSION 0x8B8C
#endif

#include "MinHook.h"
#include "offsets.h"
#include "antifreeze.h"
#include "aussie.h"     // aussiemode=1: other riders' collision bodies on the Beta 20 spring
#include "servermsg.h" // rider-visibility patch: the numbers and the arithmetic
#include "trainer.h"
#include "pluginsdk.h"  // per-title callback payload layouts
#include "masterlist.h"
#include "serverfilter.h"
#include "session.h"
#include "standalone.h" // gi.dlo: the game integration on its own, without MXB App
#include "sessionlog.h"
#include "gamefeed.h"  // the Game SDK feed MXB App reads (raw plugin payloads)
#include "changefree.h" // bike change: free the old own-vehicle record
#include "lookrefresh.h" // a changed outfit: the game's own profile reader, and when it may run
#include "refreshgate.h" // content refresh kinds, and the pages a refresh waits out
#include "racefilter.h" // race mode: which tracks/bikes the mods scan shows
#include <io.h>         // _finddata64i32_t (the race filter's find hooks)
#include <memory>
#include "crashreport.h"
#include "protection.h"  // what the guards caught, for MXB App (frostmod-protection.jsonl)
#include "worldwatch.h" // when a timed-out master login is the wedge, and when it is an outage
#include "memdiag.h"    // memdiag=1: where the game's RAM goes (GL uploads vs the process)
#include "texcompress.h" // texcompress=1: which texture uploads are stored as DXT
#include "laptimer.h"
#include "displayfeed.h"  // the display channels MXB App writes for frost_custom faces    // the lap time drawn onto a model part textured with the frost_laptimer template
#include "gfxcfg.h"     // live bike gfx.cfg: the keys, their descriptor offsets, the parser
#include "bikesync.h"   // per-rider visual bike models: pure ids, markers and remap rules
#include "nantrap.h"     // nantrap=1: where the first physics NaN is made (diagnostic, off by default)
#include "nvthread.h"    // per-exe NVIDIA threaded OpenGL optimization, applied off the game thread
#include "tyrelog.h"     // nantrap=1: the last ~2 s of tyre state, dumped when the NaN shows up
#include "tyrefallback.h" // a bike naming a tyre that isn't loaded: first loaded tyre, no crash
#include "mapguard.h"     // the quad batch's glMapBuffer: a bad pointer gets our scratch, not a write
#include "shockguard.h"   // the rear shock's curve lookup: a NaN gets curve[0], not a read 8 GB off
#include "sessionguards.h" // four end-of-session / ASLR crashes, each sent down the game's own empty path
#include "nanrecover.h"   // a bike whose physics state goes NaN is put back with the game's own reset
#include "guards.h"      // shared crash-guard installers, hooks, state and periodic logs
#include "hookutil.h"    // shared hook/scanner primitives used by both plugins
#include "unload.h"       // Shutdown/unload: threads, hooks, patches, handlers - in that order
#include "fontbuild.h"    // the overlay font: clear the GL error the game left, retry a failed build
#include "hotkey.h"       // menukey=: the key that opens the FrostMod menu (F8 by default)
#include "ridersync.h"    // content-addressed rider, helmet and boots model sync
#include "shaderup.h"     // shaders=1: upgraded material shading in the game's own GLSL (off by default)
#include "shaderswitch.h" // shaders=1: the live A/B relink that keeps the game's uniform locations
#include <intrin.h>     // _ReturnAddress (texcompress: uploads from the game only)
#include <psapi.h>      // GetProcessMemoryInfo (memdiag)

// The block MXB App reads. Null until Init maps it; every writer checks.
static frostmod::session::Block* g_sessionBlock = nullptr;
// The mapping handle, held for the life of the process and deliberately never closed:
// closing it would unmap the block out from under a reader still polling it, and the
// process exiting is the only moment this should ever go away.
static void* g_sessionMapping = nullptr;

// Whether this copy is the plugin whose only job is to name the session.
//
// True when the module was loaded under `frostmod_session.dlo` — the copy MXB App puts in
// the game's plugins folder because the callbacks that carry the server name are only ever
// delivered to a plugin, never to the injected dll. See `session.h`.
//
// Everything this mode does is: answer the plugin handshake, copy four strings out of two
// callbacks, and publish them. It installs no hooks, starts no threads, draws nothing and
// reads no offsets — so it cannot fight the injected copy for them, and there is nothing in
// it that could take the game down with it.
static bool g_sessionOnly = false;

// Decide the mode from our own module name, at load, before anything else runs.
static bool ModuleIsSessionPlugin(HMODULE self) {
    char path[MAX_PATH] = {0};
    if (!self || !GetModuleFileNameA(self, path, sizeof(path))) return false;
    const char* name = strrchr(path, '\\');
    name = name ? name + 1 : path;
    return _stricmp(name, frostmod::session::kSessionPluginFileName) == 0;
}

// gi.dlo with no MXB App beside it (standalone.h). Its files are plugins\gi\ and plugins\gi.ini,
// and nothing only the app reads is written: no session block, Game SDK feed, command files,
// master list or protection log.
static bool g_standalone = false;
static bool g_besideApp = false;   // gi.dlo beside MXB App's frostmod.dlo: the app's copy runs

namespace { void Log(const char* fmt, ...); }

// The descriptor every block below is created with: this Windows user only, and nothing below
// medium integrity (a sandboxed browser tab, say), which Windows' default would still let read.
// A block that already exists keeps the descriptor it was made with.
static SECURITY_ATTRIBUTES* UserOnly() {
    static SECURITY_ATTRIBUTES* sa = []() -> SECURITY_ATTRIBUTES* {
        static SECURITY_ATTRIBUTES out{sizeof(out)};
        HANDLE tok = nullptr;
        BYTE buf[256];
        DWORD len = 0;
        char* sid = nullptr;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
            if (GetTokenInformation(tok, TokenUser, buf, sizeof(buf), &len))
                ConvertSidToStringSidA(((TOKEN_USER*)buf)->User.Sid, &sid);
            CloseHandle(tok);
        }
        const std::string sddl = std::string("D:P(A;;GA;;;") + (sid ? sid : "") + ")S:(ML;;NWNR;;;ME)";
        const bool ok = sid && ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl.c_str(), SDDL_REVISION_1,
                                                                                    &out.lpSecurityDescriptor, nullptr);
        if (sid) LocalFree(sid);
        // Wine may not parse the label: the blocks still work then, with the default descriptor
        if (!ok) Log("[session] no per-user descriptor (error %lu): the blocks get Windows' default", GetLastError());
        return ok ? &out : nullptr;
    }();
    return sa;
}

// Create the mapping MXB App reads the session out of.
//
// Created rather than opened: the app may not be running yet, may be restarted, and on
// Linux lives outside this Wine prefix entirely. Whoever is here first makes it, and a
// reader that arrives later finds it already there.
static bool SessionInit() {
    HANDLE h = CreateFileMappingA(INVALID_HANDLE_VALUE, UserOnly(), PAGE_READWRITE, 0,
                                  (DWORD)sizeof(frostmod::session::Block),
                                  g_sessionOnly ? frostmod::session::kPluginMappingName
                                                : frostmod::session::kMappingName);
    if (!h) return false;
    void* view = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(frostmod::session::Block));
    if (!view) { CloseHandle(h); return false; }
    // A mapping we just created is already zeroed; one we attached to belongs to a previous
    // load of this dll and holds a session that has ended.
    std::memset(view, 0, sizeof(frostmod::session::Block));
    g_sessionMapping = h;
    g_sessionBlock = (frostmod::session::Block*)view;
    g_sessionBlock->version = frostmod::session::kVersion;
    g_sessionBlock->raceNum = -1;
    return true;
}

// The Game SDK feed (gamefeed.h): every plugin callback's payload, copied into a block MXB App
// reads. Only a copy the game loaded as a plugin is fed (the injected copy is never called).
static frostmod::gamefeed::Writer g_feed;

// Created rather than opened, for the same reasons as SessionInit. Held for the life of the
// process: a reader may still be polling it.
static bool FeedInit(const GameOffsets* g) {
    if (g_feed.attached()) return true;
    HANDLE h = CreateFileMappingA(INVALID_HANDLE_VALUE, UserOnly(), PAGE_READWRITE, 0,
                                  (DWORD)sizeof(frostmod::gamefeed::Block),
                                  frostmod::gamefeed::kMappingName);
    if (!h) return false;
    void* view = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(frostmod::gamefeed::Block));
    if (!view) { CloseHandle(h); return false; }
    const uint32_t game = g == &GAME_KRP ? 3 : g == &GAME_GPB ? 2 : 1;
    g_feed.Attach((frostmod::gamefeed::Block*)view, game, (uint32_t)g->plugin_data_version);
    // The track's centreline beside it; the feed works without it.
    HANDLE th = CreateFileMappingA(INVALID_HANDLE_VALUE, UserOnly(), PAGE_READWRITE, 0,
                                   (DWORD)sizeof(frostmod::gamefeed::TrackBlock),
                                   frostmod::gamefeed::kTrackMappingName);
    if (void* tv = th ? MapViewOfFile(th, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(frostmod::gamefeed::TrackBlock)) : nullptr)
        g_feed.AttachTrack((frostmod::gamefeed::TrackBlock*)tv);
    else if (th)
        CloseHandle(th);
    return true;
}

// Forget the session, keeping the block. Called when the event closes, so a rider back in
// the menus does not leave the app talking to a room they have left.
static void SessionClear() {
    auto* block = g_sessionBlock;
    if (!block) return;
    frostmod::session::BeginWrite(*block);
    frostmod::session::SetField(block->serverName, "");
    frostmod::session::SetField(block->trackId, "");
    frostmod::session::SetField(block->riderName, "");
    block->raceNum = -1;
    block->riderCount = 0;
    frostmod::session::EndWrite(*block);
}
#include "cmdchannel.h" // MXB App command files: which one is new, and what it says
#include "version.h"    // FROSTMOD_VERSION
#include "petride.h"    // riding vs paused (the panel waits for Esc) + Pip riding along
#include "pip3d.h"      // Pip on the bike itself, in 3D (PIP3D section)
#include "floatscreen.h"  // a video screen floating on any bike (PIP3D section draws it)
#include "displayinput.h" // the mouse and keys on that screen, to MXB App
#include "coachline.h"  // the game's camera from its GL matrices (MXB Coach's, shared)
#include "dyncam.h"     // camon=1: the dynamic first-person camera (F8 > C, MXB App's Camera section)
#include "roost.h"
#include <Xinput.h>     // XINPUT_STATE (the camera's right-stick look; xinput is loaded at run time)
#include "hangwatch.h"  // a stack in the log when the game stops presenting frames
#include <tlhelp32.h>   // the hang report walks the game's threads

using hookutil::AllocNear;
using hookutil::GetExecRange;
using hookutil::InstallHook;
using hookutil::MatchAt;
using hookutil::PatternScan;
using hookutil::SafeReadBytes;
using hookutil::SafeReadInt;
using hookutil::SafeCopyStr;
using hookutil::Code;
using hookutil::CodeMatches;
using hookutil::WaitForScanner;

// ---------------------------------------------------------------------------
// logging -> <dll folder>\frostmod.log (+ OutputDebugString). Next to the dll,
// not %TEMP%, so the exe and injected dll agree on the file even when a
// Steam-launched game has a different %TEMP%. Falls back to %TEMP% if read-only.
// ---------------------------------------------------------------------------
namespace {

std::mutex g_logMutex;
char g_logPath[MAX_PATH] = {0};

// lifecycle: FrostMod loads two ways - injected (frostmod.exe) or as a PiBoSo
// plugin the game loads itself from its plugins folder. Either way we run Init
// exactly once (guarded), then install the same hooks.
std::atomic<bool> g_initStarted{false};
HMODULE g_selfModule = nullptr;
HANDLE  g_initThread = nullptr;       // joined (bounded) at Shutdown
// Set first thing at Shutdown: from then on no hook goes in, so an Init still running or a
// lazy first-frame install cannot put one back after the teardown took them all out.
std::atomic<bool> g_unloading{false};
char    g_savePath[MAX_PATH] = {0};   // PiBoSo Startup() save/data path (plugin mode)
char    g_modsPath[MAX_PATH] = {0};   // mods folder (from frostmod_mods.txt the launcher writes)
char    g_inactivePath[MAX_PATH] = {0}; // <MX Bikes>\FrostMod Inactive Tracks (deactivated .pkz store)
static std::atomic<bool> g_rsOn{false};
static std::mutex g_riderLooksMutex;
static std::vector<frostmod::RiderLook> g_riderLooks;
void RiderLooksSet(std::vector<frostmod::RiderLook> looks);

// frostmod.dir: where FrostMod's files live when the dll does not sit with them. As a
// plugin, FrostMod is <game>\plugins\frostmod.dlo, but its log, settings, flags, command
// file and crash reports belong in MXB App's FrostMod folder - the one the app writes
// frostmod_mods.txt into and sweeps for "Send logs". So MXB App writes that folder's path
// into frostmod.dir beside the .dlo (UTF-8, one line), the way mxbsecure.dir points
// mxbsecure at its folder. No file, an unreadable one, or a folder that does not exist:
// the dll's own folder, as before. Every FrostMod path derives from g_logPath's folder, so
// this one decision moves all of them.
static char g_baseNote[MAX_PATH + 64] = {0};   // logged once the log exists
static bool ReadBasePointer(const char* dllDir, char (&out)[MAX_PATH]) {
    out[0] = 0;
    char ptr[MAX_PATH];
    strcpy_s(ptr, dllDir);
    strcat_s(ptr, "frostmod.dir");
    FILE* f = nullptr;
    if (fopen_s(&f, ptr, "rb") != 0 || !f) return false;
    char buf[MAX_PATH * 3] = {0};
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    char* s = buf;
    if ((unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s += 3;
    if (char* e = strpbrk(s, "\r\n")) *e = 0;
    while (*s == ' ' || *s == '\t') ++s;
    size_t len = strlen(s);
    while (len && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\\' || s[len - 1] == '/'))
        s[--len] = 0;
    if (!len) return false;
    // UTF-8 on disk; FrostMod's paths are ANSI. A folder the code page cannot spell is refused
    // rather than opened under a best-fit name that is some other folder.
    wchar_t w[MAX_PATH];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, MAX_PATH)) return false;
    // With the UTF-8 system code page the no-best-fit flag and the default-char probe are
    // invalid - and not needed: UTF-8 spells every folder.
    char a[MAX_PATH];
    const bool acpUtf8 = GetACP() == CP_UTF8;
    BOOL lossy = FALSE;
    if (!WideCharToMultiByte(CP_ACP, acpUtf8 ? 0 : WC_NO_BEST_FIT_CHARS, w, -1, a, MAX_PATH,
                             nullptr, acpUtf8 ? nullptr : &lossy) || lossy) {
        sprintf_s(g_baseNote, "[init] frostmod.dir names a folder this code page cannot spell - using the dll's folder");
        return false;
    }
    // Room for "\" and the longest file FrostMod keeps there (frostmod_unsafe_reload.flag,
    // frostmod_serverfilter.yaml, ...): a path that fits now but not with a name on it would
    // overflow the first strcat_s - in DllMain, which takes the game down.
    if (strlen(a) + 1 + 48 >= MAX_PATH) {
        sprintf_s(g_baseNote, "[init] frostmod.dir names a folder too long for FrostMod's files - using the dll's folder");
        return false;
    }
    const DWORD attr = GetFileAttributesA(a);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        sprintf_s(g_baseNote, "[init] frostmod.dir names a folder that does not exist - using the dll's folder");
        return false;
    }
    strcpy_s(out, a);
    strcat_s(out, "\\");
    return true;
}

// Open a log for append, sharing it with every other reader and writer.
//
// fopen_s opens a file for writing with NO sharing, so while anything else had the log open -
// our own Log() writing a line on the Init thread, MXB App reading it for "Send logs", an
// editor - the open failed. That is how a player's log stopped after its load banner: the
// game's Startup() re-resolved the path at the very moment the Init thread was writing that
// banner, the probe open hit our own handle, and FrostMod moved itself to %TEMP% - log,
// filter rules, filter flag, command file, everything. Brief retries cover an open that
// lands mid-write.
static FILE* OpenLogShared(const char* path) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (FILE* f = _fsopen(path, "a", _SH_DENYNO)) return f;
        if (errno != EACCES) break;   // a sharing clash; anything else will not clear by waiting
        Sleep(2);
    }
    return nullptr;
}

// Set once g_logPath is FrostMod's own folder (not the %TEMP% fallback). From then on the
// path never moves: every file FrostMod keeps is found next to the log.
static bool g_logPathSettled = false;
// Why the log is in %TEMP%, if it is. Logged by Init and Startup, so the fallback is never silent.
static char g_logNote[MAX_PATH * 2 + 128] = {0};

// Resolve the log path from the dll's own module handle (its folder is the same folder as
// frostmod.exe) or the folder frostmod.dir names. Called from DllMain before anything else
// logs, and again from Startup(); a path already settled is kept as it is.
void InitLogPath(HMODULE self) {
    // Under the log mutex: Log() reads g_logPath on other threads while this writes it.
    std::lock_guard<std::mutex> lk(g_logMutex);
    if (g_logPathSettled) return;
    char p[MAX_PATH];
    if (self && GetModuleFileNameA(self, p, sizeof(p))) {
        if (char* slash = strrchr(p, '\\')) *(slash + 1) = 0;
        // The session-only copy keeps its own log beside it; the pointer is the full copy's.
        char based[MAX_PATH];
        if (!g_sessionOnly && ReadBasePointer(p, based)) {
            sprintf_s(g_baseNote, "[init] frostmod.dir: FrostMod's files are in %s", based);
            strcpy_s(p, based);
        } else if (g_standalone) {
            // One folder of ours in plugins, as Animate keeps plugins\animate\.
            strcat_s(p, frostmod::standalone::kFolderName);
            CreateDirectoryA(p, nullptr);
            strcat_s(p, "\\");
        }
        char cand[MAX_PATH];
        strcpy_s(cand, p);
        // Its own file: the session plugin's folder is the game's `plugins`, which is also
        // where a hand-installed `frostmod.dlo` logs, and two of us appending to one file
        // makes both halves harder to read at the moment someone needs them.
        strcat_s(cand, g_sessionOnly ? "frostmod_session.log"
                       : g_standalone ? frostmod::standalone::kLogFileName : "frostmod.log");
        if (FILE* f = OpenLogShared(cand)) {
            fclose(f);
            if (g_logPath[0] && _stricmp(g_logPath, cand) != 0)
                sprintf_s(g_logNote, "[init] log: %s is writable again - logging there (earlier lines went to %s)",
                          cand, g_logPath);
            else
                g_logNote[0] = 0;
            strcpy_s(g_logPath, cand);
            g_logPathSettled = true;
            return;
        }
        const int err = errno;
        sprintf_s(g_logNote, "[init] log: cannot write %s (errno %d) - logging to %%TEMP%% instead, and "
                  "FrostMod's settings, filter rules and flags are read from there too", cand, err);
    } else {
        sprintf_s(g_logNote, "[init] log: cannot find this dll's own path (error %lu) - logging to %%TEMP%%",
                  GetLastError());
    }
    char t[MAX_PATH];
    if (GetTempPathA(sizeof(t), t)) { strcat_s(t, "frostmod.log"); strcpy_s(g_logPath, t); }
}

void Log(const char* fmt, ...);

// Say where the log went when that is not FrostMod's own folder.
void LogPathNote() {
    char note[sizeof(g_logNote)];
    { std::lock_guard<std::mutex> lk(g_logMutex); strcpy_s(note, g_logNote); }
    if (note[0]) Log("%s", note);
}

void Log(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);

    std::lock_guard<std::mutex> lk(g_logMutex);
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");

    // fall back to %TEMP% if InitLogPath hasn't run yet
    char temp[MAX_PATH];
    const char* path = g_logPath[0] ? g_logPath
                     : (GetTempPathA(sizeof(temp), temp) ? (strcat_s(temp, "frostmod.log"), temp) : nullptr);
    if (path) {
        if (FILE* f = OpenLogShared(path)) {
            SYSTEMTIME st; GetLocalTime(&st);
            fprintf(f, "[%02d:%02d:%02d] %s\n", st.wHour, st.wMinute, st.wSecond, buf);
            fclose(f);
        }
    }
}

// adapter so serverfilter (which takes a plain void(*)(const char*)) logs here
void SfLog(const char* msg) { Log("%s", msg); }

// Crash reports live in crashreport.h/.cpp: the trail of what happened, the session
// context, the unwound stack and the minidump. This is the adapter that lets that
// module write through our log, and the folder it puts dumps in (the log's own).
void CrashLog(const char* msg) { Log("%s", msg); }

void InstallCrashReports() {
    // Dumps only from the injected copy. Its folder is FrostMod's own, which is what
    // MXB App's "Send logs" sweeps; the session plugin lives in the game's `plugins`
    // folder, where a .dmp nobody collects is a file left on a player's disk for nothing.
    // Its text report still goes to its own log.
    char dir[MAX_PATH] = {0};
    if (!g_sessionOnly && g_logPath[0]) {
        strcpy_s(dir, g_logPath);
        if (char* slash = strrchr(dir, '\\')) *slash = 0; else dir[0] = 0;
    }
    frostmod::crash::Install(&CrashLog, dir[0] ? dir : nullptr, FROSTMOD_VERSION);
}

// ---------------------------------------------------------------------------
// game-thread task queue: UI thread enqueues, render thread drains
// ---------------------------------------------------------------------------
std::mutex g_taskMutex;
std::deque<std::function<void()>> g_tasks;

void EnqueueGameThreadTask(std::function<void()> task) {
    std::lock_guard<std::mutex> lk(g_taskMutex);
    g_tasks.push_back(std::move(task));
}

void DrainGameThreadTasks() {
    for (;;) {
        std::function<void()> task;
        {
            std::lock_guard<std::mutex> lk(g_taskMutex);
            if (g_tasks.empty()) return;
            task = std::move(g_tasks.front());
            g_tasks.pop_front();
        }
        task();
    }
}

// ---------------------------------------------------------------------------
// resolved game addresses + captured call arguments
// ---------------------------------------------------------------------------
uintptr_t g_base = 0;

// Which PiBoSo title this DLL is living inside.
//
// The same binary serves all three titles — the engine is identical and its scanner
// prologue is byte-for-byte the same, so only a couple of RVAs differ (see offsets.h).
// Detected from the host process's image name rather than passed in, because the DLL is
// injected and has no argv of its own.
//
// Resolved at LOAD time, not in Init: in plugin mode the game calls GetModID() to decide
// whether to keep us, and it can do that the instant it LoadLibrary's the .dlo — before
// the Init thread has necessarily run. Answering that handshake with another title's id
// gets the plugin dropped on the spot, which is how it looks when nothing happens at all.
static const GameOffsets* ResolveHostGame() {
    char path[MAX_PATH] = {0};
    if (!GetModuleFileNameA(nullptr, path, sizeof(path))) return nullptr;
    const char* exe = strrchr(path, '\\');
    exe = exe ? exe + 1 : path;
    for (const GameOffsets* g : ALL_GAMES)
        if (_stricmp(exe, g->exe) == 0) return g;
    return nullptr;
}

// The host title, or MX Bikes for an unrecognised process — which is what every install
// was before the ports, and the only guess with any chance of being right.
static const GameOffsets* HostGame() {
    static const GameOffsets* g = ResolveHostGame();
    return g ? g : &GAME_MXB;
}

const GameOffsets* g_game = HostGame();
// The callback payload layouts for that title. Reading one title's structs with another's
// yields plausible garbage rather than an error — see pluginsdk.h.
const PluginAbi*   g_abi  = PluginAbiFor(g_game);

// Report what we're attached to. Resolution already happened above; this only says so.
static void LogHostGame() {
    if (ResolveHostGame()) return;
    char path[MAX_PATH] = {0};
    const char* exe = "?";
    if (GetModuleFileNameA(nullptr, path, sizeof(path))) {
        const char* slash = strrchr(path, '\\');
        exe = slash ? slash + 1 : path;
    }
    Log("[init] unrecognised host process '%s' - assuming %s offsets.", exe, g_game->display);
}
// Build drift: (address where the scanner signature was actually found) minus its
// expected RVA. 0 when offsets.h matches this build exactly; nonzero when the game
// binary shifted (a game update, or SteamStub unpacking to a different layout).
// EVERY fixed RVA we use must add this, or it points at the wrong bytes on a build
// that differs from the one offsets.h was RE'd against (e.g. a friend's PC).

// fcn.140158be0 - folder scanner  (4 register args, no stack args)
using ScanFolder_t = int64_t(__fastcall*)(void*, void*, void*, void*);
ScanFolder_t g_origScan = nullptr;

// fcn.1400ef210 - the game's content-load / app-init routine; re-running it
// rescans all content (bikes/tracks/tyres/...) from disk. This is the reload
// target. Resolved (g_base + RVA_CONTENT_INIT) in Init; null if unavailable.
using ContentInit_t = int64_t(__fastcall*)(int, int64_t, int64_t, int64_t);
ContentInit_t g_contentInit = nullptr;

// fcn.140159340 - registry reset/rebuild  (2 register args)
using RegistryReset_t = int64_t(__fastcall*)(void*, void*);
RegistryReset_t g_origReset = nullptr;

struct CapturedCall {
    std::atomic<bool> valid{false};
    void* a0{}; void* a1{}; void* a2{}; void* a3{};
};
CapturedCall g_resetArgs;  // last args seen for the registry reset (probe only)

// Every DISTINCT (dir, ext) scan the game made at startup. Diagnostic capture only
// (the reload uses kReloadSteps, not these): a0 (status)/a3 (out buf) were the
// game's stack buffers at capture time; a1 (dir)/a2 (ext) point into module data.
struct ScanCall { void* a0{}; void* a1{}; void* a2{}; void* a3{}; std::string dir, ext; };
std::mutex g_scansMutex;
std::vector<ScanCall> g_scans;

// Read a NUL-terminated string from a (possibly bogus) pointer, safely.
std::string SafeStr(void* p) {
    if (!p) return "<null>";
    char tmp[261];
    if (!SafeCopyStr(p, tmp, sizeof(tmp))) return "<unreadable>";
    return std::string(tmp);
}

// ---------------------------------------------------------------------------
// DIAGNOSTIC: log the CALL STACK of the boot content scans.
//
// The function that BUILDS the game's track/bike list calls the walker through
// the engine's API dispatcher (fcn.140120CC0, invoked via the global fn-ptr
// qword_140566C48), so static xrefs can't find it. A runtime stack walk does:
// it shows the whole chain  walker <- dispatcher <- LOADER <- boot-init. The
// frame with a small rva (< 0x1000000 -> inside mxbikes.exe, ~14MB) that sits
// just above the dispatcher IS the content-loader = the reload target. Logged
// for the first several DISTINCT scans only; harmless, no game state touched.
// ---------------------------------------------------------------------------
using RtlCaptureStackBackTrace_t = USHORT(NTAPI*)(ULONG, ULONG, PVOID*, PULONG);
std::atomic<int> g_stackShots{0};

void LogScanCallers(const std::string& dir, const std::string& ext) {
    static RtlCaptureStackBackTrace_t cap = []() -> RtlCaptureStackBackTrace_t {
        HMODULE nt = GetModuleHandleA("ntdll.dll");
        return nt ? (RtlCaptureStackBackTrace_t)GetProcAddress(nt, "RtlCaptureStackBackTrace")
                  : nullptr;
    }();
    // On a ported title a handful of shots is plenty - they only confirm the build still
    // looks the way offsets.h says. On a title with NO table this log is the derivation
    // itself (one loader per content category, ~13 of them, each scanning two directories),
    // and GP Bikes' port was left guessing at 8 of 13 categories precisely because this cap
    // cut its log short. See tasks/kart-racing-pro-port.md.
    const int limit = g_game->reload_steps ? 16 : 96;
    if (!cap || g_stackShots.fetch_add(1) >= limit) return;

    void* frames[24] = {0};
    USHORT n = cap(1 /*skip LogScanCallers itself*/, 24, frames, nullptr);
    std::string chain;
    char b[80];
    for (USHORT i = 0; i < n; ++i) {
        uintptr_t rva = (uintptr_t)frames[i] - g_base;
        _snprintf_s(b, sizeof(b), _TRUNCATE, "%s0x%zx%s",
                    i ? " <- " : "", (size_t)rva, (rva < 0x1000000) ? "" : "(ext)");
        chain += b;
    }
    Log("[stack] dir='%s' ext='%s': %s", dir.c_str(), ext.c_str(), chain.c_str());
}

// ---------------------------------------------------------------------------
// RACE MODE: the mod list MXB App's Auto race mode wants the game to see
// ---------------------------------------------------------------------------
// frostmod_racemode.txt (next to frostmod_mods.txt) lists the tracks and bikes a race
// needs; the rules are in racefilter.h. The scanner (0x158BE0) builds its whole listing
// inside one call - folders via _findfirst/_findnext, then every *.pkz in the folder,
// opened and walked for the folders inside it - and hands it out entry by entry later
// (job 0x30D -> 0x159250). So the filter sits on MSVCR90's find functions, armed only
// while hkScan is running a scan the list has a say over: an entry skipped there is never
// listed, and a skipped .pkz is never opened. Stock content (tracks/..., relative to the
// game folder) is never in scope; only paths under the mods folder are.
// Map: mxbikes/engine/content.c.
using RaceFilterPtr = std::shared_ptr<const frostmod::RaceFilter>;
static std::mutex g_rfMutex;
static RaceFilterPtr g_rf;                               // null = no filtering
static std::string g_rfModsDir;
static std::set<std::string> g_rfSeen, g_rfHidden;       // this pass, for the one log line
static std::atomic<ULONGLONG> g_rfLastHit{0};
static std::atomic<bool> g_rfDirty{false};
static thread_local const frostmod::RaceFilter* t_rf = nullptr;   // armed by hkScan
static thread_local const std::string* t_rfScope = nullptr;

using FindFirst_t = intptr_t(__cdecl*)(const char*, _finddata64i32_t*);
using FindNext_t  = int(__cdecl*)(intptr_t, _finddata64i32_t*);
using FindClose_t = int(__cdecl*)(intptr_t);
static FindFirst_t g_origFindFirst = nullptr;
static FindNext_t  g_origFindNext = nullptr;
static FindClose_t g_findClose = nullptr;
static bool g_rfHooked = false, g_rfNextHooked = false, g_rfFirstHooked = false;

static std::string RfSibling(const char* name) {
    std::string p = g_logPath;
    const size_t s = p.find_last_of("\\/");
    return s == std::string::npos ? std::string() : p.substr(0, s + 1) + name;
}
static bool RfReadFile(const std::string& path, std::string& out) {
    out.clear();
    FILE* f = nullptr;
    if (path.empty() || fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0 && out.size() < (4u << 20); ) out.append(buf, n);
    fclose(f);
    return true;
}

// (Re)read the list. From Init before the scan hook goes in, and from the race_filter verb.
void RaceFilterLoad(const char* why) {
    std::string mods = g_modsPath, text;
    if (mods.empty() && RfReadFile(RfSibling("frostmod_mods.txt"), text)) {
        mods = text.substr(0, text.find_first_of("\r\n"));
        while (!mods.empty() && (mods.back() == ' ' || mods.back() == '\t')) mods.pop_back();
    }
    const bool haveFile = RfReadFile(RfSibling("frostmod_racemode.txt"), text);
    auto f = std::make_shared<frostmod::RaceFilter>();
    const int n = haveFile ? f->Load(text) : 0;
    {
        std::lock_guard<std::mutex> lk(g_rfMutex);
        g_rf = f->Active() ? RaceFilterPtr(f) : nullptr;
        g_rfModsDir = mods;
        g_rfSeen.clear(); g_rfHidden.clear();
    }
    g_rfDirty.store(false);
    if (n > 0)
        Log("[racemode] %s: %d mod(s) listed in frostmod_racemode.txt - the game sees only "
            "those under mods/tracks and mods/bikes", why, n);
    else
        Log("[racemode] %s: %s - nothing filtered", why,
            haveFile ? "frostmod_racemode.txt lists no tracks/ or bikes/ mod" : "no frostmod_racemode.txt");
}

// The game's find functions are the narrow (ANSI code page) ones; the list is UTF-8.
static std::string RfUtf8(const char* acp) {
    wchar_t w[MAX_PATH];
    const int n = MultiByteToWideChar(CP_ACP, 0, acp, -1, w, MAX_PATH);
    if (n <= 0) return acp;
    char u[MAX_PATH * 3];
    return WideCharToMultiByte(CP_UTF8, 0, w, -1, u, sizeof(u), nullptr, nullptr) > 0 ? u : acp;
}
static bool RfPass(const _finddata64i32_t* fd) {
    const std::string name = RfUtf8(fd->name);
    const bool ok = t_rf->Allows(*t_rfScope, name, g_rsOn.load());
    if (name != "." && name != "..") {
        const std::string key = *t_rfScope + "/" + frostmod::RaceFilter::Norm(name);
        std::lock_guard<std::mutex> lk(g_rfMutex);
        g_rfSeen.insert(key);
        if (!ok) g_rfHidden.insert(key);
        g_rfLastHit.store(GetTickCount64());
        g_rfDirty.store(true);
    }
    return ok;
}
intptr_t __cdecl hkFindFirst(const char* spec, _finddata64i32_t* fd) {
    const intptr_t h = g_origFindFirst(spec, fd);
    if (h == -1 || !t_rf) return h;
    while (!RfPass(fd)) {
        if (g_origFindNext(h, fd) != 0) {                // nothing left to show
            if (g_findClose) g_findClose(h);
            return -1;                                  // the game then skips its findclose
        }
    }
    return h;
}
int __cdecl hkFindNext(intptr_t h, _finddata64i32_t* fd) {
    for (;;) {
        const int r = g_origFindNext(h, fd);
        if (r != 0 || !t_rf || RfPass(fd)) return r;
    }
}
// The find hooks go in only once there is a list, so a player who never uses race mode
// runs the game's CRT untouched.
void RaceFilterEnsureHooks() {
    if (g_rfHooked) return;
    {
        std::lock_guard<std::mutex> lk(g_rfMutex);
        if (!g_rf) return;
    }
    HMODULE crt = GetModuleHandleA("MSVCR90.dll");
    auto ff = crt ? GetProcAddress(crt, "_findfirst64i32") : nullptr;
    auto fn = crt ? GetProcAddress(crt, "_findnext64i32") : nullptr;
    g_findClose = crt ? (FindClose_t)GetProcAddress(crt, "_findclose") : nullptr;
    if (!ff || !fn || !g_findClose) {
        Log("[racemode] MSVCR90 find functions not found - the list cannot be applied");
        return;
    }
    // next first: once findfirst is live it calls through g_origFindNext. Each is tracked on
    // its own so a retry (the race_filter verb) finishes a half-done install.
    if (!g_rfNextHooked)
        g_rfNextHooked = InstallHook((void*)fn, (void*)&hkFindNext, (void**)&g_origFindNext, "MSVCR90!_findnext64i32");
    if (g_rfNextHooked && !g_rfFirstHooked)
        g_rfFirstHooked = InstallHook((void*)ff, (void*)&hkFindFirst, (void**)&g_origFindFirst, "MSVCR90!_findfirst64i32");
    g_rfHooked = g_rfNextHooked && g_rfFirstHooked;
}
// Once a frame: one line per scan pass saying how much the list hid.
void RaceFilterTick() {
    if (!g_rfDirty.load() || GetTickCount64() - g_rfLastHit.load() < 1500) return;
    g_rfDirty.store(false);
    std::lock_guard<std::mutex> lk(g_rfMutex);
    Log("[racemode] %zu of %zu tracks/bikes entries hidden", g_rfHidden.size(), g_rfSeen.size());
    g_rfSeen.clear(); g_rfHidden.clear();
}

// ---------------------------------------------------------------------------
// hooks that CAPTURE the game's own content-load calls
// ---------------------------------------------------------------------------
int64_t __fastcall hkScan(void* a0, void* a1, void* a2, void* a3) {
    // This scanner is GENERIC: (status, directory, file-extension, buf). The game
    // calls it for many folders - e.g. ui/str, and mods content with ext "pkz".
    std::string dir = SafeStr(a1);
    std::string ext = SafeStr(a2);

    // Race mode: arm the find hooks for this scan if the list has a say over the folder.
    RaceFilterPtr rf;
    std::string rfScope;
    if (g_rfHooked) {
        std::string mods;
        {
            std::lock_guard<std::mutex> lk(g_rfMutex);
            rf = g_rf; mods = g_rfModsDir;
        }
        if (rf) rfScope = rf->Scope(dir, mods);
    }
    struct RfArm {
        const frostmod::RaceFilter* prevRf; const std::string* prevScope;
        RfArm(const frostmod::RaceFilter* f, const std::string* s) : prevRf(t_rf), prevScope(t_rfScope) {
            t_rf = f; t_rfScope = s;
        }
        ~RfArm() { t_rf = prevRf; t_rfScope = prevScope; }
    } rfArm(rfScope.empty() ? nullptr : rf.get(), &rfScope);

    // Record each DISTINCT (dir, ext) once; store all, but only LOG the first few
    // (the startup scan fires hundreds of times and would bury everything else).
    {
        bool isNew = false;
        size_t count = 0;
        {
            std::lock_guard<std::mutex> lk(g_scansMutex);
            bool exists = false;
            for (const auto& c : g_scans) if (c.dir == dir && c.ext == ext) { exists = true; break; }
            if (!exists && g_scans.size() < 128) {
                g_scans.push_back(ScanCall{a0, a1, a2, a3, dir, ext});
                isNew = true; count = g_scans.size();
            }
        }
        // tid: the boot scans run on the thread that owns the content lists, so this is
        // the value the [reload] line's tid has to match for a replay to be safe.
        if (isNew && count <= 5)
            Log("[capture] scan dir='%s' ext='%s' tid=%lu (rcx=%p rdx=%p r8=%p r9=%p)",
                dir.c_str(), ext.c_str(), GetCurrentThreadId(), a0, a1, a2, a3);
        else if (isNew && count == 6)
            Log("[capture] ...(further startup scans still recorded, logging suppressed)");

        // Pin the content-loader: log who called us (up through the API dispatcher).
        if (isNew) LogScanCallers(dir, ext);
    }

    return g_origScan(a0, a1, a2, a3);
}

int64_t __fastcall hkReset(void* a0, void* a1) {
    if (!g_resetArgs.valid.load()) {
        Log("[capture] registryReset(0x159340) args: rcx=%p rdx=%p", a0, a1);
    }
    g_resetArgs.a0 = a0; g_resetArgs.a1 = a1;
    g_resetArgs.valid.store(true);
    return g_origReset(a0, a1);
}

// ---------------------------------------------------------------------------
// DIAGNOSTIC: capture bike-model (.edf) file opens + their CALL STACK.
// Opt-in via a frostmod_edfcap.flag file next to frostmod.log (see Init()).
//
// WHY: the garage bike PREVIEW only re-reads a swapped model.edf after the user
// switches bike class away and back - the surgical reload rebuilds the content
// CATALOGS but not the live preview instance, and static tracing couldn't pin the
// scene-level mesh loader or its identity/cache behaviour. Loose bike files are
// real disk opens, so hooking kernel32!CreateFileW/A and logging every '.edf' open
// WITH a stack walk answers both open questions from the log alone:
//   (A) ANSWERED in play: a plain re-select of the same bike does NOT show the new
//       model, so the mesh is cached by identity and the fix must replicate the
//       away-and-back. The capture still names the loader that invalidates it.
//   (B) switch class away+back: the [edf] line's stack names the mesh loader (the
//       top mxbikes.exe RVA) and the "selected-bike-changed" caller above it.
// Read-only: we call the original CreateFile unchanged and only log.
using CreateFileW_t = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateFileA_t = HANDLE(WINAPI*)(LPCSTR,  DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
CreateFileW_t    g_origCreateFileW = nullptr;
CreateFileA_t    g_origCreateFileA = nullptr;
std::atomic<int> g_edfShots{0};

// True if the path contains ".edf" (case-insensitive) - no allocation.
static bool PathHasEdf(const char* p) {
    for (const char* s = p; s[0]; ++s)
        if (s[0] == '.' && (s[1]|0x20) == 'e' && (s[2]|0x20) == 'd' && (s[3]|0x20) == 'f') return true;
    return false;
}

// Stack walk formatted as game-module RVAs (frames outside mxbikes.exe -> "[ext]").
// The first RVA is the game's own file-open wrapper; walk up to the mesh loader.
static std::string EdfStackChain() {
    static RtlCaptureStackBackTrace_t cap = []() -> RtlCaptureStackBackTrace_t {
        HMODULE nt = GetModuleHandleA("ntdll.dll");
        return nt ? (RtlCaptureStackBackTrace_t)GetProcAddress(nt, "RtlCaptureStackBackTrace") : nullptr;
    }();
    if (!cap) return "<no stackwalk>";
    void* frames[32] = {0};
    USHORT n = cap(2 /*skip EdfStackChain + the detour*/, 32, frames, nullptr);
    std::string chain; char b[48];
    for (USHORT i = 0; i < n; ++i) {
        uintptr_t a = (uintptr_t)frames[i], rva = a - g_base;
        bool inGame = (a >= g_base && rva < 0x1000000);          // mxbikes.exe is ~14MB
        _snprintf_s(b, sizeof(b), _TRUNCATE, "%s%s", i ? " <- " : "", inGame ? "" : "[ext]");
        chain += b;
        if (inGame) { _snprintf_s(b, sizeof(b), _TRUNCATE, "0x%zx", (size_t)rva); chain += b; }
    }
    return chain;
}

static void EdfLog(const char* path) {
    if (!path || !PathHasEdf(path)) return;
    static thread_local bool inHook = false;   // our Log()->fopen must not recurse in
    if (inHook) return;
    int n = g_edfShots.fetch_add(1);
    if (n >= 400) return;                       // cap the log; the capture is short-lived
    inHook = true;
    Log("[edf] #%d open '%s' <- %s", n + 1, path, EdfStackChain().c_str());
    inHook = false;
}

HANDLE WINAPI hkCreateFileW(LPCWSTR name, DWORD acc, DWORD shr, LPSECURITY_ATTRIBUTES sa,
                            DWORD disp, DWORD fl, HANDLE tmpl) {
    HANDLE h = g_origCreateFileW(name, acc, shr, sa, disp, fl, tmpl);
    if (name) {
        char narrow[MAX_PATH * 2] = {0};
        WideCharToMultiByte(CP_UTF8, 0, name, -1, narrow, sizeof(narrow) - 1, nullptr, nullptr);
        EdfLog(narrow);
    }
    return h;
}

HANDLE WINAPI hkCreateFileA(LPCSTR name, DWORD acc, DWORD shr, LPSECURITY_ATTRIBUTES sa,
                            DWORD disp, DWORD fl, HANDLE tmpl) {
    HANDLE h = g_origCreateFileA(name, acc, shr, sa, disp, fl, tmpl);
    EdfLog(name);
    return h;
}

// PROBE (opt-in via frostmod.exe --probe-mount): capture how the real pkz-mount
// function (0x15a9e0) is called, to learn which arg is the .pkz path. Observe-only
// pass-through; we log each arg as a string so a readable path reveals itself.
// Declared with 4 register args (safe for the near-certain <=4-arg mount fn).
using MountPkz_t = int64_t(__fastcall*)(void*, void*, void*, void*);
MountPkz_t g_origMount = nullptr;

int64_t __fastcall hkMount(void* a0, void* a1, void* a2, void* a3) {
    static std::atomic<int> n{0};
    int i = n.fetch_add(1);
    if (i < 48) {   // first calls only, avoid spam
        Log("[mount] #%d 0x15a9e0(rcx=%p('%s') rdx=%p('%s') r8=%p('%s') r9=%p('%s'))",
            i, a0, SafeStr(a0).c_str(), a1, SafeStr(a1).c_str(),
            a2, SafeStr(a2).c_str(), a3, SafeStr(a3).c_str());
    }
    return g_origMount(a0, a1, a2, a3);
}

// ---------------------------------------------------------------------------
// master server-list hook (the CLEAN filter target). 0x2A10E0 handles master
// opcodes; when a HOSTED (server-list) reply completes, RVA_MP_STATE goes to 3
// and the list text sits in the blob at RVA_MP_LIST_BLOB. We dump the blob once
// per completed list so we can see its exact record format - then a follow-up can
// edit the blob here (drop spam records) before the browser parses it, no cave.
// ---------------------------------------------------------------------------
using MpMsg_t = int64_t(__fastcall*)(void*, void*, void*, void*);
MpMsg_t g_origMpMsg = nullptr;

// force=false: only logs when the blob is non-empty AND changed since last dump
// (so the per-frame auto-dump doesn't spam). force=true: always logs (manual key).
void DumpServerListBlob(bool force) {
    static char buf[8193];
    size_t n = SafeReadBytes((const char*)(g_base + mxb::RVA_MP_LIST_BLOB), buf, sizeof(buf) - 1);
    size_t end = 0, zeros = 0;
    for (size_t i = 0; i < n; ++i) { if (buf[i] == 0) { if (++zeros >= 8) break; } else { zeros = 0; end = i + 1; } }
    if (end == 0) { if (force) Log("[srvlist] blob empty/unreadable"); return; }

    uint32_t sum = 2166136261u;                     // FNV-1a over the meaningful bytes
    for (size_t i = 0; i < end; ++i) sum = (sum ^ (uint8_t)buf[i]) * 16777619u;
    static uint32_t lastSum = 0;
    if (!force && sum == lastSum) return;           // unchanged -> skip
    lastSum = sum;

    Log("[srvlist] ==== server-list blob (%zu bytes) - records below ====", end);
    for (size_t i = 0; i < end; i += 800) {
        char chunk[801];
        size_t m = end - i < 800 ? end - i : 800;
        for (size_t j = 0; j < m; ++j) { char c = buf[i + j]; chunk[j] = (c == 0) ? '|' : (c == '\n' ? '/' : c); }
        chunk[m] = 0;
        Log("[srvlist] %s", chunk);   // NUL shown as '|', newline as '/'
    }
    Log("[srvlist] ==== end blob ====");
}

std::atomic<int> g_mpCalls{0};   // how many times the master handler has fired

int64_t __fastcall hkMpMsg(void* a0, void* a1, void* a2, void* a3) {
    int64_t r = g_origMpMsg(a0, a1, a2, a3);
    static int lastState = -1;
    int st = SafeReadInt((const int*)(g_base + mxb::RVA_MP_STATE));
    int c = g_mpCalls.fetch_add(1);
    // first few calls + every state change (does opening the browser drive state to 3?)
    if (c < 6 || st != lastState)
        Log("[srvlist] master handler call#%d state=%d", c, st);
    if (st == 3 && lastState != 3) DumpServerListBlob(false);   // list just completed
    lastState = st;
    return r;
}

// Peek how many meaningful (non-zero) bytes are at the head of the list blob.
size_t BlobHeadBytes() {
    char tmp[64];
    size_t n = SafeReadBytes((const char*)(g_base + mxb::RVA_MP_LIST_BLOB), tmp, sizeof(tmp));
    size_t nz = 0; for (size_t i = 0; i < n; ++i) if (tmp[i]) nz = i + 1;
    return nz;
}

// forward decls (defined later near setup) - AOB scan helpers the filter uses to
// self-locate its hook site across game builds.

// ---------------------------------------------------------------------------
// SERVER FILTER - hide spam/"ghost" servers from the browser.
//
// The RE (offsets.h) shows the browser builds SB_Entry working copies (stride
// 0x1D8) and a populate loop (RVA_SB_POPULATE_LOOP) emits one row each, with a
// row-skip target (RVA_SB_ROW_SKIP_TGT) that keeps the game's counts consistent.
//
// STEP BACK (2026-07-05): actually skipping rows crashed the list build (the
// game's post-loop `DISPLAY_COUNT += RAW count` desyncs the index no matter how we
// compensate). So this is now a PURE READ-ONLY DUMP: the hook observes every row,
// logs its fields + best-guess name + the filter VERDICT (keep / WOULD-HIDE), and
// never mutates a thing. Crash-proof by construction, and it doubles as the tool to
// finally pin the real SB_Entry name offset (see the [srv.hex] windows).

// ---------------------------------------------------------------------------
// POD, no C++ objects -> SEH is allowed here (a function that must unwind C++
// objects can't use __try). Reads the numeric SB_Entry fields safely.
struct SBNums { int players, maxPlayers; bool unjoinable, ok; };
static SBNums SafeReadSBNums(void* entry) {
    SBNums f{};
    __try {
        f.players    = (int)*(uint32_t*)((char*)entry + mxb::SBE_PLAYERS);
        f.maxPlayers = (int)*(uint32_t*)((char*)entry + mxb::SBE_MAXPLAYERS);
        f.unjoinable = (*(uint32_t*)((char*)entry + mxb::SBE_PING) == mxb::SBE_PING_UNJOINABLE);
        f.ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { f.ok = false; }
    return f;
}

// Log a hex+ASCII window of a byte buffer under a caller-chosen tag - so we can
// eyeball field layout (e.g. name @ +0x86, cap @ +0xC8) or a raw wire packet.
static void LogHexTag(const char* tag, const char* buf, size_t len) {
    for (size_t off = 0; off < len; off += 16) {
        char line[96]; int p = 0; char ascii[17]; int a = 0;
        p += sprintf_s(line + p, sizeof(line) - p, "+0x%03zX: ", off);
        for (size_t k = 0; k < 16; ++k) {
            if (off + k < len) {
                unsigned char c = (unsigned char)buf[off + k];
                p += sprintf_s(line + p, sizeof(line) - p, "%02X ", c);
                ascii[a++] = (c >= 0x20 && c < 0x7F) ? (char)c : '.';
            } else p += sprintf_s(line + p, sizeof(line) - p, "   ");
        }
        ascii[a] = 0;
        Log("%s %s|%s|", tag, line, ascii);
    }
}
static void LogHexWindow(const char* buf, size_t len) { LogHexTag("[srv.hex]", buf, len); }

// Log every printable-ASCII run (>=3 chars) with its offset - to locate string
// fields (folder/name) inside an unknown struct at runtime.
static void LogPrintableRuns(const char* tag, const char* buf, size_t len) {
    for (size_t i = 0; i < len; ) {
        unsigned char c = (unsigned char)buf[i];
        if (c >= 0x20 && c < 0x7F) {
            char run[160]; size_t k = 0, j = i;
            while (j < len && (unsigned char)buf[j] >= 0x20 && (unsigned char)buf[j] < 0x7F
                   && k < sizeof(run) - 1) run[k++] = buf[j++];
            run[k] = 0;
            if (k >= 3) Log("%s +0x%03zX '%s'", tag, i, run);
            i = j;
        } else ++i;
    }
}

// The engine's command bus: every dispatch site in the game calls through one fn-ptr. We only
// ever CALL it (ResolveBus); we never swap it. 16 pointer params reproduce the caller's layout.
using BusFn = int64_t(__fastcall*)(uint32_t, void*, void*, void*, void*, void*, void*, void*,
                                   void*, void*, void*, void*, void*, void*, void*, void*);

static bool SafeWriteInt(int* p, int v) {
    __try { *p = v; return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ===========================================================================
// Server browser: unwedging the master login.
//
// The bug this exists for: join a server, leave it, open Browse again, and the game says
// "connection timeout" for the rest of the session. The master is up; the main menu and the
// local/online toggle don't clear it; only restarting the game does.
//
// See the RVA_WORLD_* block in offsets.h for the machine. The short version is that the
// browser's master login lives in one global state, the opener refuses to send anything
// while that state is above 1, and the only thing that ever tears the session down is bus
// command 0x386 — which the game reaches only through the dialog's own cancel path. So a
// session that ends any other way leaves the login half-open: the socket stays bound to the
// same source port it has had since the first browse, and the master may still be holding a
// session for the account. Either one produces silence, and five seconds of silence is
// exactly what the dialog prints as "connection timeout".
//
// 0x386 fixes both, given two nudges first: it only sends LOGOUT at state >= 4, and the
// port global sits outside the block it zeroes.
// ===========================================================================

/// Call the engine command bus. Split out so the SEH lives in a function holding nothing
/// that needs unwinding, the same shape as SB_CallLoadEnter.
static bool BusCall(BusFn bus, uint32_t cmd) {
    __try {
        bus(cmd, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// The bus as the game itself reaches it: read the slot and check it lands in .text.
static BusFn ResolveBus() {
    uintptr_t slot = g_base + mxb::RVA_CMD_BUS_PTR;
    void* cur = nullptr;
    if (SafeReadBytes((const char*)slot, (char*)&cur, sizeof(cur)) != sizeof(cur) || !cur) return nullptr;
    uint8_t *b = nullptr, *e = nullptr;
    if (!GetExecRange(g_base, &b, &e)) return nullptr;
    if ((uint8_t*)cur < b || (uint8_t*)cur >= e) return nullptr;
    return (BusFn)cur;
}

/// Close the browser's master session so the next Browse starts from nothing.
///
/// `clearPort` decides how much is thrown away, and it is also the experiment. Two things can
/// produce the silence, and they want different cures:
///
///   * the master still holds a session for this account, because LOGOUT never went out —
///     the teardown alone fixes that;
///   * the master is answering a source port nothing is listening on any more, the mapping
///     having gone stale across the server session — only a new port fixes that.
///
/// Clearing both at once would work and teach us nothing. So the automatic path tries the
/// cheaper one first and the log says which one the game came back from. The button clears
/// both, because somebody pressing it wants it working, not measured.
///
/// Returns true when the block came back zeroed. Refuses outright if the state global reads
/// something this build's state machine can't produce — a `.data` RVA that drifted is a wild
/// write waiting to happen, and doing nothing is the correct answer to not knowing.
static bool ResetServerBrowser(const char* why, bool clearPort) {
    if (!g_game->offsets_complete) {
        Log("[world] reset (%s) REFUSED: these offsets are MX Bikes' and this is %s.",
            why, g_game->display);
        return false;
    }
    // .data globals have no pattern to find them by: a build whose scanner is not where the
    // offsets were read off may have moved them too, and this function writes. Not knowing
    // is a refusal, never a write at a guessed address.
    if (Code(mxb::RVA_SCAN_FOLDER) != g_base + mxb::RVA_SCAN_FOLDER) {
        Log("[world] reset (%s) REFUSED: this build's code is not where the offsets put it, so "
            "its .data layout is unverified - nothing was touched.", why);
        return false;
    }
    int* state = (int*)(g_base + mxb::RVA_WORLD_STATE);
    const int was = SafeReadInt(state);
    if (was < 0 || was > mxb::WORLD_STATE_MAX) {
        Log("[world] reset (%s) REFUSED: state @ RVA 0x%zx reads %d, which is not a state this "
            "build has - the offset is wrong here, so nothing was touched.",
            why, (size_t)mxb::RVA_WORLD_STATE, was);
        return false;
    }
    if (was == 0) {
        Log("[world] reset (%s): the browser is already closed (state 0), nothing to do.", why);
        return true;
    }
    BusFn bus = ResolveBus();
    if (!bus) {
        Log("[world] reset (%s) REFUSED: the command bus fn-ptr @ RVA 0x%zx isn't a .text "
            "address on this build.", why, (size_t)mxb::RVA_CMD_BUS_PTR);
        return false;
    }

    // The port global sits outside the block the teardown zeroes, so it survives unless we
    // say otherwise. 0 reaches bind() unchecked and means "any".
    int* port = (int*)(g_base + mxb::RVA_WORLD_PORT);
    const int wasPort = SafeReadInt(port);
    const bool portCleared = clearPort && SafeWriteInt(port, 0);

    // Say we're logged in so 0x386 actually emits LOGOUT. Safe to lie about: the next thing
    // that function does is memset the whole block, so nothing reads this value again.
    const bool armed = SafeWriteInt(state, mxb::WORLD_STATE_MAX);

    const bool called = BusCall(bus, (uint32_t)mxb::CMD_WORLD_CLOSE);
    const int after = SafeReadInt(state);
    Log("[world] reset (%s): state %d -> %d, LOGOUT %s, port %d %s.",
        why, was, after,
        !called ? "FAULTED" : armed ? "sent" : "skipped (state write faulted)",
        wasPort,
        !clearPort  ? "kept"
        : portCleared ? "-> any"
                      : "UNCHANGED (write faulted)");
    return called && after == 0;
}

/// Watch the login for the wedge, clear it without being asked, and record which half of it
/// was actually to blame.
///
/// The signature is a 2 -> 1 transition carrying reason 0: the five-second timeout firing.
/// What makes it the bug rather than an outage is having logged in successfully earlier —
/// "it worked, then it stopped" is this and nothing else. Without that, hold off until a
/// second one in a row, so a player who opens Browse during a real outage isn't quietly
/// rebinding sockets on every attempt.
///
/// The first automatic reset of an episode keeps the port, the second takes it too. Whichever
/// one the next successful login follows is the answer, and it gets written to the log in
/// those words — so the question gets settled by everyone who hits this rather than by one
/// repro.
///
/// The counters are `worldwatch::State`, in a header with no Win32 in it, because this is the
/// half of the fix that can be proved without a wedged browser and a licensed copy of the
/// game. Everything below reads the process or writes the log; the judgement is over there.
static void WorldWatch() {
    if (!g_game->offsets_complete) return;

    static int  prev = -1;
    static worldwatch::State w;
    static bool awaitingVerdict = false;  // a reset happened; the next login is the answer
    static bool verdictPortToo  = false;  // ...and whether that reset took the port as well

    const int now = SafeReadInt((const int*)(g_base + mxb::RVA_WORLD_STATE));
    if (now < 0 || now > mxb::WORLD_STATE_MAX) { prev = -1; return; }  // wrong offset: stay out

    if (now == mxb::WORLD_STATE_MAX) {
        if (awaitingVerdict) {
            awaitingVerdict = false;
            Log("[world] logged in again after the reset that %s. So on this machine the "
                "browser was wedged by %s.",
                verdictPortToo ? "also took the source port" : "only closed the session",
                verdictPortToo ? "a stale source port, not the session"
                               : "a half-open master session");
        }
        worldwatch::OnLogin(w);
    }

    if (prev == 2 && now == 1) {
        // Reason 0 is "nothing came back at all"; the master answering with a refusal takes a
        // different path and leaves its own words here instead. The timeout writes this from a
        // register that is zero on the path where no datagram arrived - which is the path this
        // bug takes. A tick that happened to process some other traffic can leave it nonzero,
        // and then we simply sit this timeout out and catch the next one five seconds later.
        const int reason = SafeReadInt((const int*)(g_base + mxb::RVA_WORLD_REASON));
        if (reason == 0) {
            const worldwatch::Decision d = worldwatch::OnTimeout(w, GetTickCount64());
            switch (d.action) {
            case worldwatch::Action::HoldForOutage:
                Log("[world] the master didn't answer the login (timeout %d). Leaving it alone "
                    "for now - nothing has logged in yet, so this may just be the master.",
                    w.timeouts);
                break;
            case worldwatch::Action::OverBudget:
                Log("[world] login timed out again, but %d resets with no login in between is "
                    "the limit (%d this run). Whatever this is, it isn't the half-open session.",
                    w.resets, w.totalResets);
                break;
            case worldwatch::Action::TooSoon:
                Log("[world] login timed out again, %llu ms too soon after the last reset; "
                    "waiting.", (unsigned long long)d.waitMs);
                break;
            case worldwatch::Action::Reset: {
                // Numbered across the whole run, so a log shows an evening of ordinary
                // one-per-session wedges apart from something resetting over and over.
                char why[32];
                snprintf(why, sizeof(why), "automatic #%d", w.totalResets);
                if (ResetServerBrowser(why, d.alsoPort)) {
                    awaitingVerdict = true;
                    verdictPortToo  = d.alsoPort;
                }
                break;
            }
            }
        }
    }
    prev = now;
}

// Read the game's track array (RVA_TRACK_LIST, stride TRACK_STRIDE, count at
// RVA_TRACK_COUNT) and log each entry's fields. Confirms the array read and pins the
// folder/name offsets the switcher relies on.
void DumpTrackList() {
    int count = SafeReadInt((const int*)(g_base + mxb::RVA_TRACK_COUNT));
    Log("[tracks] ===== track list (count=%d, stride=%d) =====", count, mxb::TRACK_STRIDE);
    if (count <= 0 || count > 100000) {
        Log("[tracks] count looks wrong - the array/count offset may not fit this build.");
        return;
    }
    // RVA_TRACK_LIST is a qword POINTER to the heap array - deref it, then index.
    uintptr_t base = 0;
    SafeReadBytes((const char*)(g_base + mxb::RVA_TRACK_LIST), (char*)&base, sizeof(base));
    Log("[tracks] array ptr @ RVA 0x%zx = 0x%zx", (size_t)mxb::RVA_TRACK_LIST, (size_t)base);
    if (!base) { Log("[tracks] null array pointer - offset wrong for this build."); return; }

    const int shown = count < 80 ? count : 80;
    for (int i = 0; i < shown; ++i) {
        char* e = (char*)(base + (size_t)i * mxb::TRACK_STRIDE);
        char folder[80] = "", disp[80] = "", resolver[80] = "";
        SafeCopyStr(e + mxb::TRK_FOLDER,        folder,   sizeof(folder));
        SafeCopyStr(e + mxb::TRK_NAME,          disp,     sizeof(disp));
        SafeCopyStr(e + mxb::TRK_RESOLVER_NAME, resolver, sizeof(resolver));
        // These 3 fields are what the switcher uses: folder + resolver(+0x33C) go into
        // the session name-config; disp(+0x20) is what we show. Verify +0x33C here.
        Log("[tracks] #%03d folder='%s' | disp='%s' | resolver@0x33C='%s'",
            i, folder, disp, resolver);
    }
    if (count > shown) Log("[tracks] (+%d more not shown)", count - shown);
    Log("[tracks] ===== end (F9) =====");
}

// ---------------------------------------------------------------------------
// TRACK MANAGER (F8 menu > "Track manager") - activate/deactivate track .pkz files
// on disk so the mods folder stays lean. Active = under <mods>\tracks\**; inactive =
// moved out to <MX Bikes>\FrostMod Inactive Tracks (outside the scanned tree, so the
// game never loads it). Open the list, toggle rows, Apply -> the changed .pkz are
// moved between the two trees and the game reloads once. Everything runs on the
// render thread (Tick polls input, DrawOverlay draws it), so the list state below
// needs no lock.
// ---------------------------------------------------------------------------
// Collect *.pkz under `root`, returning paths RELATIVE to root (e.g. "motocross\X.pkz").
static void FindPkzRecursive(const std::string& root, const std::string& rel,
                             std::vector<std::string>& out) {
    std::string dir = rel.empty() ? root : (root + "\\" + rel);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;            // "." / ".."
        std::string childRel = rel.empty() ? fd.cFileName : (rel + "\\" + fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            FindPkzRecursive(root, childRel, out);
        } else {
            size_t L = strlen(fd.cFileName);
            if (L > 4 && _stricmp(fd.cFileName + L - 4, ".pkz") == 0) out.push_back(childRel);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

void RequestReload();                          // fwd (defined with the reload code below)
void RequestPaintRefresh();                    // fwd (same place: paint lists only)
void RequestGearRefresh();                     // fwd (same place: rider gear lists)
void RequestTrackRefresh();                    // fwd (same place: the track list)
void RequestBikeRefresh();                     // fwd (same place: bikes, series, bike paints)
void NoteModelNeedsCategorySwitch(const char* bikeId, const char* why);  // fwd (bike-apply code below)
void SetStatus(const char* s, unsigned ms);    // fwd (defined with the overlay below)
void ClearClean();                             // fwd (defined with the overlay below)

// One track in the manager list. `active` = current on-disk state (true => the .pkz
// lives under mods\tracks); `staged` = the state the user wants after Apply.
struct TrackEntry { std::string rel; bool active; bool staged; };   // rel = "motocross\\X.pkz"
static std::vector<TrackEntry> g_trk;          // combined active+inactive, sorted by rel
// The cursor/scroll index into g_trkView (the filtered list), NOT g_trk directly: with a
// search query active only the matching rows are visible, and the cursor walks those.
static std::vector<int> g_trkView;             // indices into g_trk matching g_trkQuery (visible rows)
static std::string g_trkQuery;                 // lowercase search text; empty = show every track
static bool g_trkSearch = false;               // true = typing into the search box (keys build g_trkQuery)
static int  g_trkCursor = 0;                   // highlighted row (index into g_trkView)
static int  g_trkTop    = 0;                   // first visible row (scroll offset, into g_trkView)
static std::atomic<bool> g_trkOpen{false};     // manager open? (Tick + DrawOverlay both read)
static const int kTrkVisible = 16;             // rows shown at once (the list scrolls)

// Track SWITCHER (F8 > 3): pick from the game's LOADED track array and switch the
// localhost/testing map to it. Distinct from the manager above (that moves files on
// disk); this lists what's currently loaded and re-enters the session on the chosen
// track. Names cached on open; the row index == the game's array index.
static std::vector<std::string> g_swNames;     // display names for the visible list
static int  g_swCursor = 0, g_swTop = 0;
static std::atomic<bool> g_swOpen{false};

// Direct connect (F8 > 6): type an IP[:port] and JOIN that server directly (no browser).
// A one-line text box like the track search; on Enter we write SB_CONNECT_TARGET and call
// the game's JOIN-initiator on the game thread. State is touched only on the render thread
// (Tick + both draw paths), like the switcher/manager state above.
static std::atomic<bool> g_dcOpen{false};      // direct-connect box open?
static std::string       g_dcInput;            // typed "ip[:port]" (digits . : only)
static std::string       g_dcError;            // last parse error (shown red); "" = none
static bool              g_dcPrimed = false;   // first-frame key latch done? (swallows the '6')
static const size_t      kDcMax = 21;          // "255.255.255.255:65535"

// Case-insensitive substring test. `needleLower` MUST already be lowercase (g_trkQuery
// is built lowercased); each haystack char is folded on the fly so there's no locale /
// tolower() dependency and no allocation.
static bool ContainsCI(const std::string& hay, const std::string& needleLower) {
    const size_t n = hay.size(), m = needleLower.size();
    if (m == 0) return true;
    if (m > n)  return false;
    for (size_t i = 0; i + m <= n; ++i) {
        size_t j = 0;
        for (; j < m; ++j) {
            char c = hay[i + j];
            if (c >= 'A' && c <= 'Z') c += 32;      // fold to lowercase
            if (c != needleLower[j]) break;
        }
        if (j == m) return true;
    }
    return false;
}

// Rebuild g_trkView (the visible rows) from g_trk + the current search query, then
// re-clamp the cursor/scroll into the new, possibly-shorter list. Called on open and
// after every query edit. Empty query => every row is visible.
static void RebuildTrackView() {
    g_trkView.clear();
    g_trkView.reserve(g_trk.size());
    for (int i = 0; i < (int)g_trk.size(); ++i)
        if (g_trkQuery.empty() || ContainsCI(g_trk[i].rel, g_trkQuery))
            g_trkView.push_back(i);
    const int vn = (int)g_trkView.size();
    if (g_trkCursor >= vn) g_trkCursor = vn ? vn - 1 : 0;   // keep cursor in range
    if (g_trkCursor < 0)   g_trkCursor = 0;
    g_trkTop = 0;                                            // filter change -> back to top
}

// (Re)scan both trees into g_trk and open the manager. Active tracks come from
// mods\tracks, inactive from the store; deduped by rel (a rel present in both is an
// anomaly -> keep the active copy). staged starts == active (no pending change).
void OpenTrackManager() {
    if (!g_modsPath[0]) {
        Log("[trklib] cannot open - mods path unknown (run frostmod.exe so it writes frostmod_mods.txt).");
        SetStatus("track manager: mods path unknown", 4000);
        return;
    }
    std::string tracksRoot = std::string(g_modsPath) + "\\tracks";
    std::vector<std::string> active, inactive;
    FindPkzRecursive(tracksRoot, "", active);
    if (g_inactivePath[0]) FindPkzRecursive(g_inactivePath, "", inactive);

    g_trk.clear();
    for (auto& r : active) g_trk.push_back({ r, true, true });
    for (auto& r : inactive) {
        bool dup = false;
        for (auto& e : g_trk) if (_stricmp(e.rel.c_str(), r.c_str()) == 0) { dup = true; break; }
        if (dup) { Log("[trklib] '%s' is BOTH active and inactive - keeping the active copy.", r.c_str()); continue; }
        g_trk.push_back({ r, false, false });
    }
    std::sort(g_trk.begin(), g_trk.end(), [](const TrackEntry& a, const TrackEntry& b) {
        return _stricmp(a.rel.c_str(), b.rel.c_str()) < 0;
    });

    g_trkCursor = 0; g_trkTop = 0;
    g_trkQuery.clear(); g_trkSearch = false;    // fresh open: no filter, not typing
    RebuildTrackView();                         // g_trkView = every row (query empty)
    g_trkOpen.store(true);
    Log("[trklib] track manager opened - %zu tracks (%zu active, %zu inactive).",
        g_trk.size(), active.size(), g_trk.size() - active.size());
}

void CloseTrackManager() { g_trkOpen.store(false); }

// Create every missing directory along a file's parent path (kernel32 only, so no
// shell32 dependency). e.g. "...\FrostMod Inactive Tracks\motocross\X.pkz" creates the
// "motocross" folder. Already-exists is ignored.
static void EnsureDirTree(const char* filePath) {
    char dir[MAX_PATH];
    strncpy_s(dir, filePath, _TRUNCATE);
    char* slash = strrchr(dir, '\\');
    if (!slash) return;
    *slash = 0;                                 // dir = parent folder
    for (char* p = dir; *p; ++p) {
        if (*p == '\\' && p != dir) { *p = 0; CreateDirectoryA(dir, nullptr); *p = '\\'; }
    }
    CreateDirectoryA(dir, nullptr);
}

// Apply the staged toggles: move each changed .pkz between mods\tracks and the store,
// then (only if something actually moved) reload once so the game re-scans. A move that
// fails (e.g. the .pkz is held open because you're on that track) is logged and skipped,
// never fatal, and its stage is reverted so the list stays truthful.
void ApplyTrackChanges() {
    std::string tracksRoot = std::string(g_modsPath) + "\\tracks";
    int moved = 0, failed = 0, changed = 0;
    for (auto& e : g_trk) {
        if (e.staged == e.active) continue;
        ++changed;
        std::string activePath   = tracksRoot + "\\" + e.rel;
        std::string inactivePath = std::string(g_inactivePath) + "\\" + e.rel;
        const std::string& src = e.active ? activePath : inactivePath;   // deactivate: out of active
        const std::string& dst = e.active ? inactivePath : activePath;   // activate:   into active
        EnsureDirTree(dst.c_str());
        if (MoveFileExA(src.c_str(), dst.c_str(), MOVEFILE_COPY_ALLOWED)) {
            e.active = e.staged; ++moved;
            Log("[trklib] %s: %s", e.staged ? "ACTIVATED  " : "deactivated", e.rel.c_str());
        } else {
            e.staged = e.active; ++failed;                               // revert stage on failure
            Log("[trklib] MOVE FAILED (err %lu) for '%s' - skipped (file in use?).",
                GetLastError(), e.rel.c_str());
        }
    }

    CloseTrackManager();
    if (moved > 0) {
        Log("[trklib] applied: %d moved, %d failed - reloading.", moved, failed);
        RequestReload();                        // rebuild content lists live (its own status/bar)
        if (failed) SetStatus("track manager: some moves failed (see log)", 5000);
    } else if (changed > 0) {
        SetStatus("track manager: moves failed (see log)", 5000);
    } else {
        SetStatus("track manager: no changes", 3000);
    }
}

// ---------------------------------------------------------------------------
// TRACK SWITCHER load path (RE'd - see offsets.h RVA_TRK_*). fcn.1400BB510 loads the
// track named in the session config [0xE4B540] and re-enters the session; it takes
// NO args and re-derives the index by name-match, so we WRITE the name config (folder
// + resolver-name entry+0x33C) then call it ON THE GAME THREAD.
// ---------------------------------------------------------------------------
// POD + SEH: copy this entry's folder (+0x00) and resolver-name (+0x33C) into the
// session name config, exactly as the game does on a row-select.
static bool SB_WriteSessionCfg(const char* entry) {
    __try {
        char* cfg = (char*)(g_base + mxb::RVA_TRK_SESSION_CFG);
        const char* f = entry + mxb::TRK_FOLDER;
        const char* r = entry + mxb::TRK_RESOLVER_NAME;
        int i = 0; for (; i < 0x1F && f[i]; ++i) cfg[i]        = f[i]; cfg[i]        = 0; // +0x00 folder
        i = 0;     for (; i < 0x3F && r[i]; ++i) cfg[0x20 + i] = r[i]; cfg[0x20 + i] = 0; // +0x20 2nd name
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// POD + SEH: call the load-and-enter routine (no args). Runs on the game thread.
static void SB_CallLoadEnter() {
    __try { ((void (*)())(Code(mxb::RVA_TRK_LOAD_ENTER)))(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { Log("[switch] load+enter FAULTED - caught (state may be wrong)."); }
}

// Live switch is OFF unless frostmod_trackswitch.flag exists (set by --switch-live).
// fcn.1400BB510 manipulates the testing-menu widgets, so calling it MID-RIDE crashes
// (the fault can also land a frame later, past our SEH). Default: read + log only, so
// F8>3>Enter is always safe; arm the flag to test the real switch FROM THE TESTING
// MENU (where those widgets exist).
bool g_swLiveLoad = false;

// Switch the localhost map to the track at `idx`. Always logs the fields it would use
// (so +0x33C can be verified safely); only writes the config + calls the loader when
// the live-load flag is armed.
void LoadTrackByIndex(int idx) {
    uintptr_t arr = 0;
    SafeReadBytes((const char*)(g_base + mxb::RVA_TRACK_LIST), (char*)&arr, sizeof(arr));
    if (!arr) { Log("[switch] no track array pointer."); return; }
    char* entry = (char*)(arr + (size_t)idx * mxb::TRACK_STRIDE);

    char folder[80] = "", disp[80] = "", resolver[80] = "";
    SafeCopyStr(entry + mxb::TRK_FOLDER,        folder,   sizeof(folder));
    SafeCopyStr(entry + mxb::TRK_NAME,          disp,     sizeof(disp));
    SafeCopyStr(entry + mxb::TRK_RESOLVER_NAME, resolver, sizeof(resolver));
    Log("[switch] request #%d: folder='%s' disp='%s' resolver@0x33C='%s'", idx, folder, disp, resolver);

    if (!g_swLiveLoad) {
        Log("[switch] live load DISABLED (safe). fcn.1400BB510 crashes mid-ride - it needs the "
            "testing-menu state. Arm with 'frostmod.exe --switch-live' and try FROM THE TESTING MENU.");
        SetStatus("switch preview only (see log; --switch-live to arm)", 6000);
        return;
    }
    if (!SB_WriteSessionCfg(entry)) { Log("[switch] couldn't write session config."); return; }
    Log("[switch] LIVE: cfg set (+0x00='%s', +0x20='%s'); queuing load+enter on the game thread...",
        folder, resolver);
    EnqueueGameThreadTask([] {
        Log("[switch] -> fcn.1400BB510 (load+enter)...");
        SB_CallLoadEnter();
        Log("[switch] load+enter returned.");
    });
    char st[128]; sprintf_s(st, "switching to %s...", disp[0] ? disp : folder);
    SetStatus(st, 8000);
}

// (Re)read the game's loaded track array and open the switcher.
void OpenSwitcher() {
    int count = SafeReadInt((const int*)(g_base + mxb::RVA_TRACK_COUNT));
    if (count <= 0 || count > 100000) { Log("[switch] track count looks wrong (%d).", count);
        SetStatus("switcher: no tracks", 4000); return; }
    uintptr_t arr = 0;
    SafeReadBytes((const char*)(g_base + mxb::RVA_TRACK_LIST), (char*)&arr, sizeof(arr));
    if (!arr) { Log("[switch] no track array pointer."); return; }

    g_swNames.clear();
    g_swNames.reserve(count);
    for (int i = 0; i < count; ++i) {
        char nm[80] = "";
        SafeCopyStr((const char*)(arr + (size_t)i * mxb::TRACK_STRIDE) + mxb::TRK_NAME, nm, sizeof(nm));
        g_swNames.push_back(nm[0] ? nm : "(unnamed)");
    }
    g_swCursor = 0; g_swTop = 0;
    g_swOpen.store(true);
    Log("[switch] switcher opened - %d tracks. Up/Down, Enter=load, Esc=close.", count);
}
void CloseSwitcher() { g_swOpen.store(false); }

// ---------------------------------------------------------------------------
// DIRECT CONNECT (F8 > 6) - join a server by IP:port without the browser.
// PREVIEW step: parse + validate the endpoint and log it. The actual connect is NOT
// wired yet - see offsets.h "direct connect": 0xE53DE0 is connect OUTPUT (reset-to-
// sentinel, packed binary addr), not a settable target, and the real initiator is the
// engine command bus [0x566C48] cmd 0x389, which needs live menu state and an r8 input
// whose layout is still unknown (runtime dump pending). So DoDirectConnect no-ops.
// ---------------------------------------------------------------------------

// Parse "ip[:port]" into a dotted IPv4 + port. Accepts exactly four 0..255 octets and
// an optional :port (1..65535, default MXB_DEFAULT_PORT). Digits and dots only - the
// input box never lets letters in, so hostnames aren't handled here (resolve first).
// On any malformed field returns false and points *err at a short reason.
static bool ParseEndpoint(const std::string& in, char* host, size_t hostCap,
                          uint16_t* port, const char** err) {
    *err = nullptr;
    std::string h = in, p;
    size_t colon = in.rfind(':');
    if (colon != std::string::npos) { h = in.substr(0, colon); p = in.substr(colon + 1); }
    if (h.empty()) { *err = "enter an IP (e.g. 1.2.3.4:54200)"; return false; }

    int octets = 0, val = -1, digits = 0;             // walk h; a trailing sentinel flushes octet 4
    for (size_t i = 0; i <= h.size(); ++i) {
        char c = (i < h.size()) ? h[i] : '.';
        if (c == '.') {
            if (digits == 0 || val > 255) { *err = "bad IPv4 address"; return false; }
            ++octets; val = -1; digits = 0;
        } else if (c >= '0' && c <= '9') {
            val = (val < 0 ? 0 : val) * 10 + (c - '0');
            if (++digits > 3) { *err = "bad IPv4 address"; return false; }
        } else { *err = "IP: digits and dots only"; return false; }
    }
    if (octets != 4) { *err = "IPv4 needs 4 octets"; return false; }

    long portv = mxb::MXB_DEFAULT_PORT;
    if (!p.empty()) {
        portv = 0;
        for (char c : p) {
            if (c < '0' || c > '9') { *err = "bad port"; return false; }
            portv = portv * 10 + (c - '0');
            if (portv > 65535) { *err = "port > 65535"; return false; }
        }
        if (portv < 1) { *err = "bad port"; return false; }
    }
    strncpy_s(host, hostCap, h.c_str(), _TRUNCATE);
    *port = (uint16_t)portv;
    return true;
}

// PREVIEW-only (see offsets.h "direct connect" - CORRECTED MODEL): the connect is NOT
// "write a struct + call a function". 0xE53DE0 is connect OUTPUT (reset-to-sentinel,
// packed binary addr), nothing reads it to drive a socket. The real initiator is the
// engine command bus [0x566C48] cmd 0x389 (JOIN handler ~0x0F0Exx), which needs the
// live bus + menu state and an r8 input whose layout is still unknown (runtime dump
// pending). So for now we validate + log the endpoint and DO NOT touch memory or
// dispatch anything. Wiring the bus call is the next step once the r8 format is known.
void DoDirectConnect(const char* host, uint16_t port) {
    Log("[connect] target %s:%u parsed OK - NOT dispatched. Connect goes via the engine "
        "command bus [RVA 0x%zx] cmd 0x%x (needs live menu state + the r8 input layout, "
        "RE pending); 0xE53DE0 is connect OUTPUT, not a settable target. Preview only.",
        host, port, (size_t)mxb::RVA_CMD_BUS_PTR, mxb::CMD_JOIN);
    char st[112]; sprintf_s(st, "direct connect: %s:%u parsed (dispatch pending RE - see log)", host, port);
    SetStatus(st, 6000);
}

// Enter pressed in the box: parse; on error keep the box open (so it can be fixed),
// otherwise close and fire the connect.
static void AttemptDirectConnect() {
    char host[16] = "";
    uint16_t port = 0;
    const char* err = nullptr;
    if (!ParseEndpoint(g_dcInput, host, sizeof(host), &port, &err)) {
        g_dcError = err ? err : "invalid";
        Log("[connect] rejected '%s': %s", g_dcInput.c_str(), g_dcError.c_str());
        return;
    }
    g_dcOpen.store(false);                 // close before firing (DoDirectConnect owns feedback)
    DoDirectConnect(host, port);
}

void OpenDirectConnect() {
    g_dcInput.clear();
    g_dcError.clear();
    g_dcPrimed = false;                    // first dc frame latches held keys (swallows the menu '6')
    g_dcOpen.store(true);
    Log("[connect] direct connect: type IP[:port], Enter=connect, Esc=cancel (default port %u).",
        (unsigned)mxb::MXB_DEFAULT_PORT);
}
void CloseDirectConnect() { g_dcOpen.store(false); }

// ---------------------------------------------------------------------------
// BIKE MODEL SWAP (F8 menu > 3) - swap a bike's model (its whole file set) for another.
// In MX Bikes a bike lives at <mods>\bikes\<Bike>\ as loose files. A "model" is the ENTIRE
// set of top-level files: model.edf (the mesh) PLUS its .hrc/.cfg lineup/alignment - those
// are tuned to that specific mesh, so the whole set travels together. Only the paints\
// subfolder (universal liveries) stays put across a swap. We keep a per-bike library of
// alternative models at <Bike>\FrostMod Models\<Variant>\ (each variant is a FOLDER holding
// a full file set) plus an "_active.txt" marker naming the live one. Swapping MOVES the
// current file set into the library (auto-backup => reversible) and MOVES the chosen
// variant's set into the bike root, then reloads. Invariant: the ACTIVE variant's files are
// the loose files in the bike root; every OTHER variant is a folder in the library.
// Two-level list (pick bike, then variant). State is touched only on the render thread
// (Tick + draw), like the other panels above - no lock needed.
// ---------------------------------------------------------------------------
static std::atomic<bool> g_msOpen{false};       // model-swap panel open?
static int   g_msLevel = 0;                      // 0 = bike picker, 1 = variant picker
static std::vector<std::string> g_msBikes;       // bike folder names that contain a model.edf
static int   g_msBikeCursor = 0, g_msBikeTop = 0;
static std::string g_msBike;                     // chosen bike folder name (at level 1)
static std::vector<std::string> g_msVars;        // variant names for g_msBike (row 0 = active)
static int   g_msVarCursor = 0, g_msVarTop = 0;
static const char* kMsLibDir   = "FrostMod Models";  // per-bike model library folder
static const char* kMsMarker   = "_active.txt";      // names the active variant
static const char* kMsOriginal = "Original";         // name given to the model captured on first swap

// Model sync is opt-in because bike swaps create temporary bike folders before the game's
// startup scan. Changing it while the game is running cannot safely change that scan.
static frostmod::bikesync::ShadowIndex g_bmsShadows;
static std::mutex g_bmsMutex;
static std::map<std::string, std::string> g_bmsActiveId;
static frostmod::bikesync::RemapTable g_bmsTable;
static SRWLOCK g_bmsTableLock = SRWLOCK_INIT;
static std::atomic<bool> g_bmsHooksReady{false};
static uint64_t g_modelSyncPending = 0;
static int g_modelSyncPendingKey[mxb::VEHICLE_MAX] = {};

static void QueueModelSyncRebuild(int slot, int key) {
    if (slot < 0 || slot >= mxb::VEHICLE_MAX || slot >= 64 || !key) return;
    g_modelSyncPending |= 1ull << slot;
    g_modelSyncPendingKey[slot] = key;
}

static void DropModelSyncPending(int slot) {
    if (slot < 0 || slot >= mxb::VEHICLE_MAX || slot >= 64) return;
    g_modelSyncPending &= ~(1ull << slot);
    g_modelSyncPendingKey[slot] = 0;
}

static void DropStaleModelSyncPending(int slot, int key) {
    if (slot < 0 || slot >= mxb::VEHICLE_MAX || slot >= 64) return;
    if ((g_modelSyncPending & (1ull << slot)) && g_modelSyncPendingKey[slot] != key) {
        DropModelSyncPending(slot);
    }
}

static std::string MsBikesRoot()                         { return std::string(g_modsPath) + "\\bikes"; }
static std::string MsBikeDir(const std::string& b)       { return MsBikesRoot() + "\\" + b; }
static std::string MsLibDir(const std::string& b)        { return MsBikeDir(b) + "\\" + kMsLibDir; }
static std::string MsActiveEdf(const std::string& b)     { return MsBikeDir(b) + "\\model.edf"; }
static std::string MsVariantDir(const std::string& b, const std::string& n) {
    return MsLibDir(b) + "\\" + n;
}
static bool MsFileExists(const std::string& p) {
    DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool MsDirExists(const std::string& p) {
    DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
// Top-level FILE names (not subfolders) directly inside `dir`. These are a bike's model
// files (model.edf + .hrc/.cfg); the paints\ / FrostMod Models\ subfolders are skipped.
static void MsListFiles(const std::string& dir, std::vector<std::string>& out) {
    out.clear();
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        out.push_back(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

// ---------------------------------------------------------------------------
// BIKE MODEL SYNC - startup shadow folders
//
// A shadow is a second bike-list entry with the real bike's non-visual files (therefore
// the same physics) and one library variant's visual files. The detours below substitute
// that entry only while the game builds a remote rider's gfx objects.
// ---------------------------------------------------------------------------
static const char* kBmsMarker = "_modelsync.txt";

static bool BmsReadFile(const std::string& path, std::string& out) {
    out.clear();
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) != 0 && out.size() <= sizeof(buf); )
        out.append(buf, n);
    const bool ok = ferror(f) == 0 && out.size() <= sizeof(buf);
    fclose(f);
    return ok;
}

static bool BmsMarkerOf(const std::string& dir, std::string& bike, std::string& id) {
    std::string text;
    return BmsReadFile(dir + "\\" + kBmsMarker, text) &&
           frostmod::bikesync::ParseMarker(text, bike, id);
}

static void BmsListDirs(const std::string& dir, std::vector<std::string>& out) {
    out.clear();
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.' || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        out.push_back(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
        return _stricmp(a.c_str(), b.c_str()) < 0;
    });
}

struct BmsStamp { std::string name; uint64_t size; uint64_t mtime; };
struct BmsHashCache { std::vector<BmsStamp> stamps; std::string id; };
static std::map<std::string, BmsHashCache> g_bmsHashCache;

static bool BmsSameStamps(const std::vector<BmsStamp>& a, const std::vector<BmsStamp>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].name != b[i].name || a[i].size != b[i].size || a[i].mtime != b[i].mtime)
            return false;
    return true;
}

// Hash in canonical name order but open the spelling that exists on disk. The stamp cache
// avoids re-reading a large model.edf when startup checks an unchanged active id.
static std::string BmsModelId(const std::string& bike, const std::string& dir, bool cache) {
    std::vector<std::string> files;
    MsListFiles(dir, files);
    const std::vector<std::string> order = frostmod::bikesync::CanonicalVisualOrder(files);
    if (std::find(order.begin(), order.end(), "model.edf") == order.end()) return "";

    std::map<std::string, std::string> actual;
    for (const std::string& file : files)
        if (frostmod::bikesync::IsVisualFile(file)) actual[frostmod::bikesync::Lower(file)] = file;

    std::vector<BmsStamp> stamps;
    for (const std::string& lower : order) {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        const std::string path = dir + "\\" + actual[lower];
        if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &data)) return "";
        ULARGE_INTEGER size{}, time{};
        size.LowPart = data.nFileSizeLow; size.HighPart = data.nFileSizeHigh;
        time.LowPart = data.ftLastWriteTime.dwLowDateTime;
        time.HighPart = data.ftLastWriteTime.dwHighDateTime;
        stamps.push_back({lower, size.QuadPart, time.QuadPart});
    }

    const std::string cacheKey = frostmod::bikesync::Lower(dir);
    if (cache) {
        std::lock_guard<std::mutex> lk(g_bmsMutex);
        const auto it = g_bmsHashCache.find(cacheKey);
        if (it != g_bmsHashCache.end() && BmsSameStamps(it->second.stamps, stamps)) return it->second.id;
    }

    frostmod::bikesync::IdBuilder hash;
    hash.Begin(bike);
    unsigned char buf[64 * 1024];
    for (size_t i = 0; i < order.size(); ++i) {
        hash.File(order[i], stamps[i].size);
        const std::string path = dir + "\\" + actual[order[i]];
        FILE* f = nullptr;
        if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return "";
        bool ok = true;
        for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) != 0; ) hash.Bytes(buf, n);
        if (ferror(f)) ok = false;
        fclose(f);
        if (!ok) return "";
    }
    const std::string id = hash.Finish();
    if (cache) {
        std::lock_guard<std::mutex> lk(g_bmsMutex);
        g_bmsHashCache[cacheKey] = {stamps, id};
    }
    return id;
}

static bool BmsLinkOrCopy(const std::string& from, const std::string& to) {
    if (MsFileExists(to)) return true;
    if (CreateHardLinkA(to.c_str(), from.c_str(), nullptr)) return true;
    return CopyFileA(from.c_str(), to.c_str(), TRUE) != FALSE;
}

static bool BmsLinkSet(const std::string& fromDir, const std::string& toDir,
                       const std::vector<std::string>& files) {
    for (const std::string& file : files)
        if (!BmsLinkOrCopy(fromDir + "\\" + file, toDir + "\\" + file)) return false;
    return true;
}

static bool BmsLinkPaints(const std::string& bikeDir, const std::string& shadowDir) {
    const std::string from = bikeDir + "\\paints", to = shadowDir + "\\paints";
    if (!MsDirExists(from)) return true;
    if (!MsDirExists(to) && !CreateDirectoryA(to.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;
    std::vector<std::string> files;
    MsListFiles(from, files);
    return BmsLinkSet(from, to, files);
}

// This knows the exact shallow shape we create, so cleanup of a marked shadow or a failed
// half-build never recursively follows or removes an unrelated directory.
static bool BmsRemoveShadow(const std::string& dir) {
    std::vector<std::string> files;
    MsListFiles(dir + "\\paints", files);
    for (const std::string& file : files) DeleteFileA((dir + "\\paints\\" + file).c_str());
    RemoveDirectoryA((dir + "\\paints").c_str());
    MsListFiles(dir, files);
    for (const std::string& file : files) DeleteFileA((dir + "\\" + file).c_str());
    return RemoveDirectoryA(dir.c_str()) != FALSE;
}

static bool BmsWriteMarker(const std::string& dir, const std::string& bike, const std::string& id) {
    const std::string text = frostmod::bikesync::BuildMarker(bike, id);
    FILE* f = nullptr;
    if (fopen_s(&f, (dir + "\\" + kBmsMarker).c_str(), "wb") != 0 || !f) return false;
    const bool wrote = fwrite(text.data(), 1, text.size(), f) == text.size();
    const bool closed = fclose(f) == 0;
    return wrote && closed;
}

static void BikeSyncMaterialize() {
    using namespace frostmod::bikesync;
    g_bmsShadows.Clear();
    { std::lock_guard<std::mutex> lk(g_bmsMutex); g_bmsActiveId.clear(); }
    int ready = 0, removed = 0;
    if (g_game != &GAME_MXB) { Log("[modelsync] 0 shadow bike folder(s) ready, 0 removed"); return; }
    if (!g_modsPath[0]) { Log("[modelsync] 0 shadow bike folder(s) ready, 0 removed"); return; }
    const std::string root = MsBikesRoot();
    std::vector<std::string> bikes;
    BmsListDirs(root, bikes);

    if (!g_rsOn.load()) {
        for (const std::string& name : bikes) {
            if (!LooksLikeShadow(name)) continue;
            std::string bike, id;
            const std::string dir = root + "\\" + name;
            if (BmsMarkerOf(dir, bike, id) && BmsRemoveShadow(dir)) ++removed;
        }
        Log("[modelsync] %d shadow bike folder(s) ready, %d removed", ready, removed);
        return;
    }

    std::set<std::string> wanted;
    for (const std::string& bike : bikes) {
        if (LooksLikeShadow(bike)) continue;
        const std::string bikeDir = root + "\\" + bike;
        const std::string libDir = bikeDir + "\\" + kMsLibDir;
        if (!MsDirExists(libDir)) continue;
        const std::string active = BmsModelId(bike, bikeDir, true);
        if (!active.empty()) {
            std::lock_guard<std::mutex> lk(g_bmsMutex);
            g_bmsActiveId[Lower(bike)] = active;
        }
        std::vector<std::string> rootFiles, variants;
        MsListFiles(bikeDir, rootFiles);
        BmsListDirs(libDir, variants);
        for (const std::string& variant : variants) {
            if ((int)wanted.size() >= kMaxShadowFolders) break;
            const std::string variantDir = libDir + "\\" + variant;
            std::vector<std::string> variantFiles;
            MsListFiles(variantDir, variantFiles);
            const ShadowPlan plan = PlanShadow(rootFiles, variantFiles);
            if (!plan.ok) continue;
            const std::string id = BmsModelId(bike, variantDir, false);
            if (id.empty()) continue;
            const std::string name = ShadowName(bike, id), dir = root + "\\" + name;
            const std::string wantedKey = Lower(name);
            if (wanted.count(wantedKey)) continue;

            bool ok = false;
            if (MsDirExists(dir)) {
                std::string markedBike, markedId;
                if (!BmsMarkerOf(dir, markedBike, markedId)) {
                    Log("[modelsync] %s exists without a valid marker - left alone", dir.c_str());
                    continue;
                }
                if (_stricmp(markedBike.c_str(), bike.c_str()) != 0 || markedId != id) {
                    Log("[modelsync] %s has a marker for a different model - left alone", dir.c_str());
                    wanted.insert(wantedKey); // an id8 collision must not delete the occupied folder below
                    continue;
                }
                ok = BmsLinkPaints(bikeDir, dir);
            } else if (CreateDirectoryA(dir.c_str(), nullptr)) {
                ok = BmsLinkSet(bikeDir, dir, plan.fromRoot) &&
                     BmsLinkSet(variantDir, dir, plan.fromVariant) &&
                     BmsLinkPaints(bikeDir, dir) && BmsWriteMarker(dir, bike, id);
                if (!ok) BmsRemoveShadow(dir);
            }
            if (!ok) {
                Log("[modelsync] could not prepare %s (error %lu)", dir.c_str(), GetLastError());
                continue;
            }
            wanted.insert(wantedKey);
            g_bmsShadows.Set(bike, id, name);
            ++ready;
        }
    }

    BmsListDirs(root, bikes);
    for (const std::string& name : bikes) {
        if (!LooksLikeShadow(name) || wanted.count(Lower(name))) continue;
        std::string bike, id;
        const std::string dir = root + "\\" + name;
        if (BmsMarkerOf(dir, bike, id) && BmsRemoveShadow(dir)) ++removed;
    }
    Log("[modelsync] %d shadow bike folder(s) ready, %d removed", ready, removed);
}
// Move each named file from srcDir to dstDir (created if needed). All-or-nothing: on the
// first failure the ones already moved are moved back and it returns false.
static bool MsMoveSet(const std::string& srcDir, const std::string& dstDir,
                      const std::vector<std::string>& files, const char* what) {
    EnsureDirTree((dstDir + "\\x").c_str());                  // ensure dstDir exists
    std::vector<std::string> done;
    for (const auto& f : files) {
        std::string s = srcDir + "\\" + f, d = dstDir + "\\" + f;
        if (MoveFileExA(s.c_str(), d.c_str(), MOVEFILE_COPY_ALLOWED)) { done.push_back(f); continue; }
        Log("[model] %s MOVE failed (err %lu): %s -> %s (model in use? exit the bike first).",
            what, GetLastError(), s.c_str(), d.c_str());
        for (const auto& g : done) {                          // undo the ones we already moved
            std::string bs = dstDir + "\\" + g, bd = srcDir + "\\" + g;
            MoveFileExA(bs.c_str(), bd.c_str(), MOVEFILE_COPY_ALLOWED);
        }
        return false;
    }
    return true;
}
// Read the active-variant marker; "" when the bike has never been swapped (its loose files
// are still the un-captured original set).
static std::string MsReadActive(const std::string& bike) {
    std::string mk = MsLibDir(bike) + "\\" + kMsMarker;
    FILE* f = nullptr; fopen_s(&f, mk.c_str(), "rb");
    if (!f) return "";
    char buf[128] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f); fclose(f);
    buf[n] = 0;
    size_t L = strlen(buf);
    while (L && (buf[L-1]=='\n' || buf[L-1]=='\r' || buf[L-1]==' ' || buf[L-1]=='\t')) buf[--L] = 0;
    return std::string(buf);
}
static void MsWriteActive(const std::string& bike, const std::string& name) {
    EnsureDirTree((MsLibDir(bike) + "\\x").c_str());     // ensure the library folder exists
    std::string mk = MsLibDir(bike) + "\\" + kMsMarker;
    FILE* f = nullptr; fopen_s(&f, mk.c_str(), "wb");
    if (!f) { Log("[model] could not write marker %s", mk.c_str()); return; }
    fwrite(name.c_str(), 1, name.size(), f); fclose(f);
}

// Scan <mods>\bikes for subfolders that are model-swappable, sorted. A bike qualifies if
// it has a loose model.edf (a real bike) OR a "FrostMod Models" library folder. The library
// check matters when the ACTIVE variant is an Original whose set has no loose model.edf (e.g.
// the stock mesh lives in a .pkz): without it, swapping back to Original would drop the bike
// off the list and leave its remaining variants unreachable.
static void MsScanBikes() {
    g_msBikes.clear();
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((MsBikesRoot() + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        std::string bike = fd.cFileName;
        if (frostmod::bikesync::LooksLikeShadow(bike)) continue;
        if (MsFileExists(MsActiveEdf(bike)) || MsDirExists(MsLibDir(bike)))
            g_msBikes.push_back(bike);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    std::sort(g_msBikes.begin(), g_msBikes.end(),
              [](const std::string& a, const std::string& b){ return _stricmp(a.c_str(), b.c_str()) < 0; });
}

// Build the variant list for `bike`: row 0 is the ACTIVE variant (marker name, or
// "Original" if never swapped); the rest are the library's subfolders (the inactive ones).
static void MsScanVariants(const std::string& bike) {
    g_msVars.clear();
    std::string active = MsReadActive(bike);
    std::string activeLabel = active.empty() ? kMsOriginal : active;
    g_msVars.push_back(activeLabel);                          // row 0 = active
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((MsLibDir(bike) + "\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == '.') continue;
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;     // variant = subfolder
            std::string name = fd.cFileName;
            if (_stricmp(name.c_str(), activeLabel.c_str()) == 0) continue;      // active is already row 0
            g_msVars.push_back(name);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (g_msVars.size() > 2)                                  // sort the inactive tail; keep active first
        std::sort(g_msVars.begin() + 1, g_msVars.end(),
                  [](const std::string& a, const std::string& b){ return _stricmp(a.c_str(), b.c_str()) < 0; });
    g_msVarCursor = 0; g_msVarTop = 0;
}

// Swap `bike`'s model (whole file set) to variant `target`. Auto-backs-up the current set
// into the library (reversible) and moves the target's set in; on any move failure rolls
// back and aborts without a broken bike. Reloads on success. Runs on the render thread.
static void MsApply(const std::string& bike, const std::string& target) {
    std::string active = MsReadActive(bike);
    std::string activeLabel = active.empty() ? kMsOriginal : active;
    if (_stricmp(target.c_str(), activeLabel.c_str()) == 0) {
        SetStatus("model swap: already active", 3000);
        return;
    }
    std::string rootDir   = MsBikeDir(bike);                    // <Bike>\ (holds the live set)
    std::string backupDir = MsVariantDir(bike, activeLabel);    // where the current set is parked
    std::string targetDir = MsVariantDir(bike, target);         // the variant to bring in
    if (!MsDirExists(targetDir) || !MsFileExists(targetDir + "\\model.edf")) {
        Log("[model] variant '%s' invalid (need %s\\model.edf).", target.c_str(), targetDir.c_str());
        SetStatus("model swap: variant missing model.edf (see log)", 5000);
        return;
    }
    std::vector<std::string> rootFiles, targetFiles;
    MsListFiles(rootDir,   rootFiles);                          // current model files to back up
    MsListFiles(targetDir, targetFiles);                       // variant files to bring in
    // Preserve the target's id before its files move so "same as mine" stays current.
    const std::string targetId = g_rsOn.load() ? BmsModelId(bike, targetDir, false) : std::string();
    // 1) back up the current set into the library (all-or-nothing; MsMoveSet rolls itself back).
    if (!rootFiles.empty() && !MsMoveSet(rootDir, backupDir, rootFiles, "backup")) {
        SetStatus("model swap: files in use - exit the bike first", 6000);
        return;
    }
    // 2) move the variant's set into the bike root.
    if (!MsMoveSet(targetDir, rootDir, targetFiles, "activate")) {
        MsMoveSet(backupDir, rootDir, rootFiles, "rollback");  // restore the backed-up set
        SetStatus("model swap failed - rolled back (see log)", 6000);
        return;
    }
    MsWriteActive(bike, target);
    if (g_rsOn.load()) {
        std::lock_guard<std::mutex> lk(g_bmsMutex);
        const std::string key = frostmod::bikesync::Lower(bike);
        if (!targetId.empty()) {
            g_bmsActiveId[key] = targetId;
        } else {
            g_bmsActiveId.erase(key);
        }
    }
    Log("[model] %s: model set '%s' -> '%s' (%zu files) - reloading.",
        bike.c_str(), activeLabel.c_str(), target.c_str(), targetFiles.size());
    SetStatus("model swapped - reloading", 4000);
    g_msOpen.store(false);
    RequestReload();
    // The files and the catalogs are updated; the live machine is not. Tell the player to
    // switch bike category away and back. (v0.9.9 re-applied it for them and crashed the
    // game doing so - see the bike-apply block.)
    NoteModelNeedsCategorySwitch(bike.c_str(), "F8 model swap");
}

void OpenModelSwap() {
    if (!g_modsPath[0]) {
        Log("[model] cannot open - mods path unknown (run frostmod.exe so it writes frostmod_mods.txt).");
        SetStatus("model swap: mods path unknown", 4000);
        return;
    }
    MsScanBikes();
    g_msLevel = 0; g_msBikeCursor = 0; g_msBikeTop = 0;
    g_msBike.clear(); g_msVars.clear();
    g_msOpen.store(true);
    Log("[model] model swap opened - %zu bike(s) under %s.", g_msBikes.size(), MsBikesRoot().c_str());
}
void CloseModelSwap() { g_msOpen.store(false); }

static int  g_sbRow = 0;           // running row index within the current populate pass
static int  g_sbHexLeft = 0;       // hex windows still to dump this pass
static int  g_sbHidden = 0;        // rows hidden in the pass currently being built
static int  g_sbLastRows = -1;     // last tally reported, so a settled list stays quiet
static int  g_sbLastHidden = -1;

// Per-row [srv] dumping. OFF unless frostmod_srvdebug.flag exists (--srv-debug).
//
// This function runs inside the server-list populate loop, which the game re-runs
// continuously while the browser is open - so a line per row per pass is a line per
// server per repaint. Measured on a normal browse: 8,569 log lines in a single second,
// and 16.5 MB of a 17.4 MB log, every byte of it a synchronous write on the game's own
// thread. What anyone actually reads out of that log is the tally, so the tally is what
// it writes by default, and only when it changes.
bool g_srvVerbose = false;
// When true, matching rows are actually skipped (hidden) via the game's own row-skip
// label; when false the hook is a read-only PREVIEW (logs [srv] but hides nothing).
bool g_sbHideEnabled = true;

// What the game's browser received from the master, handed to MXB App (see masterlist.h).
// One vector per populate pass; the pass that just ended is published when the next one starts,
// and only when it differs from the last one written, so a browser sitting still writes nothing.
static std::vector<frostmod::masterlist::Row> g_mlPass, g_mlLast;

static void MasterListPublish() {
    if (g_standalone || g_mlPass.empty() || g_mlPass == g_mlLast || !g_logPath[0]) return;
    std::string path = g_logPath;
    if (size_t s = path.find_last_of("\\/"); s != std::string::npos) path.resize(s + 1);
    else path.clear();
    const std::string tmp = path + "frostmod_masterlist.tmp";
    path += frostmod::masterlist::kFileName;
    const uint64_t ms = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const std::string text = frostmod::masterlist::Serialize(g_mlPass, ms);
    FILE* f = nullptr;
    if (fopen_s(&f, tmp.c_str(), "wb") != 0 || !f) return;
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    fclose(f);
    if (ok && MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        g_mlLast = g_mlPass;
        Log("[masterlist] published %zu server(s) for MXB App", g_mlLast.size());
    }
}

// The asm stub calls this once per server row at the LOOP TOP (0x0AB960), BEFORE the
// row is written to the widget (the first setCellText @ 0x0ABA03). Args: index = r14
// (0-based row index within this pass), gameRsp = rsp at the hook. The per-pass record
// lives at gameRsp + index*stride (name @ +0x86, cap @ +0xC8, current @ +0xCC, ping @
// +0xDC). We read + log it and RETURN true to HIDE - the stub then jmps to 0x0ACE68,
// so the game skips straight to the loop increment and NEVER writes any cell for this
// row, i.e. the row is never created (same as the game's own name-search filter). We
// never write to the record.
extern "C" bool SB_SuppressRow(uint64_t index, void* gameRsp) {
    if (!gameRsp) return false;
    char* base = (char*)gameRsp + (size_t)index * mxb::SBE_STRIDE;   // this row's record

    if (index == 0) {                                // new populate pass (r14 restarts at 0)
        // Report the pass that just ended. There is no end-of-pass hook, so the next
        // pass starting is how we learn the last one finished - and reporting only a
        // changed tally keeps a browser that is sitting still completely silent.
        if (g_sbRow > 0 && (g_sbRow != g_sbLastRows || g_sbHidden != g_sbLastHidden)) {
            Log("[srv] %d server(s), %d hidden (%s)", g_sbRow, g_sbHidden,
                g_sbHideEnabled ? "hiding cheat/ad spam" : "PREVIEW - nothing hidden");
            g_sbLastRows = g_sbRow;
            g_sbLastHidden = g_sbHidden;
        }
        g_sbRow = 0;
        g_sbHidden = 0;
        g_sbHexLeft = g_srvVerbose ? 1 : 0;          // one hex window to re-confirm the record
        if (g_srvVerbose)
            Log("[srv] ===== server-list pass (%s) =====",
                g_sbHideEnabled ? "hiding cheat/ad spam" : "PREVIEW - nothing hidden");
    }

    char raw[0xE0];
    size_t n = SafeReadBytes(base, raw, sizeof(raw));

    SBNums nums = SafeReadSBNums(base);              // .players=+0xCC(current) .maxPlayers=+0xC8(cap)
    int ping = SafeReadInt((const int*)(base + mxb::SBE_PING));
    bool pingUnresolved = ((uint32_t)ping == mxb::SBE_PING_UNJOINABLE);

    char name[128] = "";
    SafeCopyStr(base + mxb::SBE_NAME, name, sizeof(name));           // name @ +0x86

    frostmod::serverfilter::ServerInfo si;
    si.name       = name;
    si.players    = nums.players;                    // current
    si.maxPlayers = nums.maxPlayers;                 // capacity
    si.unjoinable = false;   // ping is unresolved at build time ("---" for all) -> don't filter on it
    std::string why = frostmod::serverfilter::ShouldHide(si);
    bool hide = !why.empty() && g_sbHideEnabled;

    if (g_srvVerbose) {
        char pingStr[16];
        if (pingUnresolved) strcpy_s(pingStr, "---"); else sprintf_s(pingStr, "%d", ping);
        const char* tag = hide ? "HIDE" : (why.empty() ? "keep" : "WOULD-HIDE(preview)");
        Log("[srv] #%02llu '%s' cur=%d cap=%d ping=%s | %s%s%s",
            (unsigned long long)index, si.name.c_str(), nums.players, nums.maxPlayers, pingStr,
            tag, why.empty() ? "" : ": ", why.c_str());
    }

    if (g_sbHexLeft > 0) { LogHexWindow(raw, n); --g_sbHexLeft; }
    if (hide) ++g_sbHidden;
    ++g_sbRow;
    return hide;
}

// We hook the per-server LOOP TOP (0x0AB960: `cmp byte [0x4C8F60], r12b`) with a
// MinHook detour to a hand-built stub that reads r14 (the index) + rsp, calls
// SB_SuppressRow, restores all registers/flags byte-for-byte, then:
//   * hide -> jmp 0x0ACE68  (loop increment; no cell is written -> row never created)
//   * keep -> run the original cmp via the trampoline, continue normally
// This is BEFORE the row-creating setCellText (0x0ABA03), which is the only place a
// row can be suppressed (a cell-write auto-extends the widget - there is no addRow).
void* g_sbTramp = nullptr;

bool InstallServerFilterHook() {
    // Hook the loop TOP, confirmed by SB_POPULATE_LOOP_BYTES (the `cmp byte [rip+..], r12b`)
    // before anything is written.
    const uintptr_t target     = Code(mxb::RVA_SB_POPULATE_LOOP);
    const uintptr_t skipTarget = Code(mxb::RVA_SB_ROW_SKIP_TGT);
    if (!target || !CodeMatches(mxb::RVA_SB_POPULATE_LOOP, mxb::SB_POPULATE_LOOP_BYTES,
                                sizeof(mxb::SB_POPULATE_LOOP_BYTES))) {
        Log("[filter] could NOT locate the browser loop-top on this build - filter NOT "
            "installed (mod reload is unaffected). The server-browser code differs from "
            "offsets.h; send frostmod.log to update it.");
        return false;
    }

    if (g_unloading.load()) { Log("[filter] not installed: the plugin is unloading"); return false; }
    auto stub = (unsigned char*)VirtualAlloc(nullptr, 0x100, MEM_COMMIT | MEM_RESERVE,
                                             PAGE_EXECUTE_READWRITE);
    if (!stub) { Log("[filter] stub alloc failed"); return false; }

    // register the hook first so MinHook builds the trampoline (detour = our stub);
    // we then fill the stub bytes (which reference the trampoline), then enable.
    if (MH_CreateHook((void*)target, stub, &g_sbTramp) != MH_OK) {
        Log("[filter] MH_CreateHook failed @ RVA 0x%zx", (size_t)(target - g_base));
        VirtualFree(stub, 0, MEM_RELEASE); return false;
    }

    size_t o = 0;
    auto b  = [&](unsigned char x){ stub[o++] = x; };
    auto b8 = [&](uint64_t v){ for (int i = 0; i < 8; ++i) b((unsigned char)(v >> (i * 8))); };
    // Save volatiles+flags, call SB_SuppressRow(r14 index, gameRsp) to LOG + decide,
    // restore everything, then branch on the returned hide flag. rsp is parked in RBP
    // (non-volatile -> callee must preserve it); a volatile reg would be corrupted by
    // the callback's work (Log/std::string/regex). r14 (the loop index) is nonvolatile
    // and read before the call. 9 pushes = 0x48, so game_rsp = rsp+0x48.
    b(0x50);                                             // push rax
    b(0x51);b(0x52);b(0x41);b(0x50);b(0x41);b(0x51);     // push rcx,rdx,r8,r9
    b(0x41);b(0x52);b(0x41);b(0x53);                     // push r10,r11
    b(0x9C);                                             // pushfq
    b(0x55);                                             // push rbp   (save caller's rbp)
    b(0x44);b(0x89);b(0xF1);                             // mov ecx,r14d  (arg1 = row index, zero-extended)
    b(0x48);b(0x8D);b(0x54);b(0x24);b(0x48);             // lea rdx,[rsp+0x48]  (arg2 = game_rsp)
    b(0x48);b(0x89);b(0xE5);                             // mov rbp,rsp   (park rsp in rbp; survives the call)
    b(0x48);b(0x83);b(0xE4);b(0xF0);                     // and rsp,-16   (align)
    b(0x48);b(0x83);b(0xEC);b(0x20);                     // sub rsp,0x20  (shadow)
    b(0x48);b(0xB8);b8((uint64_t)&SB_SuppressRow);       // mov rax, &SB_SuppressRow
    b(0xFF);b(0xD0);                                     // call rax  (bool hide -> al)
    b(0x48);b(0x89);b(0xEC);                             // mov rsp,rbp   (restore rsp -> saved-rbp slot)
    b(0x5D);                                             // pop rbp    (restore caller's rbp)
    b(0x84);b(0xC0);                                     // test al,al   (al = hide; rax not yet restored)
    size_t jnzPos = o;
    b(0x75);b(0x00);                                     // jnz .hide  (rel8 patched below)
    // ---- KEEP path: restore flags+regs, continue into the original loop top (trampoline) ----
    size_t keepStart = o;
    b(0x9D);                                             // popfq
    b(0x41);b(0x5B);b(0x41);b(0x5A);b(0x41);b(0x59);b(0x41);b(0x58);b(0x5A);b(0x59);b(0x58); // pop r11..rax
    b(0xFF);b(0x25);b(0x00);b(0x00);b(0x00);b(0x00);     // jmp [rip+0] -> tramp slot
    b8((uint64_t)g_sbTramp);                             // tramp slot
    // ---- HIDE path: restore flags+regs, jmp the game's own row-skip label ----
    stub[jnzPos + 1] = (unsigned char)(o - keepStart);   // patch jnz rel8 to here
    b(0x9D);                                             // popfq
    b(0x41);b(0x5B);b(0x41);b(0x5A);b(0x41);b(0x59);b(0x41);b(0x58);b(0x5A);b(0x59);b(0x58); // pop r11..rax
    b(0xFF);b(0x25);b(0x00);b(0x00);b(0x00);b(0x00);     // jmp [rip+0] -> skip slot
    b8(skipTarget);                                      // 0x0ACE68 (row-skip: row never created)

    if (MH_EnableHook((void*)target) != MH_OK) {
        Log("[filter] MH_EnableHook failed @ RVA 0x%zx", (size_t)(target - g_base));
        return false;
    }
    Log("[filter] server-filter hook LIVE @ loop-top RVA 0x%zx. "
        "Mode=%s -> jmp RVA 0x%zx (skip before row-create). [srv]: HIDE=removed, keep=shown.",
        (size_t)(target - g_base),
        g_sbHideEnabled ? "HIDE" : "PREVIEW",
        (size_t)(skipTarget - g_base));
    return true;
}

// ---------------------------------------------------------------------------
// the reload action - runs ON THE GAME THREAD (called from the swap hook)
// ---------------------------------------------------------------------------
// SURGICAL reload: replicate ONLY the content-load section of the game's boot init
// (fcn.1400ef210) - every content list is cleared and rescanned from disk (tracks,
// bikes, tyres, helmets, boots, gloves, suits, ...), but the input/sound/Steam
// re-init and the UI transition that follow it are skipped. So new mods of ANY type
// appear with no loading screen and no bounce to the menu.
//
// The section (transcribed verbatim from fcn.1400ef210) uses two loader shapes:
//   SC  self-contained: clears its own list, scans game+mods dirs. Called with
//       ignored args -> we call (0,0).
//   DIR scan(dir): the game zeroes 3 list globals inline, then calls it once per
//       dir. We do the same - zero the 3, then scan &String (game dir = "") + &mods.
// RVAs are relative to g_base (module base). Each helper is SEH-guarded so a bad
// call/write on a mismatched build is caught rather than crashing the game.
using LoaderSC_t  = int64_t(__fastcall*)(int64_t, int64_t);
using LoaderDir_t = int64_t(__fastcall*)(const void*);

static void RL_SC (uintptr_t fn) { __try { ((LoaderSC_t)fn)(0, 0); }   __except (EXCEPTION_EXECUTE_HANDLER) {} }
static void RL_Z32(uintptr_t p)  { __try { *(volatile int*)p = 0; }     __except (EXCEPTION_EXECUTE_HANDLER) {} }
static void RL_Z64(uintptr_t p)  { __try { *(volatile int64_t*)p = 0; } __except (EXCEPTION_EXECUTE_HANDLER) {} }
static void RL_Dir(uintptr_t fn, const void* gameDir, const void* mods) {
    __try {
        ((LoaderDir_t)fn)(gameDir);
        if (mods && *(const char*)mods) ((LoaderDir_t)fn)(mods);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void SetStatus(const char* s, unsigned ms);   // in-game overlay status (defined below)

// The bikes row (0x3100) hands the game a NEW per-bike state array (offsets.h,
// RVA_BIKE_STATE): an uninitialised malloc, re-sorted bike indexes, and the bike chooser's
// filtered count 0x4C2F18 still sized for the old one. The game's caching pass fills the
// array at the next loading screen; until then the chooser walks garbage indexes - the
// _stricmp crash at +0x9259F. So after the row, each bike gets what caching would give it:
// +4 = its own index, +0 = the "available" flag the same folder had before (1 for a new
// bike), and the chooser count goes to 0 (an empty view, rebuilt by 0x8EF20 when the
// chooser is entered). 0x3100 nulls the old pointers without freeing them, so the old
// arrays are still readable here.
struct BikeStateSnap { uintptr_t list, state; int count; };
static BikeStateSnap SnapBikeState(uintptr_t b) {
    BikeStateSnap s = {0, 0, 0};
    __try {
        s.list  = *(const uintptr_t*)(b + mxb::RVA_BIKE_LIST);
        s.state = *(const uintptr_t*)(b + mxb::RVA_BIKE_STATE);
        s.count = *(const int*)(b + mxb::RVA_BIKE_COUNT);
    } __except (EXCEPTION_EXECUTE_HANDLER) { s = {0, 0, 0}; }
    if (s.count < 0 || s.count > 100000) s = {0, 0, 0};
    return s;
}
static int FixBikeStateSeh(uintptr_t b, const BikeStateSnap& old) {
    int carried = 0;
    __try {
        const uintptr_t list  = *(const uintptr_t*)(b + mxb::RVA_BIKE_LIST);
        const uintptr_t state = *(const uintptr_t*)(b + mxb::RVA_BIKE_STATE);
        const int n = *(const int*)(b + mxb::RVA_BIKE_COUNT);
        *(volatile int*)(b + mxb::RVA_BIKE_CHOOSER_N) = 0;
        if (!list || !state || n <= 0 || n > 100000) return 0;
        for (int i = 0; i < n; ++i) {
            const char* name = (const char*)(list + (uintptr_t)i * mxb::BIKE_STRIDE + mxb::BIKE_FOLDER);
            uint8_t avail = 1;
            if (old.list && old.state)
                for (int j = 0; j < old.count; ++j)
                    if (_stricmp(name, (const char*)(old.list + (uintptr_t)j * mxb::BIKE_STRIDE +
                                                     mxb::BIKE_FOLDER)) == 0) {
                        avail = *(const uint8_t*)(old.state + (uintptr_t)j * mxb::BIKE_STATE_STRIDE);
                        ++carried;
                        break;
                    }
            uint8_t* e = (uint8_t*)(state + (uintptr_t)i * mxb::BIKE_STATE_STRIDE);
            e[0] = avail; e[1] = e[2] = e[3] = 0;
            *(int*)(e + 4) = i;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    return carried;
}

// The reload is the same surgical content-load as before (each SC/DIR fully rebuilds
// one content list: SC = self-contained clear+scan; DIR = zero 3 list globals, then
// scan game dir + mods). But instead of running all of them in one blocking call (the
// render thread can't present a frame while it runs -> looks like a freeze), we drive
// them ONE PER FRAME from the swap hook. Between steps every list is complete (old or
// new), so the game stays consistent, and the overlay can draw an advancing progress
// bar + spinner so you can see it's working.
// The step table itself lives in offsets.h, per title, and is reached through
// g_game->reload_steps. It has to be per-title: the RVAs address one specific binary,
// so running MX's table inside GP Bikes calls arbitrary functions and zeroes arbitrary
// globals. A title with no table derived yet gets the reload refused (see RequestReload).

// progress state - touched on the render thread; the overlay reads the two atomics.
std::atomic<bool> g_reloadActive{false};
std::atomic<int>  g_reloadDone{0};    // steps completed (drives the progress bar)

// TEMP DIAGNOSTIC (fix/reload-plugin-draw-dispatch): tick-count until which Tick()
// logs the render-frame vs plugin-Draw() rate. Armed by RequestReload() so we can see,
// in a reporter's log, whether the game stops calling the plugin Draw() callback after a
// surgical reload (which would explain co-existing HUD plugins like MXBMRP3 going dark
// while FrostMod survives via its GL swap-hook fallback). 0 => off. Remove once confirmed.
std::atomic<uint64_t> g_drawDiagUntil{0};
static int  g_reloadCur = 0;          // next position in g_reloadPlan to run
static int  g_reloadStart = 0;        // index this run began at (nonzero only when skipping)
static bool g_reloadPrimed = false;   // have we presented one frame before starting work?
// The steps this run replays, as indices into g_game->reload_steps: every step for a full
// reload, only the paint rows for a paint refresh (see RequestPaintRefresh).
static int  g_reloadPlan[64];
static int  g_reloadPlanN = 0;
static bool g_reloadPaintsOnly = false;
// A full reload asked for while a paint refresh runs. It is not dropped: it starts as soon
// as the paint refresh finishes, since only the full reload picks up new tracks and bikes.
static bool g_fullReloadQueued = false;
// MXB App's refresh_look: the rider's outfit changed in profile.ini (LOOK REFRESH, below).
static lookrefresh::Pending g_look;
static bool g_lookNeedsRestart = false;   // one was asked for that this build can't load live
// A model was swapped since the last finished reload: its line is the one that stays on screen.
static bool g_modelSwapped = false;
static const char* g_refreshWhat = "paint refresh";   // label of the partial refresh running
// Set by a paint refresh: re-apply every remote rider's installed paints, not only the ones
// that were missing. A rider who rejoined was re-added by the game's reuse path, which does
// not re-paint, so their paint - already in the table - never shows (paint sync, live).
static bool g_reapplyAll = false;
// Set from frostmod_unsafe_reload.flag (frostmod.exe --unsafe-reload) at init: run a step
// table this title has not confirmed. Only the person collecting a diagnostic log should
// ever turn it on - see the refusal in RequestReload.
static bool g_unsafeReload = false;
// 1-based step to start the replay at, from that same flag file's contents
// (--unsafe-reload-from=N). 1 = the whole table, which is what an empty file means.
//
// GP Bikes dies on step 1 (tracks, 0x139A0) every single time it is armed - three for three
// in a v0.12.0 reporter log, with no step 2 ever reached. That leaves two explanations, and
// skipping the step separates them: if 2..13 then complete, the tracks loader alone is
// unsafe to re-run; if the new first step dies identically, replaying ANY loader from the
// present-thread call site is what kills it.
static int  g_unsafeReloadFrom = 1;

static void SnapshotMissingPaints();   // live paints, defined after RequestReload
static void CheckArrivedGear();       // automatic rider rebuild (RIDER REBUILD)
static void SnapshotMissingGear();
static void ApplyArrivedPaints();
static void RunReloadStep(int i) {
    const uintptr_t b = g_base;
    const void* S = (const void*)(b + g_game->reload_str);   // "" (game dir = cwd)
    const void* M = (const void*)(b + g_game->reload_mods);  // mods folder path global
    const RLStep& s = g_game->reload_steps[i];
    // BEFORE the call, not after: every helper below is SEH-guarded, so the faults that
    // survive to kill the process (heap corruption fail-fast, a fault raised on another
    // thread by what we just rebuilt) never come back here to be logged. Log() writes
    // through to disk per line, so whichever step is last in the log IS the one that did
    // it. This is what a crash report has to carry to be actionable - GP Bikes' reload
    // has taken the game down twice with nothing between "reload" and the next process.
    Log("[reload] step %d/%d rva=0x%zx%s%s", i + 1, g_game->reload_count, (size_t)s.rva,
        s.what ? " - " : "", s.what ? s.what : "");
    const bool bikes = g_game == &GAME_MXB && s.rva == mxb::RVA_BIKES_LOADER;
    const BikeStateSnap old = bikes ? SnapBikeState(b) : BikeStateSnap{0, 0, 0};
    if (!s.dir) RL_SC(b + s.rva);
    else { RL_Z32(b + s.z1); RL_Z32(b + s.z2); RL_Z64(b + s.z3); RL_Dir(b + s.rva, S, M); }
    if (bikes) {
        const int carried = FixBikeStateSeh(b, old);
        Log("[reload]   bike state rebuilt (%d bike(s), %d carried over%s); chooser view reset",
            SafeReadInt((const int*)(b + mxb::RVA_BIKE_COUNT)), carried < 0 ? 0 : carried,
            carried < 0 ? ", FAULTED" : "");
    }
}

// Called once per frame on the render thread (from Tick). Runs at most ONE step, so a
// frame is presented between steps and the progress bar advances instead of freezing.
void AdvanceReload() {
    if (!g_reloadActive.load()) return;
    if (!g_reloadPrimed) { g_reloadPrimed = true; return; }   // show the 0% frame first
    if (g_reloadCur < g_reloadPlanN) {
        LARGE_INTEGER t0, t1, hz;
        QueryPerformanceCounter(&t0);
        RunReloadStep(g_reloadPlan[g_reloadCur]);
        QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&hz);
        // The hitch a player feels is the longest single step (one per frame): measured.
        Log("[reload]   step took %.1f ms", 1000.0 * (double)(t1.QuadPart - t0.QuadPart) / (double)hz.QuadPart);
        ++g_reloadCur;
        // The overlay's bar is out of the full table's step count; scale a short plan to it.
        g_reloadDone.store(g_reloadPaintsOnly
                               ? g_reloadCur * g_game->reload_count / g_reloadPlanN
                               : g_reloadPlan[g_reloadCur - 1] + 1);
    } else if (g_reloadPaintsOnly) {
        g_reloadActive.store(false);
        g_reloadPaintsOnly = false;
        Log("[reload] %s done - %d list(s) rebuilt from disk.", g_refreshWhat, g_reloadPlanN);
        ApplyArrivedPaints();
        CheckArrivedGear();
        frostmod::crash::Note("%s finished", g_refreshWhat);
        SetStatus(g_refreshWhat, 2500);
        if (g_fullReloadQueued) {
            g_fullReloadQueued = false;
            Log("[reload] running the full reload that was asked for during the %s", g_refreshWhat);
            RequestReload();   // through the page gate again: the player may be on a chooser now
        }
    } else {
        g_reloadActive.store(false);
        if (g_reloadStart > 0)
            Log("[reload] done - steps %d..%d completed (1..%d were skipped). The skipped "
                "step is the one that faults.",
                g_reloadStart + 1, g_game->reload_count, g_reloadStart);
        else
            Log("[reload] done - all %d content lists rebuilt from disk.", g_game->reload_count);
        ApplyArrivedPaints();
        CheckArrivedGear();
        frostmod::crash::Note("content reload finished");
        // With an outfit still to load, its own line follows (TickLookRefresh) and ends both.
        if (!g_look.on) {
            const auto look = g_lookNeedsRestart ? lookrefresh::Look::NeedsRestart : lookrefresh::Look::None;
            SetStatus(lookrefresh::DoneText(look, g_modelSwapped), lookrefresh::DoneMs(look, g_modelSwapped));
            g_modelSwapped = g_lookNeedsRestart = false;
        }
    }
}

static void StartFullReload() {
    // No table for this title => refuse. The alternative is replaying another game's RVAs,
    // which calls arbitrary code and zeroes arbitrary memory in this process: FrostMod
    // v0.10.0 did exactly that on GP Bikes and took the game down on the first reload.
    if (!g_game->reload_steps || g_game->reload_count <= 0) {
        Log("[reload] ABORT: no content-load offsets derived for %s - reload is not "
            "supported on this title yet.", g_game->display);
        SetStatus("reload not supported on this game yet", 5000);
        return;
    }
    // A table that exists but has never been proven on the title is the more dangerous
    // case, not the safer one: it looks like a working feature right up to the moment it
    // takes the game down, and it does so with no fault we can catch (see RunReloadStep).
    // GP Bikes' table did exactly that in a v0.11.0 reporter log - one session died on
    // its first reload, another on its fourth. Refuse by default; --unsafe-reload arms it
    // for whoever is collecting the step-level log that will pin the offending loader.
    if (!g_game->reload_verified && !g_unsafeReload) {
        Log("[reload] ABORT: %s's content-load offsets are derived but NOT confirmed on "
            "the title - and they crashed it in a reporter's log. Refusing rather than "
            "risking the session. Arm with `frostmod.exe --unsafe-reload` to help pin the "
            "step that faults (the [reload] step lines name it).", g_game->display);
        SetStatus("reload not supported on this game yet", 5000);
        return;
    }
    if (!g_contentInit) {   // g_contentInit resolved <=> offsets match this build
        Log("[reload] ABORT: offsets didn't match this build (see the [sig] lines).");
        SetStatus("reload unavailable (offsets mismatch)", 5000);
        return;
    }
    if (g_reloadActive.load()) {
        if (g_reloadPaintsOnly) {
            g_fullReloadQueued = true;
            Log("[reload] a paint refresh is running - the full reload will follow it");
        } else {
            Log("[reload] already in progress - ignoring");
        }
        return;
    }
    // Re-read the server-filter blocklist too, so editing it takes effect live.
    frostmod::serverfilter::Reload();
    // Normally 0. --unsafe-reload-from=N starts partway in, so the progress bar begins at
    // the same offset rather than claiming work that was never done.
    const int first = (g_unsafeReload && g_unsafeReloadFrom > 1) ? g_unsafeReloadFrom - 1 : 0;
    g_reloadPlanN = 0;
    for (int i = first; i < g_game->reload_count && g_reloadPlanN < (int)_countof(g_reloadPlan); ++i)
        g_reloadPlan[g_reloadPlanN++] = i;
    g_reloadPaintsOnly = false;
    g_reloadCur = 0; g_reloadStart = first; g_reloadDone.store(first); g_reloadPrimed = false;
    SnapshotMissingPaints();      // which riders are stock only for want of their paint
    SnapshotMissingGear();        // and which wear a gear model this game lacks
    g_reloadActive.store(true);   // AdvanceReload() drives it, one step per frame
    // The thread id is still logged, but it is no longer the open question: a v0.12.0
    // reporter log has it matching the boot [capture] scan tid in all three sessions, so
    // we do replay on the thread that owns the content lists. The race theory is dead.
    frostmod::crash::Note("content reload started (%d steps)", g_game->reload_count - first);
    {
        auto& ctx = frostmod::crash::TheContext();
        ctx.reloads.fetch_add(1, std::memory_order_relaxed);
        ctx.lastReloadMs.store(frostmod::crash::ElapsedMs(), std::memory_order_relaxed);
    }
    Log("[reload] surgical content reload (%d step(s) from #%d, stepped over frames, tid=%lu)%s...",
        g_game->reload_count - first, first + 1, GetCurrentThreadId(),
        g_game->reload_verified ? "" : " [UNSAFE: unconfirmed table, armed by --unsafe-reload]");
    SetStatus("reloading mods...", 30000);   // long TTL; cleared when the bar completes
    // TEMP DIAGNOSTIC: watch plugin Draw() dispatch for 20s across (and after) this reload.
    g_drawDiagUntil.store(GetTickCount64() + 20000);
    Log("[drawdiag] armed 20s - watching plugin Draw() dispatch across this reload");
}

// The cheap reload, for when only paints changed (MXB App's paint sync): rebuild just the
// six paint lists - bike, suit, gloves, boots, helmet, goggles - then run the live-paints
// pass. The full reload also rescans tracks, bikes, tyres and the rest, and on a big mods
// folder that is the spike players notice; a paint sync needs none of it.
//
// Coalesces with whatever is already running: during a full reload it is dropped (that
// reload rebuilds the paint lists and runs the same pass); during another paint refresh it
// is dropped too. One sync burst therefore costs one refresh.
// A partial reload: replay only the given rows of the step table, in the table's own order
// (a model list before the paint lists that index into it), then the live-paints pass.
static void StartPartialRefresh(const uintptr_t* rvas, int nrvas, const char* what,
                                bool repaint = true) {
    if (g_game != &GAME_MXB || !g_game->reload_verified || !g_contentInit) {
        Log("[reload] %s not available here - running the full reload instead", what);
        StartFullReload();
        return;
    }
    if (g_reloadActive.load()) {
        if (g_reloadPaintsOnly && strcmp(g_refreshWhat, what) != 0) {
            // A different partial refresh is running: the full reload covers both.
            g_fullReloadQueued = true;
            Log("[reload] %s is running - the full reload will follow it", g_refreshWhat);
        } else {
            Log("[reload] %s already running - it covers this; not starting another",
                g_reloadPaintsOnly ? g_refreshWhat : "a full reload is");
        }
        return;
    }
    g_reloadPlanN = 0;
    for (int i = 0; i < g_game->reload_count; ++i)
        for (int k = 0; k < nrvas; ++k)
            if (g_game->reload_steps[i].rva == rvas[k] && g_reloadPlanN < (int)_countof(g_reloadPlan))
                g_reloadPlan[g_reloadPlanN++] = i;
    if (g_reloadPlanN == 0) {
        Log("[reload] no rows for the %s in this title's table - running the full reload instead", what);
        StartFullReload();
        return;
    }
    g_refreshWhat = what;
    g_reloadPaintsOnly = true;
    g_reapplyAll = repaint;   // a tracks refresh leaves every paint list as it was
    g_reloadCur = 0; g_reloadStart = 0; g_reloadDone.store(0); g_reloadPrimed = false;
    SnapshotMissingPaints();
    g_reloadActive.store(true);
    frostmod::crash::Note("%s started (%d steps)", what, g_reloadPlanN);
    Log("[reload] %s (%d of %d list(s), stepped over frames)", what, g_reloadPlanN,
        g_game->reload_count);
}

static void StartPaintRefresh() {
    StartPartialRefresh(mxb::kPaintReloadRvas, (int)_countof(mxb::kPaintReloadRvas), "paint refresh");
}

// Rider gear models arrived or changed (helmets, boots, rider models, protections, helmet
// cams) - MXB App sends this for a change under mods\rider that is not only paints. Their
// model lists and every paint list that indexes into them, and nothing else: tracks, bikes,
// tyres and series stay as they are.
static void StartGearRefresh() {
    if (!g_reloadActive.load()) SnapshotMissingGear();
    StartPartialRefresh(mxb::kGearReloadRvas, (int)_countof(mxb::kGearReloadRvas), "gear refresh");
}

// New or changed tracks: the track list alone. No other row of the table reads it (STEP MAP
// in offsets.h), so bikes, gear, paints, tyres and series stay as they are.
static void StartTrackRefresh() {
    StartPartialRefresh(mxb::kTrackReloadRvas, (int)_countof(mxb::kTrackReloadRvas), "track refresh",
                        false);
}

// New or changed bikes: the bike list, the series (one per bike category), and the bike
// paints, whose entries are indexes into the re-sorted bike list. The bikes row is followed
// by the bike state fix-up (RunReloadStep), then the live-paints pass as for paints.
static void StartBikeRefresh() {
    StartPartialRefresh(mxb::kBikeReloadRvas, (int)_countof(mxb::kBikeReloadRvas), "bike refresh");
}

// ---- the page gate (see refreshgate.h) ---------------------------------------------------
// A chooser page holds pointers into the lists a refresh frees; three crashes in one
// player's log are the game's _stricmp reading one of them, in the bike chooser's handler,
// seconds after a full reload. So every refresh - menu, MXB App, the reload event, a track
// or model change - waits while such a page is on the stack, and runs on the first frame
// after the player leaves it. Requests that arrive meanwhile coalesce (refreshgate.h).
static frostmod::RefreshKind g_refreshPending = frostmod::RefreshKind::None;

// The pages on the current layer's stack, as names (the same read as ChRiding, which is the
// stack read live on a server). -1 when unreadable.
static int ReadPageNames(char (&names)[64][24], const char* (&ptrs)[64]) {
    const int layer = SafeReadInt((const int*)(g_base + mxb::RVA_PAGE_LAYER));
    if (layer < 1 || layer > 16) return -1;
    int n = 0;
    for (int l = layer - 1; l < layer; ++l) {
        const uintptr_t st = g_base + mxb::RVA_PAGE_STACKS + (uintptr_t)l * mxb::PAGE_STACK_STRIDE;
        const int depth = SafeReadInt((const int*)st);
        if (depth < 0 || depth > mxb::PAGE_STACK_MAX) return -1;
        for (int i = 0; i < depth && n < 64; ++i) {
            const int page = SafeReadInt((const int*)(st + 4 + 4 * i));
            if (page < 1 || page > mxb::PAGE_COUNT) return -1;
            uintptr_t name = 0;
            if (SafeReadBytes((const char*)(g_base + mxb::RVA_PAGE_TABLE +
                                            (uintptr_t)(page - 1) * mxb::PAGE_STRIDE),
                              (char*)&name, sizeof(name)) != sizeof(name) || !name)
                return -1;
            if (!SafeCopyStr((void*)name, names[n], sizeof(names[n]))) return -1;
            ptrs[n] = names[n];
            ++n;
        }
    }
    return n;
}

// Riding by the page stack (petride::TrackOnTop): 1 the track page with nothing over it, 0 a
// page over it (Esc menu, pits, chat), -1 unreadable. Read at most every 50 ms, and the stack
// is logged when it changes, so a report shows which screen hid or showed the panel.
static int PageRiding() {
    if (g_game != &GAME_MXB || !g_base) return -1;
    static std::atomic<uint64_t> next{0};
    static std::atomic<int> last{-1};
    const uint64_t now = GetTickCount64();
    if (now < next.load(std::memory_order_relaxed)) return last.load(std::memory_order_relaxed);
    next.store(now + 50, std::memory_order_relaxed);
    char names[64][24];
    const char* ptrs[64] = {};
    const int n = ReadPageNames(names, ptrs);
    int r = n < 0 ? -1 : (petride::TrackOnTop(ptrs, n) ? 1 : 0);
    // Online the Esc menu is not a page: it is drawn over the track page, and two globals say
    // it is up (read on beta21f, offsets.h). Both have to agree before it counts.
    int uiDepth = -1, gameInput = -1;
    if (r == 1) {
        uiDepth   = SafeReadInt((const int*)(g_base + mxb::RVA_UI_DEPTH));
        gameInput = (int)(unsigned char)SafeReadInt((const int*)(g_base + mxb::RVA_GAME_INPUT));
        if (petride::EscMenuOver(uiDepth, gameInput)) r = 0;
    }
    static std::mutex m;
    static std::string shown;
    std::string cur;
    for (int i = 0; i < n; ++i) { if (i) cur += ","; cur += names[i]; }
    {
        std::lock_guard<std::mutex> lk(m);
        cur += uiDepth >= 0 ? (petride::EscMenuOver(uiDepth, gameInput) ? " +esc" : "") : "";
        if (cur != shown) { shown = cur; Log("[pages] {%s} -> %s", cur.c_str(), r == 1 ? "riding" : r == 0 ? "not riding" : "unknown"); }
    }
    last.store(r, std::memory_order_relaxed);
    return r;
}

// The page holding the lists, for the log; nullptr when it is safe to refresh now. Only
// MX Bikes has the page offsets - another title (no partial refresh, full reload refused
// unless armed) goes straight through, as before.
static const char* RefreshBlockedBy(char (&names)[64][24]) {
    if (g_game != &GAME_MXB || !g_contentInit) return nullptr;
    const char* ptrs[64] = {};
    const int n = ReadPageNames(names, ptrs);
    if (n < 0) return "an unreadable page stack";
    if (frostmod::RefreshSafeOnPages(ptrs, n)) return nullptr;
    for (int i = 0; i < n; ++i)
        if (frostmod::PageListsContent(ptrs[i])) return ptrs[i];
    return "a content page";
}

static void StartRefresh(frostmod::RefreshKind k) {
    switch (k) {
    case frostmod::RefreshKind::Paints: StartPaintRefresh(); break;
    case frostmod::RefreshKind::Gear:   StartGearRefresh();  break;
    case frostmod::RefreshKind::Tracks: StartTrackRefresh(); break;
    case frostmod::RefreshKind::Bikes:  StartBikeRefresh();  break;
    case frostmod::RefreshKind::Full:   StartFullReload();   break;
    default: break;
    }
}

void RequestRefresh(frostmod::RefreshKind k, const char* source) {
    if (k == frostmod::RefreshKind::None) return;
    Log("[ui] %s refresh requested (%s)", frostmod::RefreshKindName(k), source);
    char names[64][24] = {};
    if (const char* page = RefreshBlockedBy(names)) {
        const frostmod::RefreshKind was = g_refreshPending;
        g_refreshPending = frostmod::MergeRefresh(g_refreshPending, k);
        Log("[reload] %s refresh waits: %s is open and holds the content lists (pending: %s)",
            frostmod::RefreshKindName(k), page, frostmod::RefreshKindName(g_refreshPending));
        if (was == frostmod::RefreshKind::None)
            SetStatus("refresh waits until you leave this screen", 4000);
        return;
    }
    // Something was waiting and this request is allowed now: run the merge of both.
    k = frostmod::MergeRefresh(g_refreshPending, k);
    g_refreshPending = frostmod::RefreshKind::None;
    StartRefresh(k);
}

// Called once per frame on the render thread, before AdvanceReload.
static void DrainPendingRefresh() {
    if (g_refreshPending == frostmod::RefreshKind::None) return;
    static ULONGLONG lastCheck = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - lastCheck < 250) return;        // the page stack, four times a second
    lastCheck = now;
    char names[64][24] = {};
    if (RefreshBlockedBy(names)) return;
    const frostmod::RefreshKind k = g_refreshPending;
    g_refreshPending = frostmod::RefreshKind::None;
    Log("[reload] the content page closed - running the %s refresh that waited", frostmod::RefreshKindName(k));
    StartRefresh(k);
}

// ===========================================================================
// LOOK REFRESH (the refresh_look verb; the why and the rules are in lookrefresh.h)
// ===========================================================================
// The game's profile reader in the running build, found once by the strings it owns. 0 = not
// found on this build: the outfit then shows at the next start, and the status line says so.
static uintptr_t ProfileReader() {
    static uintptr_t reader = 0;
    static bool looked = false;
    if (looked) return reader;
    looked = true;
    const auto* dos = (const IMAGE_DOS_HEADER*)g_base;
    const auto* nt = (const IMAGE_NT_HEADERS*)(g_base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& ex = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    lookrefresh::Image im{(const uint8_t*)g_base, {0, 0}, {0, 0}, {ex.VirtualAddress, ex.Size}};
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        const lookrefresh::Span span{sec->VirtualAddress, sec->Misc.VirtualSize};
        if (!strncmp((const char*)sec->Name, ".text", 8)) im.text = span;
        else if (!strncmp((const char*)sec->Name, ".rdata", 8)) im.rdata = span;
    }
    if (im.text.len && im.rdata.len && im.pdata.len) {
        __try { reader = lookrefresh::FindReader(im); }
        __except (EXCEPTION_EXECUTE_HANDLER) { reader = 0; }
    }
    if (reader) Log("[look] profile reader at RVA 0x%zx", (size_t)reader);
    else        Log("[look] the profile reader was not found in this build - an outfit needs a restart");
    if (reader) reader += g_base;
    return reader;
}

// The reader takes no argument it uses: MXB App started it as a thread with a null one.
static bool RunProfileReader(uintptr_t fn) {
    __try { ((int64_t(__fastcall*)(void*))fn)(nullptr); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static void RequestLookRefresh(const char* swappedBike) {
    if (swappedBike && *swappedBike) NoteModelNeedsCategorySwitch(swappedBike, "MXB App model swap");
    if (g_game != &GAME_MXB || !g_contentInit || !ProfileReader()) {
        Log("[look] not available here - the outfit shows the next time the game starts");
        g_lookNeedsRestart = true;   // said again when the reload that goes with it is done
        SetStatus(lookrefresh::kRestartText, 10000);
        return;
    }
    g_look.Ask(GetTickCount64());
}

// Once per frame on the render thread, after AdvanceReload.
static void TickLookRefresh() {
    if (!g_look.on) return;
    static lookrefresh::Wait said = lookrefresh::Wait::Idle;
    lookrefresh::Now n{GetTickCount64(),
                       frostmod::crash::TheContext().inSession.load(std::memory_order_relaxed), false, false};
    n.reloading = g_reloadActive.load() || g_refreshPending != frostmod::RefreshKind::None;
    char names[64][24] = {};
    n.pagesSafe = n.inEvent || n.reloading || !RefreshBlockedBy(names);
    const lookrefresh::Wait w = g_look.Step(n);
    if (w != said) {
        if (w == lookrefresh::Wait::Event) {
            Log("[look] waits: an event is open");
            SetStatus("outfit saved - it loads when you leave the track", 6000);
        } else if (w == lookrefresh::Wait::Page) {
            Log("[look] waits: a page that holds the content lists is open");
            SetStatus("outfit loads when you leave this screen", 4000);
        }
    }
    said = w == lookrefresh::Wait::Run ? lookrefresh::Wait::Idle : w;
    if (w != lookrefresh::Wait::Run) return;
    frostmod::crash::Note("look refresh");
    Log("[look] reading profile.ini again through the game's own reader");
    const bool ok = RunProfileReader(ProfileReader());
    Log(ok ? "[look] done" : "[look] the reader FAULTED - the outfit shows the next time the game starts");
    const auto look = ok ? lookrefresh::Look::Loaded : lookrefresh::Look::NeedsRestart;
    SetStatus(lookrefresh::DoneText(look, g_modelSwapped), lookrefresh::DoneMs(look, g_modelSwapped));
    g_modelSwapped = false;
}

void RequestReload()       { RequestRefresh(frostmod::RefreshKind::Full, "reload"); }
void RequestPaintRefresh() { RequestRefresh(frostmod::RefreshKind::Paints, "paint refresh"); }
void RequestGearRefresh()  { RequestRefresh(frostmod::RefreshKind::Gear, "gear refresh"); }
void RequestTrackRefresh() { RequestRefresh(frostmod::RefreshKind::Tracks, "track refresh"); }
void RequestBikeRefresh()  { RequestRefresh(frostmod::RefreshKind::Bikes, "bike refresh"); }

// ===========================================================================
// LIVE PAINTS (add-only)
//
// A rider's paint is picked once, when the game builds their bike (0x5CAE0 ->
// paint_apply 0x4DC50): the name is looked up in the scanned paints table and, if it is
// there, the .pnt is read from disk and baked into that bike's materials. If it is not
// there the bike is built stock and nothing ever looks again - which is why a paint MXB
// App downloads mid-session stays invisible until you rejoin.
//
// So: before the reload, note every live rider whose paint name is missing from the
// table. After the reload has rescanned paints, call the game's own paint_apply for the
// ones whose paint is now there. Only those - a rider already showing their paint is
// never touched, so this never re-textures anyone twice.
//
// Removing a paint is deliberately not handled: paint_apply with a missing name hands the
// engine "", which is a no-op rather than a revert to stock.
//
// Everything runs on the render thread (RequestReload/AdvanceReload are called from Tick),
// the same single thread the game builds bikes on.
using PaintApply_t = int64_t(__fastcall*)(int, const char*, int*);

// Per rider slot: which parts were waiting on a paint when the reload began.
// Bit 0 is the bike, bit 1 + p is mxb::kGearParts[p].
static uint32_t g_paintMissing[mxb::VEHICLE_MAX];
// And what each slot had installed then, so a paint deleted during the reload can be
// taken back to stock: bit 0 = the bike paint was installed, and per gear part the
// number of its named paints that were.
static bool g_bikePaintPresent[mxb::VEHICLE_MAX];
static int  g_gearFound[mxb::VEHICLE_MAX][mxb::kGearPartCount];

static bool PaintsSupported() {
    // MX only: these are beta21e addresses with no GP Bikes / KRP counterpart yet.
    // Compared by the title, not by the step table's address: kReloadSteps is a constexpr
    // array in a header, so every translation unit has its own copy of it.
    return g_game == &GAME_MXB && g_game->offsets_complete && g_contentInit;
}

static uintptr_t VehicleAt(int i) {
    return g_base + mxb::RVA_VEHICLES + (uintptr_t)i * mxb::VEHICLE_STRIDE;
}

// Bike-array index of a folder name, the way vehicle create finds it (strcmp), or -1.
static int BikeIndexOf(const char* folder) {
    const int count = SafeReadInt((const int*)(g_base + mxb::RVA_BIKE_COUNT));
    uintptr_t arr = 0;
    if (SafeReadBytes((const char*)(g_base + mxb::RVA_BIKE_LIST), (char*)&arr, sizeof(arr)) != sizeof(arr))
        return -1;
    if (!arr || count <= 0 || count > 100000) return -1;
    char name[64];
    for (int i = 0; i < count; ++i) {
        if (!SafeCopyStr((void*)(arr + (uintptr_t)i * mxb::BIKE_STRIDE + mxb::BIKE_FOLDER), name, sizeof(name)))
            continue;
        if (strcmp(name, folder) == 0) return i;
    }
    return -1;
}

// Is (bike, paint name) in the scanned paints table? Same test as paint_apply: bike index
// equal, name _stricmp-equal.
static bool PaintInTable(int bike, const char* paint) {
    const int count = SafeReadInt((const int*)(g_base + mxb::RVA_PAINT_COUNT));
    uintptr_t tab = 0;
    if (SafeReadBytes((const char*)(g_base + mxb::RVA_PAINT_TABLE), (char*)&tab, sizeof(tab)) != sizeof(tab))
        return false;
    if (!tab || count <= 0 || count > 1000000) return false;
    char name[0x84];
    for (int i = 0; i < count; ++i) {
        const uintptr_t e = tab + (uintptr_t)i * mxb::PAINT_STRIDE;
        if (SafeReadInt((const int*)(e + mxb::PAINT_BIKE)) != bike) continue;
        if (SafeCopyStr((void*)(e + mxb::PAINT_NAME), name, sizeof(name)) && _stricmp(name, paint) == 0)
            return true;
    }
    return false;
}

// Read one live vehicle's bike folder and paint name. False for a free record, a record
// without a paint, or anything unreadable.
static bool ReadVehicle(int i, char (&bike)[32], char (&paint)[32]) {
    const uintptr_t v = VehicleAt(i);
    if (SafeReadInt((const int*)v) == 0) return false;
    if (!SafeCopyStr((void*)(v + mxb::VEH_BIKE), bike, sizeof(bike))) return false;
    if (!SafeCopyStr((void*)(v + mxb::VEH_PAINT), paint, sizeof(paint))) return false;
    return bike[0] && paint[0];
}

// A qword pointer global, safely.
static uintptr_t ReadPtr(uintptr_t rva) {
    uintptr_t p = 0;
    if (SafeReadBytes((const char*)(g_base + rva), (char*)&p, sizeof(p)) != sizeof(p)) return 0;
    return p;
}

// Index of a gear model by folder name in its list (the builder strcmps entry +0), or -1.
static int GearModelIndex(const mxb::GearPart& part, const char* folder) {
    const int count = SafeReadInt((const int*)(g_base + part.model_count));
    const uintptr_t arr = ReadPtr(part.model_table);
    if (!arr || count <= 0 || count > 100000) return -1;
    char name[64];
    for (int i = 0; i < count; ++i)
        if (SafeCopyStr((void*)(arr + (uintptr_t)i * part.model_stride), name, sizeof(name)) &&
            strcmp(name, folder) == 0)
            return i;
    return -1;
}

// The entry for (model, name) in one gear paint table, or 0. Same test as the builder:
// entry +0 == model index, _stricmp on the name at +4.
static uintptr_t GearPaintEntry(const mxb::GearSrc& src, int model, const char* paint) {
    const int count = SafeReadInt((const int*)(g_base + src.count));
    const uintptr_t tab = ReadPtr(src.table);
    if (!tab || count <= 0 || count > 1000000) return 0;
    char name[0x84];
    for (int i = 0; i < count; ++i) {
        const uintptr_t e = tab + (uintptr_t)i * mxb::PAINT_STRIDE;
        if (SafeReadInt((const int*)(e + mxb::PAINT_BIKE)) != model) continue;
        if (SafeCopyStr((void*)(e + mxb::PAINT_NAME), name, sizeof(name)) && _stricmp(name, paint) == 0)
            return e;
    }
    return 0;
}

// State of one gear part on one rider: how many paints it names and how many of those are
// installed. False when the part does not apply (no model name, model not installed, or
// no paint named) - a missing MODEL is a different object, not something a repaint fixes.
struct GearState { int model; int named; int found; bool missing; };
static bool ReadGear(uintptr_t v, const mxb::GearPart& part, GearState& st) {
    char model[32];
    if (!SafeCopyStr((void*)(v + part.veh_model), model, sizeof(model)) || !model[0]) return false;
    st = {GearModelIndex(part, model), 0, 0, false};
    if (st.model < 0) return false;
    for (int k = 0; k < part.nsrc; ++k) {
        char paint[32];
        if (!SafeCopyStr((void*)(v + part.src[k].veh_name), paint, sizeof(paint)) || !paint[0]) continue;
        ++st.named;
        if (GearPaintEntry(part.src[k], st.model, paint)) ++st.found; else st.missing = true;
    }
    return st.named > 0;
}

static void SnapshotMissingPaints() {
    memset(g_paintMissing, 0, sizeof(g_paintMissing));
    memset(g_bikePaintPresent, 0, sizeof(g_bikePaintPresent));
    memset(g_gearFound, 0, sizeof(g_gearFound));
    if (!PaintsSupported()) { Log("[paint] live paints off on this title/build"); return; }
    int n = 0, riders = 0;
    for (int i = 0; i < mxb::VEHICLE_MAX; ++i) {
        const uintptr_t v = VehicleAt(i);
        if (SafeReadInt((const int*)v) == 0) continue;
        ++riders;
        char bike[32], paint[32];
        if (ReadVehicle(i, bike, paint)) {
            const int idx = BikeIndexOf(bike);
            if (idx >= 0 && PaintInTable(idx, paint)) {
                g_bikePaintPresent[i] = true;
            } else if (idx >= 0) {
                g_paintMissing[i] |= 1u;
                Log("[paint] rider slot %d: bike paint '%s' on %s is not installed", i, paint, bike);
            }
        }
        for (int p = 0; p < mxb::kGearPartCount; ++p) {
            GearState st;
            if (!ReadGear(v, mxb::kGearParts[p], st)) continue;
            g_gearFound[i][p] = st.found;
            if (!st.missing) continue;
            g_paintMissing[i] |= 1u << (1 + p);
            Log("[paint] rider slot %d: %s paint not installed (%d of %d named are)", i,
                mxb::kGearParts[p].what, st.found, st.named);
        }
        if (g_paintMissing[i]) ++n;
    }
    Log("[paint] %d rider(s) on track, %d waiting on a paint; re-checking after the reload", riders, n);
}

static bool CallPaintApply(int bike, const char* paint, int* handle) {
    __try {
        ((PaintApply_t)(Code(mxb::RVA_PAINT_APPLY)))(bike, paint, handle);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool CallBusPaint(BusFn bus, int handle, const char* paths) {
    __try {
        bus(mxb::CMD_APPLY_PAINT, (void*)(intptr_t)handle, (void*)paths, nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// What "stock" means for a paint that is gone. The game has no revert: a name it cannot
// find hands the engine "", which leaves the old textures on. But bikes ship a paint that
// IS the stock look, named "stock", so re-painting with it takes the bike back. Gear has
// no such convention; "stock" or "default" is used when the model has one, else the
// model's first paint. Returns the table entry, or 0 when the model has no paints at all.
static uintptr_t StockEntry(uintptr_t table_rva, uintptr_t count_rva, int model) {
    const int count = SafeReadInt((const int*)(g_base + count_rva));
    const uintptr_t tab = ReadPtr(table_rva);
    if (!tab || count <= 0 || count > 1000000) return 0;
    uintptr_t first = 0;
    char name[0x84];
    for (int i = 0; i < count; ++i) {
        const uintptr_t e = tab + (uintptr_t)i * mxb::PAINT_STRIDE;
        if (SafeReadInt((const int*)(e + mxb::PAINT_BIKE)) != model) continue;
        if (!first) first = e;
        if (SafeCopyStr((void*)(e + mxb::PAINT_NAME), name, sizeof(name)) &&
            (_stricmp(name, "stock") == 0 || _stricmp(name, "default") == 0))
            return e;
    }
    return first;
}

// Paint the bike on every object the game painted when it built it: the ridden bike's
// parts in the rider-gfx block, then the cloned stand bike. paint_apply only reads the
// handle through the pointer, so it is called once per handle, as 0x4CE00 does.
// `to_stock` paints the bike's stock paint instead of the rider's, whose file is gone.
static bool ApplyBikePaint(int i, bool to_stock) {
    char bike[32], own[32], stock[0x84];
    if (!ReadVehicle(i, bike, own)) return false;
    const int idx = BikeIndexOf(bike);   // the bike array was rebuilt too
    if (idx < 0) return false;
    const char* paint = own;
    if (to_stock) {
        if (PaintInTable(idx, own)) return false;   // it came back after all
        const uintptr_t e = StockEntry(mxb::RVA_PAINT_TABLE, mxb::RVA_PAINT_COUNT, idx);
        if (!e || !SafeCopyStr((void*)(e + mxb::PAINT_NAME), stock, sizeof(stock))) {
            Log("[paint] rider slot %d: %s has no paint to go back to - left as it is", i, bike);
            return false;
        }
        paint = stock;
    } else if (!PaintInTable(idx, own)) {
        return false;
    }
    const uintptr_t v = VehicleAt(i);
    int* handles[_countof(mxb::VEH_GFX_PAINTED) + 1];
    int nh = 0;
    for (int off : mxb::VEH_GFX_PAINTED) handles[nh++] = (int*)(v + mxb::VEH_GFX + off);
    handles[nh++] = (int*)(v + mxb::VEH_HANDLE);
    // Logged before the calls, like the reload steps: a fault that escapes the guard
    // still leaves this as the last line.
    Log("[paint] rider slot %d: %s bike paint '%s' on %s (bike %d, body handle %d)", i,
        to_stock ? "reverting to" : "applying", paint, bike, idx, SafeReadInt(handles[0]));
    int ok = 0;
    for (int h = 0; h < nh; ++h) {
        if (SafeReadInt(handles[h]) <= 0) continue;
        if (CallPaintApply(idx, paint, handles[h])) ++ok;
        else Log("[paint] rider slot %d: paint_apply faulted on handle %d", i, SafeReadInt(handles[h]));
    }
    return ok > 0;
}

// Paint one gear part the way the builder does: one path per paint source, as
// fmt(root, model folder, name), joined with '|', sent to each of the part's handles.
// A source whose paint is installed uses it; with `to_stock`, one whose paint is gone uses
// the model's stock paint instead (see StockEntry).
static bool ApplyGearPaint(int i, const mxb::GearPart& part, bool to_stock) {
    const uintptr_t v = VehicleAt(i);
    GearState st;
    if (!ReadGear(v, part, st)) return false;
    if (!to_stock && st.found == 0) return false;
    const uintptr_t model = ReadPtr(part.model_table) + (uintptr_t)st.model * part.model_stride;
    char folder[64];
    if (!SafeCopyStr((void*)model, folder, sizeof(folder))) return false;
    char paths[1024] = {0};
    for (int k = 0; k < part.nsrc; ++k) {
        char paint[32];
        if (!SafeCopyStr((void*)(v + part.src[k].veh_name), paint, sizeof(paint)) || !paint[0]) continue;
        uintptr_t e = GearPaintEntry(part.src[k], st.model, paint);
        if (!e && to_stock) e = StockEntry(part.src[k].table, part.src[k].count, st.model);
        if (!e) continue;
        char root[0x104], name[0x84], one[400];
        if (!SafeCopyStr((void*)(e + 0x88), root, sizeof(root))) continue;
        if (!SafeCopyStr((void*)(e + mxb::PAINT_NAME), name, sizeof(name))) continue;
        _snprintf_s(one, sizeof(one), _TRUNCATE, part.src[k].fmt, root, folder, name);
        if (paths[0]) strcat_s(paths, "|");
        strcat_s(paths, one);
    }
    BusFn bus = ResolveBus();
    if (!paths[0] || !bus) return false;
    Log("[paint] rider slot %d: %s %s paint '%s'", i, to_stock ? "reverting" : "applying",
        part.what, paths);
    int ok = 0;
    for (int h = 0; h < part.nhandle; ++h) {
        const int handle = SafeReadInt((const int*)(v + mxb::VEH_GFX + part.handle[h]));
        if (handle <= 0) continue;
        if (CallBusPaint(bus, handle, paths)) ++ok;
        else Log("[paint] rider slot %d: %s paint faulted on handle %d", i, part.what, handle);
    }
    return ok > 0;
}

static void ApplyArrivedPaints() {
    if (!PaintsSupported()) { g_reapplyAll = false; return; }
    const bool all = g_reapplyAll;
    g_reapplyAll = false;
    const char* me = frostmod::crash::TheContext().rider;
    int applied = 0, reverted = 0;
    for (int i = 0; i < mxb::VEHICLE_MAX; ++i) {
        uint32_t was = g_paintMissing[i];
        g_paintMissing[i] = 0;
        if (all && SafeReadInt((const int*)VehicleAt(i)) != 0) {
            char name[32] = {0};
            SafeCopyStr((void*)(VehicleAt(i) + 0x10), name, sizeof(name));
            if (!(me[0] && _stricmp(name, me) == 0))    // never the local rider
                was = 0xFFFFFFFFu;                     // every part; installed ones only
        }
        // Everything is re-read: the rider may have left, or the slot been reused, during
        // the reload, and every list was rebuilt.
        if (SafeReadInt((const int*)VehicleAt(i)) == 0) continue;

        // Arrived: was missing, is installed now.
        if ((was & 1u) && ApplyBikePaint(i, false)) ++applied;
        // A paint that was deleted is NOT taken back to stock: painting the bike's "stock"
        // paint over it did not restore the stock look live (the stock look is the model's
        // own textures). That takes a rebuild; see RIDER REBUILD.

        for (int p = 0; p < mxb::kGearPartCount; ++p) {
            const mxb::GearPart& part = mxb::kGearParts[p];
            GearState st;
            const bool have = ReadGear(VehicleAt(i), part, st);
            (void)have;
            if ((was & (1u << (1 + p))) && ApplyGearPaint(i, part, false)) {
                ++applied;
            }
        }
    }
    if (applied || reverted) {
        Log("[paint] %d paint(s) applied%s, %d removed paint(s) taken back to stock",
            applied, all ? " (paint refresh: every remote rider)" : "", reverted);
        SetStatus(reverted && !applied ? "removed paints back to stock"
                                       : "rider paints updated", 4000);
    }
}

// ===========================================================================
// RIDER REBUILD (EXPERIMENTAL, F8 -> 9)
//
// A repaint cannot change a MODEL, and cannot take a paint back to stock: the stock look
// is the model's own textures, which only building the objects again restores.
//
// The game has its own rebuild for a rider it already knows: when a peer changes identity
// mid-session the server broadcasts CHANGEINFO (0x13), and every client runs the RIDER
// re-load 0x5E570(conn id) for them (net event 6 -> mode 36 -> 0x69A00; see the map's
// net/change.c). This calls exactly that, the way 0x69A00 does when the join queue is not
// deferring. Nothing is torn down by hand: the first version of this did (session-end
// teardown + vehicle create 0x5CAE0) and left the rider invisible - alive, collidable,
// drawn at a pose nobody updated.
//
// Remote riders only. The local rider's vehicle is simulated here and is never touched.
using RiderReload_t = int(__fastcall*)(int);

static int CallRiderReload(int conn) {
    __try { return ((RiderReload_t)(Code(mxb::RVA_RIDER_RELOAD)))(conn); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

// The load request that owns vehicle i (+0x30 == i + 1), or 0.
static uintptr_t LoadRequestOf(int i) {
    for (int r = 0; r < mxb::LOAD_REQUEST_MAX; ++r) {
        const uintptr_t q = g_base + mxb::RVA_LOAD_REQUESTS + (uintptr_t)r * mxb::LOAD_REQUEST_STRIDE;
        if (SafeReadInt((const int*)q) != 0 && SafeReadInt((const int*)(q + 0x30)) == i + 1) return q;
    }
    return 0;
}

// 0x5E570 announces the rider as if they had just joined ("CC_Joined"): it appends a line
// to the game's notice ring and posts it. A rebuild is not a join, so the ring is put back
// the way it was - its three counters and the one slot the line lands in.
struct NoticeRing {
    int count, wrap, seq, slot;
    uint8_t saved[mxb::NOTICE_STRIDE];
    bool ok;
};
static void SaveNotices(NoticeRing& n) {
    const uintptr_t b = g_base;
    n.count = SafeReadInt((const int*)(b + mxb::RVA_NOTICE_COUNT));
    n.wrap  = SafeReadInt((const int*)(b + mxb::RVA_NOTICE_WRAP));
    n.seq   = SafeReadInt((const int*)(b + mxb::RVA_NOTICE_SEQ));
    n.slot  = n.count < mxb::NOTICE_MAX ? n.count : n.wrap;   // where the next line goes
    n.ok = n.slot >= 0 && n.slot < mxb::NOTICE_MAX &&
           SafeReadBytes((const char*)(b + mxb::RVA_NOTICES + (uintptr_t)n.slot * mxb::NOTICE_STRIDE),
                         (char*)n.saved, sizeof(n.saved)) == sizeof(n.saved);
}
static void RestoreNotices(const NoticeRing& n) {
    if (!n.ok) return;
    const uintptr_t b = g_base;
    __try {
        memcpy((void*)(b + mxb::RVA_NOTICES + (uintptr_t)n.slot * mxb::NOTICE_STRIDE), n.saved, sizeof(n.saved));
        *(volatile int*)(b + mxb::RVA_NOTICE_COUNT) = n.count;
        *(volatile int*)(b + mxb::RVA_NOTICE_WRAP)  = n.wrap;
        *(volatile int*)(b + mxb::RVA_NOTICE_SEQ)   = n.seq;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// The rider's name as the load request carries it (+0x08). The vehicle record's own copy
// (+0x10) reads empty after a re-load.
static void RiderNameOf(uintptr_t req, char (&out)[32]) {
    out[0] = 0;
    if (req) SafeCopyStr((void*)(req + 8), out, sizeof(out));
}

static bool CallBus2(BusFn bus, uint32_t cmd, intptr_t a, intptr_t b) {
    __try {
        bus(cmd, (void*)a, (void*)b, nullptr, nullptr, nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
using AttachDrop_t = int64_t(__fastcall*)(int, int);
static bool CallAttachDrop(int a, int b) {
    __try { ((AttachDrop_t)(Code(mxb::RVA_ATTACH_DROP)))(a, b); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Make the next build of this rider load its gear MODELS again. On a rider it already has,
// the builder only repaints: the block's "built" flag (+0x1D0) sends 0x4CE00 down the
// repaint path, so a helmet or boots model installed since the join never appears. So the
// rider-part objects go, exactly as the game's own teardown 0x44950 drops them - the two
// rider attachments first (0x37C60), then each part (bus 0x5C) - and the flag is cleared.
// The bike's objects are left alone: the re-load repaints those as before.
static void DropRiderParts(int i, BusFn bus) {
    const uintptr_t blk = VehicleAt(i) + mxb::VEH_GFX;
    const auto at = [&](int off) { return SafeReadInt((const int*)(blk + off)); };
    const int body = at(0x1D4);
    if (body > 0) {
        CallAttachDrop(body, at(mxb::GFX_RIDER_ATTACH_A));
        CallAttachDrop(body, at(mxb::GFX_RIDER_ATTACH_B));
    }
    int dropped = 0;
    for (int off : mxb::GFX_RIDER_PARTS) {
        const int h = at(off);
        if (h <= 0) continue;
        if (CallBus2(bus, 0x5C, h, 0)) ++dropped;
        __try { *(volatile int*)(blk + off) = 0; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    __try { *(volatile int*)(blk + mxb::GFX_BUILT) = 0; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    Log("[rebuild] slot %d: %d rider part(s) dropped, gear models will load fresh", i, dropped);
}


// The re-load builds a NEW physics entity and a new link index (vehicle +0x5B18), and
// nothing re-sends the race-number -> slot link to it: seen live, the rebuilt rider was
// collidable but frozen, the server's updates going nowhere. A join gets the link from
// GAME_MESSAGE kind 15 (0x62A10); the rebuild replays that with the slot the race entry
// already holds (entry +0xC, set by the last kind 15).
using RiderLink_t = int64_t(__fastcall*)(int*);
static int RaceSlotOf(int raceNum) {
    const int n = SafeReadInt((const int*)(g_base + mxb::RVA_RACE_ENTRY_COUNT));
    for (int e = 0; e < n && e < 1000; ++e) {
        const uintptr_t k = g_base + mxb::RVA_RACE_ENTRY_KEY + (uintptr_t)e * mxb::RACE_ENTRY_STRIDE;
        if (SafeReadInt((const int*)k) == raceNum) return SafeReadInt((const int*)(k + 0xC));
    }
    return -2;
}
static bool CallLink(int* payload) {
    __try { ((RiderLink_t)(Code(mxb::RVA_RIDER_LINK)))(payload); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Gear MODELS, not just paints (dev: devmenu=1). 0x5E570 starts with 0x4CA20, which
// memsets the whole rider-gfx block without destroying anything in it: the old objects
// leak and stay drawn ("kept the old parts"). And while the LOCAL rider is riding (own
// vehicle +0x50C4, no change in progress) it skips the builder and leaves the rider for
// later (+0x4EE8 = 1) - with the parts dropped first that is an invisible rider. So, in
// the pits only: the game's own vehicle-gfx teardown 0x4E0D0 (attachments first, then
// every object), the +0x5B0C stand clone as session end drops it, and then 0x5E570 runs
// its full build - block reset, bike clones, and 0x4CE00 with +0x1D0 == 0, which loads
// the rider, helmet and boots models by name from the lists refresh_gear just rebuilt.
// Map: game/rider_gfx.c.
using GfxTeardown_t = int64_t(__fastcall*)(void*);
static bool CallGfxTeardown(uintptr_t block) {
    __try { ((GfxTeardown_t)(Code(mxb::RVA_VEHICLE_GFX_FREE)))((void*)block); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static void ReleaseRiderGfx(int i, BusFn bus) {
    const uintptr_t v = VehicleAt(i);
    const uintptr_t blk = v + mxb::VEH_GFX;
    Log("[rebuild] slot %d: tearing down its gfx (body %d, boots %d/%d, helmet %d, stand clone %d)", i,
        SafeReadInt((const int*)(blk + 0x1D4)), SafeReadInt((const int*)(blk + 0x1D8)),
        SafeReadInt((const int*)(blk + 0x1DC)), SafeReadInt((const int*)(blk + 0x1E0)),
        SafeReadInt((const int*)(v + mxb::VEH_HANDLE)));
    if (!CallGfxTeardown(blk)) Log("[rebuild] slot %d: gfx teardown faulted", i);
    const int stand = SafeReadInt((const int*)(v + mxb::VEH_HANDLE));
    if (stand > 0 && CallBus2(bus, 0x5C, stand, 0)) {
        __try { *(volatile int*)(v + mxb::VEH_HANDLE) = 0; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    __try { *(volatile int*)(blk + mxb::GFX_BUILT) = 0; } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static bool g_rebuildModels = false;                     // set by RebuildRiders (dev path)

static bool RebuildRider(int i, BusFn bus) {
    const uintptr_t req = LoadRequestOf(i);
    char name[32];
    RiderNameOf(req, name);
    if (!req) { Log("[rebuild] slot %d: no load request - skipped", i); return false; }
    const int conn = SafeReadInt((const int*)(req + 4));
    if (g_rebuildModels) ReleaseRiderGfx(i, bus);
    // Logged before the call: a fault that escapes the guard still leaves this line last.
    Log("[rebuild] slot %d '%s': rider re-load 0x5E570(conn %d)", i, name, conn);
    NoticeRing notices;
    SaveNotices(notices);
    // Not DropRiderParts: a part drop on track was followed by a skipped build (see above).
    const int rc = CallRiderReload(conn);
    RestoreNotices(notices);
    const int raceNum = SafeReadInt((const int*)(VehicleAt(i) + mxb::VEH_KEY));
    const int slot = RaceSlotOf(raceNum);
    if (rc == 0 && slot >= 0) {
        int payload[2] = {raceNum, slot};
        Log("[rebuild] slot %d: re-linking race %d -> slot %d (entity %d, link index %d)", i, raceNum,
            slot, SafeReadInt((const int*)(VehicleAt(i) + mxb::VEH_ENTITY)),
            SafeReadInt((const int*)(VehicleAt(i) + mxb::VEH_LINK)));
        if (!CallLink(payload)) Log("[rebuild] slot %d: re-link faulted", i);
    } else if (rc == 0) {
        Log("[rebuild] slot %d: no race entry for race %d - not re-linked (rider will be static)", i, raceNum);
    }
    if (g_rebuildModels) {
        const uintptr_t blk = VehicleAt(i) + mxb::VEH_GFX;
        Log("[rebuild] slot %d: after: built %d, body %d, boots %d/%d, helmet %d, pending %d", i,
            SafeReadInt((const int*)(blk + mxb::GFX_BUILT)), SafeReadInt((const int*)(blk + 0x1D4)),
            SafeReadInt((const int*)(blk + 0x1D8)), SafeReadInt((const int*)(blk + 0x1DC)),
            SafeReadInt((const int*)(blk + 0x1E0)), SafeReadInt((const int*)(VehicleAt(i) + 0x4EE8)));
    }
    Log("[rebuild] slot %d: rider re-load returned %d (0 = built)%s", i, rc,
        notices.ok ? ", join notice suppressed" : "");
    return rc == 0;
}

// Every remote rider on the client, rebuilt. Refuses unless it can tell which vehicle is
// the local rider's.
// 0x5E570's own test (0x5EEA1..0x5EED6) for skipping the builder: no change in progress
// ([0xE6270C] == 0) and the local vehicle's +0x50C4 set - the local rider is riding.
static bool GameDefersRiderBuild() {
    if (SafeReadInt((const int*)(g_base + mxb::RVA_CHANGE_BUSY)) != 0) return false;
    const int own = SafeReadInt((const int*)(g_base + mxb::RVA_OWN_VEHICLE));
    if (own < 1 || own > mxb::VEHICLE_MAX) return false;
    return SafeReadInt((const int*)(VehicleAt(own - 1) + mxb::VEH_RIDING)) != 0;
}

// The local rider must never be rebuilt: the own-vehicle index, or either copy of the name
// (the vehicle's own can read empty after an earlier re-load).
static bool IsLocalRider(int i, const char* me) {
    if (SafeReadInt((const int*)(g_base + mxb::RVA_OWN_VEHICLE)) - 1 == i) return true;
    char name[32] = {0}, reqName[32];
    SafeCopyStr((void*)(VehicleAt(i) + 0x10), name, sizeof(name));
    RiderNameOf(LoadRequestOf(i), reqName);
    return me[0] && (_stricmp(name, me) == 0 || _stricmp(reqName, me) == 0);
}

// Rebuild the remote riders in `slots` (a bit per vehicle record; ~0 = all), loading their
// gear models fresh. False, with the reason on the status line, when it cannot run now.
static bool RebuildRidersIn(uint64_t slots, const char* why) {
    if (!PaintsSupported()) { SetStatus("rebuild: not supported here", 3000); return false; }
    BusFn bus = ResolveBus();
    const char* me = frostmod::crash::TheContext().rider;
    if (!bus || !me[0]) {
        Log("[rebuild] refused: %s", !bus ? "no engine bus" : "local rider name unknown (not in a session?)");
        SetStatus("rebuild: not in a session", 3000);
        return false;
    }
    // Not mid-reload: the model and paint lists are half rebuilt until it finishes.
    if (g_reloadActive.load()) {
        Log("[rebuild] not now: a reload is running");
        SetStatus("rebuild: wait for the reload to finish", 3000);
        return false;
    }
    // In the pits only: while the local rider rides, 0x5E570 resets the block but skips the
    // build, and a torn-down rider would stay invisible.
    if (GameDefersRiderBuild()) {
        Log("[rebuild] not now: on track - the game defers rider builds while you ride");
        SetStatus("go to the pits to rebuild riders", 4000);
        return false;
    }
    g_rebuildModels = true;
    Log("[rebuild] %s: rebuilding remote riders with fresh gear models (local rider '%s' is skipped)", why, me);
    int done = 0, tried = 0;
    for (int i = 0; i < mxb::VEHICLE_MAX && i < 64; ++i) {
        if (!(slots & (1ull << i))) continue;
        if (SafeReadInt((const int*)VehicleAt(i)) == 0) continue;
        if (IsLocalRider(i, me)) { Log("[rebuild] slot %d: local rider - skipped", i); continue; }
        ++tried;
        if (RebuildRider(i, bus)) ++done;
    }
    g_rebuildModels = false;
    Log("[rebuild] done: %d of %d remote rider(s) rebuilt", done, tried);
    SetStatus(tried ? "riders rebuilt with their gear" : "no remote riders to rebuild", 4000);
    return true;
}

void RebuildRiders() { RebuildRidersIn(~0ull, "F8 menu"); }

// ---- per-rider bike model sync ------------------------------------------------------
static std::string BmsActiveIdOf(const char* bike) {
    const std::string key = frostmod::bikesync::Lower(bike);
    {
        std::lock_guard<std::mutex> lk(g_bmsMutex);
        const auto it = g_bmsActiveId.find(key);
        if (it != g_bmsActiveId.end()) return it->second;
    }
    // Render thread: never hash here (a model.edf is tens of MB). Library bikes were hashed
    // at Init; a bike with no library has no shadows, so ChooseShadow cannot pick one.
    return "";
}

static uintptr_t BmsBikeEntry(int index) {
    const int count = SafeReadInt((const int*)(g_base + mxb::RVA_BIKE_COUNT));
    uintptr_t arr = 0;
    if (index < 0 || index >= count || count <= 0 || count > 100000 ||
        SafeReadBytes((const char*)(g_base + mxb::RVA_BIKE_LIST), (char*)&arr, sizeof(arr)) != sizeof(arr))
        return 0;
    return arr ? arr + (uintptr_t)index * mxb::BIKE_STRIDE : 0;
}

static bool BmsGfxLoaded(uintptr_t entry) {
    int state = 0;
    return entry && SafeReadBytes((const char*)(entry + mxb::BIKE_GFX_STATE),
                                  (char*)&state, sizeof(state)) == sizeof(state) && state != 0;
}

static int BmsLoadedBikeGfx() {
    const int count = SafeReadInt((const int*)(g_base + mxb::RVA_BIKE_COUNT));
    uintptr_t arr = 0;
    if (count <= 0 || count > 100000 ||
        SafeReadBytes((const char*)(g_base + mxb::RVA_BIKE_LIST), (char*)&arr, sizeof(arr)) != sizeof(arr) || !arr)
        return frostmod::bikesync::kMaxLoadedBikeGfx;
    int loaded = 0;
    for (int i = 0; i < count; ++i)
        if (BmsGfxLoaded(arr + (uintptr_t)i * mxb::BIKE_STRIDE))
            ++loaded;
    return loaded;
}

using BmsGfxLoad_t = int(__fastcall*)(int, int);
static bool BmsCallGfxLoad(int bike) {
    __try { ((BmsGfxLoad_t)(Code(mxb::RVA_BIKE_GFX_LOAD)))(bike, 0); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static int BmsDistinctShadows(int exceptSlot) {
    std::set<std::string> shadows;
    AcquireSRWLockShared(&g_bmsTableLock);
    for (int i = 0; i < mxb::VEHICLE_MAX; ++i) {
        if (i == exceptSlot) continue;
        const auto* entry = g_bmsTable.Get(i);
        if (entry && !entry->shadow.empty()) shadows.insert(entry->shadow);
    }
    ReleaseSRWLockShared(&g_bmsTableLock);
    return (int)shadows.size();
}

void BikeSyncTick() {
    using namespace frostmod::bikesync;
    if (!g_rsOn.load() || !g_bmsHooksReady.load() || g_reloadActive.load() || !PaintsSupported()) return;
    static ULONGLONG next = 0;
    const ULONGLONG now = GetTickCount64();
    if (now < next) return;
    next = now + 500;

    std::vector<frostmod::RiderLook> looks;
    {
        std::lock_guard<std::mutex> lk(g_riderLooksMutex);
        looks = g_riderLooks;
    }
    static std::set<std::string> said;
    static std::set<std::string> bad;
    const char* me = frostmod::crash::TheContext().rider;

    for (int i = 0; i < mxb::VEHICLE_MAX; ++i) {
        if (SafeReadInt((const int*)VehicleAt(i)) == 0) {
            AcquireSRWLockExclusive(&g_bmsTableLock);
            g_bmsTable.Clear(i);
            ReleaseSRWLockExclusive(&g_bmsTableLock);
            DropModelSyncPending(i);
            continue;
        }
        if (IsLocalRider(i, me)) continue;
        char bike[32] = {0};
        char paint[32] = {0};
        char rider[32] = {0};
        if (!ReadVehicle(i, bike, paint)) continue;
        RiderNameOf(LoadRequestOf(i), rider);
        if (!rider[0]) continue;
        const int key = SafeReadInt((const int*)(VehicleAt(i) + mxb::VEH_KEY));

        const frostmod::RiderLook* look = nullptr;
        for (const auto& candidate : looks) {
            if (frostmod::NameMatches(candidate.rider, rider)) {
                look = &candidate;
                break;
            }
        }
        const std::string swapId = look ? frostmod::BikeSwapId(*look, bike) : std::string();
        std::string want = ChooseShadow(swapId, bike, BmsActiveIdOf(bike), g_bmsShadows);

        RemapTable::Entry old;
        bool haveOld = false;
        AcquireSRWLockShared(&g_bmsTableLock);
        if (const auto* entry = g_bmsTable.Get(i)) {
            old = *entry;
            haveOld = true;
        }
        ReleaseSRWLockShared(&g_bmsTableLock);
        const bool sameVehicle = haveOld && old.key == key;
        if (sameVehicle && old.shadow == want) continue;

        if (!want.empty()) {
            const std::string badKey = Lower(want);
            int shadowIdx = bad.count(badKey) ? -1 : BikeIndexOf(want.c_str());
            uintptr_t entry = shadowIdx >= 0 ? BmsBikeEntry(shadowIdx) : 0;
            if (shadowIdx < 0 || !entry) {
                if (said.insert("missing:" + badKey).second) {
                    Log("[modelsync] shadow bike '%s' is not in the game bike list - staying stock",
                        want.c_str());
                }
                want.clear();
            } else if (!BmsGfxLoaded(entry)) {
                const bool shadowCap = BmsDistinctShadows(i) >= kMaxShadowsInUse;
                const bool gfxCap = BmsLoadedBikeGfx() >= kMaxLoadedBikeGfx;
                if (shadowCap || gfxCap) {
                    const std::string reason = shadowCap ? "shadow-cap:" : "gfx-cap:";
                    if (said.insert(reason + badKey).second) {
                        Log("[modelsync] refusing to preload '%s': %s - staying stock", want.c_str(),
                            shadowCap ? "six distinct shadows are already in use"
                                      : "eight bike gfx entries are already loaded");
                    }
                    want.clear();
                } else if (!BmsCallGfxLoad(shadowIdx) || !BmsGfxLoaded(entry)) {
                    bad.insert(badKey);
                    Log("[modelsync] gfx load faulted or did not load '%s' - bad for this session, staying stock",
                        want.c_str());
                    want.clear();
                }
            }
        }

        const bool rebuild = !want.empty() || (sameVehicle && !old.shadow.empty());
        AcquireSRWLockExclusive(&g_bmsTableLock);
        g_bmsTable.Set(i, key, want);
        ReleaseSRWLockExclusive(&g_bmsTableLock);
        if (rebuild) QueueModelSyncRebuild(i, key);
    }
}

// ---- automatic: a gear refresh brought in a model a rider on the server is wearing ------
// Before the refresh, note every remote rider whose rider, helmet or boots model is not in
// the lists (the game built them with a stand-in). After it, the ones whose models are all
// there now are rebuilt - at once in the pits, or as soon as the local rider is back there.
static uint64_t g_gearMissing = 0, g_gearArrived = 0;
static int g_gearKey[64];
static int g_gearMask[64];                                 // which parts were missing
static bool g_gearWaitLogged = false;

// Bit per part whose model is not in the lists: 1 rider, 2 helmet, 4 boots.
static int RiderGearMissing(int i) {
    const uintptr_t v = VehicleAt(i);
    const struct { const mxb::GearPart* part; int off; } parts[] = {
        {&mxb::kGearParts[0], 0xD0}, {&mxb::kGearParts[2], 0xF0}, {&mxb::kGearParts[1], 0x1B0}};
    int mask = 0;
    for (int k = 0; k < 3; ++k) {
        char name[32] = {0};
        if (!SafeCopyStr((void*)(v + parts[k].off), name, sizeof(name)) || !name[0]) continue;
        if (GearModelIndex(*parts[k].part, name) < 0) mask |= 1 << k;
    }
    return mask;
}
static void SnapshotMissingGear() {
    g_gearMissing = 0;
    const char* me = frostmod::crash::TheContext().rider;
    for (int i = 0; i < mxb::VEHICLE_MAX && i < 64; ++i) {
        if (SafeReadInt((const int*)VehicleAt(i)) == 0 || IsLocalRider(i, me)) continue;
        const int mask = RiderGearMissing(i);
        if (!mask) continue;
        g_gearMissing |= 1ull << i;
        g_gearKey[i] = SafeReadInt((const int*)(VehicleAt(i) + mxb::VEH_KEY));
        g_gearMask[i] = mask;
    }
    if (g_gearMissing)
        Log("[rebuild] gear refresh: %d rider(s) are wearing a model this game lacks",
            (int)__popcnt64(g_gearMissing));
}
// After any reload that rebuilt the gear lists.
static void CheckArrivedGear() {
    for (int i = 0; i < mxb::VEHICLE_MAX && i < 64; ++i) {
        if (!(g_gearMissing & (1ull << i))) continue;
        if (SafeReadInt((const int*)VehicleAt(i)) == 0 ||
            SafeReadInt((const int*)(VehicleAt(i) + mxb::VEH_KEY)) != g_gearKey[i]) continue;
        // Any part that arrived is worth a rebuild; one still missing keeps its stand-in.
        const int now = RiderGearMissing(i);
        if (!(g_gearMask[i] & ~now)) continue;
        Log("[rebuild] slot %d (race %d): gear model(s) arrived (missing before 0x%x, now 0x%x) - rebuilding",
            i, g_gearKey[i], g_gearMask[i], now);
        g_gearArrived |= 1ull << i;
    }
    g_gearMissing = 0;
    g_gearWaitLogged = false;
}
// Once a frame, from Tick.
void ArrivedGearTick() {
    if (!g_gearArrived || g_reloadActive.load()) return;
    for (int i = 0; i < mxb::VEHICLE_MAX && i < 64; ++i)       // gone or replaced: drop
        if ((g_gearArrived & (1ull << i)) &&
            (SafeReadInt((const int*)VehicleAt(i)) == 0 ||
             SafeReadInt((const int*)(VehicleAt(i) + mxb::VEH_KEY)) != g_gearKey[i]))
            g_gearArrived &= ~(1ull << i);
    if (!g_gearArrived) return;
    if (GameDefersRiderBuild()) {
        if (!g_gearWaitLogged)
            Log("[rebuild] new gear models waiting - riders are rebuilt when you are back in the pits");
        g_gearWaitLogged = true;
        return;
    }
    const uint64_t slots = g_gearArrived;
    g_gearArrived = 0;
    RebuildRidersIn(slots, "new gear models arrived");
}

// ===========================================================================
// RIDER MODEL SYNC
static ridersync::GearIndex g_rsIndex;
static ridersync::Override g_rsOverride[mxb::VEHICLE_MAX];
static char g_rsFolder[mxb::VEHICLE_MAX][ridersync::kParts][32] = {};
static HANDLE g_rsIndexThread = nullptr;
static std::atomic<bool> g_rsIndexRunning{false};
struct RsCacheEntry { uint64_t mtime, size; std::string id; };
static std::mutex g_rsCacheMutex;
static std::map<std::string, RsCacheEntry> g_rsCache;

static const mxb::GearPart& RsGearPart(ridersync::Part p) {
    return mxb::kGearParts[p == ridersync::Rider ? 0 : p == ridersync::Boots ? 1 : 2];
}
static int RsVehOffset(ridersync::Part p) {
    return p == ridersync::Rider ? 0xD0 : p == ridersync::Helmet ? 0xF0 : 0x1B0;
}
static bool RsInstalled(ridersync::Part p, const std::string& folder) {
    return GearModelIndex(RsGearPart(p), folder.c_str()) >= 0;
}
// budget: bytes this call may read on a cache miss (nullptr = no limit). The receiver index
// spends at most kRsIndexBudget per pass, so a big gear folder library is hashed over several
// passes instead of in one burst of disk reads.
static constexpr uint64_t kRsIndexBudget = 512ull * 1024 * 1024;
static bool RsHashFolder(ridersync::Part part, const std::string& path, std::string& id,
                         uint64_t* budget = nullptr) {
    std::vector<ridersync::FileEntry> found, files;
    uint64_t maxTime = 0, total = 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((path + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const uint64_t size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        const uint64_t mt = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        if (mt > maxTime) maxTime = mt;
        total += size;
        found.push_back({fd.cFileName, size});
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (!ridersync::CanonicalFiles(std::move(found), files)) return false;
    const std::string cacheKey = ridersync::Lower(path) + "|" + std::to_string((int)part);
    {
        std::lock_guard<std::mutex> lk(g_rsCacheMutex);
        auto it = g_rsCache.find(cacheKey);
        if (it != g_rsCache.end() && it->second.mtime == maxTime && it->second.size == total) {
            id = it->second.id;
            return true;
        }
    }
    if (budget) {
        if (total > *budget) return false;
        *budget -= total;
    }
    ridersync::GearHasher hash;
    hash.Begin(part);
    unsigned char buf[64 * 1024];
    for (const auto& file : files) {
        if (g_unloading.load()) return false;
        hash.File(file.name, file.size);
        HANDLE in = CreateFileA((path + "\\" + file.name).c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (in == INVALID_HANDLE_VALUE) return false;
        uint64_t readTotal = 0;
        DWORD got = 0;
        BOOL ok;
        do {
            ok = ReadFile(in, buf, sizeof(buf), &got, nullptr);
            if (ok && got) {
                hash.Update(buf, got);
                readTotal += got;
            }
        } while (ok && got && !g_unloading.load());
        CloseHandle(in);
        if (!ok || readTotal != file.size || g_unloading.load()) return false;
    }
    id = hash.Final();
    {
        std::lock_guard<std::mutex> lk(g_rsCacheMutex);
        g_rsCache[cacheKey] = {maxTime, total, id};
    }
    return true;
}
static std::string RsPartRoot(ridersync::Part p) {
    return std::string(g_modsPath) + "\\rider\\" + ridersync::PartDir(p);
}

static void RsBuildIndex(ridersync::GearIndex& index) {
    if (!g_modsPath[0]) return;
    uint64_t budget = kRsIndexBudget;
    for (int pi = 0; pi < ridersync::kParts; ++pi) {
        if (g_unloading.load()) return;
        const auto p = (ridersync::Part)pi;
        const std::string root = RsPartRoot(p);
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA((root + "\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        int folders = 0;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.' || strlen(fd.cFileName) > 31) continue;
            if (++folders > 400) break;
            std::string id;
            if (RsHashFolder(p, root + "\\" + fd.cFileName, id, &budget)) index.Set(p, fd.cFileName, id);
        } while (!g_unloading.load() && FindNextFileA(h, &fd));
        FindClose(h);
    }
}

static DWORD WINAPI RsIndexThread(LPVOID) {
    ridersync::GearIndex next;
    RsBuildIndex(next);
    const size_t count = next.Size();
    if (!g_unloading.load()) {
        std::lock_guard<std::mutex> lk(g_riderLooksMutex);
        g_rsIndex = std::move(next);
    }
    static int logs = 0;
    if (!g_unloading.load() && logs++ < 5) {
        Log("[modelsync] indexed %zu installed gear model folders", count);
    }
    g_rsIndexRunning.store(false);
    return 0;
}

static void RsStartIndexBuild() {
    static uint64_t last = 0;
    const uint64_t now = GetTickCount64();
    if (last && now - last < 30000) return;
    if (g_unloading.load()) return;
    bool expected = false;
    if (!g_rsIndexRunning.compare_exchange_strong(expected, true)) return;
    if (g_unloading.load()) {
        g_rsIndexRunning.store(false);
        return;
    }
    if (g_rsIndexThread) {
        CloseHandle(g_rsIndexThread);
        g_rsIndexThread = nullptr;
    }
    g_rsIndexThread = CreateThread(nullptr, 0, RsIndexThread, nullptr, 0, nullptr);
    if (!g_rsIndexThread) {
        g_rsIndexRunning.store(false);
        Log("[modelsync] could not start the gear index thread");
        return;
    }
    last = now;
    SetThreadPriority(g_rsIndexThread, THREAD_PRIORITY_BELOW_NORMAL);
}

void RiderLooksSet(std::vector<frostmod::RiderLook> looks) {
    if (!g_rsOn.load()) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            Log("[modelsync] set_rider_looks ignored because modelsync=0");
        }
        return;
    }
    const bool needIndex = !looks.empty();
    {
        std::lock_guard<std::mutex> lk(g_riderLooksMutex);
        g_riderLooks = std::move(looks);
    }
    if (needIndex) {
        RsStartIndexBuild();
    }
}

using RiderGfxBuild_t = uintptr_t(__fastcall*)(uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,
    uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,
    uintptr_t,uintptr_t,uintptr_t);
static RiderGfxBuild_t g_rsOrigBuild = nullptr;
static bool g_rsHookTried = false;
static void RsSwapArgs(uintptr_t a1, uintptr_t& a6, uintptr_t& a7, uintptr_t& a13) {
    if (!g_rsOn.load() || g_reloadActive.load() || a1 < g_base + mxb::RVA_VEHICLES + mxb::VEH_GFX) return;
    const uintptr_t delta = a1 - mxb::VEH_GFX - (g_base + mxb::RVA_VEHICLES);
    if (delta % mxb::VEHICLE_STRIDE) return;
    const int slot = (int)(delta / mxb::VEHICLE_STRIDE);
    if (slot < 0 || slot >= mxb::VEHICLE_MAX || SafeReadInt((const int*)(g_base + mxb::RVA_OWN_VEHICLE)) - 1 == slot) return;
    const int key = SafeReadInt((const int*)(VehicleAt(slot) + mxb::VEH_KEY));
    const ridersync::Override& o = g_rsOverride[slot]; if (!key || o.key != key) return;
    uintptr_t* args[] = {&a6, &a7, &a13};
    for (int i = 0; i < ridersync::kParts; ++i) if (!o.folder[i].empty() && RsInstalled((ridersync::Part)i, o.folder[i])) {
        strcpy_s(g_rsFolder[slot][i], o.folder[i].c_str()); *args[i] = (uintptr_t)g_rsFolder[slot][i];
    }
}
static uintptr_t hkRiderGfxBuild(uintptr_t a1,uintptr_t a2,uintptr_t a3,uintptr_t a4,uintptr_t a5,uintptr_t a6,
    uintptr_t a7,uintptr_t a8,uintptr_t a9,uintptr_t a10,uintptr_t a11,uintptr_t a12,uintptr_t a13,uintptr_t a14,
    uintptr_t a15,uintptr_t a16,uintptr_t a17,uintptr_t a18,uintptr_t a19,uintptr_t a20,uintptr_t a21) {
    static bool faultLogged = false;
    const uintptr_t original6 = a6, original7 = a7, original13 = a13;
    __try { RsSwapArgs(a1, a6, a7, a13); }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        a6 = original6; a7 = original7; a13 = original13;
        if (!faultLogged) { faultLogged = true; Log("[modelsync] rider builder decision faulted; passing original args"); }
    }
    return g_rsOrigBuild(a1,a2,a3,a4,a5,a6,a7,a8,a9,a10,a11,a12,a13,a14,a15,a16,a17,a18,a19,a20,a21);
}
static void RsEnsureHook() {
    if (g_rsHookTried || !g_rsOn.load() || !PaintsSupported() || g_unloading.load()) return;
    g_rsHookTried = true; uint8_t* fn = (uint8_t*)Code(mxb::RVA_RIDER_GFX_BUILD);
    static const uint8_t sig[] = {0x40,0x53,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,0x48,0x81,0xEC,0xB8,0x09,0x00,0x00};
    if (!fn || mxb::LooksDetoured(fn) || memcmp(fn, sig, sizeof(sig))) { Log("[modelsync] rider builder 0x4CE00 is detoured or has an unknown prologue; disabled"); return; }
    if (InstallHook(fn, (void*)&hkRiderGfxBuild, (void**)&g_rsOrigBuild, "riderGfxBuild(0x4CE00)")) Log("[modelsync] rider builder hook installed");
}
static void RsScan() {
    std::vector<frostmod::RiderLook> looks;
    ridersync::GearIndex index;
    {
        std::lock_guard<std::mutex> lk(g_riderLooksMutex);
        looks = g_riderLooks;
        index = g_rsIndex;
    }
    const char* me = frostmod::crash::TheContext().rider;
    if (!me[0]) return;
    for (int i = 0; i < mxb::VEHICLE_MAX && i < 64; ++i) {
        const uintptr_t v = VehicleAt(i);
        const int key = SafeReadInt((const int*)(v + mxb::VEH_KEY));
        if (!SafeReadInt((const int*)v)) {
            g_rsOverride[i] = {};
            DropModelSyncPending(i);
            continue;
        }
        if (g_rsOverride[i].key && g_rsOverride[i].key != key) {
            g_rsOverride[i] = {};
            DropStaleModelSyncPending(i, key);
            continue;
        }
        if (IsLocalRider(i, me)) continue;
        char name[32];
        RiderNameOf(LoadRequestOf(i), name);
        if (!name[0]) continue;
        const frostmod::RiderLook* look = nullptr;
        for (const auto& candidate : looks) {
            if (frostmod::NameMatches(candidate.rider, name)) {
                look = &candidate;
                break;
            }
        }
        std::string own[ridersync::kParts];
        for (int p = 0; p < ridersync::kParts; ++p) {
            char folder[32] = {};
            SafeCopyStr((void*)(v + RsVehOffset((ridersync::Part)p)), folder, sizeof(folder));
            own[p] = folder;
        }
        auto next = ridersync::Decide(look, key, own, index, RsInstalled);
        // Nothing to draw differently before or after: remember the key, no rebuild.
        if (!next.Any() && !g_rsOverride[i].Any()) {
            g_rsOverride[i] = std::move(next);
            continue;
        }
        if (next != g_rsOverride[i]) {
            g_rsOverride[i] = std::move(next);
            QueueModelSyncRebuild(i, key);
        }
    }
}
void RiderSyncTick() {
    RsEnsureHook();
    if (!g_rsOn.load()) return;
    static uint64_t nextScan = 0;
    const uint64_t now = GetTickCount64();
    if (now >= nextScan) {
        nextScan = now + 2000;
        __try {
            RsScan();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            static bool once = false;
            if (!once) {
                once = true;
                Log("[modelsync] vehicle scan faulted");
            }
        }
    }
}

static void ModelSyncRebuildTick() {
    if (!g_modelSyncPending || g_reloadActive.load()) return;
    // One rider per rebuild, spaced out: a full grid arriving at once must not rebuild a rider
    // every frame, and a rebuild the game turns down is not retried on the next frame.
    static uint64_t nextBuild = 0;
    const uint64_t now = GetTickCount64();
    if (now < nextBuild) return;
    static bool waiting = false;
    if (GameDefersRiderBuild()) {
        if (!waiting) Log("[modelsync] waiting for the pits");
        waiting = true;
        return;
    }
    waiting = false;
    int slot = 0;
    while (slot < mxb::VEHICLE_MAX && !(g_modelSyncPending & (1ull << slot))) {
        ++slot;
    }
    if (slot >= mxb::VEHICLE_MAX) return;
    const int key = SafeReadInt((const int*)(VehicleAt(slot) + mxb::VEH_KEY));
    if (!SafeReadInt((const int*)VehicleAt(slot)) || key != g_modelSyncPendingKey[slot]) {
        DropModelSyncPending(slot);
        return;
    }
    char name[32];
    RiderNameOf(LoadRequestOf(slot), name);
    Log("[modelsync] slot %d '%s': rider='%s' helmet='%s' boots='%s'", slot, name,
        g_rsOverride[slot].folder[0].c_str(), g_rsOverride[slot].folder[1].c_str(),
        g_rsOverride[slot].folder[2].c_str());
    nextBuild = now + 2000;
    if (RebuildRidersIn(1ull << slot, "model sync")) {
        DropModelSyncPending(slot);
        // The builder may have used a shadow index; roster paint lookup must use the real bike.
        ApplyBikePaint(slot, false);
    }
}

// ===========================================================================
// CHANGE BIKE / GEAR (F8 -> 0)
//
// The game has a stock mid-session identity change (see the map's net/change.c): the
// client sends CHANGEREQUEST 0x0F with a new identity blob (bus 0x365), the server checks
// it like a join and answers CHANGEANSWER; on accept the client recomputes its content
// check itself (mode 34, 0x6ABB0) and answers CHECKENTERING, and every client - this one
// included - rebuilds the rider from CHANGEINFO (0x5E570). No stock screen reaches it in a
// session, so this panel does: pick bike, paint and gear from what is installed, and send.
//
// FrostMod builds the blob from the identity the server last accepted (0x598D78) with the
// picked names written in, and writes the same names into the local selection (0xE54A40)
// so the game's own follow-up (checksum, local rebuild) sees them. If the server refuses,
// the selection is put back. The server decides what is allowed: pits only, the bike's
// class, practice or warmup (mxbserver); a stock server applies its join checks.
std::atomic<bool> g_chOpen{false};

struct ChRow {
    const char* label;
    int blob;                        // offset of the name in the identity blob
    int sel;                         // offset in the selection struct 0xE54A40
    std::vector<std::string> opts;
    int cur = 0;
};
static std::vector<ChRow> g_chRows;
static int g_chCursor = 0;
static std::string g_chError;
// The request in flight: what was sent, what to restore, and until when to wait.
static bool g_chPending = false;
static ULONGLONG g_chDeadline = 0;
static uint8_t g_chSent[mxb::IDENTITY_MAX];
static int g_chSentLen = 0;
static uint8_t g_chSelBackup[mxb::SEL_SPAN];
// Once a change is accepted, the old own-vehicle record waiting to be freed (see changefree.h:
// the game builds the new bike in a free record and never tears the old one down).
static frostmod::ChangeSnapshot g_chFree;
static ULONGLONG g_chFreeSince = 0;
static void VehTearDown(int i);                          // fwd (the old record's teardown)

enum { CH_BIKE, CH_PAINT, CH_HELMET, CH_HELMET_PAINT, CH_GOGGLES, CH_SUIT, CH_GLOVES,
       CH_BOOTS, CH_BOOTS_PAINT, CH_COUNT };

// Names in a model list (entry +0 is the folder), or a paint table's names for one model.
static std::vector<std::string> ChModels(uintptr_t table, uintptr_t count, int stride) {
    std::vector<std::string> out;
    const int n = SafeReadInt((const int*)(g_base + count));
    const uintptr_t arr = ReadPtr(table);
    char name[64];
    for (int i = 0; arr && i < n && i < 100000; ++i)
        if (SafeCopyStr((void*)(arr + (uintptr_t)i * stride), name, sizeof(name)) && name[0]) out.push_back(name);
    return out;
}
static std::vector<std::string> ChPaints(uintptr_t table, uintptr_t count, int model) {
    std::vector<std::string> out;
    const int n = SafeReadInt((const int*)(g_base + count));
    const uintptr_t tab = ReadPtr(table);
    char name[64];
    for (int i = 0; tab && model >= 0 && i < n && i < 1000000; ++i) {
        const uintptr_t e = tab + (uintptr_t)i * mxb::PAINT_STRIDE;
        if (SafeReadInt((const int*)(e + mxb::PAINT_BIKE)) != model) continue;
        if (SafeCopyStr((void*)(e + mxb::PAINT_NAME), name, sizeof(name)) && name[0]) out.push_back(name);
    }
    return out;
}
static int ChIndexOf(const std::vector<std::string>& v, const char* name) {
    for (size_t i = 0; i < v.size(); ++i) if (_stricmp(v[i].c_str(), name) == 0) return (int)i;
    return -1;
}
static const char* ChValue(int row) {
    const ChRow& r = g_chRows[row];
    return r.opts.empty() ? "" : r.opts[r.cur].c_str();
}

// Rebuild the option lists that depend on a model after the model row moved.
static void ChRefreshDependents(const char* identity) {
    const mxb::GearPart& suit = mxb::kGearParts[0];
    const mxb::GearPart& boots = mxb::kGearParts[1];
    const mxb::GearPart& helmet = mxb::kGearParts[2];
    auto keep = [&](ChRow& r, std::vector<std::string> opts) {
        const std::string was = r.opts.empty() ? std::string() : r.opts[r.cur];
        r.opts = std::move(opts);
        int i = was.empty() ? -1 : ChIndexOf(r.opts, was.c_str());
        if (i < 0 && identity) i = ChIndexOf(r.opts, identity + r.blob);
        r.cur = i < 0 ? 0 : i;
    };
    keep(g_chRows[CH_PAINT], ChPaints(mxb::RVA_PAINT_TABLE, mxb::RVA_PAINT_COUNT,
                                      BikeIndexOf(ChValue(CH_BIKE))));
    const int h = GearModelIndex(helmet, ChValue(CH_HELMET));
    keep(g_chRows[CH_HELMET_PAINT], ChPaints(helmet.src[0].table, helmet.src[0].count, h));
    keep(g_chRows[CH_GOGGLES], ChPaints(helmet.src[1].table, helmet.src[1].count, h));
    char riderModel[32] = {0};
    if (identity) strncpy_s(riderModel, identity + 0xC0, _TRUNCATE);
    const int rm = GearModelIndex(suit, riderModel);
    keep(g_chRows[CH_SUIT], ChPaints(suit.src[0].table, suit.src[0].count, rm));
    keep(g_chRows[CH_GLOVES], ChPaints(suit.src[1].table, suit.src[1].count, rm));
    const int bt = GearModelIndex(boots, ChValue(CH_BOOTS));
    keep(g_chRows[CH_BOOTS_PAINT], ChPaints(boots.src[0].table, boots.src[0].count, bt));
}

// The identity the server last accepted from us, or false when there is none yet.
static bool ChReadIdentity(uint8_t (&blob)[mxb::IDENTITY_MAX], int& len) {
    len = SafeReadInt((const int*)(g_base + mxb::RVA_IDENTITY_LEN));
    if (len < mxb::IDENTITY_MIN || len > mxb::IDENTITY_MAX) return false;
    return SafeReadBytes((const char*)(g_base + mxb::RVA_IDENTITY), (char*)blob, len) == (size_t)len;
}

// Riding, by the game's own page stack (see PagesShowRiding). -1 = cannot tell (then the
// server decides, as before).
static int ChRiding() {
    const int layer = SafeReadInt((const int*)(g_base + mxb::RVA_PAGE_LAYER));
    if (layer < 1 || layer > 16) return -1;
    const uintptr_t st = g_base + mxb::RVA_PAGE_STACKS + (uintptr_t)(layer - 1) * mxb::PAGE_STACK_STRIDE;
    const int depth = SafeReadInt((const int*)st);
    if (depth < 0 || depth > mxb::PAGE_STACK_MAX) return -1;
    char names[mxb::PAGE_STACK_MAX][16] = {};
    const char* ptrs[mxb::PAGE_STACK_MAX] = {};
    for (int i = 0; i < depth; ++i) {
        const int page = SafeReadInt((const int*)(st + 4 + 4 * i));
        if (page < 1 || page > mxb::PAGE_COUNT) return -1;
        const uintptr_t name = ReadPtr(mxb::RVA_PAGE_TABLE + (uintptr_t)(page - 1) * mxb::PAGE_STRIDE);
        if (!name || !SafeCopyStr((void*)name, names[i], sizeof(names[i]))) return -1;
        ptrs[i] = names[i];
    }
    return frostmod::PagesShowRiding(ptrs, depth) ? 1 : 0;
}
static const char kChGoToPits[] = "Go to the pits to change bike";

void OpenChange() {
    g_chError.clear();
    if (!PaintsSupported()) { SetStatus("change: not supported here", 3000); return; }
    if (ChRiding() == 1) {
        Log("[change] panel refused - on track (the game is on its track page, not the pits)");
        SetStatus(kChGoToPits, 4000);
        return;
    }
    uint8_t id[mxb::IDENTITY_MAX] = {0};
    int len = 0;
    if (!ChReadIdentity(id, len)) {
        Log("[change] no accepted identity yet - join a server first");
        SetStatus("change: join a server first", 3000);
        return;
    }
    const char* ident = (const char*)id;
    const mxb::GearPart& boots = mxb::kGearParts[1];
    const mxb::GearPart& helmet = mxb::kGearParts[2];
    g_chRows = {
        {"Bike",         0x020, 0xAE0, {}}, {"Bike paint",   0x080, 0xB40, {}},
        {"Helmet",       0x0E0, 0xBA0, {}}, {"Helmet paint", 0x100, 0xBC0, {}},
        {"Goggles",      0x120, 0xBE0, {}}, {"Suit",         0x160, 0xC20, {}},
        {"Gloves",       0x1E0, 0xCA0, {}}, {"Boots",        0x1A0, 0xC60, {}},
        {"Boots paint",  0x1C0, 0xC80, {}},
    };
    // Bikes: folder names from the bike array, in its own order.
    {
        std::vector<std::string> bikes;
        const int n = SafeReadInt((const int*)(g_base + mxb::RVA_BIKE_COUNT));
        const uintptr_t arr = ReadPtr(mxb::RVA_BIKE_LIST);
        char name[64];
        for (int i = 0; arr && i < n && i < 100000; ++i)
            if (SafeCopyStr((void*)(arr + (uintptr_t)i * mxb::BIKE_STRIDE + mxb::BIKE_FOLDER), name, sizeof(name)) &&
                name[0] && !frostmod::bikesync::LooksLikeShadow(name))
                bikes.push_back(name);
        g_chRows[CH_BIKE].opts = bikes;
    }
    g_chRows[CH_HELMET].opts = ChModels(helmet.model_table, helmet.model_count, helmet.model_stride);
    g_chRows[CH_BOOTS].opts  = ChModels(boots.model_table, boots.model_count, boots.model_stride);
    for (int r : {CH_BIKE, CH_HELMET, CH_BOOTS}) {
        const int i = ChIndexOf(g_chRows[r].opts, ident + g_chRows[r].blob);
        g_chRows[r].cur = i < 0 ? 0 : i;
    }
    ChRefreshDependents(ident);
    g_chCursor = 0;
    g_chOpen.store(true);
    Log("[change] panel opened - %zu bike(s), %zu helmet(s), %zu boots; current bike '%s'",
        g_chRows[CH_BIKE].opts.size(), g_chRows[CH_HELMET].opts.size(),
        g_chRows[CH_BOOTS].opts.size(), ident + 0x20);
}
void CloseChange() { g_chOpen.store(false); }

// The server's answer. The client's CHANGEANSWER handler (0x2A51E9) hands the code to the
// game as net event 4 through the event callback pointer [0x9CB8B0]; while a change is in
// flight that pointer is wrapped so the code is seen here, then passed on untouched.
using NetEvent_t = int64_t(__fastcall*)(int, int, int, int);
static NetEvent_t g_origNetEvent = nullptr;
static std::atomic<int> g_chAnswer{INT_MIN};           // INT_MIN = no answer yet
// An accepted change from anywhere - this panel or the game's own menu - as the own vehicle
// stood when the answer came in: index << 32 | race number, -1 = none. Taken before the
// game's callback runs, which is what moves the own vehicle to the new record.
static std::atomic<int64_t> g_chAccepted{-1};
static int64_t __fastcall ChNetEvent(int ev, int a, int b, int c) {
    if (ev == mxb::NET_EVENT_CHANGEANSWER) {
        g_chAnswer.store(a);
        const int own = SafeReadInt((const int*)(g_base + mxb::RVA_OWN_VEHICLE)) - 1;
        const auto snap = frostmod::SnapshotOnAnswer(a, own, own >= 0 && own < mxb::VEHICLE_MAX
            ? SafeReadInt((const int*)(VehicleAt(own) + mxb::VEH_KEY)) : 0, mxb::VEHICLE_MAX);
        if (snap.index >= 0) g_chAccepted.store((int64_t)snap.index << 32 | (uint32_t)snap.key);
        Log("[change] got CHANGEANSWER (0x10) rej=%d, own vehicle %d", a, own);
    }
    return g_origNetEvent ? g_origNetEvent(ev, a, b, c) : 0;
}
static bool SwapNetEvent(bool on) {
    const uintptr_t slot = g_base + mxb::RVA_NET_EVENT_PTR;
    __try {
        void* cur = *(void* volatile*)slot;
        if (on) {
            if (cur == (void*)&ChNetEvent) return true;
            if (!cur) return false;
            g_origNetEvent = (NetEvent_t)cur;
            *(void* volatile*)slot = (void*)&ChNetEvent;
        } else if (cur == (void*)&ChNetEvent && g_origNetEvent) {
            *(void* volatile*)slot = (void*)g_origNetEvent;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// mxbserver's codes (#99). A stock server answers with its own join-check codes, which share
// these numbers but not their meanings, and the client cannot tell the two hosts apart, so the
// meaning is only a hint after the code.
static const char* ChRejText(int rej) {
    switch (rej) {
    case 1: return "malformed request";
    case 2: return "bike/series/tyre not allowed on this server";
    case 3: return "you are on track - go to the pits";
    case 4: return "only in waiting, practice or warmup";
    case 5: return "wait 5 s between changes";
    case 6: return "server busy, try again";
    default: return nullptr;
    }
}

static bool CallChangeRequest(BusFn bus, const uint8_t* blob, int len) {
    __try {
        bus(mxb::CMD_CHANGE_REQUEST, (void*)blob, (void*)(intptr_t)len, nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static bool WriteBytes(uintptr_t at, const void* src, size_t n) {
    __try { memcpy((void*)at, src, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Send the picked identity. Frame thread only (called from the key handler in Tick).
static void ApplyChange() {
    if (g_chPending) { g_chError = "a change is already waiting for the server"; return; }
    if (ChRiding() == 1) { g_chError = kChGoToPits; Log("[change] not sent - on track"); return; }
    BusFn bus = ResolveBus();
    uint8_t blob[mxb::IDENTITY_MAX] = {0};
    int len = 0;
    if (!bus || !ChReadIdentity(blob, len)) { g_chError = "not connected to a server"; return; }
    const uintptr_t sel = g_base + mxb::RVA_SELECTION;
    if (SafeReadBytes((const char*)(sel + mxb::SEL_FIRST), (char*)g_chSelBackup, mxb::SEL_SPAN) != mxb::SEL_SPAN) {
        g_chError = "cannot read the game's selection"; return;
    }
    bool changed = false;
    for (const ChRow& r : g_chRows) {
        char field[32] = {0};
        strncpy_s(field, ChValue((int)(&r - &g_chRows[0])), _TRUNCATE);
        if (strncmp((const char*)blob + r.blob, field, sizeof(field)) != 0) changed = true;
        memcpy(blob + r.blob, field, sizeof(field));
        if (!WriteBytes(sel + r.sel, field, sizeof(field))) { g_chError = "cannot write the selection"; return; }
    }
    if (!changed) { g_chError = "nothing changed"; return; }
    memcpy(g_chSent, blob, len);
    g_chSentLen = len;
    Log("[change] CHANGEREQUEST: bike '%s' paint '%s' helmet '%s' boots '%s' (%d bytes)",
        blob + 0x20, blob + 0x80, blob + 0xE0, blob + 0x1A0, len);
    if (!CallChangeRequest(bus, blob, len)) {
        WriteBytes(sel + mxb::SEL_FIRST, g_chSelBackup, mxb::SEL_SPAN);
        g_chError = "sending the change faulted";
        Log("[change] bus 0x365 faulted - selection restored");
        return;
    }
    g_chAnswer.store(INT_MIN);
    g_chPending = true;
    g_chDeadline = GetTickCount64() + 8000;
    CloseChange();
    SetStatus("change sent - waiting for the server", 8000);
}

// Settle a change in flight, once a frame from Tick. Accepted = the server's CHANGEANSWER
// made our identity the blob we sent. Anything else by the deadline is a refusal (pits
// only, class, session type...), and the selection goes back to what it was.
// After an accept: free the old own-vehicle record once the game has moved off it.
static void ChFreeOldTick() {
    if (const int64_t acc = g_chAccepted.exchange(-1); acc >= 0) {
        g_chFree = {(int)(acc >> 32), (int)(uint32_t)acc};
        g_chFreeSince = GetTickCount64();
    }
    if (g_chFree.index < 0) return;
    // Left the server (no accepted identity): whatever was pending belongs to that session.
    const int idLen = SafeReadInt((const int*)(g_base + mxb::RVA_IDENTITY_LEN));
    if (idLen < mxb::IDENTITY_MIN || idLen > mxb::IDENTITY_MAX) { g_chFree = {}; return; }
    const uintptr_t v = VehicleAt(g_chFree.index);
    const int now = SafeReadInt((const int*)(g_base + mxb::RVA_OWN_VEHICLE)) - 1;
    const auto d = frostmod::DecideChangeFree(g_chFree, now, SafeReadInt((const int*)v) != 0,
                                              SafeReadInt((const int*)(v + mxb::VEH_KEY)),
                                              GetTickCount64() - g_chFreeSince, mxb::VEHICLE_MAX);
    if (d == frostmod::ChangeFree::Wait) return;
    if (d == frostmod::ChangeFree::Free) {
        Log("[change] own bike moved from vehicle %d to %d - freeing the old one (race %d) so it "
            "does not stay on the stand", g_chFree.index, now, g_chFree.key);
        VehTearDown(g_chFree.index);
    } else {
        Log("[change] own vehicle %d not freed (index now %d; it was already gone, reused, or the "
            "game never moved off it)", g_chFree.index, now);
    }
    g_chFree = {};
}

void PollChange() {
    SwapNetEvent(true);   // stays on while connected: a change from the game's menu needs it too
    ChFreeOldTick();
    if (!g_chPending) return;
    const int ans = g_chAnswer.load();
    if (ans != INT_MIN && ans != 0) {                     // an explicit refusal
        g_chPending = false;
        WriteBytes(g_base + mxb::RVA_SELECTION + mxb::SEL_FIRST, g_chSelBackup, mxb::SEL_SPAN);
        char msg[160];
        const char* hint = ChRejText(ans);
        if (hint) sprintf_s(msg, "change refused by the server (%d; on mxbserver: %s)", ans, hint);
        else      sprintf_s(msg, "change refused by the server (%d)", ans);
        Log("[change] %s - selection restored", msg);
        SetStatus(msg, 6000);
        return;
    }
    uint8_t now[mxb::IDENTITY_MAX] = {0};
    int len = 0;
    if (ChReadIdentity(now, len) && len == g_chSentLen && memcmp(now, g_chSent, 0x240) == 0) {
        g_chPending = false;
        Log("[change] accepted by the server - the game rebuilds the bike from here");
        SetStatus("change accepted", 4000);
        return;
    }
    if (GetTickCount64() < g_chDeadline) return;
    g_chPending = false;
    WriteBytes(g_base + mxb::RVA_SELECTION + mxb::SEL_FIRST, g_chSelBackup, mxb::SEL_SPAN);
    Log("[change] no answer within 8 s%s - selection restored",
        ans == INT_MIN ? " (no CHANGEANSWER seen at all)" : " (accepted but identity differs)");
    SetStatus(ans == INT_MIN ? "no answer from the server" : "change not applied", 6000);
}

// Keys while the panel is open: Up/Down row, Left/Right value, Enter send, Esc close.
void HandleChangeKeys() {
    if (!g_chOpen.load() || g_chRows.empty()) return;
    static bool pU, pD, pL, pR, pE, pX;
    auto edge = [](int vk, bool& prev) {
        const bool k = (GetAsyncKeyState(vk) & 0x8000) != 0;
        const bool e = k && !prev; prev = k; return e;
    };
    const int n = (int)g_chRows.size();
    if (edge(VK_UP, pU))   g_chCursor = (g_chCursor - 1 + n) % n;
    if (edge(VK_DOWN, pD)) g_chCursor = (g_chCursor + 1) % n;
    const bool left = edge(VK_LEFT, pL), right = edge(VK_RIGHT, pR);
    if (left || right) {
        ChRow& r = g_chRows[g_chCursor];
        const int m = (int)r.opts.size();
        if (m) {
            r.cur = (r.cur + (right ? 1 : m - 1)) % m;
            if (g_chCursor == CH_BIKE || g_chCursor == CH_HELMET || g_chCursor == CH_BOOTS)
                ChRefreshDependents(nullptr);
            g_chError.clear();
        }
    }
    if (edge(VK_RETURN, pE)) ApplyChange();
    if (edge(VK_ESCAPE, pX)) { CloseChange(); Log("[change] panel closed (Esc)"); }
}

// Panel text, shared by both renderers.
static int ChangeLines(char (*out)[160], int max) {
    int k = 0;
    sprintf_s(out[k++], 160, ChRiding() == 1 ? "Change bike / gear   (go to the pits to change bike)"
                                             : "Change bike / gear   (in the pits; the server decides)");
    for (int i = 0; i < (int)g_chRows.size() && k < max - 2; ++i) {
        const ChRow& r = g_chRows[i];
        sprintf_s(out[k++], 160, "%s %-13s < %s >%s", i == g_chCursor ? ">" : " ", r.label,
                  r.opts.empty() ? "(none installed)" : r.opts[r.cur].c_str(),
                  r.opts.size() > 1 ? "" : "");
    }
    sprintf_s(out[k++], 160, "%s", g_chError.empty()
        ? "  Up/Down row   Left/Right choose   Enter send   Esc close" : g_chError.c_str());
    return k;
}


// ===========================================================================
// RIDER TELEMETRY  -  sanctioned PiBoSo callbacks
//
// The radar and the on-screen rider outlines this section used to feed were removed in
// v0.39.3. What remains is the data itself, because the MXB App session block (voice
// chat's who-is-where) publishes the same table - see SessionPublish.
//
// Data comes entirely from the plugin API callbacks (implemented at the bottom
// of this file, next to Draw()): RunTelemetry (our world pos), RaceTrackPosition
// (EVERY rider's live world pos + yaw), RaceAddEntry/RaceClassification (race
// number -> name + laps-done, for the lap-status coloring). No memory reads.
//
// The one thing the plugin API does NOT give us is the camera view-projection
// matrix, which the on-screen outline needs to project a rider's world XYZ to a
// screen box. MX Bikes is OpenGL, so we capture it from the fixed-function GL
// pipeline (hkGlLoadMatrixf below). If capture ever fails validation, the ESP
// degrades to a screen-edge directional arrow that needs no matrix.
//
// The world-axis / yaw conventions are settled from PiBoSo's SDK header and
// MXBMRP3's working implementation -- see the block above GroundUV below. What
// still wants a live run is the GL view-projection capture the outline needs;
// the radar itself no longer depends on anything unconfirmed.
// ===========================================================================

// ---- SDK structs -----------------------------------------------------------
// In pluginsdk.h, one layout per title: the three games hand these callbacks different
// structs, and `g_abi` says which. What is shared (`sdk::`) is shared because all three
// SDKs agree byte for byte, not because it was convenient. Every ingest below still
// guards on the size the callback itself reports.


// ---- shared rider snapshot (producer = game data threads; consumer = render) -

// ---- overlay size ----------------------------------------------------------
// The GL overlay lays out in device pixels, so on a 4K screen it drew at half the
// apparent size it has at 1080p. Both renderers now multiply by a scale: the GL one
// by the viewport height as well (so a panel is the same share of any screen, which
// the normalized Draw() path already was), and both by this user setting (F8 > 6).
static std::atomic<int> g_uiPct{100};                          // percent, persisted
static const int        kUiSteps[] = { 75, 100, 125, 150, 175, 200 };
static float UiUserScale() { return g_uiPct.load() * 0.01f; }
static void  UiCycleScale() {
    const int n = (int)(sizeof(kUiSteps) / sizeof(kUiSteps[0]));
    int cur = g_uiPct.load(), next = kUiSteps[0];
    for (int i = 0; i < n; ++i) if (kUiSteps[i] == cur) { next = kUiSteps[(i + 1) % n]; break; }
    g_uiPct.store(next);
}

static std::mutex g_radMutex;                // guards everything below
struct RadRider { int raceNum; float x, y, z, yawDeg; int crashed; };
static bool     g_radHaveMe = false;
static float    g_radMeX = 0, g_radMeY = 0, g_radMeZ = 0;   // from RunTelemetry
static int      g_radN = 0;
static RadRider g_radRiders[64];             // from RaceTrackPosition
static ULONGLONG g_radStampMs = 0;
struct RadEntry { int raceNum; int numLaps; char name[24]; };
static int      g_radNEntries = 0;
static RadEntry g_radEntries[64];            // from RaceAddEntry / RaceClassification
static std::uint32_t g_radRemoveCount = 0;

static int RadFindEntry(int raceNum) {       // caller holds g_radMutex
    for (int i = 0; i < g_radNEntries; ++i)
        if (g_radEntries[i].raceNum == raceNum) return i;
    return -1;
}

// ---- ingest (called from the plugin callbacks; take the lock) ---------------
static void RadStoreTelemetry(const void* d, int size) {
    if (!d || size < (int)sizeof(sdk::VehicleDataPrefix)) return;
    const auto* b = (const sdk::VehicleDataPrefix*)d;
    std::lock_guard<std::mutex> lk(g_radMutex);
    g_radMeX = b->m_fPosX; g_radMeY = b->m_fPosY; g_radMeZ = b->m_fPosZ;
    g_radHaveMe = true;
}
// `elem` is the game's stride, and we walk the array with it. A stride LARGER than our
// struct is fine and expected -- a later game build appending fields still puts the ones
// we read at the same offsets. A stride SMALLER than it is not: we'd read each element's
// tail out of the next element, and the last one off the end of the array.
// The element size compared against is THIS TITLE's: Kart Racing Pro's entry is 24 bytes
// where the bike titles' is 28 (it has no crashed flag), so a guard written against MX's
// struct throws every kart on the grid away and the radar just stays empty.
static void RadStoreTrackPositions(int n, const void* arr, int elem) {
    if (!arr || elem < g_abi->tp_size) {
        std::lock_guard<std::mutex> lk(g_radMutex); g_radN = 0; return;
    }
    std::lock_guard<std::mutex> lk(g_radMutex);
    if (n < 0) n = 0; if (n > 64) n = 64;
    g_radN = 0;
    for (int i = 0; i < n; ++i) {
        const char* p = (const char*)arr + (size_t)i * elem;
        const auto* e = (const sdk::TrackPositionPrefix*)p;
        RadRider& r = g_radRiders[g_radN++];
        r.raceNum = e->m_iRaceNum; r.x = e->m_fPosX; r.y = e->m_fPosY; r.z = e->m_fPosZ;
        r.yawDeg = e->m_fYaw;
        // Absent on a title that has no such field: not crashed, rather than whatever the
        // next element's race number happens to be.
        r.crashed = (g_abi->tp_crashed >= 0 && elem >= g_abi->tp_crashed + (int)sizeof(int))
                    ? *(const int*)(p + g_abi->tp_crashed) : 0;
    }
    g_radStampMs = GetTickCount64();
}
static void RadAddEntry(const void* d, int size) {
    if (!d || size < (int)sizeof(sdk::RaceAddEntry)) return;
    const auto* a = (const sdk::RaceAddEntry*)d;
    std::lock_guard<std::mutex> lk(g_radMutex);
    int i = RadFindEntry(a->m_iRaceNum);
    // New to us, rather than the same rider's entry being restated: only the first is
    // "someone joined", and the trail is 32 lines long - it cannot afford repeats.
    const bool isNew = (i < 0);
    if (i < 0 && g_radNEntries < 64) { i = g_radNEntries++; g_radEntries[i].numLaps = 0; }
    if (i >= 0) { g_radEntries[i].raceNum = a->m_iRaceNum;
                  strncpy_s(g_radEntries[i].name, a->m_szName, _TRUNCATE); }
    // The crashes this trail exists for are reported as worse on a full server, so how
    // full it was getting is part of the report.
    if (i >= 0 && isNew)
        frostmod::crash::Note("rider #%d joined (%d in the session)",
                              a->m_iRaceNum, g_radNEntries);
}
static void RadRemoveEntry(const void* d, int size) {
    if (!d || size < (int)sizeof(int)) return;
    int raceNum = *(const int*)d;            // payload starts with m_iRaceNum
    std::lock_guard<std::mutex> lk(g_radMutex);
    int i = RadFindEntry(raceNum);
    if (i >= 0) g_radEntries[i] = g_radEntries[--g_radNEntries];
    if (i >= 0) {
        frostmod::crash::Note("rider #%d left (%d in the session)",
                              raceNum, g_radNEntries);
        if (sessionlog::ShouldLogRemove(++g_radRemoveCount))
            Log("[session] rider #%d removed by the game (%d left on the list)",
                raceNum, g_radNEntries);
    }
}
// GP Bikes and Kart Racing Pro carry an m_fBestSpeed that MX Bikes does not, so both the
// element size and where m_iNumLaps sits inside it are per-title (see pluginsdk.h). Read
// with the wrong one, the lap-status colouring reads a best-lap time as a lap count.
static void RadStoreClassification(const void* arr, int n, int elem) {
    if (!arr || elem < g_abi->cls_entry_size) return;  // see above
    std::lock_guard<std::mutex> lk(g_radMutex);
    if (n < 0) n = 0; if (n > 64) n = 64;
    for (int k = 0; k < n; ++k) {
        const char* c = (const char*)arr + (size_t)k * elem;
        int raceNum = *(const int*)c;                            // first field in all three
        int numLaps = *(const int*)(c + g_abi->cls_entry_num_laps);
        int i = RadFindEntry(raceNum);
        if (i < 0 && g_radNEntries < 64) { i = g_radNEntries++; g_radEntries[i].name[0] = 0; }
        if (i >= 0) { g_radEntries[i].raceNum = raceNum; g_radEntries[i].numLaps = numLaps; }
    }
}
static void RadResetRace() {
    std::lock_guard<std::mutex> lk(g_radMutex);
    g_radN = 0; g_radNEntries = 0; g_radHaveMe = false;
    g_radRemoveCount = 0;
}

// ---- rider visibility: widening the remote-rider playback gap -----------------
// What this is and why it is done this way: antifreeze.h. In short, the game stops drawing
// a remote rider whose snapshots arrive more than 0.3 s apart, and on a full gate the server
// starves the riders furthest from you until exactly that happens. We repoint one comparison
// at a number we own so the window is wider.
//
// The game's own 0.3 is NOT overwritten: 37 unrelated sites read those same eight bytes.
//
// MX Bikes only. The RVA is from that title's image; GP Bikes and Kart Racing Pro have their
// own layouts and the same address there is some other code entirely. Guarded on g_game
// rather than hoped about, for the reason offsets_test.cpp exists.
static std::atomic<bool> g_afOn{true};
static double            g_afLimit   = antifreeze::kDefaultLimitSeconds;
static double*           g_afCell    = nullptr;  // the value the patched instruction reads
static uintptr_t         g_afSite    = 0;        // VA of the instruction we rewrote
static uint8_t           g_afOrig[antifreeze::kSiteLen] = {0};
static bool              g_afPatched = false;

static double* AfAllocCellNear(uintptr_t site) {
    return (double*)AllocNear(site, sizeof(double), PAGE_READWRITE);
}

// Apply, or just retune if we are already applied. Retuning is a plain store to our own
// cell - the instruction does not change again once it points at us.
static bool AfApply(double seconds) {
    g_afLimit = antifreeze::ClampLimit(seconds);
    if (g_afPatched) { *g_afCell = g_afLimit; Log("[antifreeze] limit now %.2fs", g_afLimit); return true; }

    if (g_game != &GAME_MXB) {
        Log("[antifreeze] not applied: this is %s, the offset is MX Bikes' only",
            g_game && g_game->display ? g_game->display : "another title");
        return false;
    }
    if (!g_base) { Log("[antifreeze] not applied: no module base"); return false; }

    const uintptr_t site = Code(antifreeze::kRvaSite);
    const uint8_t*  p    = reinterpret_cast<const uint8_t*>(site);
    if (!site || !CodeMatches(antifreeze::kRvaSite, antifreeze::kSiteBytes, antifreeze::kSiteLen)) {
        // A game update, or somebody else got here first. Either way the four bytes we would
        // write are no longer the middle of the instruction we think they are.
        Log("[antifreeze] not applied: bytes at +0x%llX are not the comparison we expect "
            "(game updated?). Nothing patched.", (unsigned long long)antifreeze::kRvaSite);
        return false;
    }

    g_afCell = AfAllocCellNear(site);
    if (!g_afCell) { Log("[antifreeze] not applied: no free page within reach"); return false; }
    *g_afCell = g_afLimit;

    int32_t disp = 0;
    if (!antifreeze::PlanDisp(site, reinterpret_cast<uintptr_t>(g_afCell), &disp)) {
        VirtualFree(g_afCell, 0, MEM_RELEASE); g_afCell = nullptr;
        Log("[antifreeze] not applied: cell out of rel32 reach");
        return false;
    }

    // Only the four displacement bytes are written; the opcode is left alone. Done at init,
    // before a session exists, so the playback path this sits in is not running yet.
    DWORD prot = 0;
    if (!VirtualProtect((void*)site, antifreeze::kSiteLen, PAGE_EXECUTE_READWRITE, &prot)) {
        VirtualFree(g_afCell, 0, MEM_RELEASE); g_afCell = nullptr;
        Log("[antifreeze] not applied: VirtualProtect failed (%lu)", GetLastError());
        return false;
    }
    memcpy(g_afOrig, p, antifreeze::kSiteLen);
    uint8_t* w = reinterpret_cast<uint8_t*>(site);
    for (int i = 0; i < 4; ++i) w[antifreeze::kDispOffset + i] = (uint8_t)((uint32_t)disp >> (8 * i));
    VirtualProtect((void*)site, antifreeze::kSiteLen, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), (void*)site, antifreeze::kSiteLen);

    // Prove it landed by decoding the bytes back, rather than assuming the write took.
    if (antifreeze::CurrentTarget(site, p) != reinterpret_cast<uintptr_t>(g_afCell)) {
        VirtualProtect((void*)site, antifreeze::kSiteLen, PAGE_EXECUTE_READWRITE, &prot);
        memcpy(w, g_afOrig, antifreeze::kSiteLen);
        VirtualProtect((void*)site, antifreeze::kSiteLen, prot, &prot);
        FlushInstructionCache(GetCurrentProcess(), (void*)site, antifreeze::kSiteLen);
        VirtualFree(g_afCell, 0, MEM_RELEASE); g_afCell = nullptr;
        Log("[antifreeze] not applied: the patch did not verify, reverted");
        return false;
    }

    g_afSite = site; g_afPatched = true;
    Log("[antifreeze] on: distant riders kept drawn up to %.2fs between updates "
        "(stock %.2fs), at +0x%llX", g_afLimit, antifreeze::kStockLimitSeconds,
        (unsigned long long)antifreeze::kRvaSite);
    return true;
}

// Put the instruction back exactly as it shipped. Called when the player turns it off.
static void AfRevert() {
    if (!g_afPatched) return;
    DWORD prot = 0;
    if (VirtualProtect((void*)g_afSite, antifreeze::kSiteLen, PAGE_EXECUTE_READWRITE, &prot)) {
        memcpy(reinterpret_cast<uint8_t*>(g_afSite), g_afOrig, antifreeze::kSiteLen);
        VirtualProtect((void*)g_afSite, antifreeze::kSiteLen, prot, &prot);
        FlushInstructionCache(GetCurrentProcess(), (void*)g_afSite, antifreeze::kSiteLen);
    }
    if (g_afCell) { VirtualFree(g_afCell, 0, MEM_RELEASE); g_afCell = nullptr; }
    g_afPatched = false;
    Log("[antifreeze] off: the game's own %.2fs limit is back", antifreeze::kStockLimitSeconds);
}

// ---- Aussie mode: other riders' collision bodies on the Beta 20 spring --------
// What this is, why, and whom it affects: aussie.h. Three sites in the remote-body stepper
// (0x166A10): the 20 x mass stiffness load is repointed at a 200.0 we own, and the vertical spring
// and damper terms jump through a small cave that scales them back to 20 x mass. Off unless
// aussiemode=1. Read at load, applied before any session exists, reverted at unload.
static std::atomic<bool> g_auOn{false};
static uint8_t*          g_auPage    = nullptr;   // cells + caves, execute-read once written
static bool              g_auPatched = false;
static uintptr_t         g_auBase    = 0;         // the stepper's own base: code RVAs are added to it
static uint8_t           g_auK[aussie::kKLen];    // site A as the game had it (its disp is per build)

// Write `n` bytes over game code. Returns false (and writes nothing) if the page cannot be made
// writable.
static bool AuWrite(uintptr_t at, const uint8_t* bytes, size_t n) {
    DWORD prot = 0;
    if (!VirtualProtect((void*)at, n, PAGE_EXECUTE_READWRITE, &prot)) return false;
    memcpy((void*)at, bytes, n);
    VirtualProtect((void*)at, n, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), (void*)at, n);
    return true;
}

static void AuPutBack() {
    if (!g_auBase) return;
    AuWrite(g_auBase + aussie::kRvaYd, aussie::kYdBytes, aussie::kYdLen);
    AuWrite(g_auBase + aussie::kRvaY,  aussie::kYBytes,  aussie::kYLen);
    AuWrite(g_auBase + aussie::kRvaK,  g_auK,            aussie::kKLen);
}

static bool AuApply() {
    if (g_auPatched) return true;
    if (g_game != &GAME_MXB) {
        Log("[aussie] not applied: this is %s, the offsets are MX Bikes' only",
            g_game && g_game->display ? g_game->display : "another title");
        return false;
    }
    if (!g_base) { Log("[aussie] not applied: no module base"); return false; }
    if (aussie::StockHasBeta20Springs(g_base)) {
        Log("[aussie] not needed: this build (beta21f or later) already puts other riders' "
            "collision bodies on the Beta 20 spring (k %.0f x mass, vertical %.0f x mass). "
            "Nothing patched.", aussie::kAussieK, aussie::kStockK);
        return false;
    }

    const uintptr_t at = Code(aussie::kRvaK);
    if (!at || !CodeMatches(aussie::kRvaK, aussie::kKBytes, aussie::kKLen) ||
        !CodeMatches(aussie::kRvaY, aussie::kYBytes, aussie::kYLen) ||
        !CodeMatches(aussie::kRvaYd, aussie::kYdBytes, aussie::kYdLen)) {
        Log("[aussie] not applied: the spring code is not the bytes we expect (game updated?). "
            "Nothing patched.");
        return false;
    }
    // All three sites are in one function, so they share its shift from beta21g.
    g_auBase = at - aussie::kRvaK;
    const uint8_t* k  = reinterpret_cast<const uint8_t*>(at);
    const uint8_t* y  = reinterpret_cast<const uint8_t*>(g_auBase + aussie::kRvaY);
    const uint8_t* yd = reinterpret_cast<const uint8_t*>(g_auBase + aussie::kRvaYd);
    memcpy(g_auK, k, aussie::kKLen);

    // A page the sites can reach with rel32. AfAllocCellNear commits a whole page.
    uint8_t* page = reinterpret_cast<uint8_t*>(AfAllocCellNear(at));
    if (!page) { Log("[aussie] not applied: no free page within reach"); return false; }
    aussie::Plan plan;
    if (!aussie::MakePlan(g_auBase, reinterpret_cast<uintptr_t>(page), &plan)) {
        VirtualFree(page, 0, MEM_RELEASE);
        Log("[aussie] not applied: the cave is out of rel32 reach");
        return false;
    }
    memcpy(page, plan.page, aussie::kPageUsed);
    DWORD old = 0;
    if (!VirtualProtect(page, aussie::kPageUsed, PAGE_EXECUTE_READ, &old)) {
        VirtualFree(page, 0, MEM_RELEASE);
        Log("[aussie] not applied: could not make the cave executable (%lu)", GetLastError());
        return false;
    }
    FlushInstructionCache(GetCurrentProcess(), page, aussie::kPageUsed);

    // The caves first, so a jump never lands before its target exists; then the jumps; then k.
    const bool ok = AuWrite(g_auBase + aussie::kRvaYd, plan.yd, aussie::kYdLen) &&
                    AuWrite(g_auBase + aussie::kRvaY,  plan.y,  aussie::kYLen) &&
                    AuWrite(g_auBase + aussie::kRvaK,  plan.k,  aussie::kKLen);
    if (!ok || !aussie::Matches(yd, plan.yd, aussie::kYdLen) ||
        !aussie::Matches(y, plan.y, aussie::kYLen) || !aussie::Matches(k, plan.k, aussie::kKLen)) {
        AuPutBack();
        VirtualFree(page, 0, MEM_RELEASE);
        Log("[aussie] not applied: the patch did not verify, reverted");
        return false;
    }
    g_auPage = page; g_auPatched = true;
    Log("[aussie] on: other riders' collision bodies on the Beta 20 spring (k %.0f x mass, "
        "vertical %.0f x mass; stock %.0f x mass)", aussie::kAussieK,
        aussie::kAussieK * aussie::kYSpring, aussie::kStockK);
    return true;
}

static void AuRevert() {
    if (!g_auPatched) return;
    AuPutBack();
    if (g_auPage) { VirtualFree(g_auPage, 0, MEM_RELEASE); g_auPage = nullptr; }
    g_auPatched = false;
    Log("[aussie] off: the game's own Beta 21 spring is back");
}

// ---- vehicle teardown: the bike-change cleanup's free of the old own-vehicle record ------
// Session end's per-vehicle teardown (0x71D50, rbx = rec + 0x50AC), in its order and under
// its conditions, then the record is zeroed as session end zeroes all of them. Its only
// caller is ChFreeOldTick (see changefree.h): after an accepted bike change the game builds
// the new bike in a free record and never tears the old one down.
static bool VehBus(uint32_t cmd, intptr_t a, intptr_t b) {
    BusFn bus = ResolveBus();
    if (!bus) return false;
    __try {
        bus(cmd, (void*)a, (void*)b, nullptr, nullptr, nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
using VehicleFree_t = int64_t(__fastcall*)(void*);
static bool VehFree(uintptr_t fn, void* arg) {
    __try { ((VehicleFree_t)fn)(arg); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static void VehTearDown(int i) {
    // Last line of defence: never a vehicle index out of range, never the vehicle the local
    // rider is on right now.
    if (i < 0 || i >= mxb::VEHICLE_MAX) { Log("[change] teardown refused: vehicle %d out of range", i); return; }
    if (SafeReadInt((const int*)(g_base + mxb::RVA_OWN_VEHICLE)) - 1 == i) {
        Log("[change] teardown refused: vehicle %d is the local rider's own", i);
        return;
    }
    const uintptr_t v = g_base + mxb::RVA_VEHICLES + (uintptr_t)i * mxb::VEHICLE_STRIDE;
    const auto rd = [&](int off) { return SafeReadInt((const int*)(v + off)); };
    const int kind = rd(mxb::VEH_KIND);
    if (kind == 1) {
        if (rd(mxb::VEH_LIVE2) == 0) {
            VehBus(0x239, rd(mxb::VEH_ID), 0);
            VehFree(Code(mxb::RVA_VEHICLE_SUBFREE), (void*)(v + mxb::VEH_SUB));
        } else if (rd(mxb::VEH_ENTITY_ON) != 0) {
            VehBus(0x286, rd(mxb::VEH_ENTITY), 0);   // 0x285 in beta21e
            VehFree(Code(mxb::RVA_VEHICLE_SUBFREE), (void*)(v + mxb::VEH_SUB));
        }
    }
    if (kind <= 2) {
        VehBus(0x18C, rd(mxb::VEH_50A8), 0);
        VehBus(0xCF, SafeReadInt((const int*)(g_base + mxb::RVA_BIKE_PAINTS_ARG)), rd(mxb::VEH_50BC));
    }
    if (kind <= 3) {
        VehBus(0x27B, rd(mxb::VEH_5838), 0);   // 0x27A in beta21e
        VehBus(0x5C, rd(mxb::VEH_HANDLE), 0);
        VehFree(Code(mxb::RVA_VEHICLE_GFX_FREE), (void*)(v + mxb::VEH_GFX));
    }
    VehBus(0xEE, rd(mxb::VEH_TEAM), 0);
    __try { memset((void*)v, 0, mxb::VEHICLE_STRIDE); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// ---- server announcements: settings ----------------------------------------
// The feature itself is below, next to the overlay it draws into. Only the settings live
// up here, because the file they are saved in is written a few lines from now.
static std::atomic<bool> g_msgOn{true};        // a rider can mute a server's overlay
static std::atomic<int>  g_msgAnchor{150};     // design px up from the bottom of the screen
static std::atomic<int>  g_msgPort{54210};     // FrostServer's API port; its own default
// gfxwatch=1: re-apply the ridden bike's gfx.cfg when it is saved (LIVE BIKE GFX.CFG). Off by
// default; F8 -> G toggles it and the choice is kept here.
static std::atomic<bool> g_gfxWatch{false};
// menukey=: the key that opens the FrostMod menu, packed (hotkey::Pack) so the renderers can
// read it without a lock. F8 unless the player picks another - in the menu ("Change menu
// key") or by hand in the file (menukey=Ctrl+F9). Only written when it is not F8.
static std::atomic<int>  g_menuKey{frostmod::hotkey::Pack(frostmod::hotkey::Default())};
static frostmod::hotkey::Hotkey MenuKey() { return frostmod::hotkey::Unpack(g_menuKey.load()); }
static void MenuKeyName(char* out, size_t n) { frostmod::hotkey::Format(MenuKey(), out, n); }

// ---- persistence: frostmod_radar.cfg, next to frostmod.log ------------------
// Radar/outline toggles and the overlay size. The filename stays as it was so an
// existing install keeps its settings.
// Pip (MXB App's pet) riding along: the corner it sits in, 0 = off. pet= in
// frostmod_radar.cfg (MXB App writes it from its pet switch), F8 > P moves it.
static std::atomic<int> g_petCorner{0};
// Pip's look from MXB App (petcolor= pethat= petsize= petname= petnameshow=): read at load and
// kept for the next save. Only the app writes it; the game reads it once per start.
static petride::Look g_petLook;
// petbike= (1 bars, 2 front fender, 3 rear fender): Pip rides on the bike in 3D (PIP3D section)
// instead of sitting in a corner of the screen. Read at load, kept for the next save.
static std::atomic<int> g_petBike{0};
// pet=0 is Pip off, on the bike too: the hooks only go in once it is on.
static bool PipOnBike() { return g_petBike.load() != 0 && g_petCorner.load() != petride::OFF; }
// Where Pip's name goes on screen while it rides on the bike (0..1), from the last swap.
static std::atomic<bool>  g_pet3dNameOk{false};
static std::atomic<float> g_pet3dNameX{0.5f}, g_pet3dNameY{0.5f};
// F8 > P: Pip is being moved on the pause screen (arrows, Shift+arrows, P the quick spots,
// the menu key or riding on keeps it, Backspace puts it back). Not Enter: the game's own pause
// menu takes Enter too (it sends the rider to the pits). g_petMoveFrom* is where Pip was.
static std::atomic<bool> g_petMove{false};
static bool              g_petMovePrimed = false;
static int               g_petMoveFromCorner = 0;
static float             g_petMoveFromX = 0.5f, g_petMoveFromY = 0.9f;
// The floating screen (src/floatscreen.h): screen= and where it floats, from the file and F8 > V.
// Written only on the render thread (the menu, the move mode); read there by the swap.
static floatscreen::Config g_scr;
static std::atomic<bool>   g_scrOn{false};          // g_scr.on, for the telemetry thread
// F8 > V: the screen is being placed on the pause screen, like Pip (keys in BuildOverlayDrawLists).
static std::atomic<bool>   g_scrMove{false};
static bool                g_scrMovePrimed = false;
static floatscreen::Config g_scrMoveFrom;
static int                 g_scrSpot = -1;          // the quick spot it was last put on
// \ while it is on: the mouse and keys go to the screen (ScrWndProc), not the ride.
static std::atomic<bool>   g_scrUse{false};
// The bike is FROST_VIDEO (EventInit): with the screen off, \ puts the mouse on its tablet.
static std::atomic<bool>   g_tabOn{false};
// The hang watchdog (src/hangwatch.h): on unless hangwatch=0.
static std::atomic<bool> g_hwOn{true};
static frostmod::nvthread::Cfg g_ntoCfg;
static HANDLE g_nvThread = nullptr;

static DWORD WINAPI NvThreadWorker(void*) {
    char full[MAX_PATH] = {}, state[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, full, sizeof(full));
    const char* exe = strrchr(full, '\\'); exe = exe ? exe + 1 : full;
    strncpy_s(state, g_logPath, _TRUNCATE);
    if (char* slash = strrchr(state, '\\')) slash[1] = 0; else state[0] = 0;
    strncat_s(state, "frostmod_data", _TRUNCATE);
    CreateDirectoryA(state, nullptr);
    strncat_s(state, "\\nvthread.state", _TRUNCATE);
    frostmod::nvthread::Apply(g_ntoCfg, exe, state, &Log);
    return 0;
}

static void StartNvThread() {
    if (g_nvThread) return;
    g_nvThread = CreateThread(nullptr, 0, NvThreadWorker, nullptr, 0, nullptr);
    if (!g_nvThread) Log("[nvthread] could not start worker (error %lu) - skipped", GetLastError());
}

// The settings file: frostmod_radar.cfg next to the log, or gi.ini beside a standalone gi.dlo
// (standalone.h). Settings saves write `write`; everything reads `fallback` until it exists.
static frostmod::standalone::SettingsFiles SettingsFiles() {
    std::string base = g_logPath, plugin;
    base.resize(base.find_last_of('\\') == std::string::npos ? 0 : base.find_last_of('\\') + 1);
    char self[MAX_PATH] = {0};
    if (g_selfModule && GetModuleFileNameA(g_selfModule, self, sizeof(self))) {
        plugin = self;
        plugin.resize(plugin.find_last_of('\\') + 1);
    }
    return frostmod::standalone::Settings(g_standalone, plugin, base);
}
static void OverlaySettingsPath(char* out, size_t n) {
    const auto files = SettingsFiles();
    const bool fresh = GetFileAttributesA(files.write.c_str()) == INVALID_FILE_ATTRIBUTES &&
                       GetFileAttributesA(files.fallback.c_str()) != INVALID_FILE_ATTRIBUTES;
    strncpy_s(out, n, (fresh ? files.fallback : files.write).c_str(), _TRUNCATE);
}

// devmenu=1 in frostmod_radar.cfg shows the developer rows of the F8 menu (the
// experimental rider rebuild). Off for players.
static bool g_devMenu = false;
// filter=0 in gi.ini: no server-browser filter. Standalone only; under MXB App (or frostmod.exe)
// frostmod_filter.flag decides, as before.
static bool g_filterOn = true;
// memdiag=1 in frostmod_radar.cfg: the GL memory diagnostic (MEMDIAG section). Read early
// by MdFlagSet() so the hooks go in before the game uploads anything; kept here so a save
// of the overlay settings does not drop it.
static std::atomic<bool> g_memDiag{false};
// texcompress=1: store the game's big raw RGB/RGBA textures as DXT (MEMDIAG section,
// src/texcompress.h). texcompressdebug=1 checks glGetError after each swap and logs every
// one; texcompressmin=N is the smallest side swapped (default 256). Read early by
// MdFlagSet() so the hooks go in before the game uploads anything; kept here for the save.
// laptimer=0: no lap time on model parts textured with the frost_laptimer template (on by
// default; read at load like memdiag, so a change needs a game restart).
static std::atomic<bool> g_ltOn{true};
static std::atomic<bool> g_ltDebug{false};   // laptimerdebug=1: one log line per texture upload
static std::atomic<bool> g_ltPerf{false};    // laptimerperf=1: frame time and face cost every 10 s
static std::atomic<bool> g_texCompress{false};
static std::atomic<bool> g_tcDebug{false};
static std::atomic<int>  g_tcMinDim{256};
// nantrap=1 (and nantrapmax=N): the NaN first-fault trap around the sim step (NANTRAP section,
// src/nantrap.h). Off unless the file says exactly 1. Read early by NtReadCfg() before the hook
// goes in; kept here so a save of the overlay settings does not drop it.
static nantrap::Config g_ntCfg;
// tyrelog=0 turns nantrap's tyre ring off (TYRELOG section, src/tyrelog.h). It is on with
// nantrap=1 otherwise; without nantrap=1 the key does nothing.
static tyrelog::Config g_tlCfg;
static void ProtCatch(protection::Kind k);   // PROTECTION section: a guard caught a crash
static void ProtTick();                     // PROTECTION section: write what was caught
// shaders=1 and its strengths (SHADERS section, src/shaderup.h); off by default. Read once at
// load; F8 > S and the A/B key change it, and the live state, on the render thread only.
static shaderup::Config  g_suCfg;
// camon=, camx=, ... (DYNAMIC CAMERA section, src/dyncam.h). Read at load, then re-read when
// MXB App changes the file; F8 > C changes it live. Render thread after load.
static dyncam::Config    g_camCfg;
static roost::Config     g_roostCfg;
// shaderkey=: the live A/B key (upgraded <-> the game's own shading). Ctrl+Shift+S unless set.
static frostmod::hotkey::Hotkey SuDefaultKey() {
    frostmod::hotkey::Hotkey k; k.vk = 'S'; k.ctrl = true; k.shift = true; return k;
}
static std::atomic<int>  g_suKey{frostmod::hotkey::Pack(SuDefaultKey())};

static void SaveOverlaySettings(bool pipMoved = false) {
    char p[MAX_PATH]; OverlaySettingsPath(p, sizeof(p)); if (!p[0]) return;
    // MXB App writes Pip, texcompress=, nantrap= and aussiemode= while the game runs, and the game
    // only keeps those for this save: what the file says now wins over what was read at load, or
    // an F8 toggle would undo the app. F8 > P's own save (pipMoved) keeps where Pip was just put.
    std::string notes;
    FILE* r = nullptr;
    if (!fopen_s(&r, p, "r") && r) {
        petride::Look look;
        if (pipMoved) look.x = g_petLook.x, look.y = g_petLook.y;
        int corner = pipMoved ? g_petCorner.load() : (int)petride::OFF, bike = 0, v;
        bool tc = false, au = false;
        nantrap::Config nt;
        char line[128];
        while (fgets(line, sizeof(line), r)) {
            if (line[0] == ';' || line[0] == '#' || line[0] == '[') notes += line;   // gi.ini's own lines
            else if (sscanf_s(line, "pet=%d", &v) == 1) { if (!pipMoved) corner = (int)petride::CornerFromCfg(v); }
            else if (sscanf_s(line, "petbike=%d", &v) == 1) bike = (int)pip3d::MountFromCfg(v);
            else if (pipMoved && (!strncmp(line, "petx=", 5) || !strncmp(line, "pety=", 5))) {}
            else if (petride::ParseLookLine(line, look)) {}
            else if (sscanf_s(line, "texcompress=%d", &v) == 1) tc = v != 0;
            else if (sscanf_s(line, "aussiemode=%d", &v) == 1) au = v == 1;
            else nantrap::ParseCfgLine(line, nt);
        }
        fclose(r);
        g_petCorner.store(corner); g_petBike.store(bike); g_petLook = look;
        g_texCompress.store(tc); g_auOn.store(au); g_ntCfg = nt;
    }
    FILE* f = nullptr; if (fopen_s(&f, SettingsFiles().write.c_str(), "w") || !f) return;
    fputs(notes.c_str(), f);
    if (!g_filterOn) fputs("filter=0\n", f);
    fprintf(f, "uiscale=%d\nantifreeze=%d\nantifreezems=%d\n",
            g_uiPct.load(), g_afOn.load() ? 1 : 0, (int)(g_afLimit * 1000.0 + 0.5));
    fprintf(f, "servermsg=%d\nservermsgy=%d\nservermsgport=%d\n",
            g_msgOn.load() ? 1 : 0, g_msgAnchor.load(), g_msgPort.load());
    fprintf(f, "modelsync=%d\n", g_rsOn.load() ? 1 : 0);
    fprintf(f, "pet=%d\n", g_petCorner.load());
    if (g_petCorner.load() == petride::CUSTOM) fprintf(f, "petx=%.4f\npety=%.4f\n", g_petLook.x, g_petLook.y);
    if (g_petBike.load()) fprintf(f, "petbike=%d\n", g_petBike.load());
    if (g_petLook.colour) fprintf(f, "petcolor=%d\n", g_petLook.colour);
    if (g_petLook.hat) fprintf(f, "pethat=%d\n", g_petLook.hat);
    if (g_petLook.size != petride::MEDIUM) fprintf(f, "petsize=%d\n", g_petLook.size);
    if (g_petLook.name[0]) fprintf(f, "petname=%s\n", g_petLook.name);
    if (g_petLook.show_name) fprintf(f, "petnameshow=1\n");
    if (g_devMenu) fprintf(f, "devmenu=1\n");
    if (g_gfxWatch.load()) fprintf(f, "gfxwatch=1\n");
    if (MenuKey() != frostmod::hotkey::Default()) {
        char mk[48]; MenuKeyName(mk, sizeof(mk));
        fprintf(f, "menukey=%s\n", mk);
    }
    if (g_memDiag.load()) fprintf(f, "memdiag=1\n");
    if (g_texCompress.load()) fprintf(f, "texcompress=1\n");
    if (g_auOn.load()) fprintf(f, "aussiemode=1\n");
    if (g_tcDebug.load()) fprintf(f, "texcompressdebug=1\n");
    if (g_tcMinDim.load() != 256) fprintf(f, "texcompressmin=%d\n", g_tcMinDim.load());
    if (!g_ltOn.load()) fprintf(f, "laptimer=0\n");
    if (g_ntCfg.on) fprintf(f, "nantrap=1\n");
    if (g_ntCfg.max != 1) fprintf(f, "nantrapmax=%d\n", g_ntCfg.max);
    frostmod::nvthread::WriteCfg(f, g_ntoCfg);
    if (!g_tlCfg.on) fprintf(f, "tyrelog=0\n");
    if (!guards::mapguard_on.load()) fprintf(f, "mapguard=0\n");
    if (guards::mapguard_test_every.load() > 0) fprintf(f, "mapguardtest=%d\n", guards::mapguard_test_every.load());
    if (!guards::shockguard_on.load()) fprintf(f, "shockguard=0\n");
    if (!guards::bikelistguard_on.load()) fprintf(f, "bikelistguard=0\n");
    if (!guards::wakeguard_on.load()) fprintf(f, "wakeguard=0\n");
    if (!guards::listboxguard_on.load()) fprintf(f, "listboxguard=0\n");
    if (!guards::ptr64fix_on.load()) fprintf(f, "ptr64fix=0\n");
    if (!guards::riderinfoguard_on.load()) fprintf(f, "riderinfoguard=0\n");
    if (!guards::replayguard_on.load()) fprintf(f, "replayguard=0\n");
    if (!guards::racesortfix_on.load()) fprintf(f, "racesortfix=0\n");
    if (!guards::soundguard_on.load()) fprintf(f, "soundguard=0\n");
    if (!guards::textureguard_on.load()) fprintf(f, "textureguard=0\n");
    if (!guards::crashguard_on.load()) fprintf(f, "crashguard=0\n");
    if (!guards::positionguard_on.load()) fprintf(f, "positionguard=0\n");
    if (!guards::textguard_on.load()) fprintf(f, "textguard=0\n");
    if (!guards::memguard_on.load()) fprintf(f, "memguard=0\n");
    if (!guards::setupguard_on.load()) fprintf(f, "setupguard=0\n");
    if (!g_hwOn.load()) fprintf(f, "hangwatch=0\n");
    if (!guards::mipmapguard_on.load()) fprintf(f, "mipmapguard=0\n");
    if (!guards::eventcfgguard_on.load()) fprintf(f, "eventcfgguard=0\n");
    if (!guards::pathguard_on.load()) fprintf(f, "pathguard=0\n");
    if (!guards::lookupguard_on.load()) fprintf(f, "lookupguard=0\n");
    if (!guards::animguard_on.load()) fprintf(f, "animguard=0\n");
    if (!guards::nanrecover_on.load()) fprintf(f, "nanrecover=0\n");
    fputs(shaderup::CfgLines(g_suCfg).c_str(), f);
    fputs(floatscreen::CfgLines(g_scr).c_str(), f);
    fputs(dyncam::CfgLines(g_camCfg).c_str(), f);
    fputs(roost::CfgLines(g_roostCfg).c_str(), f);
    if (frostmod::hotkey::Unpack(g_suKey.load()) != SuDefaultKey()) {
        char sk[48]; frostmod::hotkey::Format(frostmod::hotkey::Unpack(g_suKey.load()), sk, sizeof(sk));
        fprintf(f, "shaderkey=%s\n", sk);
    }
    fclose(f);
}
static bool MenuHas(int action);
static void LoadOverlaySettings() {
    char p[MAX_PATH]; OverlaySettingsPath(p, sizeof(p)); if (!p[0]) return;
    FILE* f = nullptr; if (fopen_s(&f, p, "r") || !f) return;
    char line[128]; int v;
    while (fgets(line, sizeof(line), f)) {
        if      (sscanf_s(line, "uiscale=%d",  &v) == 1 && v >= 50 && v <= 300) g_uiPct.store(v);
        else if (sscanf_s(line, "devmenu=%d",  &v) == 1) g_devMenu = (v != 0);
        else if (sscanf_s(line, "filter=%d",   &v) == 1) g_filterOn = (v != 0);
        else if (dyncam::ParseCfgLine(line, g_camCfg)) {}
        else if (roost::ParseCfgLine(line, g_roostCfg)) {}
        else if (sscanf_s(line, "pet=%d", &v) == 1) g_petCorner.store((int)petride::CornerFromCfg(v));
        else if (sscanf_s(line, "petbike=%d", &v) == 1) g_petBike.store((int)pip3d::MountFromCfg(v));
        else if (petride::ParseLookLine(line, g_petLook)) {}
        else if (sscanf_s(line, "gfxwatch=%d", &v) == 1) g_gfxWatch.store(v == 1);
        // A key that cannot be parsed, or one that may not open the menu, keeps F8: a
        // hand-edited typo must never leave the player with no way into the menu.
        else if (strncmp(line, "menukey=", 8) == 0) {
            char* val = line + 8;
            val[strcspn(val, "\r\n")] = 0;
            frostmod::hotkey::Hotkey k;
            const char* why = nullptr;
            if (!frostmod::hotkey::Parse(val, &k))
                Log("[menu] menukey=%s is not a key FrostMod knows - keeping F8", val);
            else if (!frostmod::hotkey::Bindable(k, &why))
                Log("[menu] menukey=%s: %s - keeping F8", val, why);
            else
                g_menuKey.store(frostmod::hotkey::Pack(k));
        }
        // Only kept for the next save: whether the hooks went in was decided at load.
        else if (sscanf_s(line, "memdiag=%d",  &v) == 1) g_memDiag.store(v != 0);
        else if (sscanf_s(line, "texcompress=%d", &v) == 1) g_texCompress.store(v != 0);
        else if (sscanf_s(line, "texcompressdebug=%d", &v) == 1) g_tcDebug.store(v != 0);
        else if (sscanf_s(line, "texcompressmin=%d", &v) == 1 && v >= 4 && v <= 16384) g_tcMinDim.store(v);
        else if (sscanf_s(line, "laptimer=%d", &v) == 1) g_ltOn.store(v != 0);
        // Only kept for the next save: whether the trap went in was decided at load.
        else if (nantrap::ParseCfgLine(line, g_ntCfg)) {}
        else if (frostmod::nvthread::ParseCfgLine(line, g_ntoCfg)) {}
        else if (tyrelog::ParseCfgLine(line, g_tlCfg)) {}
        else if (sscanf_s(line, "antifreeze=%d", &v) == 1) g_afOn.store(v != 0);
        // Only read at load: the patch goes in right after this, or not at all.
        else if (sscanf_s(line, "aussiemode=%d", &v) == 1) g_auOn.store(v == 1);
        // Only read at load: the guard goes in right after this, or not at all.
        else if (sscanf_s(line, "mapguardtest=%d", &v) == 1) guards::mapguard_test_every.store(v > 0 ? v : 0);
        else if (sscanf_s(line, "mapguard=%d", &v) == 1) guards::mapguard_on.store(v != 0);
        else if (sscanf_s(line, "shockguard=%d", &v) == 1) guards::shockguard_on.store(v != 0);
        else if (sscanf_s(line, "bikelistguard=%d", &v) == 1) guards::bikelistguard_on.store(v != 0);
        else if (sscanf_s(line, "wakeguard=%d", &v) == 1) guards::wakeguard_on.store(v != 0);
        else if (sscanf_s(line, "listboxguard=%d", &v) == 1) guards::listboxguard_on.store(v != 0);
        else if (sscanf_s(line, "ptr64fix=%d", &v) == 1) guards::ptr64fix_on.store(v != 0);
        else if (sscanf_s(line, "riderinfoguard=%d", &v) == 1) guards::riderinfoguard_on.store(v != 0);
        else if (sscanf_s(line, "replayguard=%d", &v) == 1) guards::replayguard_on.store(v != 0);
        else if (sscanf_s(line, "racesortfix=%d", &v) == 1) guards::racesortfix_on.store(v != 0);
        else if (sscanf_s(line, "soundguard=%d", &v) == 1) guards::soundguard_on.store(v != 0);
        else if (sscanf_s(line, "textureguard=%d", &v) == 1) guards::textureguard_on.store(v != 0);
        else if (sscanf_s(line, "crashguard=%d", &v) == 1) guards::crashguard_on.store(v != 0);
        else if (sscanf_s(line, "positionguard=%d", &v) == 1) guards::positionguard_on.store(v != 0);
        else if (sscanf_s(line, "textguard=%d", &v) == 1) guards::textguard_on.store(v != 0);
        else if (sscanf_s(line, "memguard=%d", &v) == 1) guards::memguard_on.store(v != 0);
        else if (sscanf_s(line, "setupguard=%d", &v) == 1) guards::setupguard_on.store(v != 0);
        else if (sscanf_s(line, "hangwatch=%d", &v) == 1) g_hwOn.store(v != 0);
        else if (sscanf_s(line, "mipmapguard=%d", &v) == 1) guards::mipmapguard_on.store(v != 0);
        else if (sscanf_s(line, "eventcfgguard=%d", &v) == 1) guards::eventcfgguard_on.store(v != 0);
        else if (sscanf_s(line, "pathguard=%d", &v) == 1) guards::pathguard_on.store(v != 0);
        else if (sscanf_s(line, "lookupguard=%d", &v) == 1) guards::lookupguard_on.store(v != 0);
        else if (sscanf_s(line, "animguard=%d", &v) == 1) guards::animguard_on.store(v != 0);
        // Only kept for the next save: whether the reset went in was decided at load.
        else if (sscanf_s(line, "nanrecover=%d", &v) == 1) guards::nanrecover_on.store(v != 0);
        else if (floatscreen::ParseCfgLine(line, g_scr)) {}
        // shaders=, shaderbump=, ..., grade=. Read here once; whether the hooks go in is
        // decided right after this, at load.
        else if (shaderup::ParseCfgLine(line, g_suCfg)) {}
        // The A/B key. One that cannot be parsed, or may not be bound, keeps Ctrl+Shift+S.
        else if (strncmp(line, "shaderkey=", 10) == 0) {
            char* val = line + 10;
            val[strcspn(val, "\r\n")] = 0;
            frostmod::hotkey::Hotkey k;
            const char* why = nullptr;
            if (!frostmod::hotkey::Parse(val, &k))
                Log("[shaders] shaderkey=%s is not a key FrostMod knows - keeping Ctrl+Shift+S", val);
            else if (!frostmod::hotkey::Bindable(k, &why))
                Log("[shaders] shaderkey=%s: %s - keeping Ctrl+Shift+S", val, why);
            else if (k == MenuKey())
                Log("[shaders] shaderkey=%s is the menu key - keeping Ctrl+Shift+S", val);
            else
                g_suKey.store(frostmod::hotkey::Pack(k));
        }
        // Stored in milliseconds so the file stays integers like every other key here.
        else if (sscanf_s(line, "antifreezems=%d", &v) == 1 && v > 0)
            g_afLimit = antifreeze::ClampLimit((double)v / 1000.0);
        else if (sscanf_s(line, "servermsg=%d",  &v) == 1) g_msgOn.store(v != 0);
        else if (sscanf_s(line, "modelsync=%d", &v) == 1) g_rsOn.store(v == 1);
        // Clamped so a hand-edited file cannot park the stack off the top or bottom.
        else if (sscanf_s(line, "servermsgy=%d", &v) == 1 && v >= 40 && v <= 800) g_msgAnchor.store(v);
        else if (sscanf_s(line, "servermsgport=%d", &v) == 1 && v > 0 && v < 65536) g_msgPort.store(v);
    }
    fclose(f);
    // A switch saved by a version that had its F8 row stays off without that row.
    g_suCfg.on = g_suCfg.on && MenuHas(17);
    g_scr.on = g_scr.on && MenuHas(19);
    g_roostCfg.on = g_roostCfg.on && MenuHas(21);
    g_scrOn.store(g_scr.on);
    // Keys this version no longer knows (rejoinfix=, settingsver= from the removed rejoin
    // fix) match nothing above and are skipped; the next save drops them.
    char mk[48]; MenuKeyName(mk, sizeof(mk));
    Log("[overlay] settings loaded: size=%d%% antifreeze=%d/%.2fs servermsg=%d modelsync=%d y=%d port=%d menukey=%s%s",
        g_uiPct.load(),
        g_afOn.load(), g_afLimit, g_msgOn.load(), g_rsOn.load(), g_msgAnchor.load(), g_msgPort.load(), mk,
        g_devMenu ? " devmenu=1" : "");
    if (g_rsOn.load()) Log("[modelsync] modelsync=1: remote rider, gear and bike models are matched by content");
}



// ---- which rider is me ---------------------------------------------------
// Returns the count of OTHER riders (0..maxOut), or -1 if we have no "me" yet
// (no telemetry / no track positions). outMe* receive my world pos + heading.
// "me" = the RaceTrackPosition entry closest to my telemetry world pos. Caller holds
// g_radMutex. Shared by the radar and by the session publisher so the two can never
// disagree about which rider we are — they would be very hard to debug if they did.
static int RadFindMe() {
    if (!g_radHaveMe || g_radN == 0) return -1;
    int me = -1; float best = 1e30f;
    for (int i = 0; i < g_radN; ++i) {
        float dx = g_radRiders[i].x - g_radMeX, dy = g_radRiders[i].y - g_radMeY,
              dz = g_radRiders[i].z - g_radMeZ;
        float d2 = dx*dx + dy*dy + dz*dz;
        if (d2 < best) { best = d2; me = i; }
    }
    return me;
}


// One line the first time each plugin callback fires, with the size the game passed.
// Without this a callback that arrives with an unexpected payload size is indistinguishable
// from one that never arrives -- which is exactly how the first server-context attempt
// failed, silently, against RaceEvent.
static void LogCallbackOnce(const char* name, int size) {
    static const char* seen[24] = {0};
    static int n = 0;
    for (int i = 0; i < n; ++i) if (seen[i] == name) return;
    if (n < 24) seen[n++] = name;
    Log("[cb] %s fired (dataSize=%d)", name, size);
}

// ---- MXB App session block ---------------------------------------------------
// What the app cannot see for itself: which server the game is on, and where everyone is.
// Both reach this process through the plugin API and nowhere else, so this block is the
// whole of the channel — FrostMod writes, MXB App reads, nothing comes back.
//
// The app turns the server name into a voice room and the rider table into who you can
// hear and from which direction. We publish the same table the radar draws, in the same
// units the SDK gave us; the trigonometry is the reader's business.
//
// Written every frame from Tick(). Cheap: a memcpy of ~4 KB into a mapping that is already
// resident, between two counter bumps.
static void SessionPublish() {
    auto* block = g_sessionBlock;
    if (!block) return;

    frostmod::session::BeginWrite(*block);
    // The identity half is set by EventInit and cleared by EventDeinit; only the moving
    // parts are refreshed here.
    {
        std::lock_guard<std::mutex> lk(g_radMutex);
        const int me = RadFindMe();
        block->raceNum = (me >= 0) ? g_radRiders[me].raceNum : -1;

        int n = g_radN;
        if (n > frostmod::session::kMaxRiders) n = frostmod::session::kMaxRiders;
        block->riderCount = n;
        for (int i = 0; i < n; ++i) {
            const RadRider& r = g_radRiders[i];
            frostmod::session::Rider& out = block->riders[i];
            out.raceNum = r.raceNum;
            out.x = r.x; out.y = r.y; out.z = r.z;
            out.yawDeg = r.yawDeg;
            out.crashed = r.crashed;
            const int ei = RadFindEntry(r.raceNum);
            frostmod::session::SetField(out.name, ei >= 0 ? g_radEntries[ei].name : "");
        }
    }
    frostmod::session::EndWrite(*block);
}

// ===========================================================================
// DYNAMIC CAMERA (src/dyncam.h) - camon=1, off by default. F8 > C in the pause menu tweaks it
// live; MXB App's Camera section writes the same keys, and a change to the file is picked up
// within a second.
//
// What goes in: opengl32's glMatrixMode, glLoadIdentity, glLoadMatrixf/d, glMultMatrixf,
// glScalef, glFrustum, glOrtho and glPush/PopMatrix, the first time the camera is turned on.
// Every hook forwards to the original. The only arguments changed: a GL_MODELVIEW load in the
// world pass of a first-person frame goes on as D * m (dyncam.h, "WHERE THE CAMERA IS"), and
// with camfov= the world pass's glFrustum is widened in place. Nothing in the game's memory
// is written. Off, or in any other view, every hook is a compare and a jump.
// ===========================================================================
static std::atomic<bool> g_camOpen{false};   // the F8 > C panel
namespace camfp { extern bool fp; }

// ===========================================================================
// ROOST: telemetry-driven dirt in the world pass. The camera hooks below own the
// fixed-function seam, so this never installs a second hook on an OpenGL entry point.
namespace roostgl {
using UseProgram_t = void(APIENTRY*)(GLuint);
using GenBuffers_t = void(APIENTRY*)(GLsizei, GLuint*);
using BindBuffer_t = void(APIENTRY*)(GLenum, GLuint);
using BufferData_t = void(APIENTRY*)(GLenum, ptrdiff_t, const void*, GLenum);
using MapBuffer_t = void*(APIENTRY*)(GLenum, GLenum);
using UnmapBuffer_t = GLboolean(APIENTRY*)(GLenum);
using GenQueries_t = void(APIENTRY*)(GLsizei, GLuint*);
using BeginQuery_t = void(APIENTRY*)(GLenum, GLuint);
using EndQuery_t = void(APIENTRY*)(GLenum);
using GetQuery_t = void(APIENTRY*)(GLuint, GLenum, GLuint*);
using ActiveTexture_t = void(APIENTRY*)(GLenum);

static roost::Sim sim(0x46524f53u);
static roost::Bike bike;
static bool haveBike = false, drawn = false;
static coachline::ModelviewPick view;
static std::vector<roost::Vertex> vertices;
static GLuint atlas = 0, goggle = 0, pbo[2] = {}, query[2] = {};
static bool pboPending[2] = {};
static int goggleW = 0, goggleH = 0, goggleMode = 0, pboWrite = 0, queryWrite = 0;
static bool glTried = false;
static UseProgram_t useProgram = nullptr;
static GenBuffers_t genBuffers = nullptr;
static BindBuffer_t bindBuffer = nullptr;
static BufferData_t bufferData = nullptr;
static MapBuffer_t mapBuffer = nullptr;
static UnmapBuffer_t unmapBuffer = nullptr;
static GenQueries_t genQueries = nullptr;
static BeginQuery_t beginQuery = nullptr;
static EndQuery_t endQuery = nullptr;
static GetQuery_t getQuery = nullptr;
static ActiveTexture_t activeTexture = nullptr, clientActiveTexture = nullptr;
static roost::Colour groundColour;
static bool haveColour = false;
static ULONGLONG lastRiders = 0, reportAt = 0, debugAt = 0;
static LARGE_INTEGER lastQpc = {};
static double cpuSum = 0, gpuSum = 0;
static unsigned perfFrames = 0, colourFrame = 0;

static void GlInit() {
    if (glTried) return;
    glTried = true;
    useProgram = (UseProgram_t)wglGetProcAddress("glUseProgram");
    genBuffers = (GenBuffers_t)wglGetProcAddress("glGenBuffers");
    bindBuffer = (BindBuffer_t)wglGetProcAddress("glBindBuffer");
    bufferData = (BufferData_t)wglGetProcAddress("glBufferData");
    mapBuffer = (MapBuffer_t)wglGetProcAddress("glMapBuffer");
    unmapBuffer = (UnmapBuffer_t)wglGetProcAddress("glUnmapBuffer");
    genQueries = (GenQueries_t)wglGetProcAddress("glGenQueries");
    beginQuery = (BeginQuery_t)wglGetProcAddress("glBeginQuery");
    endQuery = (EndQuery_t)wglGetProcAddress("glEndQuery");
    getQuery = (GetQuery_t)wglGetProcAddress("glGetQueryObjectuiv");
    activeTexture = (ActiveTexture_t)wglGetProcAddress("glActiveTexture");
    clientActiveTexture = (ActiveTexture_t)wglGetProcAddress("glClientActiveTexture");
    vertices.reserve(6000 * 4);
    if (genBuffers && bindBuffer && bufferData && mapBuffer && unmapBuffer) {
        genBuffers(2, pbo);
        GLint old = 0; glGetIntegerv(0x88ED /*PIXEL_PACK_BUFFER_BINDING*/, &old);
        for (GLuint id : pbo) { bindBuffer(0x88EB /*PIXEL_PACK_BUFFER*/, id); bufferData(0x88EB, 68, nullptr, 0x88E1 /*STREAM_READ*/); }
        bindBuffer(0x88EB, (GLuint)old);
    }
    if (genQueries && beginQuery && endQuery && getQuery) genQueries(2, query);
}

static void MakeAtlas() {
    if (atlas) return;
    GLint oldActive = 0, oldTexture = 0; glGetIntegerv(0x84E0 /*ACTIVE_TEXTURE*/, &oldActive); if (activeTexture) activeTexture(0x84C0 /*TEXTURE0*/); glGetIntegerv(0x8069 /*TEXTURE_BINDING_2D*/, &oldTexture);
    std::vector<unsigned char> px(128 * 128 * 4, 255);
    for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x) {
        const int cellX = x / 64, cellY = y / 64, lx = x & 63, ly = y & 63;
        const float dx = (lx - 31.5f) / 31.5f, dy = (ly - 31.5f) / 31.5f, r = std::sqrt(dx * dx + dy * dy);
        float a;
        if (cellX == 0 && cellY == 0) { const float t = std::atan2(dy, dx), edge = .8f + .12f * std::sin(3 * t + 2) + .08f * std::sin(5 * t); a = std::pow(roost::Clamp(1 - r / edge, 0.0f, 1.0f), 1.8f) * .8f; }
        else if (cellX == 0 && cellY == 1) a = std::exp(-dy * dy * 18) * roost::Clamp(1 - std::fabs(dx), 0.0f, 1.0f);
        else if (cellY == 0) { const float t = std::atan2(dy, dx); a = roost::Clamp((.72f + .12f * std::sin(3 * t) + .06f * std::sin(7 * t + 1) - r) * 10, 0.0f, 1.0f); }
        else {   // a few chunks thrown together
            static const float c[5][3] = {{-.2f, -.1f, .42f}, {.28f, -.22f, .3f}, {.12f, .3f, .28f}, {-.45f, .35f, .12f}, {.55f, .3f, .1f}};
            const float wobble = .05f * std::sin(dx * 9 + dy * 4) + .04f * std::sin(dy * 11 - dx * 3);
            a = 0; for (const auto& k : c) { const float d = std::sqrt((dx - k[0]) * (dx - k[0]) + (dy - k[1]) * (dy - k[1])); a = (std::max)(a, roost::Clamp((k[2] + wobble - d) * 14, 0.0f, 1.0f)); }
        }
        if (cellX == 1) {   // clods: lit from above so they read as lumps, not flat cut-outs
            const float shade = roost::Clamp(.75f - .35f * (dx + dy) + .06f * std::sin(dx * 5 + dy * 3), .35f, 1.0f);
            px[(y * 128 + x) * 4] = px[(y * 128 + x) * 4 + 1] = px[(y * 128 + x) * 4 + 2] = (unsigned char)(shade * 255);
        }
        px[(y * 128 + x) * 4 + 3] = (unsigned char)(a * 255);
    }
    glGenTextures(1, &atlas); glBindTexture(GL_TEXTURE_2D, atlas);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, 0x8191 /*GENERATE_MIPMAP*/, GL_TRUE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 128, 128, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    glBindTexture(GL_TEXTURE_2D, (GLuint)oldTexture); if (activeTexture) activeTexture((GLenum)oldActive);
}

static void DrawVertices() {
    if (vertices.empty()) return;
    GLint program = 0, array = 0, oldActive = 0, oldClientActive = 0;
    glGetIntegerv(0x8B8D /*CURRENT_PROGRAM*/, &program); glGetIntegerv(0x8894 /*ARRAY_BUFFER_BINDING*/, &array); glGetIntegerv(0x84E0, &oldActive); glGetIntegerv(0x84E1 /*CLIENT_ACTIVE_TEXTURE*/, &oldClientActive);
    glPushAttrib(GL_ALL_ATTRIB_BITS); glPushClientAttrib(GL_CLIENT_ALL_ATTRIB_BITS);
    if (useProgram) useProgram(0); if (activeTexture) activeTexture(0x84C0); if (clientActiveTexture) clientActiveTexture(0x84C0); if (bindBuffer) bindBuffer(0x8892 /*ARRAY_BUFFER*/, 0);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE); glDisable(GL_ALPHA_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_SCISSOR_TEST);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glDisable(GL_TEXTURE_GEN_S); glDisable(GL_TEXTURE_GEN_T);
    glDisable(GL_LIGHTING); glDisable(GL_FOG); glDisable(GL_CULL_FACE); glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, atlas);
    glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_TEXTURE_COORD_ARRAY); glEnableClientState(GL_COLOR_ARRAY);
    const char* p = (const char*)vertices.data();
    glVertexPointer(3, GL_FLOAT, sizeof(roost::Vertex), p);
    glTexCoordPointer(2, GL_FLOAT, sizeof(roost::Vertex), p + 3 * sizeof(float));
    glColorPointer(4, GL_FLOAT, sizeof(roost::Vertex), p + 5 * sizeof(float));
    glDrawArrays(GL_QUADS, 0, (GLsizei)vertices.size());
    glPopClientAttrib(); glPopAttrib();
    if (bindBuffer) bindBuffer(0x8892, (GLuint)array); if (clientActiveTexture) clientActiveTexture((GLenum)oldClientActive); if (activeTexture) activeTexture((GLenum)oldActive); if (useProgram) useProgram((GLuint)program);
}

static void MakeGoggle(int mode, int w, int h) {
    const int tw = (std::max)(1, w / 4), th = (std::max)(1, h / 4);
    if (goggle && goggleW == tw && goggleH == th && goggleMode == mode) return;
    GLint oldActive = 0, oldTexture = 0; glGetIntegerv(0x84E0 /*ACTIVE_TEXTURE*/, &oldActive); if (activeTexture) activeTexture(0x84C0); glGetIntegerv(0x8069 /*TEXTURE_BINDING_2D*/, &oldTexture);
    if (!goggle) glGenTextures(1, &goggle); goggleW = tw; goggleH = th; goggleMode = mode;
    std::vector<unsigned char> px((size_t)tw * th * 4);
    for (int y = 0; y < th; ++y) for (int x = 0; x < tw; ++x) {
        const float nx = (x + .5f) / tw, ny = (y + .5f) / th; float a = mode == 2 ? .04f : .05f;
        unsigned char r = mode == 2 ? 110 : 150, g = mode == 2 ? 110 : 120, b = mode == 2 ? 110 : 80;
        if (mode == 2) { if (ny > .98f) a = .8f * (ny - .98f) / .02f; }
        else {
            const float rx = std::fabs(nx - .5f) - .44f, ry = std::fabs(ny - .5f) - .38f;
            const float outside = std::sqrt((std::max)(rx, 0.0f) * (std::max)(rx, 0.0f) + (std::max)(ry, 0.0f) * (std::max)(ry, 0.0f)) + (std::min)((std::max)(rx, ry), 0.0f) - .09f;
            const float nose = roost::Clamp((.11f * (1 - ny / .16f) - std::fabs(nx - .5f)) / .012f, 0.0f, 1.0f);
            if (outside > 0) r = g = b = 0, a = 1; else if (outside > -.04f) r = g = b = 8, a = .75f * (outside + .04f) / .04f;
            if (nose > 0) r = g = b = 0, a = (std::max)(a, nose);
        }
        size_t i = ((size_t)y * tw + x) * 4; px[i] = r; px[i+1] = g; px[i+2] = b; px[i+3] = (unsigned char)(roost::Clamp(a,0.0f,1.0f)*255);
    }
    glBindTexture(GL_TEXTURE_2D, goggle); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    glBindTexture(GL_TEXTURE_2D, (GLuint)oldTexture); if (activeTexture) activeTexture((GLenum)oldActive);
}

static void DrawGoggle(int mode, int w, int h) {
    MakeGoggle(mode, w, h); GLint program = 0, oldActive = 0; glGetIntegerv(0x8B8D, &program); glGetIntegerv(0x84E0, &oldActive);
    glPushAttrib(GL_ALL_ATTRIB_BITS); if (useProgram) useProgram(0); if (activeTexture) activeTexture(0x84C0);
    glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE); glDisable(GL_LIGHTING); glDisable(GL_FOG); glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, goggle);
    glMatrixMode(GL_PROJECTION); glPushMatrix(); glLoadIdentity(); glMatrixMode(GL_MODELVIEW); glPushMatrix(); glLoadIdentity();
    glBegin(GL_QUADS); glTexCoord2f(0,0); glVertex2f(-1,-1); glTexCoord2f(1,0); glVertex2f(1,-1); glTexCoord2f(1,1); glVertex2f(1,1); glTexCoord2f(0,1); glVertex2f(-1,1); glEnd();
    glPopMatrix(); glMatrixMode(GL_PROJECTION); glPopMatrix(); glPopAttrib(); if (activeTexture) activeTexture((GLenum)oldActive); if (useProgram) useProgram((GLuint)program);
}

// The ground just behind the rear wheel, read back a frame late (never a stall), tints the dirt.
// A read whose depth is well nearer than that ground point saw the bike, the rider or a wall: skipped.
static float groundEyeZ[2];
static void ReadGround(const coachline::Mat4& v, int vp[4], float dt) {
    if (!pbo[0]) return;
    GLint old = 0; glGetIntegerv(0x88ED, &old); const int read = 1 - pboWrite;
    GLfloat p[16]; glGetFloatv(GL_PROJECTION_MATRIX, p);
    bindBuffer(0x88EB, pbo[read]);
    if (pboPending[read]) if (void* mapped = mapBuffer(0x88EB, 0x88B8 /*READ_ONLY*/)) {
        const unsigned char* q = (const unsigned char*)mapped; float r = 0, g = 0, b = 0, depth = 1;
        for (int i = 0; i < 16; ++i) r += q[i*4], g += q[i*4+1], b += q[i*4+2];
        std::memcpy(&depth, q + 64, 4);
        unmapBuffer(0x88EB); pboPending[read] = false;
        const float eyeZ = std::fabs(p[14] / (p[11] * (2 * depth - 1) - p[10]));
        if (eyeZ > groundEyeZ[read] * .85f) {
            roost::Colour sample{r/4080.0f, g/4080.0f, b/4080.0f};
            const float lum = .2126f*sample.r + .7152f*sample.g + .0722f*sample.b, target = roost::Clamp(lum, .15f, .7f);
            if (lum > .001f) sample.r *= target/lum, sample.g *= target/lum, sample.b *= target/lum;
            const float a = haveColour ? 1 - std::exp(-dt/.5f) : 1;
            groundColour.r += (sample.r-groundColour.r)*a; groundColour.g += (sample.g-groundColour.g)*a; groundColour.b += (sample.b-groundColour.b)*a; haveColour = true;
        }
    }
    if ((colourFrame++ % 6) == 0 && haveBike) {
        const roost::Vec3 f = roost::Normal({bike.velocity.x, 0, bike.velocity.z});
        const roost::Vec3 c = bike.pos - f*(g_roostCfg.back + 1.2f) + roost::Vec3{0, -g_roostCfg.down, 0}; float e[4], clip[4];
        const float wv[4] = {c.x, c.y, c.z, 1}; for (int row = 0; row < 4; ++row) e[row] = v.m[row]*wv[0] + v.m[4+row]*wv[1] + v.m[8+row]*wv[2] + v.m[12+row];
        for (int row = 0; row < 4; ++row) clip[row] = p[row]*e[0] + p[4+row]*e[1] + p[8+row]*e[2] + p[12+row]*e[3];
        if (clip[3] > 0) { const int x = vp[0] + int((clip[0]/clip[3]*.5f + .5f)*vp[2]) - 2, y = vp[1] + int((clip[1]/clip[3]*.5f + .5f)*vp[3]) - 2;
            if (x >= vp[0] && y >= vp[1] && x + 4 <= vp[0] + vp[2] && y + 4 <= vp[1] + vp[3]) {
                bindBuffer(0x88EB, pbo[pboWrite]); glReadPixels(x, y, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                glReadPixels(x + 2, y + 2, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, (void*)64);
                groundEyeZ[pboWrite] = std::fabs(e[2]); pboPending[pboWrite] = true; pboWrite = read; }
        }
    }
    bindBuffer(0x88EB, (GLuint)old);
}

void Offer(const GLfloat* m) {
    if (!m || !haveBike) return; coachline::Mat4 a; std::memcpy(a.m,m,sizeof(a.m));
    coachline::ModelviewOffer(view,a,bike.pos.x,bike.pos.y,bike.pos.z,0);
}

void Seam(int vp[4]) {
    if (drawn) return;
    drawn = true; GlInit(); LARGE_INTEGER q,f; QueryPerformanceCounter(&q); QueryPerformanceFrequency(&f);
    float dt = lastQpc.QuadPart ? float(double(q.QuadPart-lastQpc.QuadPart)/f.QuadPart) : 1/60.0f; lastQpc=q;
    sim.SetConfig(g_roostCfg);
    if (g_roostCfg.on) {
        const roost::Colour colour = haveColour ? groundColour : roost::Colour{};
        if (haveBike) {
        sim.EmitOwn(bike,dt,colour);
        RadRider riders[64]; int nr=0; ULONGLONG stamp=0; float mx=0,my=0,mz=0;
        { std::lock_guard<std::mutex> lk(g_radMutex); nr=g_radN; std::memcpy(riders,g_radRiders,sizeof(RadRider)*nr); stamp=g_radStampMs; mx=g_radMeX;my=g_radMeY;mz=g_radMeZ; }
        if (g_roostCfg.others && stamp && stamp != lastRiders) { lastRiders=stamp; int me=-1; float nearest=1e30f;
            for(int i=0;i<nr;++i){float dx=riders[i].x-mx,dy=riders[i].y-my,dz=riders[i].z-mz,d=dx*dx+dy*dy+dz*dz;if(d<nearest)nearest=d,me=i;}
            for(int i=0;i<nr;++i) if(i!=me){float dx=riders[i].x-bike.pos.x,dy=riders[i].y-bike.pos.y,dz=riders[i].z-bike.pos.z;if(dx*dx+dy*dy+dz*dz<=14400) sim.EmitOther(riders[i].raceNum,{riders[i].x,riders[i].y,riders[i].z},riders[i].crashed!=0,stamp/1000.0f,colour);}
        }
        }
        sim.Update(dt);
        if (view.ok) { float cx,cy,cz; coachline::CameraPos(view.view,cx,cy,cz);
        vertices.clear(); sim.Build({view.view.m[0],view.view.m[4],view.view.m[8]},{view.view.m[1],view.view.m[5],view.view.m[9]},{cx,cy,cz},vertices);
        MakeAtlas();
        // glLoadMatrixf is hooked: through it the camera offset would be applied to the view a second time.
        glMatrixMode(GL_MODELVIEW); glPushMatrix(); glLoadIdentity(); glMultMatrixf(view.view.m);
        if(query[queryWrite]) beginQuery(0x88BF /*TIME_ELAPSED*/,query[queryWrite]); DrawVertices(); if(query[queryWrite]) endQuery(0x88BF); glPopMatrix();
        if(query[1-queryWrite]) { GLuint ready=0; getQuery(query[1-queryWrite],0x8867 /*RESULT_AVAILABLE*/,&ready); if(ready){GLuint ns=0;getQuery(query[1-queryWrite],0x8866 /*RESULT*/,&ns);gpuSum+=ns/1e6;} } queryWrite=1-queryWrite;
        ReadGround(view.view,vp,dt); }
    }
    if (g_camCfg.on && g_camCfg.goggle && camfp::fp) DrawGoggle(g_camCfg.goggle,vp[2],vp[3]);
    LARGE_INTEGER end; QueryPerformanceCounter(&end); cpuSum += double(end.QuadPart-q.QuadPart)*1000/f.QuadPart; ++perfFrames;
    const ULONGLONG now=GetTickCount64(); if(!reportAt)reportAt=now+5000; if(g_roostCfg.on&&now>=reportAt){Log("[roost] particles %zu cpu %.3f ms gpu %.3f ms (5 s mean)",sim.count(),perfFrames?cpuSum/perfFrames:0,perfFrames?gpuSum/perfFrames:0);reportAt=now+5000;cpuSum=gpuSum=0;perfFrames=0;}
    if(g_roostCfg.debug&&now>=debugAt){debugAt=now+1000;roost::Vec3 fwd=roost::Normal({bike.velocity.x,0,bike.velocity.z});float fs=roost::Dot(bike.velocity,fwd);auto e=sim.emitted();float cx=0,cy=0,cz=0; if(view.ok) coachline::CameraPos(view.view,cx,cy,cz); Log("[roost] throttle %.2f wheels %.2f/%.2f materials %d/%d forward %.2f slip %.2f emitted %u/%u/%u colour %.2f %.2f %.2f axis %s | view %d cam %.1f %.1f %.1f bike %.1f %.1f %.1f alive %zu",bike.throttle,bike.wheelFront,bike.wheelRear,bike.materialFront,bike.materialRear,fs,bike.wheelRear-fs,e.clod,e.spray,e.dust,groundColour.r,groundColour.g,groundColour.b,sim.forwardAxisName(),(int)view.ok,cx,cy,cz,bike.pos.x,bike.pos.y,bike.pos.z,sim.count());sim.ClearEmitted();}
    glMatrixMode(GL_PROJECTION);
}

void SetBike(const roost::Bike& b, bool fresh) { bike=b; haveBike=fresh; }
void Swap() { drawn = false; view = coachline::ModelviewPick{}; }
} // namespace roostgl

namespace camfp {
using Mode_t     = void(APIENTRY*)(GLenum);
using Loadf_t    = void(APIENTRY*)(const GLfloat*);
using Loadd_t    = void(APIENTRY*)(const GLdouble*);
using Void_t     = void(APIENTRY*)();
using Scalef_t   = void(APIENTRY*)(GLfloat, GLfloat, GLfloat);
using Frustum_t  = void(APIENTRY*)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble);
Mode_t    oMode = nullptr;
Void_t    oIdentity = nullptr, oPush = nullptr, oPop = nullptr;
Loadf_t   oLoadf = nullptr, oMultf = nullptr;
Loadd_t   oLoadd = nullptr;
Scalef_t  oScalef = nullptr;
Frustum_t oFrustum = nullptr, oOrtho = nullptr;

bool  tried = false, hooked = false;
DWORD thread = 0;               // the thread that presents frames
// The pass, followed on the render thread only.
GLenum mode = GL_MODELVIEW;
struct Pass { bool world = false, flip = false; unsigned start = 0; };   // start: nLoads when the pass began
Pass   pass;
Pass   stack[16];
int    depth = 0;
// This frame's decision, made at the swap before it.
bool  apply = false;            // first person and on: world loads get D
float dNo[16], dFlip[16];       // D for an eye looking down -z, and down +z
float fov = 0;                  // camfov for this frame's frustum, 0 = the game's
// The first-person test, from the original loads.
float bikeGl[3] = {0, 0, 1e9f}; // the bike, telemetry world (render-thread copy)
bool  haveBike = false;
float minEye = 1e9f;            // this frame's nearest eye to the bike
bool  fp = false;               // the verdict with hysteresis
int   fpIn = 0, fpOut = 0;
unsigned nLoads = 0, nMoved = 0;
// The telemetry, from the game's data thread.
std::mutex      mtx;
dyncam::Bike    bike;
roost::Bike     roostBike;
bool            haveRoostBike = false;
ULONGLONG       bikeMs = 0;
dyncam::Rig     rig;
dyncam::Pose    pose;
LARGE_INTEGER   lastQpc = {};

inline bool Mine() { return GetCurrentThreadId() == thread; }

void APIENTRY hkMode(GLenum m) {
    if (Mine()) mode = m;
    oMode(m);
}
void APIENTRY hkIdentity() {
    if (mode == GL_PROJECTION && Mine()) {
        // Reset first: the seam's own drawing loads identities on GL_PROJECTION too.
        // The sky is a world pass of its own (a few loads) drawn before the scene: only the scene's end is the seam.
        const bool ended = pass.world && nLoads - pass.start >= 50;
        pass = Pass{};
        if ((g_roostCfg.on || (g_camCfg.on && g_camCfg.goggle)) && ended) {
            GLint fbo = -1, vp[4] = {}; glGetIntegerv(0x8CA6 /*FRAMEBUFFER_BINDING*/, &fbo); glGetIntegerv(GL_VIEWPORT, vp);
            RECT rc = {}; HWND wnd = WindowFromDC(wglGetCurrentDC());
            if (fbo == 0 && wnd && GetClientRect(wnd, &rc) && vp[2] >= (rc.right - rc.left) * .9f) { roostgl::Seam(vp); }
        }
    }
    oIdentity();
}
void APIENTRY hkPush() {
    if (mode == GL_PROJECTION && Mine() && depth < 16) stack[depth++] = pass;
    oPush();
}
void APIENTRY hkPop() {
    if (mode == GL_PROJECTION && Mine() && depth > 0) pass = stack[--depth];
    oPop();
}
void APIENTRY hkFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    if (mode == GL_PROJECTION && Mine()) {
        const double w = r - l, h = t - b;
        pass.world = h != 0 && std::fabs(std::fabs(w / h) - 1) > 0.05;
        pass.flip  = false;
        pass.start = nLoads;
        if (pass.world && apply && fov > 0) dyncam::WidenFrustum(l, r, b, t, n, fov);
    }
    oFrustum(l, r, b, t, n, f);
}
void APIENTRY hkOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    if (mode == GL_PROJECTION && Mine()) pass = Pass{};
    oOrtho(l, r, b, t, n, f);
}
void APIENTRY hkScalef(GLfloat x, GLfloat y, GLfloat z) {
    if (mode == GL_PROJECTION && pass.world && z < 0 && Mine()) pass.flip = !pass.flip;
    oScalef(x, y, z);
}
void APIENTRY hkMultf(const GLfloat* m) {
    // The game's constant z flip, multiplied onto the frustum.
    if (m && mode == GL_PROJECTION && pass.world && Mine() && m[10] < 0 && m[0] > 0 && m[5] > 0 &&
        m[1] == 0 && m[2] == 0 && m[4] == 0 && m[6] == 0 && m[8] == 0 && m[9] == 0 &&
        m[12] == 0 && m[13] == 0 && m[14] == 0)
        pass.flip = !pass.flip;
    oMultf(m);
}
/// A load: on GL_PROJECTION it says which pass this is; on GL_MODELVIEW in the world pass it
/// is watched for the first-person eye and, in a first-person frame, moved by D.
inline const GLfloat* Load(const GLfloat* m, GLfloat* out) {
    if (!m || !Mine()) return m;
    if (mode == GL_PROJECTION) {
        bool flip = false;
        pass.world = dyncam::WorldProjection(m, &flip);
        pass.flip  = flip;
        pass.start = nLoads;
        return m;
    }
    if (mode != GL_MODELVIEW || !pass.world) return m;
    ++nLoads;
    if (haveBike && minEye > 0.2f) {
        const float e = dyncam::EyeToBike(m, bikeGl);
        if (e < minEye) minEye = e;
    }
    const GLfloat* loaded = m;
    if (apply) { dyncam::Mul(pass.flip ? dFlip : dNo, m, out); ++nMoved; loaded = out; }
    roostgl::Offer(loaded);
    return loaded;
}
void APIENTRY hkLoadf(const GLfloat* m) {
    GLfloat t[16];
    oLoadf(Load(m, t));
}
void APIENTRY hkLoadd(const GLdouble* m) {
    if (m && Mine() && (mode == GL_PROJECTION || (mode == GL_MODELVIEW && pass.world))) {
        GLfloat f[16], t[16];
        for (int i = 0; i < 16; ++i) f[i] = GLfloat(m[i]);
        const GLfloat* r = Load(f, t);
        if (r == t) {
            GLdouble d[16];
            for (int i = 0; i < 16; ++i) d[i] = t[i];
            oLoadd(d);
            return;
        }
    }
    oLoadd(m);
}

/// The hooks, once, the first time the camera is on. On the render thread.
void EnsureHooks() {
    if (tried) return;
    tried = true;
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    if (!gl) { Log("[cam] opengl32.dll is not loaded - the camera stays the game's"); return; }
    struct H { const char* name; void* d; void** o; } hs[] = {
        {"glMatrixMode", (void*)&hkMode, (void**)&oMode},
        {"glLoadIdentity", (void*)&hkIdentity, (void**)&oIdentity},
        {"glPushMatrix", (void*)&hkPush, (void**)&oPush},
        {"glPopMatrix", (void*)&hkPop, (void**)&oPop},
        {"glFrustum", (void*)&hkFrustum, (void**)&oFrustum},
        {"glOrtho", (void*)&hkOrtho, (void**)&oOrtho},
        {"glScalef", (void*)&hkScalef, (void**)&oScalef},
        {"glMultMatrixf", (void*)&hkMultf, (void**)&oMultf},
        {"glLoadMatrixd", (void*)&hkLoadd, (void**)&oLoadd},
        {"glLoadMatrixf", (void*)&hkLoadf, (void**)&oLoadf},   // last: the one that moves the view
    };
    int ok = 0;
    for (const H& h : hs) {
        void* p = (void*)GetProcAddress(gl, h.name);
        char label[64];
        sprintf_s(label, "camera opengl32!%s", h.name);
        if (p && InstallHook(p, h.d, h.o, label)) ++ok;
        else break;   // in order: the view is never moved without the pass being followed
    }
    hooked = ok == (int)(sizeof(hs) / sizeof(hs[0]));
    Log("[cam] %s", hooked ? "hooks in: the first-person view follows F8 > C / MXB App's Camera settings"
                           : "not every hook went in - the camera stays the game's");
}

// ---- OpenTrack: UDP on 127.0.0.1 only ----------------------------------------
using socket_t      = SOCKET(WSAAPI*)(int, int, int);
using bind_t        = int(WSAAPI*)(SOCKET, const sockaddr*, int);
using ioctl_t       = int(WSAAPI*)(SOCKET, long, u_long*);
using recvfrom2_t   = int(WSAAPI*)(SOCKET, char*, int, int, sockaddr*, int*);
using close_t       = int(WSAAPI*)(SOCKET);
using startup_t     = int(WSAAPI*)(WORD, LPWSADATA);
SOCKET   otSock = INVALID_SOCKET;
int      otPort = 0;
ULONGLONG otRetry = 0, otLastMs = 0;
dyncam::HeadPose ot;
unsigned otPackets = 0;
recvfrom2_t pRecv = nullptr;
close_t     pClose = nullptr;

void OtClose() {
    if (otSock != INVALID_SOCKET && pClose) pClose(otSock);
    if (otSock != INVALID_SOCKET) Log("[cam] OpenTrack: stopped listening on 127.0.0.1:%d", otPort);
    otSock = INVALID_SOCKET;
    otPort = 0;
}
void OtOpen(int port) {
    HMODULE ws = LoadLibraryA("ws2_32.dll");
    if (!ws) return;
    auto pStartup = (startup_t)(void*)GetProcAddress(ws, "WSAStartup");
    auto pSocket  = (socket_t)(void*)GetProcAddress(ws, "socket");
    auto pBind    = (bind_t)(void*)GetProcAddress(ws, "bind");
    auto pIoctl   = (ioctl_t)(void*)GetProcAddress(ws, "ioctlsocket");
    pRecv  = (recvfrom2_t)(void*)GetProcAddress(ws, "recvfrom");
    pClose = (close_t)(void*)GetProcAddress(ws, "closesocket");
    if (!pStartup || !pSocket || !pBind || !pIoctl || !pRecv || !pClose) return;
    WSADATA wd;
    if (pStartup(MAKEWORD(2, 2), &wd) != 0) return;
    SOCKET s = pSocket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return;
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port   = _byteswap_ushort((u_short)port);   // network order, without ws2_32's htons
    a.sin_addr.s_addr = _byteswap_ulong(0x7F000001u);  // 127.0.0.1 only: no other interface, no firewall prompt
    u_long nb = 1;
    if (pBind(s, (sockaddr*)&a, sizeof(a)) != 0 || pIoctl(s, FIONBIO, &nb) != 0) {
        pClose(s);
        Log("[cam] OpenTrack: 127.0.0.1:%d is taken - retrying every 5 s", port);
        return;
    }
    otSock = s;
    otPort = port;
    Log("[cam] OpenTrack: listening on 127.0.0.1:%d (UDP over network)", port);
}
// OpenTrack's freetrack 2.0 output: the FT_SharedMem mapping, opened read only while it exists.
HANDLE    ftMap = nullptr;
const void* ftView = nullptr;
ULONGLONG ftRetry = 0, ftLastMs = 0;
int       ftLastId = INT_MIN;
dyncam::HeadPose ftPose;
void FtClose() {
    if (ftView) UnmapViewOfFile(ftView);
    if (ftMap) CloseHandle(ftMap);
    ftView = nullptr, ftMap = nullptr, ftLastId = INT_MIN;
}
/// The freetrack pose, while its DataID keeps moving (the tracker is running).
bool FtPoll(ULONGLONG now, dyncam::HeadPose* out) {
    if (!ftView) {
        if (now < ftRetry) return false;
        ftRetry = now + 2000;
        ftMap = OpenFileMappingA(FILE_MAP_READ, FALSE, "FT_SharedMem");
        if (!ftMap) return false;
        ftView = MapViewOfFile(ftMap, FILE_MAP_READ, 0, 0, 0);
        if (!ftView) { CloseHandle(ftMap); ftMap = nullptr; return false; }
        Log("[cam] OpenTrack: freetrack output found (FT_SharedMem)");
    }
    MEMORY_BASIC_INFORMATION mi = {};
    if (!VirtualQuery(ftView, &mi, sizeof(mi)) || mi.RegionSize < 36) { FtClose(); return false; }
    dyncam::HeadPose p;
    int id = 0;
    if (dyncam::ParseFreeTrack(ftView, 36, &p, &id) && id != ftLastId) {
        if (ftLastId != INT_MIN) { ftPose = p; ftLastMs = now; }
        ftLastId = id;
    }
    if (now - ftLastMs > 500) return false;
    *out = ftPose;
    return true;
}
/// The newest head pose from either OpenTrack output, if one came in the last half second.
bool OtPoll(const dyncam::Config& c, dyncam::HeadPose* out) {
    const ULONGLONG now = GetTickCount64();
    if (!c.on || !c.opentrack) { OtClose(); FtClose(); return false; }
    if (FtPoll(now, out)) return true;
    if (otSock != INVALID_SOCKET && otPort != c.otport) OtClose();
    if (otSock == INVALID_SOCKET) {
        if (now < otRetry) return false;
        otRetry = now + 5000;
        OtOpen(c.otport);
        if (otSock == INVALID_SOCKET) return false;
    }
    char buf[256];
    for (int i = 0; i < 64; ++i) {
        const int n = pRecv(otSock, buf, sizeof(buf), 0, nullptr, nullptr);
        if (n <= 0) break;
        dyncam::HeadPose p;
        if (dyncam::ParseOpenTrack(buf, n, &p)) {
            ot = p;
            otLastMs = now;
            if (otPackets++ == 0) Log("[cam] OpenTrack: first head pose received");
        }
    }
    if (now - otLastMs > 500) return false;
    *out = ot;
    return true;
}

// ---- look: right stick or mouse (right button held) -------------------------
using XInputGetState_t = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
XInputGetState_t xget = nullptr;
bool xtried = false;
float mouseX = 0, mouseY = 0;
POINT lastCur = {};
bool  mouseHeld = false;
void LookInput(const dyncam::Config& c, float* lx, float* ly) {
    *lx = *ly = 0;
    if (c.look == dyncam::LOOK_STICK) {
        if (!xtried) {
            xtried = true;
            HMODULE m = LoadLibraryA("xinput1_4.dll");
            if (!m) m = LoadLibraryA("xinput9_1_0.dll");
            if (m) xget = (XInputGetState_t)(void*)GetProcAddress(m, "XInputGetState");
        }
        if (!xget) return;
        for (DWORD i = 0; i < 4; ++i) {
            XINPUT_STATE st = {};
            if (xget(i, &st) != ERROR_SUCCESS) continue;
            auto axis = [](SHORT v) {
                float f = v / 32767.0f;
                const float dz = 0.15f;
                if (std::fabs(f) < dz) return 0.0f;
                f = (std::fabs(f) - dz) / (1 - dz) * (f < 0 ? -1 : 1);
                return dyncam::Clamp(f, -1, 1);
            };
            *lx = axis(st.Gamepad.sThumbRX);
            *ly = axis(st.Gamepad.sThumbRY);
            return;
        }
    } else if (c.look == dyncam::LOOK_MOUSE) {
        POINT p;
        const bool held = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0 && GetCursorPos(&p);
        if (held) {
            if (mouseHeld) {
                mouseX = dyncam::Clamp(mouseX + (p.x - lastCur.x) / 300.0f, -1, 1);
                mouseY = dyncam::Clamp(mouseY - (p.y - lastCur.y) / 300.0f, -1, 1);
            }
            lastCur = p;
        } else {
            mouseX = mouseY = 0;   // let go: back to straight ahead (smoothed)
        }
        mouseHeld = held;
        *lx = mouseX, *ly = mouseY;
    }
}
}  // namespace camfp

/// RunTelemetry: the bike as the game reports it.
static void CamTelemetry(const void* data, int size) {
    dyncam::Bike b;
    roost::Bike rb;
    if (!dyncam::ReadBike(data, size, &b) || !roost::ReadBike(data, size, &rb)) return;
    std::lock_guard<std::mutex> lk(camfp::mtx);
    camfp::bike   = b;
    camfp::roostBike = rb;
    camfp::haveRoostBike = true;
    camfp::bikeMs = GetTickCount64();
}

// The cfg file changing under us (MXB App's Camera section): the camera's keys re-read.
static ULONGLONG g_camFileCheck = 0;
static FILETIME  g_camFileTime = {};
static bool      g_camDirty = false;
static ULONGLONG g_camDirtyMs = 0;
static FILETIME CamFileTime() {
    char p[MAX_PATH]; OverlaySettingsPath(p, sizeof(p));
    WIN32_FILE_ATTRIBUTE_DATA fa = {};
    if (!p[0] || !GetFileAttributesExA(p, GetFileExInfoStandard, &fa)) return FILETIME{};
    return fa.ftLastWriteTime;
}
static void CamSave() {
    SaveOverlaySettings();
    g_camFileTime = CamFileTime();
    g_camDirty = false;
}
static void CamReloadFromFile() {
    char p[MAX_PATH]; OverlaySettingsPath(p, sizeof(p)); if (!p[0]) return;
    FILE* f = nullptr; if (fopen_s(&f, p, "r") || !f) return;
    dyncam::Config c;
    roost::Config r;
    c.debug = g_camCfg.debug;
    r.debug = g_roostCfg.debug;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        if (dyncam::ParseCfgLine(line, c)) continue;
        roost::ParseCfgLine(line, r);
    }
    fclose(f);
    r.on = r.on && MenuHas(21);
    if (c != g_camCfg) {
        Log("[cam] settings changed on disk (MXB App): %s", c.on ? "on" : "off");
        g_camCfg = c;
    }
    if (!(r == g_roostCfg)) { Log("[roost] settings changed on disk: %s", r.on ? "on" : "off"); g_roostCfg = r; }
}

/// Once a frame, at the swap, on the render thread: decide the next frame's camera.
static void CamFrame() {
    using namespace camfp;
    thread = GetCurrentThreadId();
    const ULONGLONG now = GetTickCount64();
    if (now >= g_camFileCheck) {
        g_camFileCheck = now + 1000;
        const FILETIME ft = CamFileTime();
        if (CompareFileTime(&ft, &g_camFileTime) != 0) {
            const bool first = g_camFileTime.dwLowDateTime == 0 && g_camFileTime.dwHighDateTime == 0;
            g_camFileTime = ft;
            if (!first && !g_camDirty) CamReloadFromFile();
        }
    }
    if (g_camDirty && now - g_camDirtyMs > 600) CamSave();
    const dyncam::Config c = g_camCfg;
    if (c.on || g_roostCfg.on) EnsureHooks();
    static bool conflictLogged = false;
    if (!conflictLogged && PipOnBike() && (c.on || g_roostCfg.on)) { conflictLogged = true; Log("[cam] camera/roost and PIP3D both requested; OpenGL allows only one hook owner"); }
    // The verdict on the frame just drawn: was its eye at the rider's head?
    // A swap with no world pass (a menu, a second present of one frame) says nothing either way.
    const float seen = minEye;
    const unsigned loads = nLoads, moved = nMoved;
    if (loads > 0) {
        if (seen < dyncam::kFirstPersonM) { fpOut = 0; if (!fp && ++fpIn >= 2) { fp = true; Log("[cam] first-person view (eye %.2f m from the bike): the camera settings apply", seen); } }
        else { fpIn = 0; if (fp && ++fpOut >= 3) { fp = false; Log("[cam] left the first-person view (nearest eye %.1f m): the game's camera", seen < 1e8f ? seen : -1.0f); } }
    }
    minEye = 1e9f;
    nLoads = nMoved = 0;
    pass = Pass{};
    depth = 0;
    roostgl::Swap();
    // Time and input.
    LARGE_INTEGER q, fq;
    QueryPerformanceCounter(&q);
    QueryPerformanceFrequency(&fq);
    float dt = lastQpc.QuadPart ? float(double(q.QuadPart - lastQpc.QuadPart) / double(fq.QuadPart)) : 0;
    lastQpc = q;
    dyncam::Input in;
    in.dt = dt;
    {
        std::unique_lock<std::mutex> lk(mtx, std::try_to_lock);
        if (lk.owns_lock() && bikeMs) {
            in.bike = bike;
            haveBike = true;
            bikeGl[0] = bike.pos[0], bikeGl[1] = bike.pos[1], bikeGl[2] = bike.pos[2];
            in.have_bike = now - bikeMs <= petride::kTelemetryFreshMs;
            if (haveRoostBike) roostgl::SetBike(roostBike, in.have_bike);
        }
    }
    if (!c.on || !hooked) {
        apply = false;
        rig.reset();
        OtPoll(c, &in.ot);   // closes the socket when off
        return;
    }
    LookInput(c, &in.look_x, &in.look_y);
    in.have_ot = OtPoll(c, &in.ot);
    pose = rig.step(c, in);
    dyncam::EyeDelta(pose, false, dNo);
    dyncam::EyeDelta(pose, true, dFlip);
    fov   = c.fov;
    apply = fp && (!dyncam::Identity(pose) || c.fov > 0);
    if (c.debug) {
        static ULONGLONG next = 0;
        if (now >= next) {
            next = now + 1000;
            Log("[cam] fp=%d eye=%.2f apply=%d loads=%u moved=%u | accel %.2f %.2f %.2f steer %.1f roll %.1f | "
                "pose yaw %.1f pitch %.1f roll %.1f xyz %.3f %.3f %.3f | ot=%d look %.2f %.2f",
                fp ? 1 : 0, seen < 1e8f ? seen : -1.0f, apply ? 1 : 0, loads, moved, in.bike.accel[0],
                in.bike.accel[1], in.bike.accel[2], in.bike.steer, in.bike.roll, pose.yaw, pose.pitch,
                pose.roll, pose.x, pose.y, pose.z, in.have_ot ? 1 : 0, in.look_x, in.look_y);
        }
    }
}

// ---- the F8 > C panel ---------------------------------------------------------
enum CamRow { CR_ON, CR_PRESET, CR_Z, CR_Y, CR_X, CR_PITCH, CR_FOV, CR_STEER, CR_LEAN, CR_SMOOTH,
              CR_MOTION, CR_LOOK, CR_LOOKDEG, CR_OT, CR_GOGGLE, CR_COUNT };
static int g_camCursor = 0;
static void OpenCam()  { g_camOpen.store(true); g_camCursor = 0; Log("[cam] panel opened"); }
static void CloseCam() {
    if (!g_camOpen.exchange(false)) return;
    if (g_camDirty) CamSave();
    Log("[cam] panel closed: %s", dyncam::CfgLines(g_camCfg).empty() ? "stock" : "saved");
}
static void CamStep(int row, int dir) {
    dyncam::Config& c = g_camCfg;
    auto f = [&](float& v, float step) { v += dir * step; };
    switch (row) {
    case CR_ON:      c.on = !c.on; break;
    case CR_PRESET:  { int p = dyncam::PresetOf(c); p = p == dyncam::PRESET_CUSTOM ? (dir > 0 ? 0 : 2) : (p + dir + 3) % 3;
                       dyncam::ApplyPreset(c, p); } break;
    case CR_Z:       f(c.z, 0.01f); break;
    case CR_Y:       f(c.y, 0.01f); break;
    case CR_X:       f(c.x, 0.01f); break;
    case CR_PITCH:   f(c.pitch, 1); break;
    case CR_FOV:     if (c.fov == 0) c.fov = dir > 0 ? 70.0f : 0.0f;
                     else { c.fov += dir; if (c.fov < 40) c.fov = 0; } break;
    case CR_STEER:   f(c.steer, 0.05f); break;
    case CR_LEAN:    f(c.lean, 0.05f); break;
    case CR_SMOOTH:  f(c.smooth, 0.05f); break;
    case CR_MOTION:  f(c.motion, 0.1f); break;
    case CR_LOOK:    c.look = (c.look + dir + 3) % 3; break;
    case CR_LOOKDEG: f(c.lookdeg, 5); break;
    case CR_OT:      c.opentrack = !c.opentrack; break;
    case CR_GOGGLE:  c.goggle = (c.goggle + dir + 3) % 3; break;
    default: break;
    }
    // Rounded to the step so the file reads cleanly.
    auto r = [](float& v, float s) { v = std::round(v / s) * s; };
    r(c.x, 0.01f); r(c.y, 0.01f); r(c.z, 0.01f); r(c.steer, 0.05f); r(c.lean, 0.05f); r(c.smooth, 0.05f);
    r(c.motion, 0.1f);
    dyncam::Sanitize(c);
    g_camDirty = true;
    g_camDirtyMs = GetTickCount64();
}
// Keys while the panel is open: Up/Down row, Left/Right change (held: repeats), Esc close.
static void HandleCamKeys() {
    if (!g_camOpen.load()) return;
    static bool pU, pD, pX;
    static int  heldDir = 0;
    static ULONGLONG nextRep = 0;
    auto edge = [](int vk, bool& prev) {
        const bool k = (GetAsyncKeyState(vk) & 0x8000) != 0;
        const bool e = k && !prev; prev = k; return e;
    };
    if (edge(VK_UP, pU))   g_camCursor = (g_camCursor - 1 + CR_COUNT) % CR_COUNT;
    if (edge(VK_DOWN, pD)) g_camCursor = (g_camCursor + 1) % CR_COUNT;
    const bool l = (GetAsyncKeyState(VK_LEFT) & 0x8000) != 0, r = (GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0;
    const int dir = r && !l ? 1 : l && !r ? -1 : 0;
    const ULONGLONG now = GetTickCount64();
    if (dir == 0) heldDir = 0;
    else if (dir != heldDir) { heldDir = dir; nextRep = now + 400; CamStep(g_camCursor, dir); }
    else if (now >= nextRep && g_camCursor != CR_ON && g_camCursor != CR_OT && g_camCursor != CR_GOGGLE && g_camCursor != CR_LOOK &&
             g_camCursor != CR_PRESET) { nextRep = now + 60; CamStep(g_camCursor, dir); }
    if (edge(VK_ESCAPE, pX)) CloseCam();
}
static int CamLines(char (*out)[160], int max) {
    const dyncam::Config& c = g_camCfg;
    int k = 0;
    sprintf_s(out[k++], 160, "Camera   (first-person view; Shift+C to it)%s",
              c.on && camfp::tried && !camfp::hooked ? "  - not available on this setup" : "");
    static const char* const looks[] = {"off", "right stick", "mouse (hold right button)"};
    char v[CR_COUNT][64];
    sprintf_s(v[CR_ON], "%s", c.on ? "on" : "off");
    sprintf_s(v[CR_PRESET], "%s", dyncam::PresetName(dyncam::PresetOf(c)));
    sprintf_s(v[CR_Z], "%+.0f cm", c.z * 100);
    sprintf_s(v[CR_Y], "%+.0f cm", c.y * 100);
    sprintf_s(v[CR_X], "%+.0f cm", c.x * 100);
    sprintf_s(v[CR_PITCH], "%+.0f deg", c.pitch);
    if (c.fov > 0) sprintf_s(v[CR_FOV], "%.0f deg", c.fov); else sprintf_s(v[CR_FOV], "the game's");
    sprintf_s(v[CR_STEER], "%.0f%%", c.steer * 100);
    sprintf_s(v[CR_LEAN], "%.0f%%", c.lean * 100);
    sprintf_s(v[CR_SMOOTH], "%.0f%%", c.smooth * 100);
    sprintf_s(v[CR_MOTION], "%.0f%%", c.motion * 100);
    sprintf_s(v[CR_LOOK], "%s", looks[c.look]);
    sprintf_s(v[CR_LOOKDEG], "%.0f deg", c.lookdeg);
    sprintf_s(v[CR_OT], c.opentrack ? "on (freetrack 2.0, or UDP 127.0.0.1:%d)" : "off", c.otport);
    static const char* const goggles[] = {"off", "goggles", "visor"};
    sprintf_s(v[CR_GOGGLE], "%s", goggles[c.goggle]);
    static const char* const names[CR_COUNT] = {
        "Dynamic camera", "Preset", "Forward / back", "Up / down", "Left / right", "Pitch", "FOV",
        "Look into turns", "Tilt with the bike", "Smoothing", "G-forces and bumps", "Look with",
        "Look range", "OpenTrack", "Goggle / visor"};
    for (int i = 0; i < CR_COUNT && k < max - 1; ++i)
        sprintf_s(out[k++], 160, "%s %-19s < %s >", i == g_camCursor ? ">" : " ", names[i], v[i]);
    sprintf_s(out[k++], 160, "  Up/Down row   Left/Right change   Esc close");
    return k;
}

// ---------------------------------------------------------------------------
// in-game overlay - a corner hint drawn with immediate-mode GL inside the
// wglSwapBuffers hook, plus the F8 menu and a transient post-reload status line.
// On a core GL profile the fixed-function calls are no-ops (overlay stays hidden);
// everything is push/pop-wrapped so the game's GL state is never disturbed.
// ---------------------------------------------------------------------------
std::atomic<bool>      g_overlayOn{true};
// Clean view: hide EVERYTHING FrostMod draws, for recording a replay. Stronger than
// g_overlayOn, which only drops the corner hint and leaves the radar, the outlines and any
// open panel on screen. Input is untouched while it is on - that is what lets the same key
// bring the overlay back, and it is why this can never leave someone stranded with a UI
// they cannot see. Not persisted: it is a per-session thing you turn on to record.
std::atomic<bool>      g_cleanView{false};
std::atomic<bool>      g_menuOpen{false};       // the menu key (F8) opens the action menu
// Riding or paused (src/petride.h). RunStart/RunStop set g_simRunning; RunTelemetry stamps
// g_lastTeleMs. While riding nothing of the panel draws, not even its frame: it is for Esc.
std::atomic<bool>      g_simRunning{false};
std::atomic<uint64_t>  g_lastTeleMs{0};
static int PageRiding();   // the page stack's say (defined with ReadPageNames)
static bool RidingNow() {
    return petride::Riding(PageRiding(), g_simRunning.load(), GetTickCount64(), g_lastTeleMs.load());
}
std::mutex             g_petMutex;
petride::Sample        g_petSample;             // the latest telemetry, under g_petMutex
std::atomic<int>       g_drawState{-1};         // Draw()'s _iState: 0 track, 1 spectate, 2 replay
std::atomic<float>     g_screenAspect{16.0f / 9.0f};
// "Change menu key": the next key pressed becomes the menu key, Esc cancels. Set by
// MenuAction() and run by Tick(), both on the render thread; atomic for the renderers.
std::atomic<bool>      g_menuKeyCapture{false};
std::atomic<ULONGLONG> g_statusUntil{0};        // show g_statusText until this tick
std::mutex             g_statusMutex;
char                   g_statusText[128] = {0};

// The menu (the menu key, F8 by default). One entry per action - press its key, from any tab.
// New features add a row here instead of another global F-key. `tab` is the pill it sits under
// (kMenuTabNames). `action` is what MenuAction() runs;
// the key is only what is shown and pressed. `dev` rows show only with devmenu=1 in
// frostmod_radar.cfg, and sit last.
struct MenuItem { char key; const char* label; bool showsSize; int action; int tab; bool dev; };
static const MenuItem kMenu[] = {
    // Refresh kinds (refreshgate.h): the smaller ones skip the slow lists (tracks, bikes).
    { '1', "Refresh paints",                false, 11, 0 },
    { '2', "Refresh gear and paints",       false, 12, 0 },
    { 'T', "Refresh tracks",                false, 13, 0 },
    { 'B', "Refresh bikes",                 false, 14, 0 },
    { '3', "Reload all mods",               false, 1,  0 },
    { '0', "Rebuild riders (new gear)",     false, 9,  0 },
    { '4', "Change bike / gear (pits)",     false, 10, 1 },
    { '5', "Bike model swap",               false, 3,  1 },
    { 'G', "Watch gfx.cfg",                 false, 15, 1 },
    { 'C', "Camera",                        false, 20, 1 },
    { '7', "Overlay size",                  true,  6,  2 },
    { '8', "Toggle this overlay",           false, 2,  2 },
    { '9', "Hide overlay (recording)",      false, 7,  2 },
    { '6', "Server announcements",          false, 8,  2 },
    { 'K', "Change menu key",               false, 16, 2 },
    // Hidden (code kept, not reachable from the menu): Track manager, Switch track,
    // Track list, Direct connect, and the looks that belong to Spectra / Animate rather than
    // here (MenuAction 17 Material shaders, 21 Roost and dust, 19 Video screen, 18 Pet).
    // Re-add a row here to expose one again.
};
static const int kMenuRows = (int)(sizeof(kMenu) / sizeof(kMenu[0]));
static bool MenuHas(int action) {
    for (const MenuItem& m : kMenu) if (m.action == action) return true;
    return false;
}
static int MenuCount() {                 // the rows shown: the dev rows only on request
    int n = 0;
    for (int i = 0; i < kMenuRows; ++i) if (!kMenu[i].dev || g_devMenu) ++n;
    return n;
}
// A row's state: 1 on / 0 off for the switch (-1: no switch), and a short
// value text (the size, the key) right-aligned before it.
static int MenuRowSwitch(int i) {
    switch (kMenu[i].action) {
    case 2:  return g_overlayOn.load();
    case 8:  return g_msgOn.load();
    case 15: return g_gfxWatch.load();
    case 20: return g_camCfg.on;
    default: return -1;
    }
}
static void MenuRowValue(int i, char* out, size_t n) {
    out[0] = 0;
    if (kMenu[i].showsSize) sprintf_s(out, n, "%d%%", g_uiPct.load());
    else if (kMenu[i].action == 16) MenuKeyName(out, n);
}

// The menu's last line: how to close it, or, while "Change menu key" waits, what to press.
static void MenuFooterText(char* out, size_t n) {
    if (g_menuKeyCapture.load()) { strcpy_s(out, n, "Press the new key (Esc cancels)"); return; }
    char mk[48]; MenuKeyName(mk, sizeof(mk));
    sprintf_s(out, n, "%s or Esc closes", mk);
}

// The menu's window: Dear ImGui with Spectra's F11 setup (fxmenu.dlo) - its style, fonts, glass and
// lit pills, drawn from the swap hook with the GL3 backend. Mouse first: a pill opens its tab, a row
// runs it, and every row's key still works from any tab (Tick). The window sizes itself to its text
// at the font's size, so nothing can run past its edge at any resolution or overlay size.
static const char* const kMenuTabNames[] = {"Mods", "Bike", "Overlay"};
static const int kMenuTabs = (int)(sizeof(kMenuTabNames) / sizeof(kMenuTabNames[0]));
static std::atomic<int> g_menuTab{0};          // the open tab; kept while the game runs, not saved
// The window holds the mouse: the game's DirectInput mouse reads come back empty (DiState).
static std::atomic<bool> g_giMouseHeld{false};
void MenuAction(int d);                        // fwd (the actions, below)

namespace gimenu {
HWND   window = nullptr;
bool   ready = false, cursorShown = false;
HHOOK  hook = nullptr;
float  scale = 0;
ImFont* title = nullptr;
using BindFn = void(APIENTRY*)(GLenum, GLuint);
BindFn bindFramebuffer = nullptr, bindBuffer = nullptr;

// Spectra's brand spectrum (fxmenu ui.cpp): red, orange, yellow, green, cyan, blue, violet.
static ImU32 Spectrum(float t, float alpha) {
    static const int stops[][3] = {{255, 45, 85}, {255, 149, 0}, {255, 230, 0}, {52, 224, 122}, {34, 200, 255}, {91, 91, 255}, {192, 60, 255}};
    t = std::clamp(t, 0.0f, 1.0f) * 6;
    const int i = (std::min)((int)t, 5);
    const float f = t - i;
    auto mix = [&](int c) { return (int)(stops[i][c] + (stops[i + 1][c] - stops[i][c]) * f); };
    return IM_COL32(mix(0), mix(1), mix(2), (int)(255 * alpha * ImGui::GetStyle().Alpha));
}
// Recolours the vertices added since `first`: by x across [x0, x1], or by angle round `centre` when x1 <= x0.
static void Paint(ImDrawList* dl, int first, float x0, float x1, float alpha, ImVec2 centre = ImVec2()) {
    for (int i = first; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        const float t = x1 > x0 ? (v.pos.x - x0) / (x1 - x0) : std::fabs(std::atan2(v.pos.y - centre.y, v.pos.x - centre.x)) / 3.14159265f;
        v.col = Spectrum(t, alpha * ((v.col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f);
    }
}
static void LitPill(ImVec2 a, ImVec2 b) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = (b.y - a.y) * 0.5f, alpha = ImGui::GetStyle().Alpha;
    dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, (int)(24 * alpha)), r);
    const int first = dl->VtxBuffer.Size;
    dl->AddRect(a, b, IM_COL32(255, 255, 255, 255), r, 0, 1.0f);
    Paint(dl, first, a.x, b.x, 0.9f);
}
// Spectra's round toggle at `c`: an empty ring when off, a lit spectrum dot with a tick when on.
static void Dot(ImVec2 c, float s, bool on, bool hovered) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = s * 0.36f, alpha = ImGui::GetStyle().Alpha;
    if (!on) { dl->AddCircle(c, r, IM_COL32(255, 255, 255, (int)((hovered ? 110 : 60) * alpha)), 0, 1.5f); return; }
    for (int i = 3; i >= 1; --i) dl->AddCircleFilled(c, r + r * 0.25f * i, IM_COL32(255, 255, 255, (int)(14 / i * alpha)));
    const int first = dl->VtxBuffer.Size;
    dl->AddCircleFilled(c, r, IM_COL32(255, 255, 255, 255));
    Paint(dl, first, 0, 0, 1, c);
    const float k = r * 0.5f;
    const ImVec2 tick[] = {{c.x - k, c.y}, {c.x - k * 0.25f, c.y + k * 0.75f}, {c.x + k, c.y - k * 0.7f}};
    dl->AddPolyline(tick, 3, IM_COL32(12, 12, 20, (int)(255 * alpha)), 0, 2.0f);
}
// Dark glass: a top-lit sheen over the window's own fill and a spectrum rim.
static void Glass() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetWindowPos(), size = ImGui::GetWindowSize(), b(a.x + size.x, a.y + size.y);
    const float r = ImGui::GetStyle().WindowRounding;
    dl->PushClipRectFullScreen();
    int first = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 255), r);
    for (int i = first; i < dl->VtxBuffer.Size; ++i)
        dl->VtxBuffer[i].col = IM_COL32(255, 255, 255, (int)(9 - 7 * (std::min)(1.0f, (dl->VtxBuffer[i].pos.y - a.y) / size.y * 2.5f)));
    first = dl->VtxBuffer.Size;
    dl->AddRect(a, b, IM_COL32(255, 255, 255, 255), r, 0, 1.2f);
    Paint(dl, first, 0, 0, 0.7f, ImVec2((a.x + b.x) * 0.5f, a.y + size.y * 0.35f));
    dl->PopClipRect();
}

static void Style() {   // fxmenu.cpp Style(), unchanged
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 18; s.ChildRounding = 12; s.PopupRounding = 12; s.FrameRounding = 100; s.GrabRounding = 100; s.ScrollbarRounding = 100;
    s.WindowBorderSize = 0; s.ChildBorderSize = 0; s.FrameBorderSize = 1; s.PopupBorderSize = 1;
    s.ItemSpacing = ImVec2(10, 8); s.FramePadding = ImVec2(10, 6); s.WindowPadding = ImVec2(14, 12);
    s.Colors[ImGuiCol_WindowBg] = ImVec4(0.031f, 0.031f, 0.055f, 0.86f);
    s.Colors[ImGuiCol_PopupBg] = ImVec4(0.055f, 0.055f, 0.094f, 0.97f);
    s.Colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    s.Colors[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.09f);
    s.Colors[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.08f);
    s.Colors[ImGuiCol_Text] = ImVec4(0.94f, 0.945f, 0.97f, 1);
    s.Colors[ImGuiCol_TextDisabled] = ImVec4(0.56f, 0.58f, 0.67f, 1);
    s.Colors[ImGuiCol_FrameBg] = ImVec4(1, 1, 1, 0.035f);
    s.Colors[ImGuiCol_FrameBgHovered] = ImVec4(1, 1, 1, 0.06f);
    s.Colors[ImGuiCol_FrameBgActive] = ImVec4(1, 1, 1, 0.08f);
    s.Colors[ImGuiCol_Button] = ImVec4(1, 1, 1, 0.035f);
    s.Colors[ImGuiCol_ButtonHovered] = ImVec4(1, 1, 1, 0.07f);
    s.Colors[ImGuiCol_ButtonActive] = ImVec4(1, 1, 1, 0.11f);
    s.Colors[ImGuiCol_CheckMark] = ImVec4(1, 1, 1, 1);
    s.Colors[ImGuiCol_Header] = ImVec4(0, 0, 0, 0);
    s.Colors[ImGuiCol_HeaderHovered] = ImVec4(1, 1, 1, 0.06f);
    s.Colors[ImGuiCol_HeaderActive] = ImVec4(1, 1, 1, 0.09f);
    s.Colors[ImGuiCol_TextSelectedBg] = ImVec4(0.13f, 0.78f, 1, 0.35f);
}

// Spectra's fonts at `s`: Segoe UI 17 px for text, Segoe UI Semibold 22 px for the title.
static void Fonts(float s) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    static const ImWchar ranges[] = {0x0020, 0x00FF, 0x2010, 0x2027, 0x2212, 0x2212, 0};
    io.FontDefault = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 17 * s, nullptr, ranges);
    title = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", 22 * s, nullptr, ranges);
    if (!io.FontDefault) io.FontDefault = io.Fonts->AddFontDefault();
    if (!title) title = io.FontDefault;
    if (ready) ImGui_ImplOpenGL3_DestroyFontsTexture();   // NewFrame uploads it again
    scale = s;
    // The style's sizes are in 1080p pixels, like the fonts. From the defaults: ScaleAllSizes also scales what Style() leaves.
    ImGui::GetStyle() = ImGuiStyle();
    Style();
    ImGui::GetStyle().ScaleAllSizes(s);
}

static bool InputMessage(UINT m) {
    return (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) || (m >= WM_KEYFIRST && m <= WM_KEYLAST) || m == WM_INPUT;
}
// A message hook, not a subclass: the video screen's ScrWndProc puts the window's own procedure back
// on its way out, which would drop a subclass of ours (fxmenu.dlo does the same for the same reason).
// While the window holds the mouse, the game never sees the click.
static LRESULT CALLBACK MessageHook(int code, WPARAM remove, LPARAM lp) {
    MSG* m = reinterpret_cast<MSG*>(lp);
    if (code == HC_ACTION && remove == PM_REMOVE && m->hwnd == window && g_menuOpen.load() && ready && InputMessage(m->message)) {
        ImGui_ImplWin32_WndProcHandler(m->hwnd, m->message, m->wParam, m->lParam);
        if (m->message >= WM_MOUSEFIRST && m->message <= WM_MOUSELAST && ImGui::GetIO().WantCaptureMouse) m->message = WM_NULL;
    }
    return CallNextHookEx(nullptr, code, remove, lp);
}

static void Init(HWND hwnd) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO(); io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    ImGui_ImplWin32_Init(hwnd); ImGui_ImplOpenGL3_Init("#version 130");
    window = hwnd;
    hook = SetWindowsHookExW(WH_GETMESSAGE, &MessageHook, nullptr, GetWindowThreadProcessId(hwnd, nullptr));
    bindFramebuffer = (BindFn)wglGetProcAddress("glBindFramebuffer");
    if (!bindFramebuffer) bindFramebuffer = (BindFn)wglGetProcAddress("glBindFramebufferEXT");
    bindBuffer = (BindFn)wglGetProcAddress("glBindBuffer");
    ready = true;
}

// One row: the whole row is a button; its value, switch and key sit right-aligned on it.
static void Row(int i, float width) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const float h = ImGui::GetFrameHeight();
    const int sw = MenuRowSwitch(i);
    char val[64]; MenuRowValue(i, val, sizeof(val));
    const char key[2] = {kMenu[i].key, 0};
    ImGui::PushID(i);
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0, 0.5f));
    const bool clicked = ImGui::Button(kMenu[i].label, ImVec2(width, h));
    ImGui::PopStyleVar();
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float x = b.x - st.FramePadding.x;
    const ImVec2 kw = ImGui::CalcTextSize(key);
    const float kb = (std::max)(kw.x + st.FramePadding.x, h * 0.8f);       // the key's badge
    const ImVec2 k0(x - kb, a.y + h * 0.1f), k1(x, b.y - h * 0.1f);
    dl->AddRect(k0, k1, ImGui::GetColorU32(ImGuiCol_Border), h * 0.2f, 0, 1.0f);
    dl->AddText(ImVec2((k0.x + k1.x - kw.x) * 0.5f, (a.y + b.y - kw.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled), key);
    x = k0.x - st.ItemSpacing.x;
    if (sw >= 0) { Dot(ImVec2(x - h * 0.5f, (a.y + b.y) * 0.5f), h, sw != 0, hovered); x -= h + st.ItemInnerSpacing.x; }
    if (val[0]) {
        const ImVec2 vw = ImGui::CalcTextSize(val);
        dl->AddText(ImVec2(x - vw.x, (a.y + b.y - vw.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled), val);
    }
    ImGui::PopID();
    if (clicked && !g_menuKeyCapture.load()) {
        MenuAction(kMenu[i].action);
        if (sw >= 0 && kMenu[i].action != 20) g_menuOpen.store(true);   // a switch stays in view as it flips
    }
}

// The width a row needs: label, value, switch, key and the gaps between them.
static float RowWidth(int i) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const float h = ImGui::GetFrameHeight();
    char val[64]; MenuRowValue(i, val, sizeof(val));
    const char key[2] = {kMenu[i].key, 0};
    float w = st.FramePadding.x * 2 + ImGui::CalcTextSize(kMenu[i].label).x + st.ItemSpacing.x * 3;
    w += (std::max)(ImGui::CalcTextSize(key).x + st.FramePadding.x, h * 0.8f);
    if (MenuRowSwitch(i) >= 0) w += h + st.ItemInnerSpacing.x;
    if (val[0]) w += ImGui::CalcTextSize(val).x;
    return w;
}

static void Draw(int width, int height) {
    const ImGuiStyle& st = ImGui::GetStyle();
    // One width for every tab, so switching never moves the edge under the mouse.
    float rows = 0;
    for (int i = 0; i < MenuCount(); ++i) rows = (std::max)(rows, RowWidth(i));
    char foot[96]; MenuFooterText(foot, sizeof(foot));
    const float pad_x = 12 * scale, pad_y = 6 * scale, gap = 24 * scale;
    float tabs = 0;
    for (int t = 0; t < kMenuTabs; ++t) tabs += ImGui::CalcTextSize(kMenuTabNames[t]).x + (t ? gap : 0);
    ImGui::PushFont(title);
    const float head = ImGui::CalcTextSize("Game Integration").x;
    ImGui::PopFont();
    const float inner = (std::max)({rows, tabs + pad_x * 2, head + st.ItemSpacing.x * 2 + ImGui::CalcTextSize("v" FROSTMOD_VERSION).x,
                                  ImGui::CalcTextSize(foot).x});

    ImGui::SetNextWindowPos(ImVec2(20 * scale, 20 * scale));
    ImGui::SetNextWindowSizeConstraints(ImVec2(inner + st.WindowPadding.x * 2, 0), ImVec2((float)width, (float)height));
    ImGui::Begin("Game Integration##gi", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
    Glass();
    ImGui::PushFont(title);
    ImGui::TextUnformatted("Game Integration");
    ImGui::PopFont();
    const float ty = ImGui::GetItemRectMin().y - ImGui::GetWindowPos().y, th = ImGui::GetItemRectSize().y;
    // From the needed width, not the window's own edge: that would keep it at its widest.
    ImGui::SameLine(st.WindowPadding.x + inner - ImGui::CalcTextSize("v" FROSTMOD_VERSION).x);
    ImGui::SetCursorPosY(ty + (th - ImGui::GetTextLineHeight()) * 0.5f);
    ImGui::TextDisabled("v" FROSTMOD_VERSION);

    // fxmenu's tab row: the active tab's pill hugs its label and is drawn over the layout.
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad_x);
    ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.5f, 0.5f));
    for (int t = 0; t < kMenuTabs; ++t) {
        if (t) ImGui::SameLine(0, gap);
        const bool active = g_menuTab.load() == t;
        const ImVec2 at = ImGui::GetCursorScreenPos(), size(ImGui::CalcTextSize(kMenuTabNames[t]).x, ImGui::GetTextLineHeight() + pad_y * 2);
        const bool hot = !active && ImGui::IsMouseHoveringRect(at, ImVec2(at.x + size.x, at.y + size.y));
        ImGui::PushStyleColor(ImGuiCol_Text, active || hot ? st.Colors[ImGuiCol_Text] : st.Colors[ImGuiCol_TextDisabled]);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, 0); ImGui::PushStyleColor(ImGuiCol_HeaderActive, 0);
        if (ImGui::Selectable(kMenuTabNames[t], active, 0, size)) g_menuTab.store(t);
        ImGui::PopStyleColor(3);
        if (active) LitPill(ImVec2(at.x - pad_x, at.y), ImVec2(at.x + size.x + pad_x, at.y + size.y));
    }
    ImGui::PopStyleVar();
    ImGui::Separator();

    for (int i = 0; i < MenuCount(); ++i)
        if (kMenu[i].tab == g_menuTab.load()) Row(i, inner);

    ImGui::Separator();
    if (g_menuKeyCapture.load()) ImGui::TextUnformatted(foot);
    else ImGui::TextDisabled("%s", foot);
    g_giMouseHeld.store(ImGui::GetIO().WantCaptureMouse);
    ImGui::End();
}

// Show the system cursor while the menu is open. Driven by the open flag, not by who closed it:
// a dozen places close the menu, and ShowCursor counts.
static void Cursor(bool show) {
    if (show == cursorShown) return;
    if (show) { int n; do { n = ShowCursor(TRUE); } while (n < 0); }
    else ShowCursor(FALSE);
    cursorShown = show;
}

// From hkWglSwapBuffers, on the render thread with the game's context current.
void Frame(HDC hdc) {
    const bool open = g_menuOpen.load() && !g_reloadActive.load() && !g_cleanView.load();
    Cursor(open);
    if (!open) { g_giMouseHeld.store(false); return; }
    HWND hwnd = WindowFromDC(hdc);
    RECT rc{};
    if (!hwnd || !GetClientRect(hwnd, &rc) || rc.bottom <= 0) return;
    if (!ready) Init(hwnd);
    const float s = std::clamp(rc.bottom / 1080.0f, 0.9f, 2.0f) * UiUserScale();
    if (std::fabs(s - scale) > 0.01f) Fonts(s);   // scale starts at 0: the first frame always loads them
    // fxmenu's DrawFrame: reset the projection the way the game's HUD does (so Spectra's post pass runs
    // before the panel, not over it), then the GL3 backend with the draw framebuffer and unpack state
    // it does not cover put back.
    GLint mode = GL_MODELVIEW;
    glGetIntegerv(GL_MATRIX_MODE, &mode);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glMatrixMode(mode);
    GLint fbo = 0, unpack = 0;
    if (bindFramebuffer) { glGetIntegerv(0x8CA6 /*DRAW_FRAMEBUFFER_BINDING*/, &fbo); bindFramebuffer(0x8CA9 /*DRAW_FRAMEBUFFER*/, 0); }
    if (bindBuffer) { glGetIntegerv(0x88EF /*PIXEL_UNPACK_BUFFER_BINDING*/, &unpack); bindBuffer(0x88EC /*PIXEL_UNPACK_BUFFER*/, 0); }
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0); glPixelStorei(GL_UNPACK_SWAP_BYTES, 0);
    ImGui_ImplOpenGL3_NewFrame(); ImGui_ImplWin32_NewFrame(); ImGui::NewFrame();
    Draw(rc.right, rc.bottom);
    ImGui::Render(); ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glPopClientAttrib();
    if (bindBuffer) bindBuffer(0x88EC, (GLuint)unpack);
    if (bindFramebuffer) bindFramebuffer(0x8CA9, (GLuint)fbo);
}
}  // namespace gimenu
// The corner hint: the version and the key that opens the menu.
static void HintText(char* out, size_t n) {
    char mk[48]; MenuKeyName(mk, sizeof(mk));
    sprintf_s(out, n, "Game Integration v" FROSTMOD_VERSION " - %s", mk);
}

// Clean view is cleared by anything that puts a panel on screen, so opening something can
// never look like it did nothing. Called before the panel opens, not after.
void ClearClean() {
    if (g_cleanView.exchange(false)) Log("[clean] overlay shown again (a panel opened)");
}

void SetStatus(const char* s, unsigned ms) {
    std::lock_guard<std::mutex> lk(g_statusMutex);
    strncpy_s(g_statusText, s, _TRUNCATE);
    g_statusUntil.store(GetTickCount64() + ms);
}

// GL bitmap font built from a GDI font via wglUseFontBitmaps. Needs a current GL
// context, so we build it lazily on the first overlay draw. The glyphs are bitmaps in
// device pixels - the projection below cannot scale them - so a size change rebuilds
// the lists. When to build, and the GL error the game leaves pending: src/fontbuild.h.
GLuint g_fontBase = 0;
namespace fontbuild = frostmod::fontbuild;
static fontbuild::State g_font;   // size, tries and result of the last build
// Advance width of each glyph, in device pixels, measured when the lists are built. Only
// the per-character colouring in the announcement overlay needs them: the raster colour is
// latched when the position is set, so a line in more than one colour has to position every
// glyph itself rather than let glCallLists walk the string.
int    g_charW[256] = {0};

void EnsureFont(HDC hdc, int px) {
    px = px < 10 ? 10 : (px > 64 ? 64 : px);
    if (px == g_font.px && g_font.ready) return;
    const uint64_t now = GetTickCount64();
    if (!fontbuild::ShouldBuild(g_font, px, now)) return;
    if (g_fontBase) { glDeleteLists(g_fontBase, 256); g_fontBase = 0; }
    HFONT font = CreateFontA(-px, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                             ANSI_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                             ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, "Segoe UI");
    GLuint base = 0;
    if (font) {
        HGDIOBJ old = SelectObject(hdc, font);
        const bool ok = fontbuild::BuildLists([] { return (unsigned)glGetError(); }, [&] {
            base = glGenLists(256);
            return base && wglUseFontBitmaps(hdc, 0, 256, base);
        });
        if (ok)        g_fontBase = base;
        else if (base) glDeleteLists(base, 256);
        if (!GetCharWidth32A(hdc, 0, 255, g_charW))
            for (int i = 0; i < 256; ++i) g_charW[i] = px / 2;   // a usable guess, not a failure
        SelectObject(hdc, old);
        DeleteObject(font);
    }
    const int tries = (g_font.px == px ? g_font.tries : 0) + 1;
    switch (fontbuild::Record(g_font, px, g_fontBase != 0, now)) {
        case fontbuild::Note::Ready:
            Log(tries > 1 ? "[overlay] font %dpx ready (try %d)" : "[overlay] font %dpx ready", px, tries);
            break;
        case fontbuild::Note::GaveUp:
            Log("[overlay] font %dpx unavailable after %d tries (hint text hidden)", px, tries);
            break;
        default: break;
    }
}

void GlText(int x, int y, const char* s) {
    if (!g_fontBase || !s || !*s) return;
    glRasterPos2i(x, y);
    glListBase(g_fontBase);
    glCallLists((GLsizei)strlen(s), GL_UNSIGNED_BYTE, s);
}

static void FillRect(int x0, int y0, int x1, int y1) {
    glBegin(GL_QUADS);
      glVertex2i(x0, y0); glVertex2i(x1, y0); glVertex2i(x1, y1); glVertex2i(x0, y1);
    glEnd();
}

// The track-manager panel (top-left, like the menu but taller + scrolled). Cursor row
// is prefixed '>' and highlighted; [x]/[ ] is the STAGED active/inactive state; a
// trailing '*' (amber) marks a row whose staged state differs from disk (pending move).
static void DrawTrackManager(int w, int h, int lh) {
    const int total = (int)g_trk.size();          // all tracks (staged count is over these)
    const int vn    = (int)g_trkView.size();      // visible rows after the search filter
    if (g_trkCursor < g_trkTop)                g_trkTop = g_trkCursor;           // scroll up
    if (g_trkCursor >= g_trkTop + kTrkVisible) g_trkTop = g_trkCursor - kTrkVisible + 1; // down
    if (g_trkTop < 0) g_trkTop = 0;

    const int shown     = vn < kTrkVisible ? vn : kTrkVisible;
    const int listLines = vn == 0 ? 1 : shown;    // reserve a line for the "(no matches)" text
    const bool hasFind  = g_trkSearch || !g_trkQuery.empty();
    const int rows  = listLines + (hasFind ? 4 : 3);  // title [+search] + list + spacer + footer
    const int bw = 600, bh = rows * lh + 8;            // wide enough for the key-hint footer
    const int x0 = 10, x1 = x0 + bw, y1 = h - 10, y0 = y1 - bh;
    glColor4f(0.04f, 0.05f, 0.08f, 0.90f);
    FillRect(x0, y0, x1, y1);

    int pending = 0; for (auto& e : g_trk) if (e.staged != e.active) ++pending;
    int y = y1 - 17;
    glColor4f(0.47f, 0.78f, 1.0f, 1.0f);
    char title[112];
    sprintf_s(title, "FrostMod - Track Manager   (%d/%d shown, %d staged)", vn, total, pending);
    GlText(x0 + 8, y, title); y -= lh;

    // Search box: shown while typing OR whenever a filter is active. A blinking-free
    // caret '_' in search mode makes it obvious the manager is capturing keystrokes.
    if (hasFind) {
        char sline[160];
        sprintf_s(sline, "  Search: %s%s", g_trkQuery.c_str(), g_trkSearch ? "_" : "");
        if (g_trkSearch) glColor4f(0.55f, 0.95f, 0.75f, 1.0f);   // green while typing
        else             glColor4f(0.70f, 0.78f, 0.90f, 1.0f);   // dim once committed
        GlText(x0 + 8, y, sline); y -= lh;
    }

    if (vn == 0) {
        glColor4f(0.80f, 0.62f, 0.62f, 1.0f);
        GlText(x0 + 8, y, g_trkQuery.empty() ? "  (no tracks found)" : "  (no matches)");
        y -= lh;
    }
    for (int vi = g_trkTop; vi < g_trkTop + shown && vi < vn; ++vi) {
        const TrackEntry& e = g_trk[g_trkView[vi]];         // map view row -> real entry
        bool cur = (vi == g_trkCursor);
        if (cur) { glColor4f(0.47f, 0.78f, 1.0f, 0.18f); FillRect(x0 + 4, y - 3, x1 - 4, y + lh - 4); }
        char row[160];
        sprintf_s(row, "%s [%c] %s%s", cur ? ">" : " ", e.staged ? 'x' : ' ',
                  e.rel.c_str(), (e.staged != e.active) ? "  *" : "");
        if (e.staged != e.active) glColor4f(1.0f, 0.85f, 0.45f, 1.0f);   // amber = pending change
        else                      glColor4f(0.90f, 0.94f, 1.0f, 1.0f);
        GlText(x0 + 8, y, row); y -= lh;
    }

    y -= 2;
    glColor4f(0.6f, 0.66f, 0.76f, 1.0f);
    char foot[160];
    if (g_trkSearch)
        sprintf_s(foot, "  type to filter   Backspace del   Enter done   Esc clear   [%d matches]", vn);
    else
        sprintf_s(foot, "  Up/Down  Space toggle  A all  F find  Enter apply  Esc close   [%d-%d/%d]",
                  vn ? g_trkTop + 1 : 0, g_trkTop + shown, vn);
    GlText(x0 + 8, y, foot);
}

// The track switcher panel: scrolled list of the loaded tracks' display names; Enter
// loads the highlighted one into the localhost session.
static void DrawSwitcher(int w, int h, int lh) {
    const int n = (int)g_swNames.size();
    if (g_swCursor < g_swTop)                g_swTop = g_swCursor;
    if (g_swCursor >= g_swTop + kTrkVisible) g_swTop = g_swCursor - kTrkVisible + 1;
    if (g_swTop < 0) g_swTop = 0;

    const int shown = n < kTrkVisible ? n : kTrkVisible;
    const int rows  = shown + 3;
    const int bw = 480, bh = rows * lh + 8;
    const int x0 = 10, x1 = x0 + bw, y1 = h - 10, y0 = y1 - bh;
    glColor4f(0.04f, 0.05f, 0.08f, 0.90f);
    FillRect(x0, y0, x1, y1);

    int y = y1 - 17;
    glColor4f(0.47f, 0.78f, 1.0f, 1.0f);
    char title[96]; sprintf_s(title, "FrostMod - Switch Track (localhost)   (%d tracks)", n);
    GlText(x0 + 8, y, title); y -= lh;

    for (int i = g_swTop; i < g_swTop + shown && i < n; ++i) {
        bool cur = (i == g_swCursor);
        if (cur) { glColor4f(0.47f, 0.78f, 1.0f, 0.18f); FillRect(x0 + 4, y - 3, x1 - 4, y + lh - 4); }
        char row[160]; sprintf_s(row, "%s %s", cur ? ">" : " ", g_swNames[i].c_str());
        glColor4f(0.90f, 0.94f, 1.0f, 1.0f);
        GlText(x0 + 8, y, row); y -= lh;
    }

    y -= 2;
    glColor4f(0.6f, 0.66f, 0.76f, 1.0f);
    char foot[128];
    sprintf_s(foot, "  Up/Down move   Enter load   Esc cancel   [%d-%d/%d]",
              n ? g_swTop + 1 : 0, g_swTop + shown, n);
    GlText(x0 + 8, y, foot);
}

// The direct-connect panel: a single IP:port text line (green, with a caret) plus an
// optional red error line. Mirrors the track-search box styling.
static void DrawDirectConnect(int w, int h, int lh) {
    const bool hasErr = !g_dcError.empty();
    const int rows = hasErr ? 4 : 3;             // title + input [+ error] + footer
    const int bw = 420, bh = rows * lh + 8;
    const int x0 = 10, x1 = x0 + bw, y1 = h - 10, y0 = y1 - bh;
    glColor4f(0.04f, 0.05f, 0.08f, 0.90f);
    FillRect(x0, y0, x1, y1);

    int y = y1 - 17;
    glColor4f(0.47f, 0.78f, 1.0f, 1.0f);
    GlText(x0 + 8, y, "FrostMod - Direct Connect"); y -= lh;
    char inl[96]; sprintf_s(inl, "  IP:  %s_", g_dcInput.c_str());
    glColor4f(0.55f, 0.95f, 0.75f, 1.0f);        // green input line + caret
    GlText(x0 + 8, y, inl); y -= lh;
    if (hasErr) {
        char el[128]; sprintf_s(el, "  ! %s", g_dcError.c_str());
        glColor4f(0.95f, 0.55f, 0.55f, 1.0f);
        GlText(x0 + 8, y, el); y -= lh;
    }
    glColor4f(0.6f, 0.66f, 0.76f, 1.0f);
    GlText(x0 + 8, y, "  digits . :   Enter connect   Esc cancel");
}

// The model-swap panel: two-level scrolled list. Level 0 lists bikes; level 1 lists the
// chosen bike's variants with row 0 = the active one (green "(active)"). Switcher styling.
static void DrawCamGL(int w, int h, int lh) {
    (void)w;
    char lines[18][160];
    const int n = CamLines(lines, 18);
    const int bw = 560, bh = n * lh + 8;
    const int x0 = 10, x1 = x0 + bw, y1 = h - 10, y0 = y1 - bh;
    glColor4f(0.04f, 0.05f, 0.08f, 0.90f);
    FillRect(x0, y0, x1, y1);
    int y = y1 - 17;
    for (int i = 0; i < n; ++i) {
        if (i - 1 == g_camCursor) { glColor4f(0.47f, 0.78f, 1.0f, 0.18f); FillRect(x0 + 4, y - 3, x1 - 4, y + lh - 4); }
        if (i == 0) glColor4f(0.47f, 0.78f, 1.0f, 1.0f);
        else if (i == n - 1) glColor4f(0.6f, 0.66f, 0.76f, 1.0f);
        else glColor4f(0.90f, 0.94f, 1.0f, 1.0f);
        GlText(x0 + 8, y, lines[i]); y -= lh;
    }
}
static void DrawChangeGL(int w, int h, int lh) {
    char lines[16][160];
    const int n = ChangeLines(lines, 16);
    const int bw = 600, bh = n * lh + 8;
    const int x0 = 10, x1 = x0 + bw, y1 = h - 10, y0 = y1 - bh;
    glColor4f(0.04f, 0.05f, 0.08f, 0.90f);
    FillRect(x0, y0, x1, y1);
    int y = y1 - 17;
    for (int i = 0; i < n; ++i) {
        if (i == 0) glColor4f(0.47f, 0.78f, 1.0f, 1.0f);
        else if (i == n - 1) glColor4f(g_chError.empty() ? 0.6f : 1.0f, g_chError.empty() ? 0.66f : 0.62f,
                                        g_chError.empty() ? 0.76f : 0.45f, 1.0f);
        else glColor4f(0.90f, 0.94f, 1.0f, 1.0f);
        if (i - 1 == g_chCursor) { glColor4f(0.47f, 0.78f, 1.0f, 0.18f); FillRect(x0 + 4, y - 3, x1 - 4, y + lh - 4);
                                   glColor4f(0.90f, 0.94f, 1.0f, 1.0f); }
        GlText(x0 + 8, y, lines[i]); y -= lh;
    }
}

static void DrawModelSwap(int w, int h, int lh) {
    const bool lvl1 = (g_msLevel == 1);
    std::vector<std::string>& items = lvl1 ? g_msVars : g_msBikes;
    int& cursor = lvl1 ? g_msVarCursor : g_msBikeCursor;
    int& top    = lvl1 ? g_msVarTop    : g_msBikeTop;
    const int n = (int)items.size();
    if (cursor < top)                top = cursor;
    if (cursor >= top + kTrkVisible) top = cursor - kTrkVisible + 1;
    if (top < 0) top = 0;

    const int shown     = n < kTrkVisible ? n : kTrkVisible;
    const bool needHint = lvl1 && n <= 1;            // only the active variant => show "add .edf" hint
    const int listLines = n == 0 ? 1 : shown;
    const int rows = listLines + (needHint ? 4 : 3); // title + list [+ hint] + spacer + footer
    const int bw = 560, bh = rows * lh + 8;
    const int x0 = 10, x1 = x0 + bw, y1 = h - 10, y0 = y1 - bh;
    glColor4f(0.04f, 0.05f, 0.08f, 0.90f);
    FillRect(x0, y0, x1, y1);

    int y = y1 - 17;
    glColor4f(0.47f, 0.78f, 1.0f, 1.0f);
    char title[160];
    if (lvl1) sprintf_s(title, "Model Swap   %s   (%d)", g_msBike.c_str(), n);
    else      sprintf_s(title, "Model Swap   (%d bikes)", n);
    GlText(x0 + 8, y, title); y -= lh;

    if (n == 0) {
        glColor4f(0.80f, 0.62f, 0.62f, 1.0f);
        GlText(x0 + 8, y, "  (no bikes found under mods\\bikes)"); y -= lh;
    }
    for (int i = top; i < top + shown && i < n; ++i) {
        bool cur = (i == cursor);
        if (cur) { glColor4f(0.47f, 0.78f, 1.0f, 0.18f); FillRect(x0 + 4, y - 3, x1 - 4, y + lh - 4); }
        char row[220];
        if (lvl1) {
            bool active = (i == 0);                  // row 0 is the active variant
            sprintf_s(row, "%s %s%s", cur ? ">" : " ", items[i].c_str(), active ? "   (active)" : "");
            if (active) glColor4f(0.55f, 0.95f, 0.75f, 1.0f);
            else        glColor4f(0.90f, 0.94f, 1.0f, 1.0f);
        } else {
            sprintf_s(row, "%s %s", cur ? ">" : " ", items[i].c_str());
            glColor4f(0.90f, 0.94f, 1.0f, 1.0f);
        }
        GlText(x0 + 8, y, row); y -= lh;
    }
    if (needHint) {
        glColor4f(0.70f, 0.74f, 0.82f, 1.0f);
        GlText(x0 + 8, y, "  add a variant folder (model.edf + its .hrc/.cfg) under 'FrostMod Models'"); y -= lh;
    }

    y -= 2;
    glColor4f(0.6f, 0.66f, 0.76f, 1.0f);
    char foot[160];
    if (lvl1) sprintf_s(foot, "  Up/Down  Enter swap+reload  Esc back    [%d-%d/%d]",
                        n ? top + 1 : 0, top + shown, n);
    else      sprintf_s(foot, "  Up/Down  Enter choose bike  Esc close    [%d-%d/%d]",
                        n ? top + 1 : 0, top + shown, n);
    GlText(x0 + 8, y, foot);
}

// ---- radar + ESP, GL immediate-mode (used in injected/menu contexts) --------
static float ClampF(float v,float lo,float hi){ return v<lo?lo:(v>hi?hi:v); }

// ---------------------------------------------------------------------------
// server announcements
//
// A dedicated server cannot choose the colour of anything it says: the receiving client
// paints every server chat line from a constant of its own, and there is no field on the
// wire that changes it. So these do not travel as chat. FrostServer publishes them over the
// same small HTTP API it already serves the current map from, we fetch them, and we draw
// them ourselves - which is the only place the colour, the animation and the glyphs are
// ours to pick. A rider without FrostMod loses nothing: the server's ordinary chat line is
// untouched and still arrives.
//
// The model, the feed format and every animation curve live in servermsg.h so that
// tests/servermsg_test.cpp can drive them off Windows. What is here is the three things
// that need this process: where the server is, fetching, and the drawing.
//
// On traffic: we talk only to the server the player has joined, only while they are on it,
// and we stop asking after a few failures - a server with no FrostServer costs one probe.
// ---------------------------------------------------------------------------
static std::mutex        g_msgMutex;
static servermsg::Queue  g_msgQueue;

// The address the game is sending to, i.e. the server we are on. Latched in hkSendto, which
// already sees every outbound datagram; only where it went is read, never what was in it.
static std::atomic<uint32_t> g_msgServerIp{0};
// When the game last sent to it. EventDeinit reaches the PLUGIN copy of this dll, and the
// latch lives in the INJECTED one, so leaving a server is not an event we are told about -
// we notice it by the traffic stopping.
static std::atomic<uint64_t> g_msgServerSeenMs{0};
static constexpr uint64_t    kMsgStaleMs = 15000;
static std::atomic<bool>     g_msgQuit{false};
static HANDLE                g_msgThread = nullptr;

static constexpr int kMsgPollMs  = 5000;   // how often we ask
static constexpr int kMsgMaxFail = 3;      // then stop asking this server

static double MsgNowSec() { return (double)GetTickCount64() / 1000.0; }

static bool MsgFeedLive() {
    if (!g_msgOn.load()) return false;
    std::lock_guard<std::mutex> lk(g_msgMutex);
    return !g_msgQueue.Live().empty();
}

// A different server means a different sequence; keeping the old one would swallow the new
// server's first announcements.
static void MsgResetForNewServer() {
    std::lock_guard<std::mutex> lk(g_msgMutex);
    g_msgQueue.Reset();
}

// GET the feed from <ip>:<port>. "" on any failure, which the caller counts.
static std::string MsgHttpGet(uint32_t ipNet, int port, uint32_t since) {
    std::string out;
    const unsigned char* b = (const unsigned char*)&ipNet;
    wchar_t host[32], path[64];
    _snwprintf_s(host, _countof(host), _TRUNCATE, L"%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    _snwprintf_s(path, _countof(path), _TRUNCATE, L"/frostserver/messages?since=%u", (unsigned)since);

    // NO_PROXY: this is a direct address on the player's own route to the game server, and
    // a corporate proxy has no business in the middle of it.
    HINTERNET hSes = WinHttpOpen(L"FrostMod", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSes) return out;
    WinHttpSetTimeouts(hSes, 1500, 1500, 2500, 2500);   // never hold the poll thread long
    if (HINTERNET hCon = WinHttpConnect(hSes, host, (INTERNET_PORT)port, 0)) {
        if (HINTERNET hReq = WinHttpOpenRequest(hCon, L"GET", path, nullptr,
                WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0)) {
            if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                   WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hReq, nullptr)) {
                DWORD code = 0, sz = sizeof(code);
                WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
                if (code == 200) {
                    for (;;) {
                        DWORD avail = 0;
                        if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) break;
                        if (out.size() + avail > 64 * 1024) break;   // a feed is never this big
                        std::string chunk(avail, '\0');
                        DWORD got = 0;
                        if (!WinHttpReadData(hReq, &chunk[0], avail, &got) || got == 0) break;
                        out.append(chunk.data(), got);
                    }
                }
            }
            WinHttpCloseHandle(hReq);
        }
        WinHttpCloseHandle(hCon);
    }
    WinHttpCloseHandle(hSes);
    return out;
}

static DWORD WINAPI MsgFeedThread(LPVOID) {
    uint32_t lastIp = 0;
    int      fails  = 0;
    bool     logged = false;
    while (!g_msgQuit.load()) {
        // Sliced so Shutdown does not wait a whole poll interval for us.
        for (int slept = 0; slept < kMsgPollMs && !g_msgQuit.load(); slept += 250) Sleep(250);
        if (g_msgQuit.load()) break;

        // Nothing sent for a while means the player has left; drop the latch so an old
        // server is not polled from the main menu.
        const uint64_t seen = g_msgServerSeenMs.load(std::memory_order_relaxed);
        if (seen && GetTickCount64() - seen > kMsgStaleMs) {
            if (g_msgServerIp.exchange(0) != 0) Log("[servermsg] left the server.");
            g_msgServerSeenMs.store(0, std::memory_order_relaxed);
            MsgResetForNewServer();
        }

        const uint32_t ip = g_msgServerIp.load();
        if (!ip) { lastIp = 0; fails = 0; logged = false; continue; }   // not on a server
        if (ip != lastIp) {
            lastIp = ip; fails = 0; logged = false;
            MsgResetForNewServer();
        }
        if (!g_msgOn.load() || fails >= kMsgMaxFail) continue;

        uint32_t since;
        { std::lock_guard<std::mutex> lk(g_msgMutex); since = g_msgQueue.LastSeq(); }

        const std::string body = MsgHttpGet(ip, g_msgPort.load(), since);
        std::vector<servermsg::Message> msgs;
        uint32_t head = 0;
        if (body.empty() || !servermsg::ParseFeedJson(body, msgs, head)) {
            if (++fails >= kMsgMaxFail)
                Log("[servermsg] no FrostServer feed on this server - not asking again.");
            continue;
        }
        fails = 0;
        if (!logged) {
            logged = true;
            Log("[servermsg] feed found on this server (seq %u).", head);
        }
        if (msgs.empty()) continue;
        uint32_t droppedBefore = 0, droppedAfter = 0;
        {
            std::lock_guard<std::mutex> lk(g_msgMutex);
            droppedBefore = g_msgQueue.Dropped();
            g_msgQueue.Ingest(msgs, MsgNowSec());
            droppedAfter = g_msgQueue.Dropped();
        }
        if (droppedAfter != droppedBefore)
            Log("[servermsg] refused %u announcement(s) that claimed to be FrostMod or MXB App",
                droppedAfter - droppedBefore);
        Log("[servermsg] %zu new announcement(s), newest seq %u", msgs.size(), head);
    }
    return 0;
}

static void MsgFeedStart() {
    if (g_msgThread) return;
    g_msgThread = CreateThread(nullptr, 0, MsgFeedThread, nullptr, 0, nullptr);
    Log("[servermsg] poll thread %s", g_msgThread ? "started" : "could NOT start");
}

static void MsgFeedStop(bool canBlock) {
    g_msgQuit.store(true);
    if (g_msgThread && canBlock) {
        WaitForSingleObject(g_msgThread, 2000);
        CloseHandle(g_msgThread);
        g_msgThread = nullptr;
    }
}

// One icon, as filled cells of an 8x8 grid, in whatever colour is current.
static void DrawIconGL(int idx, float x, float y, float px) {
    size_t n = 0;
    const servermsg::Icon* all = servermsg::Icons(n);
    if (idx < 0 || (size_t)idx >= n) return;
    const float s = px / (float)servermsg::kIconSize;
    glBegin(GL_QUADS);
    for (int r = 0; r < servermsg::kIconSize; ++r) {
        const unsigned char bits = all[idx].rows[r];
        if (!bits) continue;
        for (int c = 0; c < servermsg::kIconSize; ++c) {
            if (!(bits & (0x80u >> c))) continue;
            // Row 0 is the top of the icon and y runs up the screen, so rows invert.
            const float cx = x + (float)c * s;
            const float cy = y + (float)(servermsg::kIconSize - 1 - r) * s;
            glVertex2f(cx, cy); glVertex2f(cx + s, cy);
            glVertex2f(cx + s, cy + s); glVertex2f(cx, cy + s);
        }
    }
    glEnd();
}

// The stack of live announcements, oldest at the top, newest nearest the chat - the order
// a conversation reads in. `pxPerDesign` converts the font's device-pixel advances into the
// design-pixel space everything else here is laid out in.
static void DrawMessagesGL(int w, int lh, float pxPerDesign) {
    if (!g_msgOn.load() || !g_fontBase) return;

    std::vector<servermsg::Message> lines;
    const double now = MsgNowSec();
    {
        std::lock_guard<std::mutex> lk(g_msgMutex);
        g_msgQueue.Expire(now);
        lines = g_msgQueue.Live();
    }
    if (lines.empty()) return;
    if (pxPerDesign <= 0.0f) pxPerDesign = 1.0f;

    const int   x0     = 14;
    const int   baseY  = g_msgAnchor.load();
    const float iconPx = (float)lh * 0.72f;
    const int   count  = (int)lines.size();

    for (int i = 0; i < count; ++i) {
        const servermsg::Message& m = lines[i];
        const int y = baseY + (count - 1 - i) * lh;

        const std::vector<servermsg::Span> spans = servermsg::Tokenise(m.text);
        const int cells = servermsg::CellCount(spans);
        const servermsg::Rgba lead = servermsg::ColorAt(m, 0, cells, now);
        if (lead.a <= 0.01f) continue;

        // Every line opens with the fixed "[server] " tag in its own colour, whatever the
        // server sent: the feed is plain HTTP from the joined server, so its text must never
        // read as FrostMod's own overlay. Lines that claim to be FrostMod or MXB App never get
        // this far (servermsg::ImpersonatesUs, applied in Queue::Ingest).
        const char*  tag    = servermsg::kServerTag;
        const size_t tagLen = std::strlen(tag);
        float tagWide = 0.0f;
        for (size_t k = 0; k < tagLen; ++k) tagWide += (float)g_charW[(unsigned char)tag[k]] / pxPerDesign;

        // A backing strip, so a pale colour still reads over a pale track.
        float wide = tagWide;
        for (const auto& sp : spans) {
            if (sp.icon) { wide += iconPx + 3.0f; continue; }
            for (unsigned char ch : sp.text) wide += (float)g_charW[ch] / pxPerDesign;
        }
        const float maxWide = (float)(w - x0 - 10);
        if (wide > maxWide) wide = maxWide;
        glColor4f(0.03f, 0.04f, 0.07f, 0.55f * lead.a);
        FillRect(x0 - 6, y - 4, x0 + (int)wide + 8, y + lh - 4);

        const uint32_t tagRgb = servermsg::kServerTagRgb;
        glColor4f(((tagRgb >> 16) & 0xFF) / 255.0f, ((tagRgb >> 8) & 0xFF) / 255.0f,
                  (tagRgb & 0xFF) / 255.0f, lead.a);
        glRasterPos2f((float)x0, (float)y);
        glListBase(g_fontBase);
        glCallLists((GLsizei)tagLen, GL_UNSIGNED_BYTE, tag);

        const bool perCell = (m.style == servermsg::Style::Rainbow);
        float x = (float)x0 + tagWide;
        int   cell = 0;
        for (const auto& sp : spans) {
            if (sp.icon) {
                const servermsg::Rgba c = servermsg::ColorAt(m, cell, cells, now);
                glColor4f(c.r, c.g, c.b, c.a);
                DrawIconGL(sp.iconIndex, x, (float)y + 1.0f, iconPx);
                x += iconPx + 3.0f;
                ++cell;
                continue;
            }
            if (!perCell) {
                // One colour for the whole run: let glCallLists walk it, which is what the
                // rest of the overlay does and costs one raster position instead of N.
                const servermsg::Rgba c = servermsg::ColorAt(m, cell, cells, now);
                glColor4f(c.r, c.g, c.b, c.a);
                glRasterPos2f(x, (float)y);
                glListBase(g_fontBase);
                glCallLists((GLsizei)sp.text.size(), GL_UNSIGNED_BYTE, sp.text.data());
                for (unsigned char ch : sp.text) x += (float)g_charW[ch] / pxPerDesign;
                cell += (int)sp.text.size();
                continue;
            }
            for (unsigned char ch : sp.text) {
                const servermsg::Rgba c = servermsg::ColorAt(m, cell, cells, now);
                glColor4f(c.r, c.g, c.b, c.a);
                glRasterPos2f(x, (float)y);
                glListBase(g_fontBase);
                glCallLists(1, GL_UNSIGNED_BYTE, &ch);
                x += (float)g_charW[ch] / pxPerDesign;
                ++cell;
            }
        }
    }
}

void DrawOverlay(HDC hdc) {
    // Clean view wins over everything, including an open panel: the point is a frame with
    // nothing of ours in it. Anything that opens a panel clears it first (see ClearClean).
    if (g_cleanView.load()) return;
    // The menu always draws (even if the corner hint was toggled off), so it's never
    // possible to hide the overlay and lose the way back to it.
    if (!g_overlayOn.load() && !g_menuOpen.load() && !g_reloadActive.load()
        && !g_trkOpen.load() && !g_swOpen.load() && !g_dcOpen.load() && !g_msOpen.load()
        && !g_chOpen.load() && !g_camOpen.load() && !MsgFeedLive()) return;

    // glGetIntegerv is a round trip to the driver's worker thread (the CPU waits for the frame's
    // queued GL): the viewport is asked on the first frame and every 32nd, not each one (v0.48.2).
    static GLint vp[4] = {0, 0, 0, 0};
    static unsigned vpAge = 0;
    if (vp[2] <= 0 || vp[3] <= 0 || (vpAge++ & 31) == 0) glGetIntegerv(GL_VIEWPORT, vp);
    const int pw = vp[2], ph = vp[3];
    if (pw <= 0 || ph <= 0) return;

    // Everything below is laid out in "design pixels"; the projection maps them onto the
    // real viewport, so every constant here scales without being touched. autoS keeps a
    // panel the same share of the screen at any resolution, and the user's overlay size
    // (F8 > 6) rides on top of it.
    const float autoS = ClampF(ph / 1080.0f, 1.0f, 3.0f);
    const float S     = autoS * UiUserScale();
    const int   w = (int)(pw / S), h = (int)(ph / S);
    EnsureFont(hdc, (int)(15.0f * S + 0.5f));

    static unsigned frame = 0; ++frame;              // advances every presented frame
    const bool reloading = g_reloadActive.load();
    const bool menu      = g_menuOpen.load() && !reloading;
    const bool trk       = g_trkOpen.load() && !reloading;
    const bool sw        = g_swOpen.load()  && !reloading;
    const bool dc        = g_dcOpen.load()  && !reloading;
    const bool ms        = g_msOpen.load()  && !reloading;
    const int  done = g_reloadDone.load(), total = g_game->reload_count;
    const float frac = (reloading && total) ? (float)done / (float)total : 0.0f;

    char line[128];
    if (reloading) {
        static const char spin[4] = {'|', '/', '-', '\\'};
        sprintf_s(line, "%c  Reloading mods...  %d%%", spin[(frame / 3) % 4],
                  total ? (done * 100 / total) : 0);
    } else if (GetTickCount64() < g_statusUntil.load()) {
        std::lock_guard<std::mutex> lk(g_statusMutex);
        strncpy_s(line, g_statusText, _TRUNCATE);
    } else {
        HintText(line, sizeof(line));
    }

    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glMatrixMode(GL_PROJECTION); glPushMatrix(); glLoadIdentity();
    glOrtho(0, w, 0, h, -1, 1);                  // origin bottom-left, design pixels
    glMatrixMode(GL_MODELVIEW);  glPushMatrix(); glLoadIdentity();
    glDisable(GL_DEPTH_TEST); glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);   glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    const int lh = 18;                           // line height
    if (g_camOpen.load() && !reloading) {
        DrawCamGL(w, h, lh);
    } else if (g_chOpen.load() && !reloading) {
        DrawChangeGL(w, h, lh);
    } else if (ms) {
        DrawModelSwap(w, h, lh);
    } else if (trk) {
        DrawTrackManager(w, h, lh);
    } else if (sw) {
        DrawSwitcher(w, h, lh);
    } else if (dc) {
        DrawDirectConnect(w, h, lh);
    } else if (menu) {
        // the menu itself: gimenu::Frame, from the swap hook
    } else if (g_overlayOn.load() || reloading || GetTickCount64() < g_statusUntil.load()) {
        // compact pill: hint / status, or the reload progress bar
        const int bw = 250, bh = reloading ? 38 : 24;
        const int x0 = 10, x1 = x0 + bw, y1 = h - 10, y0 = y1 - bh;
        glColor4f(0.0f, 0.0f, 0.0f, 0.45f);          // faded black
        FillRect(x0, y0, x1, y1);
        glColor4f(0.0f, 0.443f, 0.890f, 1.0f);       // mxbsecure blue #0071e3
        GlText(x0 + 8, y1 - 17, line);
        if (reloading) {                             // progress bar along the bottom
            const int bx0 = x0 + 8, bx1 = x1 - 8, by0 = y0 + 7, by1 = by0 + 6;
            glColor4f(1.0f, 1.0f, 1.0f, 0.25f); FillRect(bx0, by0, bx1, by1);
            glColor4f(0.0f, 0.443f, 0.890f, 0.95f);
            FillRect(bx0, by0, bx0 + (int)((bx1 - bx0) * frac), by1);
        }
    }

    // Announcements sit low on the left, just above where the game stacks its own chat,
    // so a styled line reads as part of the conversation rather than as a separate HUD.
    DrawMessagesGL(w, lh, w > 0 ? (float)pw / (float)w : 1.0f);


    glMatrixMode(GL_PROJECTION); glPopMatrix();
    glMatrixMode(GL_MODELVIEW);  glPopMatrix();
    glPopAttrib();
}

// ---------------------------------------------------------------------------
// Sanctioned overlay path: the PiBoSo Draw() callback (see the export below).
// On track/spectate/replay the game calls Draw() and renders the quads+strings
// we hand it - no GL, no SwapBuffers draw, resolution-independent. We mirror the
// same panels DrawOverlay() builds, but in the engine's normalized 0..1 space
// (top-left origin, ABGR colors). In menus - where Draw() is NOT called - and in
// injected mode, the GL DrawOverlay() path still runs; g_drawCalls lets the swap
// hook suppress the GL draw whenever Draw() is live, so there is never a double
// image. Input (Tick, via the swap hook) is unchanged and drives both paths.
// ---------------------------------------------------------------------------
std::atomic<uint64_t> g_drawCalls{0};   // ++ each Draw(); the swap hook watches it

// PiBoSo draw items (from mxb_example.c). The engine reads these AFTER Draw()
// returns, so the arrays handed back must persist - they are the static ones below.
struct SPluginQuad_t {
    float         m_aafPos[4][2];   // 4 corners, normalized 0..1, counter-clockwise
    int           m_iSprite;        // 1-based sprite; 0 = solid fill with m_ulColor
    unsigned long m_ulColor;        // ABGR
};
struct SPluginString_t {
    char          m_szString[100];
    float         m_afPos[2];       // normalized 0..1 (top-left origin)
    int           m_iFont;          // 1-based font index (1 = engine default)
    float         m_fSize;
    int           m_iJustify;       // 0 left, 1 center, 2 right
    unsigned long m_ulColor;        // ABGR
};

// Sized with headroom for the radar disc + blips and per-rider outline boxes on
// top of a panel; DQuad/DText bounds-check against these so overflow just drops.
static SPluginQuad_t   g_drawQuads[128];
static SPluginString_t g_drawStrs[128];
static int             g_nDrawQuads = 0, g_nDrawStrs = 0;

// our glColor4f palette -> ABGR (so both renderers share exactly one set of colors)
static unsigned long ToABGR(float r, float g, float b, float a) {
    auto c = [](float v) { int i = (int)(v * 255.0f + 0.5f); return (unsigned long)(i < 0 ? 0 : i > 255 ? 255 : i); };
    return (c(a) << 24) | (c(b) << 16) | (c(g) << 8) | c(r);
}

// The whole layout is emitted through DQuad/DText, so one multiplier scales it without
// touching a single constant below. It is the user's overlay size for the panels, and 1
// for the radar/outline HUD, which is placed against the screen rather than the panel.
static float g_dScale = 1.0f;

static void DQuad(float x0, float y0, float x1, float y1, unsigned long abgr) {
    if (g_nDrawQuads >= (int)(sizeof(g_drawQuads) / sizeof(g_drawQuads[0]))) return;
    x0 *= g_dScale; y0 *= g_dScale; x1 *= g_dScale; y1 *= g_dScale;
    SPluginQuad_t& q = g_drawQuads[g_nDrawQuads++];
    q.m_aafPos[0][0] = x0; q.m_aafPos[0][1] = y0;   // top-left
    q.m_aafPos[1][0] = x0; q.m_aafPos[1][1] = y1;   // bottom-left
    q.m_aafPos[2][0] = x1; q.m_aafPos[2][1] = y1;   // bottom-right
    q.m_aafPos[3][0] = x1; q.m_aafPos[3][1] = y0;   // top-right
    q.m_iSprite = 0;
    q.m_ulColor = abgr;
}


static void DText(float x, float y, const char* s, unsigned long abgr, float size, int justify = 0) {
    if (g_nDrawStrs >= (int)(sizeof(g_drawStrs) / sizeof(g_drawStrs[0])) || !s || !*s) return;
    SPluginString_t& t = g_drawStrs[g_nDrawStrs++];
    strncpy_s(t.m_szString, s, _TRUNCATE);
    t.m_afPos[0] = x * g_dScale; t.m_afPos[1] = y * g_dScale;
    t.m_iFont = 1; t.m_fSize = size * g_dScale; t.m_iJustify = justify; t.m_ulColor = abgr;
}

// Fill g_drawQuads/g_drawStrs from the same overlay state DrawOverlay() reads.
// Normalized-coord mirror of DrawOverlay: quads are backgrounds/highlights/bars
// (no font needed), strings are labels (font index 1). Panel widths are fractions
// tuned to match the GL layout's proportions - adjust here if text overflows.
// Pip riding along (src/petride.h), on track only. Drawn first so an open panel covers it.
static void BuildPetDrawList() {
    static petride::Mood mood;
    static uint64_t lastMs = 0;
    const int corner = g_petCorner.load();
    if (corner == 0 && g_petMove.load() && g_drawState.load() == 0 && g_abi == &kAbiMxb) {   // moving, at "off"
        DQuad(0.18f, 0.52f, 0.82f, 0.56f, ToABGR(0.0f, 0.0f, 0.0f, 0.55f));   // mid-screen: no spot is there
        DText(0.5f, 0.528f, "Pip: off   P next spot   F8 keep (hidden)   Backspace cancel", ToABGR(1.0f, 1.0f, 1.0f, 0.95f), 0.022f, 1);
    }
    if (PipOnBike() && !g_petMove.load()) {        // on the bike (PIP3D): just its name
        if (g_drawState.load() == 0 && g_abi == &kAbiMxb && g_petLook.show_name && g_petLook.name[0] &&
            g_pet3dNameOk.load()) {
            const float nx = g_pet3dNameX.load(), ny = g_pet3dNameY.load();
            DText(nx + 0.0012f, ny + 0.0018f, g_petLook.name, ToABGR(0.0f, 0.0f, 0.0f, 0.6f), petride::kNameSize, 1);
            DText(nx, ny, g_petLook.name, ToABGR(1.0f, 1.0f, 1.0f, 0.95f), petride::kNameSize, 1);
        }
        lastMs = 0;
        return;
    }
    if (corner == 0 || g_drawState.load() != 0 || g_abi != &kAbiMxb) { lastMs = 0; return; }
    const uint64_t now = GetTickCount64();
    const float dt = lastMs ? (float)(now - lastMs) / 1000.0f : 0.0f;
    lastMs = now;
    petride::Sample s;
    { std::lock_guard<std::mutex> lk(g_petMutex); s = g_petSample; }
    mood.step(s, RidingNow(), dt);
    static std::vector<petride::Quad> quads;
    quads.clear();
    const float aspect = g_screenAspect.load();
    petride::Build(quads, (petride::Corner)corner, aspect, mood, g_petLook);
    for (const petride::Quad& q : quads)
        DQuad(q.x0, q.y0, q.x1, q.y1,
              ToABGR(((q.rgb >> 16) & 0xff) / 255.0f, ((q.rgb >> 8) & 0xff) / 255.0f,
                     (q.rgb & 0xff) / 255.0f, q.alpha));
    if (mood.face == petride::SLEEP) {
        float x, y; petride::ZPos((petride::Corner)corner, aspect, &x, &y, g_petLook);
        DText(x, y, "z z", ToABGR(0.85f, 0.88f, 0.95f, 0.9f), 0.022f);
    }
    if (g_petMove.load()) {
        char hint[160];
        char mk[48]; MenuKeyName(mk, sizeof(mk));
        sprintf_s(hint, "Pip: %s   arrows move (Shift faster)   P next spot   %s keep   Backspace cancel",
                  petride::SpotName((petride::Corner)corner, g_petLook), mk);
        DQuad(0.18f, 0.52f, 0.82f, 0.56f, ToABGR(0.0f, 0.0f, 0.0f, 0.55f));   // mid-screen: no spot is there
        DText(0.5f, 0.528f, hint, ToABGR(1.0f, 1.0f, 1.0f, 0.95f), 0.022f, 1);
        const petride::Box b = petride::Place((petride::Corner)corner, aspect, g_petLook);
        const float t = 0.002f, lift = b.h * petride::kHatRows / petride::kH;   // a frame round Pip
        const unsigned long fc = ToABGR(1.0f, 0.85f, 0.2f, 0.9f);
        DQuad(b.x0 - t * 3, b.y0 - lift - t * 3, b.x0 + b.w + t * 3, b.y0 - lift - t, fc);
        DQuad(b.x0 - t * 3, b.y0 + b.h + t, b.x0 + b.w + t * 3, b.y0 + b.h + t * 3, fc);
        DQuad(b.x0 - t * 3, b.y0 - lift - t * 3, b.x0 - t, b.y0 + b.h + t * 3, fc);
        DQuad(b.x0 + b.w + t, b.y0 - lift - t * 3, b.x0 + b.w + t * 3, b.y0 + b.h + t * 3, fc);
    }
    float nx, ny;
    if (petride::NamePos((petride::Corner)corner, aspect, g_petLook, &nx, &ny)) {
        DText(nx + 0.0012f, ny + 0.0018f, g_petLook.name, ToABGR(0.0f, 0.0f, 0.0f, 0.6f), petride::kNameSize, 1);  // shadow
        DText(nx, ny, g_petLook.name, ToABGR(1.0f, 1.0f, 1.0f, 0.95f), petride::kNameSize, 1);
    }
}

// While riding the panel stays shut: nothing of it draws, and what was open closes, so a
// digit pressed on the bike can never run a menu row. Esc (the pause screen) brings it back.
// Pip's move mode ends: kept (saved for the next start too) or put back where it was.
static void KeepPetMove() {
    if (!g_petMove.exchange(false)) return;
    SaveOverlaySettings(true);
    const petride::Corner c = (petride::Corner)g_petCorner.load();
    char msg[96]; sprintf_s(msg, "Pip: %s", petride::SpotName(c, g_petLook));
    SetStatus(msg, 2000);
    Log("[pet] kept: %s (pet=%d x=%.4f y=%.4f)", petride::SpotName(c, g_petLook), (int)c, g_petLook.x, g_petLook.y);
}
static void CancelPetMove() {
    if (!g_petMove.exchange(false)) return;
    g_petCorner.store(g_petMoveFromCorner);
    g_petLook.x = g_petMoveFromX; g_petLook.y = g_petMoveFromY;
    Log("[pet] move cancelled");
}
// The floating screen's move mode ends the same ways.
static void KeepScrMove() {
    if (!g_scrMove.exchange(false)) return;
    SaveOverlaySettings();
    const floatscreen::Place& p = floatscreen::Active(g_scr);
    SetStatus(g_scr.on ? "video screen: kept" : "video screen: off", 2000);
    Log("[screen] kept: %s, %.3f right %.3f up %.3f ahead, pitch %.0f yaw %.0f, %.2f m wide", g_scr.on ? "on" : "off",
        p.right, p.up, p.ahead, p.pitch, p.yaw, p.width);
}
static void CancelScrMove() {
    if (!g_scrMove.exchange(false)) return;
    g_scr = g_scrMoveFrom; g_scrOn.store(g_scr.on);
    Log("[screen] move cancelled");
}

static void ClosePanelsForRiding() {
    if (g_menuOpen.exchange(false)) Log("[overlay] riding - menu closed (it opens from the pause screen)");
    g_menuKeyCapture.store(false);
    KeepPetMove();                                   // riding again (Esc): the spot is kept
    KeepScrMove();
    if (g_chOpen.load()) CloseChange();
    if (g_camOpen.load()) CloseCam();
    if (g_msOpen.load()) CloseModelSwap();
    if (g_trkOpen.load()) CloseTrackManager();
    if (g_swOpen.load()) CloseSwitcher();
    if (g_dcOpen.load()) CloseDirectConnect();
}

static void BuildOverlayDrawLists() {
    g_nDrawQuads = 0; g_nDrawStrs = 0; g_dScale = 1.0f;
    if (g_cleanView.load()) return;      // hand the engine nothing at all
    BuildPetDrawList();
    if (RidingNow()) return;             // the panel is for the pause screen only
    if (g_scrMove.load()) {
        char hint[256], mk[48]; MenuKeyName(mk, sizeof(mk));
        sprintf_s(hint, "Video screen %s, %s: %s   arrows, PgUp/PgDn move (Shift faster)   T/G tilt   Y/H turn   +/- size   "
                  "Q next spot   A view/bike   O on/off   %s keep   Backspace cancel", g_scr.on ? "on" : "off",
                  g_scr.bike ? "on the bike" : "in the view", floatscreen::SpotName(g_scrSpot, !g_scr.bike), mk);
        DQuad(0.05f, 0.52f, 0.95f, 0.56f, ToABGR(0.0f, 0.0f, 0.0f, 0.55f));
        DText(0.5f, 0.528f, hint, ToABGR(1.0f, 1.0f, 1.0f, 0.95f), 0.018f, 1);
    }
    if (!g_overlayOn.load() && !g_menuOpen.load() && !g_reloadActive.load()
        && !g_trkOpen.load() && !g_swOpen.load() && !g_dcOpen.load() && !g_msOpen.load()
        && !g_chOpen.load() && !g_camOpen.load()) return;

    // HUD overlays draw first (independent of the modal panel chain below), so the
    // panels' quads sit on top of them and both share the 64-quad budget.
    g_dScale = UiUserScale();                 // from here on: the panels

    const bool reloading = g_reloadActive.load();
    const bool menu = g_menuOpen.load() && !reloading;
    const bool trk  = g_trkOpen.load()  && !reloading;
    const bool sw   = g_swOpen.load()   && !reloading;
    const bool dc   = g_dcOpen.load()   && !reloading;
    const bool ms   = g_msOpen.load()   && !reloading;
    const int  done = g_reloadDone.load(), total = g_game->reload_count;
    const float frac = (reloading && total) ? (float)done / (float)total : 0.0f;

    const float MX = 0.010f, MY = 0.014f;   // top-left anchor
    const float LH = 0.028f, FS = 0.021f;   // line height, font size (normalized)
    const float PADX = 0.006f;

    const unsigned long cPanel = ToABGR(0.04f, 0.05f, 0.08f, 0.90f);
    const unsigned long cBlue  = ToABGR(0.47f, 0.78f, 1.0f, 1.0f);
    const unsigned long cWhite = ToABGR(0.90f, 0.94f, 1.0f, 1.0f);
    const unsigned long cGray  = ToABGR(0.60f, 0.66f, 0.76f, 1.0f);
    const unsigned long cAmber = ToABGR(1.0f,  0.85f, 0.45f, 1.0f);
    const unsigned long cHi    = ToABGR(0.47f, 0.78f, 1.0f, 0.18f);

    if (g_camOpen.load() && !reloading) {
        char lines[18][160];
        const int n = CamLines(lines, 18);
        const float w = 0.44f, h = n * LH + 0.010f;
        DQuad(MX, MY, MX + w, MY + h, cPanel);
        float y = MY + 0.006f;
        for (int i = 0; i < n; ++i) {
            if (i - 1 == g_camCursor) DQuad(MX + 0.003f, y - 0.002f, MX + w - 0.003f, y + LH - 0.004f, cHi);
            DText(MX + PADX, y, lines[i], i == 0 ? cBlue : i == n - 1 ? cGray : cWhite, FS);
            y += LH;
        }
        return;
    }
    if (g_chOpen.load() && !reloading) {
        char lines[16][160];
        const int n = ChangeLines(lines, 16);
        const float w = 0.46f, h = n * LH + 0.010f;
        DQuad(MX, MY, MX + w, MY + h, cPanel);
        float y = MY + 0.006f;
        for (int i = 0; i < n; ++i) {
            if (i - 1 == g_chCursor) DQuad(MX + 0.003f, y - 0.002f, MX + w - 0.003f, y + LH - 0.004f, cHi);
            const unsigned long c = i == 0 ? cBlue : i == n - 1 ? (g_chError.empty() ? cGray : cAmber) : cWhite;
            DText(MX + PADX, y, lines[i], c, FS);
            y += LH;
        }
        return;
    }
    if (ms) {
        const bool lvl1 = (g_msLevel == 1);
        std::vector<std::string>& items = lvl1 ? g_msVars : g_msBikes;
        int& cursor = lvl1 ? g_msVarCursor : g_msBikeCursor;
        int& top    = lvl1 ? g_msVarTop    : g_msBikeTop;
        const int n = (int)items.size();
        if (cursor < top)                top = cursor;
        if (cursor >= top + kTrkVisible) top = cursor - kTrkVisible + 1;
        if (top < 0) top = 0;
        const int  shown     = n < kTrkVisible ? n : kTrkVisible;
        const bool needHint  = lvl1 && n <= 1;
        const int  listLines = n == 0 ? 1 : shown;
        const int  rows      = listLines + (needHint ? 4 : 3);
        const float w = 0.44f, h = rows * LH + 0.010f;
        DQuad(MX, MY, MX + w, MY + h, cPanel);
        float y = MY + 0.006f;
        char title[160];
        if (lvl1) sprintf_s(title, "Model Swap   %s   (%d)", g_msBike.c_str(), n);
        else      sprintf_s(title, "Model Swap   (%d bikes)", n);
        DText(MX + PADX, y, title, cBlue, FS); y += LH;
        if (n == 0) {
            DText(MX + PADX, y, "  (no bikes found under mods\\bikes)", ToABGR(0.80f, 0.62f, 0.62f, 1.0f), FS);
            y += LH;
        }
        for (int i = top; i < top + shown && i < n; ++i) {
            bool cur = (i == cursor);
            if (cur) DQuad(MX + 0.003f, y - 0.002f, MX + w - 0.003f, y + LH - 0.004f, cHi);
            char row[220];
            if (lvl1) {
                bool active = (i == 0);
                sprintf_s(row, "%s %s%s", cur ? ">" : " ", items[i].c_str(), active ? "   (active)" : "");
                DText(MX + PADX, y, row, active ? ToABGR(0.55f, 0.95f, 0.75f, 1.0f) : cWhite, FS);
            } else {
                sprintf_s(row, "%s %s", cur ? ">" : " ", items[i].c_str());
                DText(MX + PADX, y, row, cWhite, FS);
            }
            y += LH;
        }
        if (needHint) {
            DText(MX + PADX, y, "  add a variant folder (model.edf + .hrc/.cfg) under 'FrostMod Models'",
                  ToABGR(0.70f, 0.74f, 0.82f, 1.0f), FS);
            y += LH;
        }
        y += 0.004f;
        char foot[160];
        if (lvl1) sprintf_s(foot, "  Up/Down  Enter swap+reload  Esc back   [%d-%d/%d]",
                            n ? top + 1 : 0, top + shown, n);
        else      sprintf_s(foot, "  Up/Down  Enter choose bike  Esc close   [%d-%d/%d]",
                            n ? top + 1 : 0, top + shown, n);
        DText(MX + PADX, y, foot, cGray, FS);
    } else if (trk) {
        const int total_t = (int)g_trk.size();
        const int vn      = (int)g_trkView.size();
        if (g_trkCursor < g_trkTop)                g_trkTop = g_trkCursor;
        if (g_trkCursor >= g_trkTop + kTrkVisible) g_trkTop = g_trkCursor - kTrkVisible + 1;
        if (g_trkTop < 0) g_trkTop = 0;
        const int  shown     = vn < kTrkVisible ? vn : kTrkVisible;
        const bool hasFind   = g_trkSearch || !g_trkQuery.empty();
        const int  listLines = vn == 0 ? 1 : shown;
        const int  rows      = listLines + (hasFind ? 4 : 3);
        const float w = 0.46f, h = rows * LH + 0.010f;
        DQuad(MX, MY, MX + w, MY + h, cPanel);
        int pending = 0; for (auto& e : g_trk) if (e.staged != e.active) ++pending;
        float y = MY + 0.006f;
        char title[112];
        sprintf_s(title, "FrostMod - Track Manager   (%d/%d shown, %d staged)", vn, total_t, pending);
        DText(MX + PADX, y, title, cBlue, FS); y += LH;
        if (hasFind) {
            char sline[160]; sprintf_s(sline, "  Search: %s%s", g_trkQuery.c_str(), g_trkSearch ? "_" : "");
            DText(MX + PADX, y, sline, g_trkSearch ? ToABGR(0.55f, 0.95f, 0.75f, 1.0f)
                                                   : ToABGR(0.70f, 0.78f, 0.90f, 1.0f), FS);
            y += LH;
        }
        if (vn == 0) {
            DText(MX + PADX, y, g_trkQuery.empty() ? "  (no tracks found)" : "  (no matches)",
                  ToABGR(0.80f, 0.62f, 0.62f, 1.0f), FS);
            y += LH;
        }
        for (int vi = g_trkTop; vi < g_trkTop + shown && vi < vn; ++vi) {
            const TrackEntry& e = g_trk[g_trkView[vi]];
            bool cur = (vi == g_trkCursor);
            if (cur) DQuad(MX + 0.003f, y - 0.002f, MX + w - 0.003f, y + LH - 0.004f, cHi);
            char row[160];
            sprintf_s(row, "%s [%c] %s%s", cur ? ">" : " ", e.staged ? 'x' : ' ',
                      e.rel.c_str(), (e.staged != e.active) ? "  *" : "");
            DText(MX + PADX, y, row, (e.staged != e.active) ? cAmber : cWhite, FS); y += LH;
        }
        y += 0.004f;
        char foot[160];
        if (g_trkSearch)
            sprintf_s(foot, "  type to filter   Backspace del   Enter done   Esc clear   [%d matches]", vn);
        else
            sprintf_s(foot, "  Up/Down  Space toggle  A all  F find  Enter apply  Esc close   [%d-%d/%d]",
                      vn ? g_trkTop + 1 : 0, g_trkTop + shown, vn);
        DText(MX + PADX, y, foot, cGray, FS);
    } else if (sw) {
        const int n = (int)g_swNames.size();
        if (g_swCursor < g_swTop)                g_swTop = g_swCursor;
        if (g_swCursor >= g_swTop + kTrkVisible) g_swTop = g_swCursor - kTrkVisible + 1;
        if (g_swTop < 0) g_swTop = 0;
        const int shown = n < kTrkVisible ? n : kTrkVisible;
        const int rows  = shown + 3;
        const float w = 0.36f, h = rows * LH + 0.010f;
        DQuad(MX, MY, MX + w, MY + h, cPanel);
        float y = MY + 0.006f;
        char title[96]; sprintf_s(title, "FrostMod - Switch Track (localhost)   (%d tracks)", n);
        DText(MX + PADX, y, title, cBlue, FS); y += LH;
        for (int i = g_swTop; i < g_swTop + shown && i < n; ++i) {
            bool cur = (i == g_swCursor);
            if (cur) DQuad(MX + 0.003f, y - 0.002f, MX + w - 0.003f, y + LH - 0.004f, cHi);
            char row[160]; sprintf_s(row, "%s %s", cur ? ">" : " ", g_swNames[i].c_str());
            DText(MX + PADX, y, row, cWhite, FS); y += LH;
        }
        y += 0.004f;
        char foot[128];
        sprintf_s(foot, "  Up/Down move   Enter load   Esc cancel   [%d-%d/%d]",
                  n ? g_swTop + 1 : 0, g_swTop + shown, n);
        DText(MX + PADX, y, foot, cGray, FS);
    } else if (dc) {
        const bool hasErr = !g_dcError.empty();
        const int rows = hasErr ? 4 : 3;
        const float w = 0.32f, h = rows * LH + 0.010f;
        DQuad(MX, MY, MX + w, MY + h, cPanel);
        float y = MY + 0.006f;
        DText(MX + PADX, y, "FrostMod - Direct Connect", cBlue, FS); y += LH;
        char inl[96]; sprintf_s(inl, "  IP:  %s_", g_dcInput.c_str());
        DText(MX + PADX, y, inl, ToABGR(0.55f, 0.95f, 0.75f, 1.0f), FS); y += LH;
        if (hasErr) {
            char el[128]; sprintf_s(el, "  ! %s", g_dcError.c_str());
            DText(MX + PADX, y, el, ToABGR(0.95f, 0.55f, 0.55f, 1.0f), FS); y += LH;
        }
        DText(MX + PADX, y, "  digits . :   Enter connect   Esc cancel", cGray, FS);
    } else if (menu) {
        // the menu itself: gimenu::Frame, from the swap hook
    } else if (g_overlayOn.load() || reloading || GetTickCount64() < g_statusUntil.load()) {
        char line[128];
        if (reloading) {
            static const char spin[4] = {'|', '/', '-', '\\'};
            unsigned f = (unsigned)g_drawCalls.load();
            sprintf_s(line, "%c  Reloading mods...  %d%%", spin[(f / 3) % 4], total ? (done * 100 / total) : 0);
        } else if (GetTickCount64() < g_statusUntil.load()) {
            std::lock_guard<std::mutex> lk(g_statusMutex);
            strncpy_s(line, g_statusText, _TRUNCATE);
        } else {
            HintText(line, sizeof(line));
        }
        const float w = 0.20f, h = reloading ? 0.060f : 0.034f;
        DQuad(MX, MY, MX + w, MY + h, ToABGR(0.0f, 0.0f, 0.0f, 0.45f));   // faded black
        DText(MX + PADX, MY + 0.006f, line, cBlue, FS);   // light blue: #0071e3 was unreadable on the dark pill
        if (reloading) {
            const float bx0 = MX + PADX, bx1 = MX + w - PADX, by0 = MY + h - 0.014f, by1 = by0 + 0.008f;
            DQuad(bx0, by0, bx1, by1, ToABGR(1.0f, 1.0f, 1.0f, 0.25f));
            DQuad(bx0, by0, bx0 + (bx1 - bx0) * frac, by1, ToABGR(0.0f, 0.443f, 0.890f, 0.95f));
        }
    }
}

// ---------------------------------------------------------------------------
// MASTER CAPTURE  (opt-in: frostmod.exe --capture-master)
//
// Reverse-engineer the master protocol before building the mimic master server.
// We hook the ws2_32 EXPORTS (standard, stable signatures - offset-drift-proof,
// unlike the game's internal net wrappers, and no signature to author) and log
// ONLY the datagrams to/from the master: UDP 54200, or the IP master.mx-bikes.com
// resolved to. Read-only - every packet passes through untouched.
//
// Works even while the real master is DOWN: the client still SENDs GETLIST (~3s
// cadence) and a local `mxbikes.exe --dedicated` still SENDs REGISTER - both are
// captured on the outbound side regardless of any reply. The HOSTED reply format
// is captured later against our own daemon during bring-up.
//
// If the game uses WSASendTo/WSARecvFrom instead of classic sendto/recvfrom, the
// [cap] getaddrinfo line still fires (the host resolves) but no [cap] SEND/RECV
// will - that's the signal to add the WSA variants.
// ---------------------------------------------------------------------------
static const uint16_t kMasterPort = 54200;   // 0xD3B8 - the master server-list port
std::atomic<uint32_t> g_capMasterIp{0};       // master IPv4 as stored in sockaddr (net order); 0 = unknown
std::atomic<int>      g_capLeft{300};          // cap total [cap] dumps so the log can't run away

using sendto_t      = int (WSAAPI*)(SOCKET, const char*, int, int, const sockaddr*, int);
using recvfrom_t    = int (WSAAPI*)(SOCKET, char*, int, int, sockaddr*, int*);
using getaddrinfo_t = int (WSAAPI*)(const char*, const char*, const addrinfo*, addrinfo**);
static sendto_t      g_origSendto      = nullptr;
static recvfrom_t    g_origRecvfrom    = nullptr;
static getaddrinfo_t g_origGetaddrinfo = nullptr;

// The IPv4 address and host-order port of a sockaddr, parsed by hand so we need no ws2_32 calls:
//   +0 family(u16 host order)  +2 port(u16 big-endian)  +4 addr (AF_INET, net order)
// The game's socket is dual-stack: it sends to an IPv4 server as AF_INET6 ::ffff:a.b.c.d (addr at +20).
static bool SockV4(const void* sa, uint32_t* ip, uint16_t* port) {
    if (!sa) return false;
    const unsigned char* p = (const unsigned char*)sa;
    static const unsigned char kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    const uint16_t family = (uint16_t)(p[0] | (p[1] << 8));
    if (family == AF_INET) memcpy(ip, p + 4, 4);
    else if (family == AF_INET6 && memcmp(p + 8, kMapped, 12) == 0) memcpy(ip, p + 20, 4);
    else return false;
    *port = (uint16_t)((p[2] << 8) | p[3]);
    return true;
}

static bool CapIsMaster(const void* sa) {
    uint32_t ip; uint16_t port;
    if (!SockV4(sa, &ip, &port)) return false;
    if (port == kMasterPort) return true;
    uint32_t m = g_capMasterIp.load();
    return m && ip == m;
}

static void CapLog(const char* dir, const void* sa, const char* buf, int len) {
    if (g_capLeft.load() <= 0) return;
    g_capLeft.fetch_sub(1);
    uint32_t ip; uint16_t port;
    if (!SockV4(sa, &ip, &port)) return;
    const unsigned char* a = (const unsigned char*)&ip;
    Log("[cap] %s %u.%u.%u.%u:%u  len=%d", dir, a[0], a[1], a[2], a[3], port, len);
    int n = len; if (n < 0) n = 0; if (n > 512) n = 512;   // clamp the dump
    if (n) { LogHexTag("[cap.hex]", buf, (size_t)n); LogPrintableRuns("[cap.str]", buf, (size_t)n); }
}

// Where the game is sending, which is the server the player joined. Only the destination
// address is read - never the datagram - and only to know who to ask for announcements.
static void MsgLatchServer(const sockaddr* to) {
    uint32_t ip; uint16_t port;
    if (!SockV4(to, &ip, &port) || !ip) return;
    if (CapIsMaster(to)) return;                 // the master server, not a game server
    const unsigned char* p = (const unsigned char*)&ip;
    g_msgServerSeenMs.store(GetTickCount64(), std::memory_order_relaxed);
    if (g_msgServerIp.exchange(ip) != ip)
        Log("[servermsg] on %u.%u.%u.%u - will ask it for announcements",
            p[0], p[1], p[2], p[3]);
}

int WSAAPI hkSendto(SOCKET s, const char* buf, int len, int flags, const sockaddr* to, int tolen) {
    MsgLatchServer(to);
    if (CapIsMaster(to)) CapLog("SEND", to, buf, len);
    return g_origSendto(s, buf, len, flags, to, tolen);
}
int WSAAPI hkRecvfrom(SOCKET s, char* buf, int len, int flags, sockaddr* from, int* fromlen) {
    int r = g_origRecvfrom(s, buf, len, flags, from, fromlen);
    if (r > 0 && CapIsMaster(from)) CapLog("RECV", from, buf, r);
    return r;
}
int WSAAPI hkGetaddrinfo(const char* node, const char* service, const addrinfo* hints, addrinfo** res) {
    int r = g_origGetaddrinfo(node, service, hints, res);
    auto containsCI = [](const char* hay, const char* nee) {
        if (!hay) return false;
        auto lc = [](char c) { return (c >= 'A' && c <= 'Z') ? char(c + 32) : c; };
        for (const char* h = hay; *h; ++h) {
            const char* a = h; const char* b = nee;
            while (*a && *b && lc(*a) == lc(*b)) { ++a; ++b; }
            if (!*b) return true;
        }
        return false;
    };
    if (node && containsCI(node, "mx-bikes")) {
        Log("[cap] getaddrinfo node='%s' service='%s' rc=%d", node, service ? service : "(null)", r);
        if (r == 0 && res) {
            for (addrinfo* ai = *res; ai; ai = ai->ai_next) {
                uint32_t ip; uint16_t port;
                if (SockV4(ai->ai_addr, &ip, &port)) {
                    const unsigned char* p = (const unsigned char*)&ip;
                    Log("[cap]   resolved -> %u.%u.%u.%u", p[0], p[1], p[2], p[3]);
                    uint32_t expected = 0;
                    g_capMasterIp.compare_exchange_strong(expected, ip);   // latch the first
                }
            }
        }
    }
    return r;
}

// ---------------------------------------------------------------------------
// SwapBuffers hooks - our per-frame tick on the render thread
// ---------------------------------------------------------------------------
using SwapBuffers_t    = BOOL(WINAPI*)(HDC);
using wglSwapBuffers_t = BOOL(WINAPI*)(HDC);
SwapBuffers_t    g_origSwapBuffers    = nullptr;
wglSwapBuffers_t g_origWglSwapBuffers = nullptr;

// Cross-process triggers from frostmod.exe (named auto-reset events, consumed on
// the render thread). "Local\..." scopes them to the logon session. Created in Init.
HANDLE g_reloadEvent = nullptr;   // R in the console -> reload
HANDLE g_dumpEvent   = nullptr;   // D in the console -> dump the server-list blob now
// MXB App -> FrostMod command channel (payload in %TEMP%\frostmod_cmd.json). Kept
// separate from the reload event so a command can never be mistaken for a rescan.
HANDLE g_cmdEvent    = nullptr;

void DumpServerListBlob(bool force);   // fwd (defined near hkMpMsg)
void HandleFrostModCommand();          // fwd (defined with the bike-apply code below)
void PollCommandFiles();               // fwd (same block: the event-less arrival path)
void SeedCommandFiles();               // fwd (same block: what to ignore at load)
// g_origMpMsg (defined above) is non-null once --dump-serverlist hooked the handler

// Run a FrostMod menu action by its digit key. Add a case + a kMenu[] row to expose
// a new feature - no new global F-key needed. Most actions close the menu after.
void RebuildRiders();   // fwd (RIDER REBUILD, with the live paints)
void GfxWatchToggle();  // fwd (LIVE BIKE GFX.CFG)
void GfxWatchTick();    // fwd (same place)
void ArrivedGearTick(); // fwd (same place)
void OpenChange(); void CloseChange(); void HandleChangeKeys(); void PollChange();   // fwd (CHANGE)
extern std::atomic<bool> g_chOpen;
void SuMenuToggle();    // fwd (SHADERS)
void MenuAction(int d) {   // d = the row's action, not its key
    switch (d) {
    case 1: RequestReload();    g_menuOpen.store(false); break;   // reload mods (shows the bar)
    case 11: RequestPaintRefresh(); g_menuOpen.store(false); break; // the six paint lists only
    case 12: RequestGearRefresh();  g_menuOpen.store(false); break; // gear models + paint lists
    case 13: RequestTrackRefresh(); g_menuOpen.store(false); break; // the track list only
    case 14: RequestBikeRefresh();  g_menuOpen.store(false); break; // bikes, series, bike paints
    case 2: { bool on = !g_overlayOn.load(); g_overlayOn.store(on);
              Log("[overlay] hint %s", on ? "shown" : "hidden"); g_menuOpen.store(false); } break;
    case 3: g_menuOpen.store(false); OpenModelSwap();    break;   // swap a bike's model.edf (list UI)
    case 6: UiCycleScale(); SaveOverlaySettings();                // menu stays OPEN, so
            Log("[overlay] size %d%%", g_uiPct.load()); break;     // the change is visible
    // Closes the menu on the way out: the whole point is a clean frame, and a menu left
    // open behind an invisible overlay is a trap the next keypress falls into.
    case 7: g_menuOpen.store(false); g_cleanView.store(true);
            Log("[clean] overlay hidden - press F7 to bring it back");
            break;
    case 8: { bool on = !g_msgOn.load(); g_msgOn.store(on); SaveOverlaySettings();
              SetStatus(on ? "server announcements: on" : "server announcements: off", 1500);
              Log("[servermsg] %s", on ? "on" : "off"); g_menuOpen.store(false); } break;
    case 15: g_menuOpen.store(false); GfxWatchToggle(); break;   // live bike gfx.cfg
    case 17: g_menuOpen.store(false); SuMenuToggle(); break;     // upgraded material shaders
    case 9: g_menuOpen.store(false); RebuildRiders(); break;   // EXPERIMENTAL
    case 10: g_menuOpen.store(false); ClearClean(); OpenChange(); break;   // change bike / gear
    case 20: g_menuOpen.store(false); ClearClean(); OpenCam(); break;      // the dynamic camera
    case 21: g_roostCfg.on = !g_roostCfg.on; SaveOverlaySettings();
             SetStatus(g_roostCfg.on ? "roost and dust: on" : "roost and dust: off", 1500);
             Log("[roost] %s", g_roostCfg.on ? "on" : "off"); g_menuOpen.store(false); break;
    // Menu stays open: the next key pressed is the new menu key (Tick), Esc cancels.
    // Pip's move mode: the menu closes so Pip and the hint over it are in plain view.
    case 18: g_menuOpen.store(false);
             g_petMoveFromCorner = g_petCorner.load();
             g_petMoveFromX = g_petLook.x; g_petMoveFromY = g_petLook.y;
             if (g_petCorner.load() == petride::OFF) g_petCorner.store(petride::BOTTOM_RIGHT);
             g_petMovePrimed = false;
             g_petMove.store(true);
             Log("[pet] move: arrows, Shift+arrows, P quick spots, menu key keeps, Backspace cancels");
             break;
    // The floating screen's move mode, like Pip's: on (if it was off) and in plain view.
    case 19: g_menuOpen.store(false);
             g_scrMoveFrom = g_scr;
             g_scr.on = true; g_scrOn.store(true);
             g_scrMovePrimed = false;
             g_scrMove.store(true);
             Log("[screen] move: arrows, PgUp/PgDn, T/G tilt, Y/H turn, +/- size, Q quick spots, A view/bike, O off, "
                 "menu key keeps, Backspace cancels");
             break;
    case 16: g_menuKeyCapture.store(true);
             Log("[menu] change menu key: press the new key (Esc cancels)");
             break;
    default: break;
    }
    // Hidden actions kept for reference / easy re-enable (their functions still exist):
    //   OpenTrackManager()               - track manager      OpenSwitcher() - switch track
    //   DumpTrackList()                  - track list -> log   OpenDirectConnect() - direct connect
}

// ===========================================================================
// MEMDIAG  -  where the game's system RAM goes (opt-in: memdiag=1 in frostmod_radar.cfg)
//
// A stock game was seen at 9 GB. MX Bikes renders with OpenGL, and the driver keeps a
// system-RAM copy of what it is handed, so the question is how much of that is texture /
// buffer data (which compressed textures would shrink) and how much is the game's own heap.
// These hooks only count: every one calls the game's function first, unchanged, and then
// records what was uploaded (src/memdiag.h). Every 10 s and on each track load the log gets
// the live GL totals next to the process's PrivateUsage / WorkingSet / PagefileUsage.
//
// The entry points are the ones the game actually uses. Imported from OPENGL32.dll (its
// import table): glTexImage2D, glTexSubImage2D, glDeleteTextures. Resolved by name through
// wglGetProcAddress (the names are in the exe): glCompressedTexImage2DARB, glBufferDataARB,
// glDeleteBuffersARB. It imports nothing from GLU32, so gluBuild2DMipmaps is not used.
// The ARB ones are the driver's own addresses, so they are hooked on the render thread with
// the context current, the way mxbcoach hooks its shader entry points.
// ===========================================================================
static std::atomic<bool> g_mdLive{false};       // hooks in and recording
static std::mutex        g_mdMutex;             // guards g_mdTracker
static memdiag::Tracker  g_mdTracker;
static std::atomic<uint64_t> g_mdSubCalls{0};   // glTexSubImage2D: counted without the lock
static std::atomic<uint64_t> g_mdSubBytes{0};

using MdTexImage2D_t  = void(APIENTRY*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
using MdTexSub2D_t    = void(APIENTRY*)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*);
using MdDeleteNames_t = void(APIENTRY*)(GLsizei, const GLuint*);
using MdCompTex2D_t   = void(APIENTRY*)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void*);
using MdBufferData_t  = void(APIENTRY*)(GLenum, ptrdiff_t, const void*, GLenum);
static MdTexImage2D_t  g_mdoTexImage2D   = nullptr;
static MdTexSub2D_t    g_mdoTexSub2D     = nullptr;
static MdDeleteNames_t g_mdoDeleteTex    = nullptr;
static MdCompTex2D_t   g_mdoCompTex2D    = nullptr;
static MdBufferData_t  g_mdoBufferData   = nullptr;
static MdDeleteNames_t g_mdoDeleteBufs   = nullptr;

// The texture an upload to `target` lands in, read from the current context's binding. A
// target we do not follow (rectangle, 3D, proxies) gives false and is counted as traffic only.
static bool MdBoundTexture(GLenum target, GLuint* id, int* face) {
    GLenum q;
    if (target == GL_TEXTURE_2D) { q = 0x8069 /*GL_TEXTURE_BINDING_2D*/; *face = 0; }
    else if (target >= 0x8515 && target <= 0x851A) { q = 0x8514 /*CUBE_MAP*/; *face = (int)(target - 0x8515); }
    else return false;
    GLint v = 0;
    glGetIntegerv(q, &v);
    *id = (GLuint)v;
    return true;
}
static GLuint MdBoundBuffer(GLenum target) {
    GLenum q;
    switch (target) {
    case 0x8892: q = 0x8894; break;   // ARRAY_BUFFER
    case 0x8893: q = 0x8895; break;   // ELEMENT_ARRAY_BUFFER
    case 0x88EB: q = 0x88ED; break;   // PIXEL_PACK_BUFFER
    case 0x88EC: q = 0x88EF; break;   // PIXEL_UNPACK_BUFFER
    default: return 0;
    }
    GLint v = 0;
    glGetIntegerv(q, &v);
    return (GLuint)v;
}

// Any failure in here (an allocation, say) turns the diagnostic off rather than the game.
static void MdRecordLevel(GLenum target, GLint level, uint32_t fmt, GLsizei w, GLsizei h,
                          uint64_t bytes, bool precompressed) {
    if (target == 0x8064 /*PROXY_2D*/ || target == 0x851B /*PROXY_CUBE*/) return;
    GLuint id = 0; int face = 0;
    if (!MdBoundTexture(target, &id, &face)) id = 0;
    try {
        std::lock_guard<std::mutex> lk(g_mdMutex);
        g_mdTracker.TexLevel(id, face, level, fmt, w, h, bytes, precompressed);
    } catch (...) { g_mdLive.store(false); }
}

// ---------------------------------------------------------------------------
// TEXCOMPRESS (texcompress=1): the same glTexImage2D hook asks the driver for DXT1 / DXT5
// instead of the raw RGB / RGBA the game asks for, so the driver compresses on upload and
// its system-RAM copy is 8x / 4x smaller. Which uploads, and why the rest are left alone,
// is src/texcompress.h. A swapped texture that later gets glTexSubImage2D is turned back
// into what the game asked for (read back decompressed, re-uploaded) before the update
// lands, and its name is never swapped again while it lives.
// ---------------------------------------------------------------------------
static std::atomic<bool>   g_tcLive{false};
static std::mutex          g_tcMutex;            // guards g_tcTable and the tallies
static texcompress::Table  g_tcTable;
static std::atomic<int>    g_tcSupported{-1};    // GL_EXT_texture_compression_s3tc: -1 not asked yet
static uintptr_t           g_tcExeLo = 0, g_tcExeHi = 0;   // mxbikes.exe's image
struct TcTally { uint64_t n = 0, raw = 0, dxt = 0; };
static TcTally             g_tcSwapped[2];       // [0] DXT1, [1] DXT5: levels swapped
static uint64_t            g_tcSkip[texcompress::SK_COUNT] = {};
static uint64_t            g_tcSkipBytes[texcompress::SK_COUNT] = {};
static uint64_t            g_tcUndone = 0, g_tcGlErrors = 0, g_tcLogged = 0;
// Who re-uploads a sub-imaged texture whole, per 10 s line: these are the uploads that cost
// frames (hundreds a second in some sessions) and the caller is the only way to tell whose.
struct TcCaller { void* at = nullptr; GLuint id = 0; GLsizei w = 0, h = 0; uint64_t n = 0; };
static TcCaller            g_tcSubCallers[8];
static std::atomic<uint64_t> g_tcChanges{0};     // bumps on every decision, for the reporter

static bool TcSupported() {
    const int s = g_tcSupported.load(std::memory_order_relaxed);
    if (s >= 0) return s == 1;
    if (!wglGetCurrentContext()) return false;   // no context on this thread: ask later
    const char* ext = (const char*)glGetString(GL_EXTENSIONS);
    const int now = (ext && strstr(ext, "GL_EXT_texture_compression_s3tc")) ? 1 : 0;
    int expect = -1;
    if (g_tcSupported.compare_exchange_strong(expect, now))
        Log("[texcompress] GL_EXT_texture_compression_s3tc %s", now ? "supported - swapping on"
                                                                    : "NOT supported - texcompress off");
    return g_tcSupported.load() == 1;
}

// Decide the internal format for this upload. `idOut` gets the bound texture (0 if none).
static GLint TcChoose(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border,
                      GLenum format, GLenum type, const void* px, void* caller, GLuint* idOut) {
    *idOut = 0;
    if (target != GL_TEXTURE_2D) return ifmt;     // cheap out before any GL query
    if (!TcSupported()) {
        if (g_tcSupported.load(std::memory_order_relaxed) == 0) g_tcLive.store(false);
        return ifmt;
    }
    GLint bound = 0;
    glGetIntegerv(0x8069 /*GL_TEXTURE_BINDING_2D*/, &bound);
    *idOut = (GLuint)bound;
    texcompress::Request r{};
    r.target = target; r.ifmt = (uint32_t)ifmt; r.format = format; r.type = type;
    r.level = level; r.w = w; r.h = h; r.border = border;
    r.fromGame = (uintptr_t)caller >= g_tcExeLo && (uintptr_t)caller < g_tcExeHi;
    GLint pbo = 0;
    if (!px) glGetIntegerv(0x88EF /*GL_PIXEL_UNPACK_BUFFER_BINDING*/, &pbo);
    r.hasPixels = px != nullptr || pbo != 0;
    r.px = nullptr; r.tightRgba = false;
    if (level == 0 && px && type == GL_UNSIGNED_BYTE && (format == GL_RGBA || format == 0x80E1 /*BGRA*/)) {
        GLint rl = 0, sr = 0, sp = 0;
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rl);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS, &sr);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &sp);
        if ((rl == 0 || rl == w) && sr == 0 && sp == 0) { r.tightRgba = true; r.px = (const uint8_t*)px; }
    }
    texcompress::Decision d;
    {
        std::lock_guard<std::mutex> lk(g_tcMutex);
        d = g_tcTable.Choose(*idOut, r);
        if (d.skip == texcompress::SK_NONE) {
            TcTally& t = g_tcSwapped[d.ifmt == texcompress::kDxt5 ? 1 : 0];
            ++t.n; t.raw += texcompress::RawBytes(w, h); t.dxt += texcompress::DxtBytes(d.ifmt, w, h);
        } else if (d.skip > 0 && d.skip < texcompress::SK_COUNT && level == 0) {
            ++g_tcSkip[d.skip];
            g_tcSkipBytes[d.skip] += texcompress::RawBytes(w, h);
            if (d.skip == texcompress::SK_SUBIMAGE) {
                TcCaller* slot = &g_tcSubCallers[0];
                for (TcCaller& c : g_tcSubCallers) {
                    if (c.at == caller && c.id == *idOut) { slot = &c; break; }
                    if (c.n < slot->n) slot = &c;   // else take the quietest slot
                }
                if (slot->at != caller || slot->id != *idOut) *slot = {caller, *idOut, w, h, 0};
                ++slot->n;
            }
        }
    }
    g_tcChanges.fetch_add(1, std::memory_order_relaxed);
    return (GLint)d.ifmt;
}

// A swapped texture is about to get glTexSubImage2D: give every level we swapped back its
// original format with its current (decompressed) texels, so the update lands on what the
// game made. The texture is bound (the update is about to use it).
static void TcUndo(GLenum target, GLuint id, const texcompress::Entry& e) {
    GLint pack = 0, unpack = 0;
    glGetIntegerv(0x88ED /*PIXEL_PACK_BUFFER_BINDING*/, &pack);
    glGetIntegerv(0x88EF /*PIXEL_UNPACK_BUFFER_BINDING*/, &unpack);
    using BindBuf_t = void(APIENTRY*)(GLenum, GLuint);
    static BindBuf_t bindBuf = (BindBuf_t)wglGetProcAddress("glBindBufferARB");
    if ((pack || unpack) && (!bindBuf || reinterpret_cast<uintptr_t>(bindBuf) <= 3)) {
        Log("[texcompress] tex %u: sub-image update with a pixel buffer bound and no glBindBufferARB - left compressed", id);
        return;
    }
    if (pack) bindBuf(0x88EB, 0);
    if (unpack) bindBuf(0x88EC, 0);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);   glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);   glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    int n = 0;
    std::vector<uint8_t> buf;
    for (int lvl = 0; lvl < 32; ++lvl) {
        if (!(e.levels & (1u << lvl))) continue;
        GLint w = 0, h = 0;
        glGetTexLevelParameteriv(target, lvl, GL_TEXTURE_WIDTH, &w);
        glGetTexLevelParameteriv(target, lvl, GL_TEXTURE_HEIGHT, &h);
        if (w <= 0 || h <= 0) continue;
        try { buf.resize((size_t)w * (size_t)h * 4); } catch (...) { break; }
        glGetTexImage(target, lvl, GL_RGBA, GL_UNSIGNED_BYTE, buf.data());
        g_mdoTexImage2D(target, lvl, (GLint)e.origIfmt, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf.data());
        if (g_mdLive.load(std::memory_order_relaxed))
            MdRecordLevel(target, lvl, e.origIfmt, w, h, memdiag::LevelBytes(e.origIfmt, w, h), false);
        ++n;
    }
    glPopClientAttrib();
    if (pack) bindBuf(0x88EB, (GLuint)pack);
    if (unpack) bindBuf(0x88EC, (GLuint)unpack);
    {
        std::lock_guard<std::mutex> lk(g_tcMutex);
        ++g_tcUndone;
    }
    Log("[texcompress] tex %u (%dx%d) is updated with glTexSubImage2D: %d level(s) back to 0x%X uncompressed",
        id, e.w0, e.h0, n, e.origIfmt);
}

// ---------------------------------------------------------------------------
// LAPTIMER: the rider's live lap data drawn onto a model part (a watch, a dash, a jersey display)
// textured with a frost_* template (one per value). src/laptimer.h has the templates and faces;
// docs/LAPTIMER.md is the modder's side. On by default; laptimer=0 in frostmod_radar.cfg
// turns it off (the texture then shows the template as the modder made it).
//
// The glTexImage2D hook below sees every texture the game uploads. A level-0 upload whose
// pixels carry the template's two checkered bands is remembered by its GL name (and which way
// up it was stored); later levels of that name are counted so every mip gets the face too.
// Each frame, from Tick() on the render thread, the face is drawn and glTexSubImage2D'd into
// every remembered name, with the binding and unpack state put back afterwards. A name the
// game deletes or re-uploads with something else is forgotten.
// ---------------------------------------------------------------------------
static std::atomic<bool> g_ltLive{false}; // the upload hook is in
struct LtFace {
    GLuint id = 0; int w = 0, h = 0, levels = 1;
    laptimer::Orient o = laptimer::TOP_FIRST;
    laptimer::Kind   kind = laptimer::K_LAP;   // which value: from the template's bottom band
    int              channel = 0;              // frost_custom<n>: the display channel that feeds it
};
static std::mutex             g_ltMutex;  // guards everything below
static std::vector<LtFace>    g_ltFaces;
static laptimer::Laps         g_ltLaps;
static LARGE_INTEGER          g_ltSampleAt = {};   // QPC of the last RunTelemetry sample
static std::atomic<uint64_t>  g_ltChanges{0};      // bumps when the face list changes
static std::atomic<size_t>    g_ltCount{0};        // g_ltFaces.size(), for the upload hook's fast path

// From hkMdTexImage2D, before the game's upload goes through. True when this upload is (a level
// of) a lap-timer face, so texcompress leaves it uncompressed for our glTexSubImage2D.
static bool LtOnUpload(GLenum target, GLint level, GLsizei w, GLsizei h, GLenum format, GLenum type,
                       const void* px) {
    if (target != GL_TEXTURE_2D) return false;
    // The common case costs no GL query: nothing that could be a face (a render target remade
    // every frame, a small or non-RGBA upload) while no face is known.
    const bool candidate = level == 0 && px && type == GL_UNSIGNED_BYTE && w >= 64 && h >= 32;
    if (!candidate && g_ltCount.load(std::memory_order_relaxed) == 0 && !g_ltDebug.load(std::memory_order_relaxed))
        return false;
    // Nor a level 0 with no pixels: it cannot be detected as a face, and the game makes one every
    // frame (mxbikes.exe+0x2316D2, then fills it with glTexSubImage2D). Under NVIDIA threaded
    // optimization the glGetIntegerv below waits for the driver thread to drain its whole queue.
    if (level == 0 && !px && !g_ltDebug.load(std::memory_order_relaxed)) return false;
    GLint bound = 0;
    glGetIntegerv(0x8069 /*GL_TEXTURE_BINDING_2D*/, &bound);
    if (g_ltDebug.load(std::memory_order_relaxed) && level == 0) {
        unsigned first = 0;
        if (px && type == GL_UNSIGNED_BYTE && (format == GL_RGBA || format == 0x80E1)) memcpy(&first, px, 4);
        static GLint lastLogged = -1;   // a render target re-made every frame logs once
        if (bound != lastLogged || px) {
            lastLogged = bound;
            char cells[200] = "";
            if (px && type == GL_UNSIGNED_BYTE && (format == GL_RGBA || format == 0x80E1) && w >= 64 && h >= 32) {
                const uint8_t* p8 = (const uint8_t*)px;
                const int band = h / laptimer::kBandDiv, rows[2] = {band / 2, h - 1 - band / 2};
                int k = 0;
                for (int r : rows) {
                    for (int c = 0; c < laptimer::kCells && k < 190; ++c) {
                        const int x = (2 * c + 1) * w / (2 * laptimer::kCells);
                        k += sprintf_s(cells + k, sizeof(cells) - k, "%02X", p8[(size_t(r) * w + x) * 4]);
                    }
                    if (k < 190) cells[k++] = '|', cells[k] = 0;
                }
            }
            Log("[laptimer] upload tex %d %dx%d format 0x%X type 0x%X px %s first %08X bands %s", bound, w, h,
                format, type, px ? "yes" : "no", first, cells);
        }
    }
    if (bound == 0) return false;
    int bpp = 0;
    if (format == GL_RGBA || format == 0x80E1 /*BGRA*/) bpp = 4;
    else if (format == GL_RGB || format == 0x80E0 /*BGR*/) bpp = 3;
    if (level > 0) {
        std::lock_guard<std::mutex> lk(g_ltMutex);
        for (LtFace& f : g_ltFaces)
            if (f.id == (GLuint)bound) { if (level + 1 > f.levels && level < 16) f.levels = level + 1; return true; }
        return false;
    }
    laptimer::Orient o = laptimer::NOT_A_TIMER;
    laptimer::Kind kind = laptimer::K_LAP;
    int channel = 0;
    if (px && bpp && type == GL_UNSIGNED_BYTE && w >= 64 && h >= 32) {
        GLint pbo = 0, rowLen = 0, align = 4, skipR = 0, skipP = 0;
        glGetIntegerv(0x88EF /*GL_PIXEL_UNPACK_BUFFER_BINDING*/, &pbo);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLen);
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skipR);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skipP);
        if (pbo == 0 && skipR == 0 && skipP == 0 && align > 0) {
            size_t stride = size_t(rowLen > 0 ? rowLen : w) * bpp;
            stride = (stride + align - 1) / align * align;
            o = laptimer::Detect((const uint8_t*)px, w, h, bpp, stride, &kind, &channel);
        }
    }
    std::lock_guard<std::mutex> lk(g_ltMutex);
    for (size_t i = 0; i < g_ltFaces.size(); ++i)
        if (g_ltFaces[i].id == (GLuint)bound) {   // the name is being refilled: by a face or not
            g_ltFaces.erase(g_ltFaces.begin() + i);
            g_ltChanges.fetch_add(1);
            g_ltCount.store(g_ltFaces.size());
            break;
        }
    if (o == laptimer::NOT_A_TIMER) return false;
    if (g_ltFaces.size() >= 32) return false;
    LtFace f;
    f.id = (GLuint)bound; f.w = w; f.h = h; f.o = o; f.kind = kind; f.channel = channel;
    g_ltFaces.push_back(f);
    g_ltChanges.fetch_add(1);
    g_ltCount.store(g_ltFaces.size());
    Log("[laptimer] model texture %u (%dx%d, %s) is a frost_%s%s face - drawing it every frame",
        f.id, w, h, o == laptimer::TOP_FIRST ? "top row first" : "bottom row first", laptimer::KindName(kind),
        kind == laptimer::K_CUSTOM ? std::to_string(channel).c_str() : "");
    return true;
}

static void LtOnDelete(GLsizei n, const GLuint* ids) {
    std::lock_guard<std::mutex> lk(g_ltMutex);
    if (g_ltFaces.empty()) return;
    for (GLsizei i = 0; i < n; ++i)
        for (size_t k = 0; k < g_ltFaces.size(); ++k)
            if (g_ltFaces[k].id == ids[i]) {
                g_ltFaces.erase(g_ltFaces.begin() + k);
                g_ltChanges.fetch_add(1);
                g_ltCount.store(g_ltFaces.size());
                break;
            }
}

// RunTelemetry / RunLap / RunInit / EventInit, from the plugin callbacks.
static void LtSample(float t, float pos) {
    if (!g_ltLive.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(g_ltMutex);
    g_ltLaps.on_sample(t, pos);
    QueryPerformanceCounter(&g_ltSampleAt);
}
// The personal best per track and bike, kept in frostmod_laptimer_pb.ini beside the log:
// one "track|bike=ms" line each. Read at EventInit, rewritten when a lap beats it.
static std::string g_ltPbKey;   // under g_ltMutex; empty until EventInit names track and bike
static std::string LtPbPath() {
    std::string p = g_logPath;
    const size_t slash = p.find_last_of('\\');
    p = slash == std::string::npos ? std::string() : p.substr(0, slash + 1);
    return p + "frostmod_laptimer_pb.ini";
}
static std::vector<std::pair<std::string, int>> LtPbRead() {
    std::vector<std::pair<std::string, int>> all;
    FILE* f = nullptr;
    if (fopen_s(&f, LtPbPath().c_str(), "r") || !f) return all;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char* eq = strrchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const int ms = atoi(eq + 1);
        if (line[0] && ms > 0) all.emplace_back(line, ms);
    }
    fclose(f);
    return all;
}
static void LtPbLoad(const std::string& key) {
    int ms = 0;
    for (auto& e : LtPbRead()) if (e.first == key) ms = e.second;
    Log("[laptimer] personal best for %s: %s", key.c_str(), ms > 0 ? laptimer::Format(ms / 1000.0).c_str() : "none yet");
    std::lock_guard<std::mutex> lk(g_ltMutex);
    g_ltPbKey = key;
    g_ltLaps.set_pb(ms > 0 ? ms / 1000.0 : -1);
}
static void LtPbSave(const std::string& key, double s) {
    if (key.empty() || !(s > 0)) return;
    auto all = LtPbRead();
    bool found = false;
    const int ms = (int)std::lround(s * 1000.0);
    for (auto& e : all) if (e.first == key) { e.second = ms; found = true; }
    if (!found) all.emplace_back(key, ms);
    FILE* f = nullptr;
    if (fopen_s(&f, LtPbPath().c_str(), "w") || !f) return;
    fprintf(f, "# FrostMod lap timer: personal best per track|bike, in ms\n");
    for (auto& e : all) fprintf(f, "%s=%d\n", e.first.c_str(), e.second);
    fclose(f);
    Log("[laptimer] new personal best %s on %s", laptimer::Format(s).c_str(), key.c_str());
}
static void LtLap(const void* data, int size) {
    if (!g_ltLive.load(std::memory_order_relaxed)) return;
    std::string key;
    double pb = -1;
    {
        std::lock_guard<std::mutex> lk(g_ltMutex);
        if (!g_ltLaps.on_lap(data, size)) return;
        key = g_ltPbKey;
        pb = g_ltLaps.pb();
    }
    LtPbSave(key, pb);
}
// RaceClassification: the session's best lap and the rider's place (entries come in order).
static void LtClassification(int session, int bestMs, int pos, int of) {
    if (!g_ltLive.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(g_ltMutex);
    g_ltLaps.on_classification(session, bestMs, pos, of);
}
static void LtReset(bool all) {
    std::lock_guard<std::mutex> lk(g_ltMutex);
    if (all) g_ltLaps.reset();
    else g_ltLaps.restart();
    g_ltSampleAt.QuadPart = 0;
}

// Tick(), render thread, context current: draw the face and upload it into every face texture.
// The display channels (src/displayfeed.h): MXB App's block, opened when a custom face exists,
// and looked for again every 2 s while it isn't there. Writable only for the press counters.
static HANDLE   g_dfMap = nullptr;
static uint8_t* g_dfView = nullptr;
static uint64_t       g_dfNextTry = 0;
static uint8_t* DfView() {
    if (g_dfView) return g_dfView;
    const uint64_t now = GetTickCount64();
    if (now < g_dfNextTry) return nullptr;
    g_dfNextTry = now + 2000;
    g_dfMap = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, displayfeed::kMappingName);
    if (!g_dfMap) return nullptr;
    g_dfView = (uint8_t*)MapViewOfFile(g_dfMap, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, displayfeed::kBytes);
    if (!g_dfView || !displayfeed::Valid(g_dfView, displayfeed::kBytes)) {
        if (g_dfView) UnmapViewOfFile(g_dfView);
        CloseHandle(g_dfMap);
        g_dfView = nullptr; g_dfMap = nullptr;
        return nullptr;
    }
    Log("[laptimer] display channels found: custom faces now show what MXB App draws");
    return g_dfView;
}

// One face's pixels (row 0 = image top) into its texture and every mip we saw. The GPU makes
// the mips when it can: box-filtering a 1024x1024 face on the CPU took the render thread
// milliseconds for every new display frame.
static void LtUpload(const LtFace& f, laptimer::Image& im) {
    using GenMip_t = void(APIENTRY*)(GLenum);
    static GenMip_t genMip = [] {
        auto p = (GenMip_t)wglGetProcAddress("glGenerateMipmap");
        if (reinterpret_cast<uintptr_t>(p) <= 3) p = (GenMip_t)wglGetProcAddress("glGenerateMipmapEXT");
        return reinterpret_cast<uintptr_t>(p) <= 3 ? nullptr : p;
    }();
    static std::vector<uint8_t> a, b;
    laptimer::ToUpload(im.px, f.w, f.h, f.o);
    glBindTexture(GL_TEXTURE_2D, f.id);
    g_mdoTexSub2D(GL_TEXTURE_2D, 0, 0, 0, f.w, f.h, GL_RGBA, GL_UNSIGNED_BYTE, im.px.data());
    if (f.levels > 1 && genMip) { genMip(GL_TEXTURE_2D); return; }
    a = im.px;
    int w = f.w, h = f.h;
    for (int lvl = 1; lvl < f.levels; ++lvl) {
        int ow, oh;
        laptimer::Half(a, w, h, b, ow, oh);
        g_mdoTexSub2D(GL_TEXTURE_2D, lvl, 0, 0, ow, oh, GL_RGBA, GL_UNSIGNED_BYTE, b.data());
        a.swap(b); w = ow; h = oh;
    }
}

// A channel frame (at most 512x256) onto a custom face on the GPU: the frame goes into a small
// texture of the channel's own and glBlitFramebuffer stretches it onto the face, then the GPU
// makes the mips. Stretching on the CPU and uploading the face at full size stalled the render
// thread 4-12 ms per new frame on 1024+ faces (4 channels at 60 Hz: +23-30% frame time on the rig,
// +1% this way). `fb` holds the game's read/draw framebuffers (-1 until asked; the caller puts
// them back). False when the driver has no framebuffer objects or the face can't be drawn into:
// the caller does it on the CPU instead.
static bool LtBlit(const LtFace& f, int ch, uint32_t seq, std::vector<uint8_t>& px, int w, int h, GLint fb[2]) {
    using GenFb_t = void(APIENTRY*)(GLsizei, GLuint*);
    using BindFb_t = void(APIENTRY*)(GLenum, GLuint);
    using FbTex_t = void(APIENTRY*)(GLenum, GLenum, GLenum, GLuint, GLint);
    using Blit_t = void(APIENTRY*)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
    using Status_t = GLenum(APIENTRY*)(GLenum);
    using GenMip_t = void(APIENTRY*)(GLenum);
    auto proc = [](const char* n) { void* p = (void*)wglGetProcAddress(n); return reinterpret_cast<uintptr_t>(p) <= 3 ? nullptr : p; };
    static auto genFb = (GenFb_t)proc("glGenFramebuffers");
    static auto bindFb = (BindFb_t)proc("glBindFramebuffer");
    static auto fbTex = (FbTex_t)proc("glFramebufferTexture2D");
    static auto blit = (Blit_t)proc("glBlitFramebuffer");
    static auto status = (Status_t)proc("glCheckFramebufferStatus");
    static auto genMip = (GenMip_t)proc("glGenerateMipmap");
    if (!genFb || !bindFb || !fbTex || !blit || !status || (f.levels > 1 && !genMip)) return false;
    static std::set<GLuint> unusable;   // faces the driver won't draw into
    if (unusable.count(f.id)) return false;
    static GLuint fbos[2] = {0, 0};
    static GLuint stage[displayfeed::kChannels + 1] = {};
    static int stageW[displayfeed::kChannels + 1] = {}, stageH[displayfeed::kChannels + 1] = {};
    static uint32_t stageSeq[displayfeed::kChannels + 1] = {};   // a channel on several faces is staged once
    if (!fbos[0]) genFb(2, fbos);
    if (fb[0] < 0) {
        glGetIntegerv(0x8CAA /*GL_READ_FRAMEBUFFER_BINDING*/, &fb[0]);
        glGetIntegerv(0x8CA6 /*GL_DRAW_FRAMEBUFFER_BINDING*/, &fb[1]);
    }
    if (!stage[ch]) glGenTextures(1, &stage[ch]);
    glBindTexture(GL_TEXTURE_2D, stage[ch]);
    const bool fresh = stageSeq[ch] != seq;
    if (fresh) {
        for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;   // a display is opaque, whatever the canvas had behind it
        stageSeq[ch] = seq;
    }
    if (stageW[ch] != w || stageH[ch] != h) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        g_mdoTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        stageW[ch] = w, stageH[ch] = h;
    } else if (fresh) {
        g_mdoTexSub2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    }
    bindFb(0x8CA8 /*GL_READ_FRAMEBUFFER*/, fbos[0]);
    fbTex(0x8CA8, 0x8CE0 /*GL_COLOR_ATTACHMENT0*/, GL_TEXTURE_2D, stage[ch], 0);
    bindFb(0x8CA9 /*GL_DRAW_FRAMEBUFFER*/, fbos[1]);
    fbTex(0x8CA9, 0x8CE0, GL_TEXTURE_2D, f.id, 0);
    if (status(0x8CA9) != 0x8CD5 /*GL_FRAMEBUFFER_COMPLETE*/ || status(0x8CA8) != 0x8CD5) {
        unusable.insert(f.id);
        Log("[laptimer] face texture %u can't be drawn into on the GPU - stretched on the CPU instead", f.id);
        return false;
    }
    glDisable(GL_SCISSOR_TEST);
    glDisable(0x8DB9 /*GL_FRAMEBUFFER_SRGB*/);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    // The channel's rows are top first; a face stored bottom first gets them upside down.
    const bool flip = f.o == laptimer::BOTTOM_FIRST;
    blit(0, 0, w, h, 0, flip ? f.h : 0, f.w, flip ? 0 : f.h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    if (f.levels > 1) {
        glBindTexture(GL_TEXTURE_2D, f.id);
        genMip(GL_TEXTURE_2D);
    }
    return true;
}

// Tick(), render thread, context current: draw the faces and upload them. A built-in face is
// redrawn when its text changes; a custom face when its channel has a new frame (or once, idle,
// while nothing has drawn on it).
static void LtRenderTickBody();
// laptimerperf=1: every 10 s, the frame time and what the faces cost on the render thread.
static void LtRenderTick() {
    if (!g_ltPerf.load(std::memory_order_relaxed)) { LtRenderTickBody(); return; }
    static LARGE_INTEGER hz{}, start{}, prev{};
    static double spent = 0, worst = 0, worstFrame = 0;
    static int frames = 0;
    LARGE_INTEGER a, b;
    QueryPerformanceCounter(&a);
    if (!hz.QuadPart) QueryPerformanceFrequency(&hz), start = a;
    if (prev.QuadPart) worstFrame = (std::max)(worstFrame, double(a.QuadPart - prev.QuadPart) * 1000.0 / hz.QuadPart);
    prev = a;
    LtRenderTickBody();
    QueryPerformanceCounter(&b);
    const double ms = double(b.QuadPart - a.QuadPart) * 1000.0 / hz.QuadPart;
    spent += ms; worst = (std::max)(worst, ms); ++frames;
    const double span = double(b.QuadPart - start.QuadPart) * 1000.0 / hz.QuadPart;
    if (span >= 10000) {
        Log("[laptimer] perf: %d frames in %.1f s, %.2f ms a frame (worst %.1f) | faces %.3f ms a frame (worst %.2f)",
            frames, span / 1000.0, span / frames, worstFrame, spent / frames, worst);
        start = b; spent = worst = worstFrame = 0; frames = 0;
    }
}
// The display buttons, ] next and [ previous (free in the game's default controls), go to
// MXB App while the game has the keyboard: for the frost_custom faces and the floating screen.
static void DfButtons(uint8_t* dview) {
    static bool nextDown = false, prevDown = false;
    DWORD fgPid = 0;
    if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &fgPid);
    const bool focused = fgPid == GetCurrentProcessId();
    const bool nd = focused && (GetAsyncKeyState(VK_OEM_6) & 0x8000) != 0;
    const bool pd = focused && (GetAsyncKeyState(VK_OEM_4) & 0x8000) != 0;
    if (dview && nd && !nextDown) displayfeed::Press(dview, displayfeed::kNext);
    if (dview && pd && !prevDown) displayfeed::Press(dview, displayfeed::kPrev);
    nextDown = nd, prevDown = pd;
}

// The mouse on the floating screen: the game window's own messages, while it is being placed
// (F8 > V) or used (\). The swap turns each into a spot on the screen (ScrMouse). A click or a
// notch over the screen, and keys while it has the focus, are kept from the game.
struct ScrMsg { UINT msg; WPARAM w; float nx, ny; };
static std::mutex             g_smMutex;
static std::vector<ScrMsg>    g_smQueue;            // guarded by g_smMutex
static std::atomic<float>     g_smNx{2}, g_smNy{2};   // the cursor over the game's picture, -1..1, y up
static std::atomic<bool>      g_smHover{false};     // over the screen last frame
static std::atomic<bool>      g_smGrab{false};      // a button went down on it and is still held
static std::atomic<bool>      g_smFocus{false};     // clicked on, not yet Esc or a click off it
static HWND                   g_smHwnd = nullptr;
static WNDPROC                g_smOrig = nullptr;
static LRESULT CALLBACK ScrWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    const bool mouse = m == WM_MOUSEMOVE || (m >= WM_LBUTTONDOWN && m <= WM_MBUTTONDBLCLK) || m == WM_MOUSEWHEEL;
    const bool key = m == WM_KEYDOWN || m == WM_KEYUP || m == WM_CHAR;
    if ((mouse || key) && (g_scrMove.load() || g_scrUse.load())) {
        if (mouse && m != WM_MOUSEWHEEL) {   // the wheel's point is in screen coordinates: the last move's
            RECT rc;
            if (GetClientRect(h, &rc) && rc.right > 0 && rc.bottom > 0) {
                g_smNx.store(2.0f * (short)LOWORD(l) / rc.right - 1);
                g_smNy.store(1 - 2.0f * (short)HIWORD(l) / rc.bottom);
            }
        }
        const bool typing = key && g_scrUse.load() && g_smFocus.load();
        if (typing || (mouse && m != WM_MOUSEMOVE)) {
            std::lock_guard<std::mutex> lk(g_smMutex);
            if (g_smQueue.size() < 256) g_smQueue.push_back({m, w, g_smNx.load(), g_smNy.load()});
        }
        if (typing || (mouse && m != WM_MOUSEMOVE && (g_smHover.load() || g_smGrab.load()))) return 0;
    }
    return CallWindowProcW(g_smOrig, h, m, w, l);
}

// The game reads its keys through DirectInput, which the window procedure above never sees:
// while the screen is used, every keyboard read the game makes comes back with only Esc in it
// (displayinput::KeyGate). Every device's reads go through the same two functions in dinput8, so
// a device that isn't a keyboard is told apart by its type and passed through.
using DiGetState = HRESULT(STDMETHODCALLTYPE*)(IDirectInputDevice8W*, DWORD, LPVOID);
using DiGetData = HRESULT(STDMETHODCALLTYPE*)(IDirectInputDevice8W*, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
static DiGetState g_diOrigStateA = nullptr, g_diOrigStateW = nullptr;
static DiGetData g_diOrigDataA = nullptr, g_diOrigDataW = nullptr;
static displayinput::KeyGate g_diGate;   // the game reads its keyboard from one thread
static void* g_diHooked[4] = {};         // switched on only while the screen is used (hkWglSwapBuffers)
// The device's type (DI8DEVTYPE_*). Keyboard and mouse reads alternate, so two are remembered.
static BYTE DiType(IDirectInputDevice8W* d) {
    static IDirectInputDevice8W* dev[2] = {};
    static BYTE type[2] = {};
    static int next = 0;
    for (int i = 0; i < 2; ++i) if (dev[i] == d) return type[i];
    DIDEVCAPS caps{sizeof(caps)};
    const BYTE t = SUCCEEDED(d->GetCapabilities(&caps)) ? (BYTE)GET_DIDEVICE_TYPE(caps.dwDevType) : 0;
    dev[next] = d; type[next] = t; next ^= 1;
    return t;
}
// The keyboard while the screen is used, and the mouse while the F8 menu's window holds it.
static HRESULT DiState(DiGetState orig, IDirectInputDevice8W* d, DWORD cb, LPVOID data) {
    const HRESULT hr = orig(d, cb, data);
    if (SUCCEEDED(hr) && data && cb == 256 && g_scrUse.load() && DiType(d) == DI8DEVTYPE_KEYBOARD) g_diGate.State((uint8_t*)data, g_smFocus.load());
    else if (SUCCEEDED(hr) && data && g_giMouseHeld.load() && DiType(d) == DI8DEVTYPE_MOUSE) memset(data, 0, cb);
    return hr;
}
static HRESULT DiData(DiGetData orig, IDirectInputDevice8W* d, DWORD cb, LPDIDEVICEOBJECTDATA ev, LPDWORD n, DWORD fl) {
    const HRESULT hr = orig(d, cb, ev, n, fl);
    if (!SUCCEEDED(hr) || !n || (fl & DIGDD_PEEK)) return hr;
    if (ev && cb == sizeof(DIDEVICEOBJECTDATA) && g_scrUse.load() && DiType(d) == DI8DEVTYPE_KEYBOARD)
        *n = g_diGate.Data(ev, *n, g_smFocus.load());
    else if (g_giMouseHeld.load() && DiType(d) == DI8DEVTYPE_MOUSE) *n = 0;
    return hr;
}
static HRESULT STDMETHODCALLTYPE hkDiStateA(IDirectInputDevice8W* d, DWORD cb, LPVOID p) { return DiState(g_diOrigStateA, d, cb, p); }
static HRESULT STDMETHODCALLTYPE hkDiStateW(IDirectInputDevice8W* d, DWORD cb, LPVOID p) { return DiState(g_diOrigStateW, d, cb, p); }
static HRESULT STDMETHODCALLTYPE hkDiDataA(IDirectInputDevice8W* d, DWORD cb, LPDIDEVICEOBJECTDATA e, LPDWORD n, DWORD f) { return DiData(g_diOrigDataA, d, cb, e, n, f); }
static HRESULT STDMETHODCALLTYPE hkDiDataW(IDirectInputDevice8W* d, DWORD cb, LPDIDEVICEOBJECTDATA e, LPDWORD n, DWORD f) { return DiData(g_diOrigDataW, d, cb, e, n, f); }
// The functions behind a keyboard device of our own, one of each character set; A and W may share
// them, and a function is hooked once.
static void DiInstallKeyboardGate() {
    using Create = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    HMODULE dll = GetModuleHandleA("dinput8.dll");
    auto create = dll ? (Create)GetProcAddress(dll, "DirectInput8Create") : nullptr;
    if (!create) { Log("[screen] dinput8 not loaded - the game's keys stay live while the screen is used"); return; }
    for (int wide = 0; wide < 2; ++wide) {
        IUnknown* di = nullptr;
        IDirectInputDevice8W* dev = nullptr;
        if (FAILED(create(GetModuleHandleA(nullptr), DIRECTINPUT_VERSION, wide ? IID_IDirectInput8W : IID_IDirectInput8A, (void**)&di, nullptr)))
            continue;
        // A and W devices share CreateDevice's slot and GUID_SysKeyboard: the layout is the same.
        if (SUCCEEDED(((IDirectInput8W*)di)->CreateDevice(GUID_SysKeyboard, &dev, nullptr))) {
            void** vt = *(void***)dev;
            if (!wide) {
                g_diHooked[0] = vt[9], g_diHooked[1] = vt[10];
                InstallHook(vt[9], (void*)&hkDiStateA, (void**)&g_diOrigStateA, "dinput8 keyboard GetDeviceState(A)");
                InstallHook(vt[10], (void*)&hkDiDataA, (void**)&g_diOrigDataA, "dinput8 keyboard GetDeviceData(A)");
            } else {
                if (vt[9] != g_diHooked[0] &&
                    InstallHook(vt[9], (void*)&hkDiStateW, (void**)&g_diOrigStateW, "dinput8 keyboard GetDeviceState(W)"))
                    g_diHooked[2] = vt[9];
                if (vt[10] != g_diHooked[1] &&
                    InstallHook(vt[10], (void*)&hkDiDataW, (void**)&g_diOrigDataW, "dinput8 keyboard GetDeviceData(W)"))
                    g_diHooked[3] = vt[10];
            }
            dev->Release();
        }
        di->Release();
    }
    for (void* t : g_diHooked)
        if (t) MH_DisableHook(t);
}

// Typed keys and text pushed to the input block, and when: wiped 2 s later (hkWglSwapBuffers),
// time enough for MXB App to have read them. Render thread only.
static std::deque<std::pair<uint32_t, ULONGLONG>> g_diTyped;

// The input block (src/displayinput.h): made by whichever of the game and MXB App opens it first.
static uint8_t* DiView() {
    static uint8_t* view = nullptr;
    static bool tried = false;
    if (view || tried) return view;
    tried = true;
    HANDLE map = CreateFileMappingA(INVALID_HANDLE_VALUE, UserOnly(), PAGE_READWRITE, 0, (DWORD)displayinput::kBytes,
                                    displayinput::kMappingName);
    if (map) view = (uint8_t*)MapViewOfFile(map, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, displayinput::kBytes);
    Log("[screen] input block %s", view ? "open" : "not available");
    return view;
}

// This frame's messages against the screen where it is drawn now (`pm`: projection * its
// modelview). Like a window: a left drag on the grab bar or the rim moves it along its face, the
// bottom right corner sizes it, a right drag on the rim tilts and turns it, Ctrl+wheel sizes it.
// While it is used (\), what lands on the picture goes to MXB App as channel 5 input, with at
// most one move a frame while the cursor moves over it; while it is placed (F8 > V) all of it is
// the window. On the pause screen a screen on the bike is placed on its last ridden pose (PipSwap).
static void ScrMouse(const coachline::Mat4& pm, bool tablet) {
    std::vector<ScrMsg> q;
    { std::lock_guard<std::mutex> lk(g_smMutex); q.swap(g_smQueue); }
    coachline::Mat4 inv;
    const bool ok = coachline::Inverse(pm, inv);
    const bool use = !g_scrMove.load();
    // The tablet is part of the bike: only its picture takes the mouse, and it never moves.
    const float width = tablet ? floatscreen::kTabletWidth : floatscreen::Active(g_scr).width, hw = width / 2, hh = width / 4;
    auto at = [&](float nx, float ny, float* x, float* y) { return ok && floatscreen::Plane(inv.m, nx, ny, x, y); };
    // The window as drawn: the picture, its glass rim, the grab bar under it and the corner handle.
    auto onWindow = [&](float x, float y) { return !tablet && std::fabs(x) <= hw + 0.03f && y <= hh + 0.01f && y >= -hh - 0.03f; };
    // just outside the picture, so a click in the picture's own corner still goes to the page
    auto onCorner = [&](float x, float y) { return !tablet && std::fabs(x - hw) < 0.03f && std::fabs(y + hh) < 0.03f && (x > hw || y < -hh); };
    const float cnx = g_smNx.load(), cny = g_smNy.load();
    float cx = 0, cy = 0, cu = 0, cv = 0;
    const bool on = at(cnx, cny, &cx, &cy);
    const bool overPic = on && floatscreen::Uv(cx, cy, width, &cu, &cv);
    g_smHover.store(on && (tablet ? overPic : onWindow(cx, cy)));
    uint8_t* iv = use ? DiView() : nullptr;
    const uint8_t mods = ((GetKeyState(VK_SHIFT) & 0x8000) ? displayinput::kShift : 0) |
                         ((GetKeyState(VK_CONTROL) & 0x8000) ? displayinput::kCtrl : 0) |
                         ((GetKeyState(VK_MENU) & 0x8000) ? displayinput::kAlt : 0);
    auto push = [&](displayinput::Event e, float u, float v) {
        if (!iv) return;
        e.channel = floatscreen::kChannel, e.u = floatscreen::Clampf(u, 0, 1), e.v = floatscreen::Clampf(v, 0, 1), e.mods = mods;
        const uint32_t n = displayinput::Push(iv, e);
        if (e.kind >= displayinput::kKeyDown) g_diTyped.push_back({n, GetTickCount64()});
    };
    enum { kNone, kSlide, kSize, kTurn };
    static int drag = kNone;
    static float gx = 0, gy = 0, pnx = 0, pny = 0, lastNx = 2, lastNy = 2;
    static int held = -1;   // the button pressed on the picture, for MXB App
    floatscreen::Place p = floatscreen::Active(g_scr);
    bool keep = false;   // let go of a drag or sized it while using it: kept, as F8 keeps it
    for (const ScrMsg& m : q) {
        float x = 0, y = 0, u = cu, v = cv;
        const bool hit = at(m.nx, m.ny, &x, &y);
        const bool pic = use && hit && floatscreen::Uv(x, y, width, &u, &v);   // MXB App's part
        const bool frame = hit && onWindow(x, y) && !pic;                      // the window's own
        const int button = m.msg == WM_LBUTTONDOWN || m.msg == WM_LBUTTONUP ? 0 : m.msg == WM_RBUTTONDOWN || m.msg == WM_RBUTTONUP ? 1 : 2;
        displayinput::Event e{};
        switch (m.msg) {
        case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
            if (use) g_smFocus.store(pic);
            if (button == 0 && hit && onCorner(x, y)) drag = kSize;
            else if (button == 0 && frame) drag = kSlide, gx = x, gy = y;
            else if (button == 1 && frame) drag = kTurn, pnx = m.nx, pny = m.ny;
            else if (pic) {
                held = button;
                e.kind = displayinput::kDown, e.button = (uint8_t)button;
                push(e, u, v);
                Log("[screen] click at %.2f %.2f on the picture%s", u, v, iv ? "" : " (no input block)");
            }
            break;
        case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP:
            if (drag != kNone) {
                if (drag == kSlide && hit) floatscreen::Slide(p, x - gx, y - gy);
                drag = kNone, keep = use;
            } else if (held == button) {
                held = -1;
                e.kind = displayinput::kUp, e.button = (uint8_t)button;
                push(e, u, v);
            }
            break;
        case WM_MOUSEWHEEL:
            if (hit && onWindow(x, y) && (!use || (mods & displayinput::kCtrl))) {
                p.width *= std::pow(1.1f, (short)HIWORD(m.w) / 120.0f), g_scrSpot = -1, keep = use;
            } else if (overPic && use) {
                e.kind = displayinput::kWheel, e.wheel = (int16_t)HIWORD(m.w);
                push(e, cu, cv);
            }
            break;
        case WM_KEYDOWN: case WM_KEYUP:
            e.kind = m.msg == WM_KEYDOWN ? displayinput::kKeyDown : displayinput::kKeyUp, e.vk = (uint16_t)m.w;
            push(e, cu, cv);
            if (m.msg == WM_KEYDOWN && m.w == VK_ESCAPE) g_smFocus.store(false);
            break;
        case WM_CHAR:
            if (m.w < 32 || m.w == 127) break;   // Backspace, Enter, Tab and Esc go as keys
            {
                const wchar_t c = (wchar_t)m.w;
                WideCharToMultiByte(CP_UTF8, 0, &c, 1, e.text, sizeof(e.text) - 1, nullptr, nullptr);
            }
            e.kind = displayinput::kText;
            push(e, cu, cv);
            break;
        }
    }
    if (drag == kSlide && on) floatscreen::Slide(p, cx - gx, cy - gy);   // the grabbed spot back under the cursor
    if (drag == kSize && on) p.width = 2 * (std::fabs(cx) > 2 * std::fabs(cy) ? std::fabs(cx) : 2 * std::fabs(cy));
    if (drag == kTurn) p.yaw += (cnx - pnx) * 90, p.pitch += (cny - pny) * 90, pnx = cnx, pny = cny;
    if (drag != kNone) g_scrSpot = -1;
    floatscreen::Active(g_scr) = p = floatscreen::Clamped(p, !g_scr.bike);
    if (keep) {
        SaveOverlaySettings();
        Log("[screen] placed by mouse %s: %.3f right %.3f up %.3f ahead, pitch %.0f yaw %.0f, %.2f m wide",
            g_scr.bike ? "on the bike" : "in the view", p.right, p.up, p.ahead, p.pitch, p.yaw, p.width);
    }
    if (use && (overPic || held >= 0) && drag == kNone && (cnx != lastNx || cny != lastNy)) {   // the cursor moved, not the bike under it
        displayinput::Event e{};
        e.kind = displayinput::kMove;
        push(e, cu, cv);
    }
    lastNx = cnx, lastNy = cny;
    g_smGrab.store(drag != kNone || held >= 0);
}
static void LtRenderTickBody() {
    if (!g_ltLive.load(std::memory_order_relaxed)) return;
    static std::vector<LtFace> faces;
    static std::string lastKey;
    static uint64_t lastChanges = ~0ull;
    static std::map<GLuint, uint32_t> customSeq;   // face -> the channel frame it shows (0 = idle face)
    laptimer::View v;
    {
        std::lock_guard<std::mutex> lk(g_ltMutex);
        if (g_ltFaces.empty()) { lastChanges = ~0ull; customSeq.clear(); }
        if (g_ltFaces.empty() && !g_scrOn.load()) return;
        faces = g_ltFaces;
        double ahead = 0;
        if (g_simRunning.load(std::memory_order_relaxed) && g_ltSampleAt.QuadPart) {
            LARGE_INTEGER now, fq;
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&fq);
            ahead = double(now.QuadPart - g_ltSampleAt.QuadPart) / double(fq.QuadPart);
            if (ahead < 0 || ahead > 0.1) ahead = 0;   // no sample lately: hold the last time
        }
        v = g_ltLaps.view(ahead);
    }
    const std::string key = laptimer::Format(v.live) + laptimer::Format(v.last) + laptimer::Format(v.best) +
                            laptimer::Format(v.pb) + laptimer::Format(v.racebest) + laptimer::Position(v.pos, v.of);
    const uint64_t ch = g_ltChanges.load();
    const bool faceSetChanged = ch != lastChanges;
    if (faceSetChanged) {
        std::map<GLuint, uint32_t> keep;   // a face that is still there keeps its frame
        for (const LtFace& f : faces)
            if (f.kind == laptimer::K_CUSTOM) {
                auto it = customSeq.find(f.id);
                keep[f.id] = it == customSeq.end() ? ~0u : it->second;
            }
        customSeq.swap(keep);
    }
    const bool builtinDue = key != lastKey || faceSetChanged;
    // The web screen without MXB App: frostmod_display.exe beside this plugin renders a web page on
    // channel 5 and steps aside while MXB App runs, so the block keeps one writer. Started once, the
    // first time the tablet or the floating screen needs channel 5, in a job that ends it (and its
    // browser) with the game, however the game exits.
    static bool hostStarted = false;
    if (!hostStarted && (g_scrOn.load() || g_tabOn.load())) {
        hostStarted = true;
        char exe[MAX_PATH] = {0};
        GetModuleFileNameA(g_selfModule, exe, sizeof(exe));
        char* slash = strrchr(exe, '\\');
        if (slash) strcpy_s(slash + 1, exe + sizeof(exe) - (slash + 1), "frostmod_display.exe");
        HANDLE job = slash && GetFileAttributesA(exe) != INVALID_FILE_ATTRIBUTES ? CreateJobObjectA(nullptr, nullptr) : nullptr;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit = {};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        STARTUPINFOA si = {sizeof(si)};
        PROCESS_INFORMATION pi = {};
        // Suspended until it is in the job, so no browser process it starts can escape it. `job`
        // stays open: the game's exit closes it, and that ends the helper.
        if (job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit)) &&
            CreateProcessA(exe, nullptr, nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
            if (AssignProcessToJobObject(job, pi.hProcess)) ResumeThread(pi.hThread);
            else TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            Log("[display] web screen started (pid %lu)", pi.dwProcessId);
        } else if (job) {
            Log("[display] web screen not started: error %lu", GetLastError());
        }
    }
    uint8_t* dview = customSeq.empty() && !g_scrOn.load() ? nullptr : DfView();

    DfButtons(dview);

    // What each custom channel has new this frame, read once however many faces show it.
    struct Frame { uint32_t seq = 0; int w = 0, h = 0; std::vector<uint8_t> px; };
    static Frame frames[displayfeed::kChannels + 1];
    bool anyCustom = false;
    for (const LtFace& f : faces) {
        if (f.kind != laptimer::K_CUSTOM) continue;
        const uint32_t shown = customSeq[f.id];
        if (shown == ~0u) { anyCustom = true; continue; }   // new: idle face, or the current frame
        if (dview && displayfeed::Seq(dview, f.channel) != shown && displayfeed::Seq(dview, f.channel) != 0)
            anyCustom = true;
    }
    if (!builtinDue && !anyCustom) return;   // nothing new to show

    // glGet* waits for the driver's worker thread, so the unpack buffer is asked at most once a
    // second, and the binding is put back with glPushAttrib instead of being read.
    static uint64_t pboAskMs = 0;
    static GLint pbo = 0;
    if (GetTickCount64() - pboAskMs >= 1000) {
        pboAskMs = GetTickCount64();
        glGetIntegerv(0x88EF /*GL_PIXEL_UNPACK_BUFFER_BINDING*/, &pbo);
    }
    if (pbo != 0) return;   // the game has an unpack buffer bound: try again later
    lastKey = key; lastChanges = ch;
    glPushAttrib(GL_TEXTURE_BIT | GL_ENABLE_BIT | GL_SCISSOR_BIT | GL_COLOR_BUFFER_BIT);   // LtBlit's state too
    GLint fb[2] = {-1, -1};
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_SWAP_BYTES, GL_FALSE);
    glPixelStorei(GL_UNPACK_LSB_FIRST, GL_FALSE);
    static laptimer::Image im;
    bool read[displayfeed::kChannels + 1] = {};
    for (const LtFace& f : faces) {   // a deleted face is already gone (hkMdDeleteTex)
        if (f.kind != laptimer::K_CUSTOM) {
            if (!builtinDue) continue;
            laptimer::Render(im, f.w, f.h, v, f.kind);
            LtUpload(f, im);
            continue;
        }
        if (f.channel < 1 || f.channel > displayfeed::kChannels) continue;
        Frame& fr = frames[f.channel];
        if (dview && !read[f.channel]) {
            read[f.channel] = true;
            int w = 0, h = 0;
            if (const uint32_t s = displayfeed::Read(dview, displayfeed::kBytes, f.channel, fr.seq, fr.px, w, h))
                fr.seq = s, fr.w = w, fr.h = h;
        }
        uint32_t& shown = customSeq[f.id];
        if (fr.seq != 0 && fr.seq != shown) {
            if (!LtBlit(f, f.channel, fr.seq, fr.px, fr.w, fr.h, fb)) {
                laptimer::Scale(fr.px.data(), fr.w, fr.h, im, f.w, f.h);
                LtUpload(f, im);
            }
            shown = fr.seq;
        } else if (shown == ~0u) {   // nothing on the channel yet: show which one feeds it
            // unless animate.dlo (docs/ANIMATE.md) is in the game: it draws the face then
            char name[64];
            sprintf_s(name, "Local\\FrostModAnimate-%lu", GetCurrentProcessId());
            HANDLE lite = OpenMutexA(SYNCHRONIZE, FALSE, name);
            if (lite) CloseHandle(lite);
            else {
                laptimer::RenderCustomIdle(im, f.w, f.h, f.channel);
                LtUpload(f, im);
            }
            shown = 0;
        }
    }
    if (fb[0] >= 0) {
        using BindFb_t = void(APIENTRY*)(GLenum, GLuint);
        static auto bindFb = (BindFb_t)wglGetProcAddress("glBindFramebuffer");
        bindFb(0x8CA8 /*GL_READ_FRAMEBUFFER*/, (GLuint)fb[0]);
        bindFb(0x8CA9 /*GL_DRAW_FRAMEBUFFER*/, (GLuint)fb[1]);
    }
    glPopClientAttrib();
    glPopAttrib();
}

// Same-size re-specification. mxbikes.exe+0x2316D8 re-specifies a few textures with glTexImage2D
// every frame (in Sean's game a 1024x1024 and a 256x1024 one, ~890 MB/s), and each call makes the
// driver throw the storage away and allocate it again. When the bound level already has that
// size and internal format, the pixels go in with glTexSubImage2D instead; a call with no pixels
// only asked for fresh, undefined storage, so the old storage is kept.
struct TrSpec { GLsizei w, h; GLint ifmt; };
static std::mutex                            g_trMutex;
static std::unordered_map<uint64_t, TrSpec> g_trSpecs;   // (name << 8 | level) -> last glTexImage2D
static std::atomic<uint64_t>                 g_trInPlace{0}, g_trInPlaceBytes{0};
static uint64_t TrKey(GLuint id, GLint level) { return (uint64_t)id << 8 | (uint64_t)level; }

// The check costs a glGetIntegerv on every upload, and the game uploads these textures every
// frame. Under NVIDIA threaded optimization (which nvthreadopt=1 turns on) that call waits for
// the driver thread to empty its queue, which costs more than the re-allocation it saves.
// So the first kTrProbe checks are timed, and if they averaged above kTrProbeMaxUs, the check
// stops for the session and the game's uploads go through as they are.
static constexpr unsigned kTrProbe = 64;
static constexpr double   kTrProbeMaxUs = 20.0;
static std::atomic<bool>     g_trOff{false};
static std::atomic<unsigned> g_trProbeN{0};
static std::atomic<int64_t>  g_trProbeTicks{0};

// True when the glTexImage2D about to happen re-specifies the bound level exactly as it is.
// The driver's own width/height/compressed state is checked too: glCompressedTexImage2D and
// glCopyTexImage2D can change a level without passing through this hook.
static bool TrSameSpec(GLint level, GLint ifmt, GLsizei w, GLsizei h, GLuint* id) {
    GLint bound = 0;
    const bool probe = g_trProbeN.load(std::memory_order_relaxed) < kTrProbe;
    LARGE_INTEGER t0, t1;
    if (probe) QueryPerformanceCounter(&t0);
    glGetIntegerv(0x8069 /*GL_TEXTURE_BINDING_2D*/, &bound);
    if (probe) {
        QueryPerformanceCounter(&t1);
        const int64_t dt = t1.QuadPart - t0.QuadPart;
        const int64_t ticks = g_trProbeTicks.fetch_add(dt) + dt;
        if (g_trProbeN.fetch_add(1) + 1 == kTrProbe) {
            LARGE_INTEGER f;
            QueryPerformanceFrequency(&f);
            const double us = 1e6 * (double)ticks / (double)f.QuadPart / kTrProbe;
            if (us > kTrProbeMaxUs) g_trOff.store(true);
            Log("[texrespec] the bound-texture check takes %.1f us on average (%u uploads)%s", us, kTrProbe,
                us > kTrProbeMaxUs ? " - the driver queues GL on another thread, so asking costs more than "
                                     "re-allocating: same-size uploads go through as the game makes them"
                                   : "");
        }
    }
    *id = (GLuint)bound;
    if (!bound) return false;
    {
        std::lock_guard<std::mutex> lk(g_trMutex);
        auto it = g_trSpecs.find(TrKey(*id, level));
        if (it == g_trSpecs.end() || it->second.w != w || it->second.h != h || it->second.ifmt != ifmt) return false;
    }
    GLint cw = 0, ch = 0, comp = 1;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_WIDTH, &cw);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_HEIGHT, &ch);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, level, 0x86A1 /*GL_TEXTURE_COMPRESSED*/, &comp);
    return cw == w && ch == h && !comp;
}

static void APIENTRY hkMdTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h,
                                    GLint border, GLenum format, GLenum type, const void* px) {
    GLint use = ifmt;
    GLuint id = 0;
    bool face = false;
    if (g_ltLive.load(std::memory_order_relaxed)) {
        try { face = LtOnUpload(target, level, w, h, format, type, px); }
        catch (...) { g_ltLive.store(false); Log("[laptimer] error - lap timer off"); }
    }
    if (!face && g_tcLive.load(std::memory_order_relaxed)) {
        try {
            use = TcChoose(target, level, ifmt, w, h, border, format, type, px, _ReturnAddress(), &id);
        } catch (...) { use = ifmt; g_tcLive.store(false); Log("[texcompress] error - swapping off"); }
    }
    const bool track = !face && use == ifmt && target == GL_TEXTURE_2D && border == 0 && level >= 0 && level < 16 &&
                       !g_trOff.load(std::memory_order_relaxed);
    GLuint bound = 0;
    if (track) {
        bool same = false;
        try { same = TrSameSpec(level, ifmt, w, h, &bound); } catch (...) {}
        if (same) {
            GLint pbo = 0;
            if (!px) glGetIntegerv(0x88EF /*GL_PIXEL_UNPACK_BUFFER_BINDING*/, &pbo);
            if (px || pbo) g_mdoTexSub2D(target, level, 0, 0, w, h, format, type, px);
            g_trInPlace.fetch_add(1, std::memory_order_relaxed);
            g_trInPlaceBytes.fetch_add(memdiag::TransferBytes(format, type, w, h), std::memory_order_relaxed);
            static std::atomic<bool> told{false};
            if (!told.exchange(true)) {
                HMODULE m = nullptr;
                char mod[MAX_PATH] = "?";
                void* at = _ReturnAddress();
                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       (LPCSTR)at, &m))
                    GetModuleFileNameA(m, mod, sizeof(mod));
                const char* base = strrchr(mod, '\\');
                Log("[texrespec] tex %u %dx%d level %d re-specified at the same size from %s+0x%llX (%s) - "
                    "such uploads now update the texture in place", bound, w, h, level, base ? base + 1 : mod,
                    (unsigned long long)((uintptr_t)at - (uintptr_t)m), (px || pbo) ? "with pixels" : "no pixels");
            }
            return;
        }
    }
    if (use != ifmt && g_tcDebug.load(std::memory_order_relaxed)) {
        // Debug: errors already pending are the game's, not ours - drain and say so.
        for (int i = 0; i < 8; ++i) {
            const GLenum pre = glGetError();
            if (pre == GL_NO_ERROR) break;
            Log("[texcompress] note: GL error 0x%X was already pending before tex %u's upload", pre, id);
        }
    }
    g_mdoTexImage2D(target, level, use, w, h, border, format, type, px);
    if (use != ifmt && g_tcDebug.load(std::memory_order_relaxed)) {
        const GLenum err = glGetError();
        bool log;
        {
            std::lock_guard<std::mutex> lk(g_tcMutex);
            if (err != GL_NO_ERROR) { ++g_tcGlErrors; g_tcTable.Revert(id); }
            log = g_tcLogged++ < 2000;
        }
        if (err != GL_NO_ERROR) {
            Log("[texcompress] GL error 0x%X swapping tex %u level %d %dx%d to 0x%X - uploaded as given instead",
                err, id, level, w, h, (unsigned)use);
            g_mdoTexImage2D(target, level, ifmt, w, h, border, format, type, px);
            use = ifmt;
        } else if (log) {
            Log("[texcompress] tex %u level %d %dx%d 0x%X -> %s ok", id, level, w, h, (unsigned)ifmt,
                use == (GLint)texcompress::kDxt5 ? "DXT5" : "DXT1");
        }
    }
    if (track && bound) {
        try {
            std::lock_guard<std::mutex> lk(g_trMutex);
            g_trSpecs[TrKey(bound, level)] = {w, h, use};
        } catch (...) {}
    }
    if (g_mdLive.load(std::memory_order_relaxed))
        MdRecordLevel(target, level, (uint32_t)use, w, h, memdiag::LevelBytes((uint32_t)use, w, h), false);
}

// The texcompress line: what was swapped, what it saved, and why the rest was left.
static void TcReport(const char* why) {
    TcTally s[2]; uint64_t sk[texcompress::SK_COUNT], skb[texcompress::SK_COUNT], undone, errs;
    TcCaller callers[8];
    {
        std::lock_guard<std::mutex> lk(g_tcMutex);
        memcpy(callers, g_tcSubCallers, sizeof(callers));
        for (TcCaller& c : g_tcSubCallers) c = {};
        s[0] = g_tcSwapped[0]; s[1] = g_tcSwapped[1];
        memcpy(sk, g_tcSkip, sizeof(sk)); memcpy(skb, g_tcSkipBytes, sizeof(skb));
        undone = g_tcUndone; errs = g_tcGlErrors;
    }
    char line[700];
    int k = sprintf_s(line, "[texcompress] %s: swapped DXT1 %llu levels %.0f->%.0f MB, DXT5 %llu levels %.0f->%.0f MB "
                      "(saved %.0f MB) | undone by sub-image %llu | GL errors %llu | left as given (level 0):",
                      why, (unsigned long long)s[0].n, memdiag::MBu(s[0].raw), memdiag::MBu(s[0].dxt),
                      (unsigned long long)s[1].n, memdiag::MBu(s[1].raw), memdiag::MBu(s[1].dxt),
                      memdiag::MBu(s[0].raw - s[0].dxt + s[1].raw - s[1].dxt),
                      (unsigned long long)undone, (unsigned long long)errs);
    for (int i = 1; i < texcompress::SK_COUNT && k > 0 && k < (int)sizeof(line); ++i)
        if (sk[i]) k += sprintf_s(line + k, sizeof(line) - k, " %s %llu/%.0fMB", texcompress::SkipName(i),
                                  (unsigned long long)sk[i], memdiag::MBu(skb[i]));
    Log("%s", line);
    if (const uint64_t n = g_trInPlace.exchange(0))
        Log("[texrespec] %s: %llu same-size re-uploads done in place (%.0f MB)", why, (unsigned long long)n,
            memdiag::MBu(g_trInPlaceBytes.exchange(0)));
    for (const TcCaller& c : callers) {
        if (c.n < 10) continue;
        HMODULE m = nullptr;
        char mod[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)c.at, &m))
            GetModuleFileNameA(m, mod, sizeof(mod));
        const char* base = strrchr(mod, '\\');
        Log("[texcompress]   re-uploaded after sub-image: tex %u %dx%d x%llu from %s+0x%llX", c.id, c.w, c.h,
            (unsigned long long)c.n, base ? base + 1 : mod,
            (unsigned long long)((uintptr_t)c.at - (uintptr_t)m));
    }
}
static void APIENTRY hkMdCompTex2D(GLenum target, GLint level, GLenum ifmt, GLsizei w, GLsizei h,
                                   GLint border, GLsizei imageSize, const void* data) {
    g_mdoCompTex2D(target, level, ifmt, w, h, border, imageSize, data);
    if (g_mdLive.load(std::memory_order_relaxed))
        MdRecordLevel(target, level, (uint32_t)ifmt, w, h, imageSize > 0 ? (uint64_t)imageSize : 0, true);
}
static void APIENTRY hkMdTexSub2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
                                  GLenum format, GLenum type, const void* px) {
    if (g_tcLive.load(std::memory_order_relaxed) && target == GL_TEXTURE_2D) {
        GLint bound = 0;
        glGetIntegerv(0x8069 /*GL_TEXTURE_BINDING_2D*/, &bound);
        texcompress::Entry undo{};
        bool have = false;
        try {
            std::lock_guard<std::mutex> lk(g_tcMutex);
            if (const texcompress::Entry* e = g_tcTable.SubImage((uint32_t)bound)) { undo = *e; have = true; }
        } catch (...) { g_tcLive.store(false); }
        if (have) TcUndo(target, (GLuint)bound, undo);
    }
    g_mdoTexSub2D(target, level, x, y, w, h, format, type, px);
    if (g_mdLive.load(std::memory_order_relaxed)) {
        g_mdSubCalls.fetch_add(1, std::memory_order_relaxed);
        g_mdSubBytes.fetch_add(memdiag::TransferBytes(format, type, w, h), std::memory_order_relaxed);
    }
}
static void APIENTRY hkMdDeleteTex(GLsizei n, const GLuint* ids) {
    if (g_ltLive.load(std::memory_order_relaxed) && g_ltCount.load(std::memory_order_relaxed) && ids && n > 0 && n < (1 << 20)) {
        try { LtOnDelete(n, ids); } catch (...) { g_ltLive.store(false); }
    }
    // Recorded first, while the names still mean what the game meant by them.
    if (g_mdLive.load(std::memory_order_relaxed) && ids && n > 0 && n < (1 << 20)) {
        try {
            std::lock_guard<std::mutex> lk(g_mdMutex);
            for (GLsizei i = 0; i < n; ++i) g_mdTracker.DeleteTexture(ids[i]);
        } catch (...) { g_mdLive.store(false); }
    }
    if (g_tcLive.load(std::memory_order_relaxed) && ids && n > 0 && n < (1 << 20)) {
        std::lock_guard<std::mutex> lk(g_tcMutex);
        for (GLsizei i = 0; i < n; ++i) g_tcTable.Delete(ids[i]);
    }
    if (ids && n > 0 && n < (1 << 20)) {
        std::lock_guard<std::mutex> lk(g_trMutex);
        if (!g_trSpecs.empty())
            for (GLsizei i = 0; i < n; ++i)
                for (GLint l = 0; l < 16; ++l) g_trSpecs.erase(TrKey(ids[i], l));
    }
    g_mdoDeleteTex(n, ids);
}
static void APIENTRY hkMdBufferData(GLenum target, ptrdiff_t size, const void* data, GLenum usage) {
    g_mdoBufferData(target, size, data, usage);
    if (g_mdLive.load(std::memory_order_relaxed)) {
        const GLuint id = MdBoundBuffer(target);
        try {
            std::lock_guard<std::mutex> lk(g_mdMutex);
            g_mdTracker.BufferData(id, (int64_t)size);
        } catch (...) { g_mdLive.store(false); }
    }
}
static void APIENTRY hkMdDeleteBufs(GLsizei n, const GLuint* ids) {
    if (g_mdLive.load(std::memory_order_relaxed) && ids && n > 0 && n < (1 << 20)) {
        try {
            std::lock_guard<std::mutex> lk(g_mdMutex);
            for (GLsizei i = 0; i < n; ++i) g_mdTracker.DeleteBuffer(ids[i]);
        } catch (...) { g_mdLive.store(false); }
    }
    g_mdoDeleteBufs(n, ids);
}

// memdiag=1 / texcompress=1 (and texcompress's knobs) in frostmod_radar.cfg, read on their
// own because the hooks must go in before LoadOverlaySettings runs. True if either is on.
static bool MdFlagSet() {
    char p[MAX_PATH]; OverlaySettingsPath(p, sizeof(p)); if (!p[0]) return false;
    FILE* f = nullptr; if (fopen_s(&f, p, "r") || !f) return false;
    char line[128]; int v = 0;
    while (fgets(line, sizeof(line), f)) {
        if      (sscanf_s(line, "memdiag=%d", &v) == 1) g_memDiag.store(v != 0);
        else if (sscanf_s(line, "texcompress=%d", &v) == 1) g_texCompress.store(v != 0);
        else if (sscanf_s(line, "texcompressdebug=%d", &v) == 1) g_tcDebug.store(v != 0);
        else if (sscanf_s(line, "texcompressmin=%d", &v) == 1 && v >= 4 && v <= 16384) g_tcMinDim.store(v);
        else if (sscanf_s(line, "laptimer=%d", &v) == 1) g_ltOn.store(v != 0);
        else if (sscanf_s(line, "laptimerdebug=%d", &v) == 1) g_ltDebug.store(v != 0);
        else if (sscanf_s(line, "laptimerperf=%d", &v) == 1) g_ltPerf.store(v != 0);
    }
    fclose(f);
    return g_memDiag.load() || g_texCompress.load();
}
static bool LtFlagSet() {
    MdFlagSet();   // the same file; a missing file leaves the lap timer on
    return g_ltOn.load();
}

// One report: the process counters, the GL totals, and (when asked, or when the texture
// totals moved) the breakdown by size and by internal format.
static void MdReport(const char* why, bool detail) {
    static int64_t lastTex = -1;
    memdiag::Snapshot s;
    try {
        std::lock_guard<std::mutex> lk(g_mdMutex);
        s = g_mdTracker.Snap();
    } catch (...) { return; }
    s.subUploaded = g_mdSubBytes.load(std::memory_order_relaxed);
    PROCESS_MEMORY_COUNTERS_EX pmc = {};
    pmc.cb = sizeof(pmc);
    const bool havePmc = GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc)) != 0;
    const double gl = memdiag::MB(s.texLive.bytes + s.bufLive.bytes);
    const double priv = havePmc ? (double)pmc.PrivateUsage / (1024.0 * 1024.0) : 0.0;
    Log("[memdiag] %s: process private=%.0f MB workingset=%.0f MB pagefile=%.0f MB | GL live tex+buf=%.0f MB "
        "(%.0f%% of private)%s",
        why, priv, havePmc ? (double)pmc.WorkingSetSize / (1024.0 * 1024.0) : 0.0,
        havePmc ? (double)pmc.PagefileUsage / (1024.0 * 1024.0) : 0.0, gl,
        priv > 0 ? 100.0 * gl / priv : 0.0, g_mdLive.load() ? "" : " [recording stopped after an error]");
    char line[900];
    memdiag::FormatSummary(s, line, sizeof(line));
    Log("[memdiag]   %s sub calls=%llu", line, (unsigned long long)g_mdSubCalls.load(std::memory_order_relaxed));
    if (detail || s.texLive.bytes != lastTex) {
        memdiag::FormatDetail(s, line, sizeof(line));
        Log("[memdiag]   %s", line);
    }
    lastTex = s.texLive.bytes;
}

// Every 10 s, and when the track changes (EventInit / RaceEvent in the plugin copy, the
// mirrored session block in the injected one - both land in the crash context's track).
static std::atomic<bool> g_mdQuit{false};
static HANDLE            g_mdThread = nullptr;

static DWORD WINAPI MdThread(LPVOID) {
    char last[96] = {0};
    uint64_t next = GetTickCount64() + 10000;
    while (!g_mdQuit.load()) {
        // Sliced so Shutdown does not wait a whole second for us.
        for (int slept = 0; slept < 1000 && !g_mdQuit.load(); slept += 250) Sleep(250);
        if (g_mdQuit.load()) break;
        char track[96];
        memcpy(track, frostmod::crash::TheContext().track, sizeof(track));
        track[sizeof(track) - 1] = 0;
        if (strcmp(track, last) != 0) {
            strcpy_s(last, track);
            if (track[0]) {
                char why[128];
                sprintf_s(why, "track load '%s'", track);
                if (g_memDiag.load()) MdReport(why, true);
                if (g_texCompress.load()) TcReport(why);
                next = GetTickCount64() + 10000;
                continue;
            }
        }
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 10000;
            if (g_memDiag.load()) MdReport("10s", false);
            static uint64_t tcSeen = 0;   // texcompress: only when something was decided
            const uint64_t tc = g_tcChanges.load(std::memory_order_relaxed);
            if (g_texCompress.load() && tc != tcSeen) { tcSeen = tc; TcReport("10s"); }
        }
    }
    return 0;
}

static void MdStop(bool canBlock) {
    g_mdQuit.store(true);
    if (g_mdThread && canBlock) {
        WaitForSingleObject(g_mdThread, 2000);
        CloseHandle(g_mdThread);
        g_mdThread = nullptr;
    }
}

// At Init: the three OPENGL32 exports the game imports, and the reporting thread.
static void MdInstallCore() {
    const bool md = MdFlagSet(), lt = LtFlagSet();
    if (!md && !lt) { Log("[laptimer] off (laptimer=0)"); return; }
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    if (!gl) { Log("[memdiag] opengl32 not loaded - memdiag / texcompress / laptimer off"); return; }
    if (g_texCompress.load()) {
        // Only uploads from the game itself are swapped: plugin HUD textures stay as they are.
        HMODULE exe = GetModuleHandleA(nullptr);
        MODULEINFO mi = {};
        if (exe && GetModuleInformation(GetCurrentProcess(), exe, &mi, sizeof(mi))) {
            g_tcExeLo = (uintptr_t)mi.lpBaseOfDll;
            g_tcExeHi = g_tcExeLo + mi.SizeOfImage;
        }
        g_tcTable.SetMinDim(g_tcMinDim.load());
        g_tcLive.store(g_tcExeHi != 0);
        Log("[texcompress] ON (texcompress=1): raw RGB/RGBA textures from mxbikes.exe, power of two, "
            ">= %d px a side, uploaded with pixels -> DXT1 (opaque) / DXT5 (alpha)%s", g_tcTable.MinDim(),
            g_tcDebug.load() ? "; debug: glGetError after each swap" : "");
    }
    int ok = 0;
    if (auto p = GetProcAddress(gl, "glTexImage2D"))
        ok += InstallHook((void*)p, (void*)&hkMdTexImage2D, (void**)&g_mdoTexImage2D, "memdiag opengl32!glTexImage2D");
    if (auto p = GetProcAddress(gl, "glTexSubImage2D"))
        ok += InstallHook((void*)p, (void*)&hkMdTexSub2D, (void**)&g_mdoTexSub2D, "memdiag opengl32!glTexSubImage2D");
    if (auto p = GetProcAddress(gl, "glDeleteTextures"))
        ok += InstallHook((void*)p, (void*)&hkMdDeleteTex, (void**)&g_mdoDeleteTex, "memdiag opengl32!glDeleteTextures");
    if (lt) {
        g_ltLive.store(ok == 3);
        Log("[laptimer] %s", ok == 3 ? "on: model parts textured with a frost_* template show the lap data"
                                     : "off: the texture hooks did not all go in");
    }
    if (!md) return;
    if (!g_mdThread) g_mdThread = CreateThread(nullptr, 0, MdThread, nullptr, 0, nullptr);
    if (!g_memDiag.load()) return;
    g_mdLive.store(true);
    Log("[memdiag] ON (memdiag=1): %d of 3 texture hooks in; the ARB entry points follow on the "
        "first frame. Reports every 10 s and on track load. Textures uploaded before this line "
        "are not counted (their deletes show as 'untracked').", ok);
}

// First frame, render thread, context current: the extension entry points by the names the
// game asks for. A pointer we already hooked under another name is not hooked twice.
static void MdRenderTick() {
    static bool done = false;
    if (done || !g_mdLive.load(std::memory_order_relaxed)) return;
    done = true;
    struct H { const char* n; void* d; void** o; };
    const H hs[] = {{"glCompressedTexImage2DARB", (void*)&hkMdCompTex2D, (void**)&g_mdoCompTex2D},
                    {"glBufferDataARB", (void*)&hkMdBufferData, (void**)&g_mdoBufferData},
                    {"glDeleteBuffersARB", (void*)&hkMdDeleteBufs, (void**)&g_mdoDeleteBufs}};
    void* made[3] = {};
    int ok = 0;
    for (int i = 0; i < 3; ++i) {
        void* t = (void*)wglGetProcAddress(hs[i].n);
        // Drivers report a missing entry as 0, 1, 2, 3 or -1.
        if (reinterpret_cast<uintptr_t>(t) <= 3 || t == (void*)-1) {
            Log("[memdiag] %s not available from the driver - not counted", hs[i].n);
            continue;
        }
        bool dup = false;
        for (void* m : made) dup = dup || m == t;
        if (dup) continue;
        char name[96];
        sprintf_s(name, "memdiag %s", hs[i].n);
        if (InstallHook(t, hs[i].d, hs[i].o, name)) { made[i] = t; ++ok; }
    }
    Log("[memdiag] %d of 3 driver entry points hooked", ok);
    MdReport("first frame", true);
}

// ===========================================================================
// SHADERS  -  upgraded material shading in the game's own GLSL (opt-in: shaders=1)
//
// src/shaderup.h has the what and the why; this is the plumbing. Nothing here runs unless
// frostmod_radar.cfg says shaders=1 and the F8 menu has its row.
//
// HOW A SOURCE IS SWAPPED. The game resolves glShaderSourceARB, glCompileShaderARB and
// glLinkProgramARB through wglGetProcAddress once, when it makes its GL context, and builds
// every program right after. With shaders=1 we hook opengl32!wglGetProcAddress at load; when
// the game asks for one of those three, the driver function it is about to be handed gets an
// inline hook (MinHook), the way memdiag hooks its ARB entry points. Then:
//   glShaderSourceARB  hashes the source. A kKnown[] hash gets the upgraded text; anything
//                      else goes through untouched. Every source is remembered by shader name.
//   glCompileShaderARB an upgraded shader that does not compile is put back to the game's own
//                      text and compiled again, and the driver's log goes to frostmod.log.
//   glLinkProgramARB   a program that does not link with an upgraded shader in it is put back
//                      the same way and linked again. After a good link the uniform locations
//                      are kept: they are the ones the game is about to ask for, once, and keep.
// The game never checks a status itself, so a fallback here is the only one there is.
//
// LATE START. Injected after the game made its programs, the hooks go in on the first frame
// instead (same three names, same detours) and the existing programs are found by walking the
// small handle space once (glGetObjectParameterivARB answers only for live objects). They are
// then switched exactly like the live A/B below.
//
// THE LIVE A/B (shaderkey=, Ctrl+Shift+S; or F8 > S, which also saves). Switching a running
// program means re-sourcing its fragment shader and relinking it, on the render thread,
// between frames. A relink resets every uniform and may move them, and the game asked for the
// locations once. So: every active uniform's value is read first and written back after; every
// vertex attribute is bound to the location it had; and the new link must keep every uniform
// where the game believes it is (shaderup::LocationsCompatible) or the program is put back as
// it was. tools/shaderlab replays this offline for every known source: all keep their
// locations with the default shaderfresnel=80 (shaderup.h says why not 100).
//
// THE COLOUR GRADE (grade=1, needs shaders=1; off by default). One extra pass in our
// wglSwapBuffers hook, before FrostMod's own overlay: the back buffer is copied to a texture and
// drawn back through brightness / contrast / saturation (gradebright= gradecontrast= gradesat=).
// Kept to those three on purpose: a modder is writing a full grading plugin, and this is not it.
// ===========================================================================
namespace su {

using SourceFn  = void(APIENTRY*)(GLuint, GLsizei, const char* const*, const GLint*);
using CompileFn = void(APIENTRY*)(GLuint);
using LinkFn    = void(APIENTRY*)(GLuint);

constexpr GLuint kScanMax        = 4096;     // handles walked on a late start
constexpr GLenum kSourceLength   = 0x8B88;   // GL_OBJECT_SHADER_SOURCE_LENGTH_ARB
constexpr GLenum kFragmentShader = 0x8B30;

// The three detoured entry points: the trampolines (what calling the real one means).
static SourceFn  g_oSource  = nullptr;
static CompileFn g_oCompile = nullptr;
static LinkFn    g_oLink    = nullptr;
static void*     g_hookedAt[3] = {};          // driver addresses, so none is hooked twice
static std::atomic<int> g_hooked{0};          // how many of the three are in

// Everything else, resolved with a context current (render thread, or inside the link hook).
// gl.source / gl.compile / gl.link are pointed at the trampolines once the hooks are in, so our
// own calls never come back through the detours.
static shaderswitch::Api g_gl;
static std::atomic<bool> g_resolved{false};
using CreateShFn = GLuint(APIENTRY*)(GLenum);
using CreatePrFn = GLuint(APIENTRY*)(void);
using AttachFn   = void(APIENTRY*)(GLuint, GLuint);
using U1iFn      = void(APIENTRY*)(GLint, GLint);
using U3fFn      = void(APIENTRY*)(GLint, GLfloat, GLfloat, GLfloat);
using ActTexFn   = void(APIENTRY*)(GLenum);
using GetSrcFn   = void(APIENTRY*)(GLuint, GLsizei, GLsizei*, char*);
static CreateShFn g_createSh = nullptr;  static CreatePrFn g_createPr = nullptr;
static AttachFn   g_attach = nullptr;    static U1iFn      g_u1i = nullptr;
static U3fFn      g_u3f = nullptr;       static ActTexFn   g_activeTex = nullptr;
static GetSrcFn   g_getSource = nullptr;

using GetProc_t = PROC(WINAPI*)(LPCSTR);
static GetProc_t g_oGetProc = nullptr;        // opengl32!wglGetProcAddress, once hooked

struct Shader {
    std::string            orig;              // the game's own text
    const shaderup::Known* known = nullptr;   // its table row, if any
    bool                   upgraded = false;  // what the driver holds now
};
struct Program {
    std::vector<shaderup::Loc> game;          // the locations the game asked for and kept
};
static std::mutex                 g_mx;       // the game may build on another thread
static std::map<GLuint, Shader>   g_shaders;
static std::map<GLuint, Program>  g_programs;
static std::set<uint64_t>         g_unknownLogged;
static std::atomic<bool> g_live{false};       // upgraded is what new and switched programs get
static std::atomic<bool> g_want{false};       // hooks wanted (shaders=1 at load, or turned on)
static std::atomic<int>  g_swapped{0};        // sources upgraded as the game compiled them
static std::atomic<int>  g_fallbacks{0};      // upgrades put back after a failure
static bool              g_scanned = false;   // existing programs adopted (late start)

static void* Proc(const char* name) {
    void* p = g_oGetProc ? (void*)g_oGetProc(name) : (void*)wglGetProcAddress(name);
    const uintptr_t v = reinterpret_cast<uintptr_t>(p);
    return (v <= 3 || p == (void*)-1) ? nullptr : p;   // drivers report a miss as 0..3 or -1
}

// After the hooks: our own source/compile/link calls go to the driver, not the detours.
static void UseTrampolines() {
    if (g_oSource) g_gl.source = g_oSource;
    if (g_oCompile) g_gl.compile = g_oCompile;
    if (g_oLink) g_gl.link = g_oLink;
}

static bool Resolve() {
    if (g_resolved.load()) return true;
    bool ok = g_gl.Load(Proc);
    g_createSh  = (CreateShFn)Proc("glCreateShaderObjectARB");
    g_createPr  = (CreatePrFn)Proc("glCreateProgramObjectARB");
    g_attach    = (AttachFn)Proc("glAttachObjectARB");
    g_u1i       = (U1iFn)Proc("glUniform1iARB");
    g_u3f       = (U3fFn)Proc("glUniform3fARB");
    g_activeTex = (ActTexFn)Proc("glActiveTextureARB");
    g_getSource = (GetSrcFn)Proc("glGetShaderSourceARB");
    ok = ok && g_createSh && g_createPr && g_attach && g_u1i && g_u3f && g_activeTex && g_getSource;
    if (!ok) {
        static bool said = false;
        if (!said) { said = true; Log("[shaders] the driver lacks an ARB shader-object entry point - staying off"); }
        return false;
    }
    UseTrampolines();
    g_resolved.store(true);
    return true;
}

static void DrainErrors() { for (int i = 0; i < 32 && glGetError() != GL_NO_ERROR; ++i) {} }

// ---- the three detours -------------------------------------------------------------------------
static void APIENTRY hkSource(GLuint sh, GLsizei count, const char* const* str, const GLint* len) {
    if (g_unloading.load() || !str || count <= 0) { g_oSource(sh, count, str, len); return; }
    std::string src;
    for (GLsizei i = 0; i < count; ++i) {
        if (!str[i]) continue;
        if (len && len[i] >= 0) src.append(str[i], (size_t)len[i]);
        else src.append(str[i]);
    }
    const shaderup::Known* k = shaderup::Find(shaderup::Hash(src), src.size());
    shaderup::Result r;
    if (k && g_live.load()) r = shaderup::Upgrade(src, *k, g_suCfg);
    {
        std::lock_guard<std::mutex> lk(g_mx);
        Shader& s = g_shaders[sh];
        s.orig = src; s.known = k; s.upgraded = r.ok;
        // A material shader we do not know: say so once, so a new game build shows in the log.
        if (!k && src.find("gl_FrontMaterial.shininess") != std::string::npos && src.find("fm_spec(") == std::string::npos &&
            g_unknownLogged.insert(shaderup::Hash(src)).second)
            Log("[shaders] a material shader we do not know (hash %016llx, %zu bytes) - left as the game wrote it",
                (unsigned long long)shaderup::Hash(src), src.size());
    }
    if (k && g_live.load() && !r.ok)
        Log("[shaders] %s (%016llx) not upgraded: %s - left as the game wrote it", k->label,
            (unsigned long long)k->hash, r.why);
    if (r.ok) {
        g_swapped.fetch_add(1);
        Log("[shaders] shader %u: %s (%016llx) upgraded", sh, k->label, (unsigned long long)k->hash);
        const char* p = r.out.c_str();
        g_oSource(sh, 1, &p, nullptr);
        return;
    }
    g_oSource(sh, count, str, len);
}

static void APIENTRY hkCompile(GLuint sh) {
    g_oCompile(sh);
    if (g_unloading.load()) return;
    std::string orig;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_shaders.find(sh);
        if (it == g_shaders.end() || !it->second.upgraded) return;
        orig = it->second.orig;
    }
    if (!Resolve() || shaderswitch::Status(g_gl, sh, shaderswitch::kCompileStatus)) return;
    Log("[shaders] shader %u: the upgrade did not compile, the game's own is back. Driver: %s", sh,
        shaderswitch::InfoLog(g_gl, sh).c_str());
    shaderswitch::SetSource(g_gl, sh, orig);
    g_oCompile(sh);
    std::lock_guard<std::mutex> lk(g_mx);
    g_shaders[sh].upgraded = false;
    g_fallbacks.fetch_add(1);
}

static void APIENTRY hkLink(GLuint p) {
    g_oLink(p);
    if (g_unloading.load() || !Resolve()) return;
    if (!shaderswitch::Status(g_gl, p, shaderswitch::kLinkStatus)) {
        std::vector<std::pair<GLuint, std::string>> back;
        {
            std::lock_guard<std::mutex> lk(g_mx);
            for (GLuint sh : shaderswitch::Attached(g_gl, p)) {
                auto it = g_shaders.find(sh);
                if (it != g_shaders.end() && it->second.upgraded) {
                    back.push_back({sh, it->second.orig});
                    it->second.upgraded = false;
                }
            }
        }
        if (back.empty()) return;   // the game's own program failed; not ours to explain
        Log("[shaders] program %u did not link upgraded, the game's own shaders are back. Driver: %s", p,
            shaderswitch::InfoLog(g_gl, p).c_str());
        for (auto& b : back) { shaderswitch::SetSource(g_gl, b.first, b.second); g_oCompile(b.first); }
        g_oLink(p);
        g_fallbacks.fetch_add((int)back.size());
        if (!shaderswitch::Status(g_gl, p, shaderswitch::kLinkStatus)) return;
    }
    auto locs = shaderswitch::Locations(g_gl, p);
    std::lock_guard<std::mutex> lk(g_mx);
    g_programs[p].game = std::move(locs);
}

// One of the three names, hooked once at the driver address it resolves to.
static void HookOne(const char* name, void* target) {
    struct H { const char* n; void* d; void** o; };
    static const H hs[3] = {{"glShaderSourceARB", (void*)&hkSource, (void**)&g_oSource},
                            {"glCompileShaderARB", (void*)&hkCompile, (void**)&g_oCompile},
                            {"glLinkProgramARB", (void*)&hkLink, (void**)&g_oLink}};
    static std::mutex hookMx;
    if (!name || !target || !g_want.load()) return;
    std::lock_guard<std::mutex> lk(hookMx);
    for (int i = 0; i < 3; ++i) {
        if (strcmp(name, hs[i].n) != 0) continue;
        if (g_hookedAt[i]) return;                    // already in
        char label[64]; sprintf_s(label, "shaders %s", hs[i].n);
        if (InstallHook(target, hs[i].d, hs[i].o, label)) {
            g_hookedAt[i] = target;
            g_hooked.fetch_add(1);
            if (g_resolved.load()) UseTrampolines();
        }
        return;
    }
}

static PROC WINAPI hkGetProc(LPCSTR name) {
    PROC p = g_oGetProc(name);
    // Only the three names, and only while the feature is wanted.
    if (p && name && !g_unloading.load() && g_want.load() && g_hooked.load() < 3 &&
        name[0] == 'g' && name[1] == 'l' && strstr(name, "ARB"))
        HookOne(name, (void*)p);
    return p;
}

// The first frame (or the first switch-on): put in whichever of the three are missing.
static bool EnsureHooks() {
    if (g_hooked.load() == 3) return true;
    for (const char* n : {"glShaderSourceARB", "glCompileShaderARB", "glLinkProgramARB"})
        if (void* p = Proc(n)) HookOne(n, p);
    if (g_hooked.load() != 3) {
        Log("[shaders] only %d of 3 shader entry points could be hooked - staying off", g_hooked.load());
        return false;
    }
    UseTrampolines();
    return true;
}

// Late start: the programs the game made before our hooks, found by handle.
static void Scan() {
    if (g_scanned) return;
    g_scanned = true;
    int programs = 0, adopted = 0;
    for (GLuint h = 1; h <= kScanMax; ++h) {
        if (!shaderswitch::IsProgram(g_gl, h)) continue;   // a dead handle only sets an error
        ++programs;
        {
            std::lock_guard<std::mutex> lk(g_mx);
            if (g_programs.count(h)) continue;
        }
        Program pr; pr.game = shaderswitch::Locations(g_gl, h);
        std::lock_guard<std::mutex> lk(g_mx);
        g_programs[h] = std::move(pr);
        for (GLuint sh : shaderswitch::Attached(g_gl, h)) {
            if (g_shaders.count(sh)) continue;
            GLint n = 0; g_gl.param(sh, kSourceLength, &n);
            if (n <= 1 || n > 65536) continue;
            std::string src((size_t)n, '\0'); GLsizei got = 0;
            g_getSource(sh, n, &got, &src[0]);
            src.resize(got > 0 ? (size_t)got : 0);
            Shader s; s.orig = src; s.known = shaderup::Find(shaderup::Hash(src), src.size());
            g_shaders[sh] = std::move(s);
            ++adopted;
        }
    }
    DrainErrors();
    Log("[shaders] %d program(s) live, %d shader source(s) the hooks had not seen adopted", programs, adopted);
}

// Switch one program's upgradable shaders to `on`. -1 refused (left as it was), 0 nothing to
// do, 1 switched.
static int Switch(GLuint p, bool on) {
    if (!shaderswitch::IsProgram(g_gl, p)) return 0;   // the game deleted it
    std::vector<shaderswitch::Change> ch;
    std::vector<shaderup::Loc> game;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        auto pit = g_programs.find(p);
        if (pit == g_programs.end()) return 0;
        game = pit->second.game;
        for (GLuint sh : shaderswitch::Attached(g_gl, p)) {
            auto it = g_shaders.find(sh);
            if (it == g_shaders.end() || !it->second.known || it->second.upgraded == on) continue;
            const Shader& s = it->second;
            auto r = shaderup::Upgrade(s.orig, *s.known, g_suCfg);
            if (on && r.ok) ch.push_back({sh, r.out, s.orig});
            else if (!on) ch.push_back({sh, s.orig, r.ok ? r.out : s.orig});
        }
    }
    if (ch.empty()) return 0;
    std::string why;
    const auto out = shaderswitch::Relink(g_gl, p, ch, game, &why);
    if (out != shaderswitch::Outcome::Switched) {
        Log("[shaders] program %u could not be switched %s (%s); %s", p, on ? "on" : "off", why.c_str(),
            out == shaderswitch::Outcome::Refused ? "left as it was"
                                                  : "AND DID NOT GO BACK CLEANLY - restart the game");
        g_fallbacks.fetch_add(1);
        return -1;
    }
    std::lock_guard<std::mutex> lk(g_mx);
    for (const auto& c : ch) g_shaders[c.shader].upgraded = on;
    return 1;
}

// Switch every program we know of. Render thread, context current, between frames.
static void SetLive(bool on, bool quiet = false) {
    if (!Resolve()) return;
    if (on && !EnsureHooks()) return;
    g_live.store(on);
    Scan();   // once: anything built before the hooks
    std::vector<GLuint> ps;
    { std::lock_guard<std::mutex> lk(g_mx); for (auto& kv : g_programs) ps.push_back(kv.first); }
    int sw = 0, bad = 0;
    for (GLuint p : ps) { const int r = Switch(p, on); sw += r > 0; bad += r < 0; }
    DrainErrors();
    if (!quiet || sw || bad)
        Log("[shaders] %s: %d program(s) switched, %d left as they were",
            on ? "upgraded shading ON" : "the game's own shading", sw, bad);
}

// ---- the colour grade -------------------------------------------------------------------------
static GLuint g_gradeProg = 0, g_gradeTex = 0;
static GLint  g_gradeLocFrame = -1, g_gradeLocGrade = -1;
static int    g_gradeW = 0, g_gradeH = 0;
static bool   g_gradeFailed = false;

static bool GradeInit() {
    if (g_gradeProg) return true;
    if (g_gradeFailed || !Resolve()) return false;
    const GLuint fs = g_createSh(kFragmentShader);
    shaderswitch::SetSource(g_gl, fs, shaderup::GradeFragmentSource());   // never through hkSource
    g_gl.compile(fs);
    if (!shaderswitch::Status(g_gl, fs, shaderswitch::kCompileStatus)) {
        Log("[shaders] grade pass did not compile (%s) - grade off", shaderswitch::InfoLog(g_gl, fs).c_str());
        g_gradeFailed = true; DrainErrors(); return false;
    }
    const GLuint p = g_createPr();
    g_attach(p, fs);
    g_gl.link(p);
    if (!shaderswitch::Status(g_gl, p, shaderswitch::kLinkStatus)) {
        Log("[shaders] grade pass did not link (%s) - grade off", shaderswitch::InfoLog(g_gl, p).c_str());
        g_gradeFailed = true; DrainErrors(); return false;
    }
    g_gradeProg = p;
    g_gradeLocFrame = g_gl.uLoc(p, "fm_frame");
    g_gradeLocGrade = g_gl.uLoc(p, "fm_grade");
    Log("[shaders] grade pass ready (brightness %d%%, contrast %d%%, saturation %d%%)", g_suCfg.bright,
        g_suCfg.contrast, g_suCfg.sat);
    return true;
}

// The back buffer, graded in place. From the wglSwapBuffers hook, before our overlay.
static void GradePass() {
    if (!g_want.load() || !g_live.load() || !g_suCfg.grade || shaderup::GradeIsIdentity(g_suCfg) ||
        g_unloading.load())
        return;
    // glGetIntegerv is a driver round trip; the viewport and the bound framebuffer are asked
    // every 32nd frame, like the overlay does.
    static GLint vp[4] = {0, 0, 0, 0}, fbo = 0;
    static unsigned age = 0;
    if (vp[2] <= 0 || (age++ & 31) == 0) {
        glGetIntegerv(GL_VIEWPORT, vp);
        glGetIntegerv(0x8CA6 /* GL_FRAMEBUFFER_BINDING_EXT */, &fbo);
    }
    if (vp[2] <= 0 || vp[3] <= 0 || fbo != 0 || !GradeInit()) return;
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    g_activeTex(0x84C0 /* GL_TEXTURE0 */);
    if (!g_gradeTex) glGenTextures(1, &g_gradeTex);
    glBindTexture(GL_TEXTURE_2D, g_gradeTex);
    if (g_gradeW != vp[2] || g_gradeH != vp[3]) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, vp[2], vp[3], 0, GL_RGB, GL_UNSIGNED_BYTE, nullptr);
        g_gradeW = vp[2]; g_gradeH = vp[3];
    }
    glReadBuffer(GL_BACK);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, vp[0], vp[1], vp[2], vp[3]);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_ALPHA_TEST); glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST); glDisable(GL_SCISSOR_TEST); glDisable(GL_FOG); glDisable(GL_LIGHTING);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE); glDepthMask(GL_FALSE);
    glMatrixMode(GL_PROJECTION); glPushMatrix(); glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);  glPushMatrix(); glLoadIdentity();
    glMatrixMode(GL_TEXTURE);    glPushMatrix(); glLoadIdentity();
    const GLuint prev = g_gl.handle(shaderswitch::kProgramObject);
    g_gl.use(g_gradeProg);
    g_u1i(g_gradeLocFrame, 0);
    g_u3f(g_gradeLocGrade, g_suCfg.bright / 100.0f, g_suCfg.contrast / 100.0f, g_suCfg.sat / 100.0f);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(-1, -1);
    glTexCoord2f(1, 0); glVertex2f(1, -1);
    glTexCoord2f(1, 1); glVertex2f(1, 1);
    glTexCoord2f(0, 1); glVertex2f(-1, 1);
    glEnd();
    g_gl.use(prev);
    glMatrixMode(GL_TEXTURE);    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);  glPopMatrix();
    glMatrixMode(GL_PROJECTION); glPopMatrix();
    glPopAttrib();
}

}  // namespace su

// At load, right after the settings are read: with shaders=1 the hook on wglGetProcAddress goes
// in before the game makes its context. With shaders=0 nothing is hooked at all.
static void SuInstall() {
    if (!g_suCfg.on) { Log("[shaders] off"); return; }
    su::g_want.store(true);
    su::g_live.store(true);
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    void* gp = gl ? (void*)GetProcAddress(gl, "wglGetProcAddress") : nullptr;
    if (!gp || !InstallHook(gp, (void*)&su::hkGetProc, (void**)&su::g_oGetProc, "shaders opengl32!wglGetProcAddress"))
        Log("[shaders] wglGetProcAddress not hooked - the shaders are switched on the first frame instead");
    size_t known = 0; shaderup::KnownTable(&known);
    char key[48]; frostmod::hotkey::Format(frostmod::hotkey::Unpack(g_suKey.load()), key, sizeof(key));
    Log("[shaders] ON: %zu known material shaders; bump %d%% spec %d%% fresnel %d%% shadow %d%% shoulder %s, "
        "grade %s. %s switches it live for A/B.",
        known, g_suCfg.bump, g_suCfg.spec, g_suCfg.fresnel, g_suCfg.soft, g_suCfg.tone ? "on" : "off",
        g_suCfg.grade ? "on" : "off", key);
}

// F8 > S: on / off, saved. Turning it on mid-session hooks and switches what the game built.
void SuMenuToggle() {
    g_suCfg.on = !g_suCfg.on;
    SaveOverlaySettings();
    if (g_suCfg.on) su::g_want.store(true);
    if (su::g_want.load()) su::SetLive(g_suCfg.on);
    if (g_suCfg.on && !su::g_live.load())
        SetStatus("material shaders: could not switch on - see frostmod.log", 3000);
    else
        SetStatus(g_suCfg.on ? "material shaders: upgraded (saved)" : "material shaders: the game's own (saved)", 2000);
}

// Every frame, render thread: the first-frame catch-up and the A/B key.
static void SuRenderTick() {
    if (!su::g_want.load() || g_unloading.load()) return;
    static bool first = true;
    if (first) {
        first = false;
        // The hooks saw the game build its programs: nothing older to look for.
        { std::lock_guard<std::mutex> lk(su::g_mx); if (!su::g_shaders.empty()) su::g_scanned = true; }
        // Whatever the hooks missed (a late start) is switched now; after an early start this
        // finds every program already upgraded and switches nothing.
        su::SetLive(su::g_live.load(), true);
        Log("[shaders] first frame: %d source(s) upgraded as the game compiled them, %d put back after a failure",
            su::g_swapped.load(), su::g_fallbacks.load());
    }
    const frostmod::hotkey::Hotkey k = frostmod::hotkey::Unpack(g_suKey.load());
    static bool prev = false;
    const bool down = (GetAsyncKeyState(k.vk) & 0x8000) != 0 &&
                      frostmod::hotkey::Matches(k, (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0,
                                                (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0,
                                                (GetAsyncKeyState(VK_MENU) & 0x8000) != 0);
    if (down && !prev && g_suCfg.on) {
        const bool on = !su::g_live.load();
        su::SetLive(on);
        SetStatus(on ? "material shaders: UPGRADED" : "material shaders: the game's own", 1500);
    }
    prev = down;
}

// Crash context for the INJECTED copy, out of the plugin copy's block.
//
// The two copies are separate modules with separate statics, and the split runs straight
// through a crash report: the plugin copy is the one the game hands EventInit and Draw to,
// so it knows the track, the server and who is on the grid - and the injected copy is the
// one with the hooks, the guard and, for every fault inside them, the filter. Left alone,
// the injected copy's report would say "in the menus" for a rider halfway round a lap.
//
// The plugin copy already publishes all of it for MXB App. This reads that same block, with
// the same seqlock any other reader uses, and keeps the injected copy's report honest. A
// failed read is ordinary and simply means the last good answer stands.
static void MirrorPluginSession() {
    static volatile frostmod::session::Block* live = nullptr;
    static bool gaveUp = false;
    if (gaveUp) return;
    if (!live) {
        HANDLE h = OpenFileMappingA(FILE_MAP_READ, FALSE, frostmod::session::kPluginMappingName);
        if (!h) return;   // the plugin copy is not loaded yet, or not installed at all
        void* view = MapViewOfFile(h, FILE_MAP_READ, 0, 0, sizeof(frostmod::session::Block));
        CloseHandle(h);   // the view keeps the mapping alive
        if (!view) { gaveUp = true; return; }
        live = (volatile frostmod::session::Block*)view;
        Log("[crash] session context is mirrored from the plugin copy - a crash report from "
            "this copy can say where the rider was.");
    }
    frostmod::session::Block copy;
    if (!frostmod::session::TryRead(*live, copy)) return;   // mid-write; next second will do
    auto& ctx = frostmod::crash::TheContext();
    ctx.SetTrack(copy.trackId);
    ctx.SetServer(copy.serverName);
    ctx.SetRider(copy.riderName);
    ctx.riders.store(copy.riderCount > 0 ? copy.riderCount : -1, std::memory_order_relaxed);
    ctx.inSession.store(copy.trackId[0] != 0, std::memory_order_relaxed);
}

// ---- hang watchdog (src/hangwatch.h) --------------------------------------------------
// The render thread stamps g_hwBeat every frame (Tick). A thread of ours checks it twice a
// second; past 5 s with no frame it writes where the render thread is, and the top of every
// other thread of the game, to frostmod.log. A freeze otherwise leaves nothing behind.
//
// Written so a stuck game cannot also stick the report: the render thread is suspended only
// for GetThreadContext; addresses are named from a module table read while the game was still
// healthy (no loader lock); every read of the stuck stack is under SEH; and the log is
// written with WriteFile, taking FrostMod's log lock only if it is free within a second (the
// stuck thread may be the one holding it).
static std::atomic<uint64_t> g_hwBeat{0};
static std::atomic<DWORD>    g_hwRenderTid{0};
static std::atomic<bool>     g_hwStarted{false};
static HANDLE                g_hwThread = nullptr;
static HANDLE                g_hwQuit = nullptr;
static hangwatch::Module     g_hwMods[96];
static int                   g_hwModCount = 0;

static void HwRefreshModules() {
    HMODULE mods[96]; DWORD need = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &need)) return;
    int n = (int)(need / sizeof(HMODULE)); if (n > 96) n = 96;
    int k = 0;
    for (int i = 0; i < n; ++i) {
        MODULEINFO mi{};
        if (!GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof(mi))) continue;
        hangwatch::Module& m = g_hwMods[k++];
        m.base = (uintptr_t)mi.lpBaseOfDll; m.size = mi.SizeOfImage;
        if (!GetModuleBaseNameA(GetCurrentProcess(), mods[i], m.name, sizeof(m.name))) strcpy_s(m.name, "?");
    }
    g_hwModCount = k;
}

static void HwName(uintptr_t a, char* out, size_t n) {
    const hangwatch::Module* m = nullptr; uintptr_t rva = 0;
    if (hangwatch::Describe(g_hwMods, g_hwModCount, a, &m, &rva))
        _snprintf_s(out, n, _TRUNCATE, "%s+0x%llX", m->name, (unsigned long long)rva);
    else
        _snprintf_s(out, n, _TRUNCATE, "0x%llX", (unsigned long long)a);
}

// The report, built in memory first and written in one go.
static char   g_hwBuf[48 * 1024];
static size_t g_hwLen = 0;
static void HwLine(const char* fmt, ...) {
    SYSTEMTIME st; GetLocalTime(&st);
    char line[1200];
    int at = _snprintf_s(line, sizeof(line), _TRUNCATE, "[%02d:%02d:%02d] ", st.wHour, st.wMinute, st.wSecond);
    if (at < 0) return;
    va_list ap; va_start(ap, fmt);
    const int w = _vsnprintf_s(line + at, sizeof(line) - at, _TRUNCATE, fmt, ap);
    va_end(ap);
    size_t len = strlen(line);
    if (w < 0) len = sizeof(line) - 2;
    if (g_hwLen + len + 2 > sizeof(g_hwBuf)) return;
    memcpy(g_hwBuf + g_hwLen, line, len); g_hwLen += len;
    g_hwBuf[g_hwLen++] = '\r'; g_hwBuf[g_hwLen++] = '\n';
}
static void HwFlush() {
    bool locked = false;
    for (int i = 0; i < 100 && !(locked = g_logMutex.try_lock()); ++i) Sleep(10);
    HANDLE h = g_logPath[0]
        ? CreateFileA(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                      nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)
        : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        WriteFile(h, g_hwBuf, (DWORD)g_hwLen, &wrote, nullptr);
        CloseHandle(h);
    }
    if (locked) g_logMutex.unlock();
    g_hwLen = 0;
}

// The stuck thread's own unwind, frame addresses only (named afterwards).
static int HwUnwind(CONTEXT ctx, uintptr_t* out, int max) {
    int n = 0;
    __try {
        for (int frame = 0; frame < 64 && n < max && ctx.Rip; ++frame) {
            out[n++] = (uintptr_t)ctx.Rip;
            DWORD64 imageBase = 0;
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &imageBase, nullptr);
            if (!fn) { ctx.Rip = *(DWORD64*)ctx.Rsp; ctx.Rsp += 8; continue; }
            PVOID hd = nullptr; DWORD64 est = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, ctx.Rip, fn, &ctx, &hd, &est, nullptr);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}

// Another thread: its rip, plus the first return-address-looking values on its stack (a copy
// taken while it was suspended). A scan, not an unwind: it may list a stale value or two.
static size_t HwCopyStack(uintptr_t rsp, uint8_t* buf, size_t cap) {
    size_t got = 0;
    __try {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery((const void*)rsp, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return 0;
        const uintptr_t end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        got = end > rsp ? (size_t)(end - rsp) : 0;
        if (got > cap) got = cap;
        memcpy(buf, (const void*)rsp, got);
    } __except (EXCEPTION_EXECUTE_HANDLER) { got = 0; }
    return got;
}

static void HwReport(uint64_t stalledMs, bool again) {
    const DWORD tid = g_hwRenderTid.load();
    HwLine("[hang] no frame for %.1f s%s - the game's render thread (tid %lu) is stuck. Where it is:",
           stalledMs / 1000.0, again ? " (still)" : "", tid);
    if (HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid)) {
        CONTEXT ctx{}; ctx.ContextFlags = CONTEXT_FULL;
        bool got = false;
        if (SuspendThread(th) != (DWORD)-1) { got = GetThreadContext(th, &ctx) != 0; ResumeThread(th); }
        CloseHandle(th);
        if (got) {
            uintptr_t frames[48]; const int n = HwUnwind(ctx, frames, 48);
            for (int i = 0; i < n; ++i) { char w[96]; HwName(frames[i], w, sizeof(w)); HwLine("[hang]   #%-2d %s", i, w); }
            if (n == 0) HwLine("[hang]   (could not unwind; rip %llX)", (unsigned long long)ctx.Rip);
        } else HwLine("[hang]   (could not read its registers)");
    } else HwLine("[hang]   (could not open it, error %lu)", GetLastError());

    // Every other thread, briefly: a freeze that waits on a lock shows the holder here.
    if (!again) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            THREADENTRY32 te{}; te.dwSize = sizeof(te);
            const DWORD pid = GetCurrentProcessId(), self = GetCurrentThreadId();
            static uint8_t stack[16 * 1024];
            int shown = 0;
            for (BOOL ok = Thread32First(snap, &te); ok && shown < 40; ok = Thread32Next(snap, &te)) {
                if (te.th32OwnerProcessID != pid || te.th32ThreadID == self || te.th32ThreadID == tid) continue;
                HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
                if (!th) continue;
                CONTEXT c{}; c.ContextFlags = CONTEXT_FULL;
                size_t got = 0; bool haveCtx = false;
                if (SuspendThread(th) != (DWORD)-1) {
                    haveCtx = GetThreadContext(th, &c) != 0;
                    if (haveCtx) got = HwCopyStack((uintptr_t)c.Rsp, stack, sizeof(stack));
                    ResumeThread(th);
                }
                CloseHandle(th);
                if (!haveCtx) continue;
                char line[900]; int at = 0;
                char w[96]; HwName((uintptr_t)c.Rip, w, sizeof(w));
                at = _snprintf_s(line, sizeof(line), _TRUNCATE, "%s", w);
                int hits = 0;
                for (size_t o = 0; o + 8 <= got && hits < 8 && at > 0; o += 8) {
                    uintptr_t v; memcpy(&v, stack + o, 8);
                    const hangwatch::Module* m = nullptr; uintptr_t rva = 0;
                    if (!hangwatch::Describe(g_hwMods, g_hwModCount, v, &m, &rva) || rva < 0x1000) continue;
                    HwName(v, w, sizeof(w));
                    const int k = _snprintf_s(line + at, sizeof(line) - at, _TRUNCATE, " <- %s", w);
                    if (k > 0) at += k;
                    ++hits;
                }
                HwLine("[hang] thread %lu: %s", te.th32ThreadID, line);
                ++shown;
            }
            CloseHandle(snap);
        }
    }
    HwFlush();
    frostmod::crash::Note("no frame for %.1f s (hang report in frostmod.log)", stalledMs / 1000.0);
}

static DWORD WINAPI HangWatchThread(LPVOID) {
    hangwatch::State st;
    uint64_t nextMods = 0;
    while (WaitForSingleObject(g_hwQuit, hangwatch::kPollMs) == WAIT_TIMEOUT) {
        if (g_unloading.load()) break;
        const uint64_t now = GetTickCount64(), beat = g_hwBeat.load();
        // The module table, while the game is healthy: a stuck thread may hold the loader lock.
        if (now >= nextMods && beat && now - beat < 2000) { HwRefreshModules(); nextMods = now + 10000; }
        const uint64_t stallFrom = st.stallBeat;
        switch (hangwatch::Step(st, now, beat)) {
            case hangwatch::Action::Report:      HwReport(now - beat, false); break;
            case hangwatch::Action::ReportAgain: HwReport(now - beat, true);  break;
            case hangwatch::Action::Recovered:
                Log("[hang] frames again after %.1f s (a long load, or the game got unstuck)",
                    (beat - stallFrom) / 1000.0);
                break;
            default: break;
        }
    }
    return 0;
}

// Called by Tick on the render thread, every frame.
static void HangBeat() {
    g_hwBeat.store(GetTickCount64(), std::memory_order_relaxed);
    if (g_hwStarted.load(std::memory_order_relaxed)) return;
    g_hwStarted.store(true);
    if (!g_hwOn.load()) { Log("[hang] watchdog off (hangwatch=0)"); return; }
    g_hwRenderTid.store(GetCurrentThreadId());
    HwRefreshModules();
    g_hwQuit = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    g_hwThread = g_hwQuit ? CreateThread(nullptr, 0, HangWatchThread, nullptr, 0, nullptr) : nullptr;
    Log("[hang] watchdog %s: no frame for %.0f s writes the render thread's stack here (render thread %lu)",
        g_hwThread ? "on" : "could NOT start", hangwatch::kStallMs / 1000.0, GetCurrentThreadId());
}

static void HangWatchStop(bool canBlock) {
    if (g_hwQuit) SetEvent(g_hwQuit);
    if (g_hwThread && canBlock) {
        WaitForSingleObject(g_hwThread, 2000);
        CloseHandle(g_hwThread);
        g_hwThread = nullptr;
    }
}

void Tick() {
    CamFrame();   // the dynamic camera: the next frame's view (before anything can return early)
    HangBeat();
    // Heartbeat: proves the render hook fires. No [tick] line in the log => the game
    // isn't calling the SwapBuffers we hooked, so F8 / reload can't run.
    static bool firstFrame = true;
    if (firstFrame) { firstFrame = false; Log("[tick] render hook alive - first frame presented"); }

    // Once a second: take the top of the exception-filter chain back if something
    // installed over us (a crash after that point would otherwise go unreported), and
    // refresh the rider count a crash report quotes. Both are a handful of instructions;
    // neither belongs on every frame.
    {
        static uint64_t nextCrashPoll = 0;
        const uint64_t nowMs = GetTickCount64();
        if (nowMs >= nextCrashPoll) {
            nextCrashPoll = nowMs + 1000;
            frostmod::crash::Rearm();
            int n;
            { std::lock_guard<std::mutex> lk(g_radMutex); n = g_radN; }
            if (n > 0)
                frostmod::crash::TheContext().riders.store(n, std::memory_order_relaxed);
            // This copy gets no plugin callbacks, so the grid, the track and the server
            // come from the copy that does.
            MirrorPluginSession();
        }
    }

    // MXB App polls the shared block; publishing here keeps it at frame rate rather than
    // at the 10 Hz the telemetry callback runs at, which is audible as stepping when you
    // ride past someone.
    SessionPublish();
    MdRenderTick();   // memdiag=1 only: one-time hook of the driver entry points
    LtRenderTick();   // model lap timer: only while a model with the template is loaded
    SuRenderTick();   // shaders=1 only: first-frame catch-up and the A/B key

    // One int read per frame, watching for the server browser's login to wedge. Cheap enough
    // to do here rather than on a timer, and the window it watches for is only five seconds
    // wide.
    WorldWatch();
    guards::Tick();      // shock/list-box/pointer counters: log lines and crash-trail notes
    ProtTick();          // what the guards caught, to frostmod-protection.jsonl for MXB App
    ArrivedGearTick();   // riders wearing gear models a gear refresh just brought in
    RiderSyncTick();     // content-matched remote rider/helmet/boots models, when enabled
    BikeSyncTick();      // content-matched remote bike models, when enabled
    ModelSyncRebuildTick(); // one shared rider rebuild serves gear and bike changes
    RaceFilterTick();

    // TEMP DIAGNOSTIC (fix/reload-plugin-draw-dispatch): while armed by RequestReload(),
    // log once a second how many frames we presented vs how many times the game called the
    // plugin Draw() callback (g_drawCalls). On track both track the framerate. If frames/s
    // stays high but Draw()/s drops to 0 right after a reload, the game stopped dispatching
    // Draw() -> plugins with no fallback (MXBMRP3) go dark; FrostMod's GL swap-hook path
    // hides it for us. Self-silences when the window closes. Remove once the cause is fixed.
    if (uint64_t until = g_drawDiagUntil.load(std::memory_order_relaxed)) {
        static uint64_t winFrames = 0, winBaseDraw = 0, nextLog = 0;
        const uint64_t nowMs = GetTickCount64();
        bool measurable = true;
        if (nextLog == 0) {                       // first frame of a fresh window
            winFrames = 0; winBaseDraw = g_drawCalls.load(std::memory_order_relaxed);
            nextLog = nowMs + 1000;
            // This copy only sees Draw() when the game loaded IT as its plugin. Injected next
            // to the session plugin (the MXB App setup) the game calls the plugin copy, and
            // this counter is 0 before and after any reload - "DEAD" would be a false alarm.
            if (winBaseDraw == 0) {
                Log("[drawdiag] not measurable here: the game has never called this copy's "
                    "Draw() (injected beside the session plugin), so a reload's effect on "
                    "plugin HUDs cannot be seen from it");
                g_drawDiagUntil.store(0, std::memory_order_relaxed); nextLog = 0;
                measurable = false;
            }
        }
        if (measurable) ++winFrames;
        if (measurable && nowMs >= nextLog) {
            const uint64_t d = g_drawCalls.load(std::memory_order_relaxed);
            const uint64_t draws = d - winBaseDraw;
            Log("[drawdiag] frames/s=%llu Draw()/s=%llu  (plugin Draw dispatch %s)",
                (unsigned long long)winFrames, (unsigned long long)draws,
                draws ? "ALIVE" : "DEAD - co-existing HUD plugins go dark");
            winFrames = 0; winBaseDraw = d; nextLog = nowMs + 1000;
        }
        if (measurable && nowMs >= until) {
            g_drawDiagUntil.store(0, std::memory_order_relaxed); nextLog = 0;
            Log("[drawdiag] window closed");
        }
    }

    // F7 hides everything FrostMod draws, for recording. Polled unconditionally, so the
    // same key always brings it back - which is what stops clean view being a trap you
    // cannot see your way out of.
    {
        static bool prevHide = false;
        const bool down = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        if (down && !prevHide) {
            const bool on = !g_cleanView.load();
            g_cleanView.store(on);
            if (!on) SetStatus("Overlay back", 1500);
            Log("[clean] overlay %s", on ? "hidden" : "shown");
        }
        prevHide = down;
    }

    // The menu key (F8 unless menukey= says otherwise) opens the FrostMod menu; while open,
    // a row's key runs it, Esc or the menu key closes it.
    // New features are rows in kMenu[] / MenuAction(), not new global F-keys.
    static bool prevMenuKey = false, prevEsc = false, prevKey[128] = {false};
    const bool ctrlDown  = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool altDown   = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    const bool escDown   = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;

    // "Change menu key" (menu > K): the first key that goes down after the row was picked
    // becomes the menu key, with whatever Ctrl/Shift/Alt is held. Keys already down when it
    // started (the K itself) count only once released and pressed again. Esc cancels; a key
    // that may not open the menu is refused on the status line and the wait goes on. The
    // menu rows do nothing meanwhile, so the new key cannot also run one.
    if (g_menuKeyCapture.load()) {
        static bool capDown[256];
        static bool capArmed = false;
        if (!capArmed) {
            for (int vk = 1; vk < 256; ++vk) capDown[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
            capArmed = true;
        }
        if (!g_menuOpen.load()) {                     // closed some other way: drop the wait
            g_menuKeyCapture.store(false); capArmed = false;
            Log("[menu] change menu key cancelled (menu closed)");
        } else if (escDown && !capDown[VK_ESCAPE]) {
            g_menuKeyCapture.store(false); capArmed = false;
            SetStatus("menu key unchanged", 1500);
            Log("[menu] change menu key cancelled");
        } else {
            for (int vk = 1; vk < 256; ++vk) {
                const bool d = (GetAsyncKeyState(vk) & 0x8000) != 0;
                const bool edge = d && !capDown[vk];
                capDown[vk] = d;
                if (!edge || vk == VK_ESCAPE || frostmod::hotkey::IsModifier(vk) ||
                    frostmod::hotkey::IsMouse(vk))
                    continue;
                frostmod::hotkey::Hotkey k;
                k.vk = vk; k.ctrl = ctrlDown; k.shift = shiftDown; k.alt = altDown;
                char name[48]; frostmod::hotkey::Format(k, name, sizeof(name));
                const char* why = nullptr;
                char msg[128];
                if (!frostmod::hotkey::Bindable(k, &why)) {
                    sprintf_s(msg, "%s can't open the menu: %s", name, why);
                    SetStatus(msg, 2500);
                    Log("[menu] change menu key: %s refused (%s)", name, why);
                    continue;
                }
                g_menuKey.store(frostmod::hotkey::Pack(k));
                g_menuKeyCapture.store(false); capArmed = false;
                SaveOverlaySettings();
                sprintf_s(msg, "menu key: %s", name);
                SetStatus(msg, 2500);
                Log("[menu] menu key set to %s (saved as menukey=%s)", name, name);
                prevMenuKey = true;                   // this press must not close the menu
                break;
            }
        }
        prevEsc = escDown;                            // the cancelling Esc must not close it
    }

    const frostmod::hotkey::Hotkey menuKey = MenuKey();
    const bool menuKeyDown = (GetAsyncKeyState(menuKey.vk) & 0x8000) != 0 &&
                             frostmod::hotkey::Matches(menuKey, ctrlDown, shiftDown, altDown);
    const bool riding = RidingNow();
    if (riding) ClosePanelsForRiding();
    if (riding && menuKeyDown && !prevMenuKey) Log("[menu] menu key while riding - press Esc first");
    if (menuKeyDown && !prevMenuKey && !g_menuKeyCapture.load() && !riding) {
        ClearClean();                                    // never open something invisible
        if (g_camOpen.load()) {
            CloseCam();
        } else if (g_chOpen.load()) {
            CloseChange(); Log("[change] panel closed (menu key)");
        } else if (g_msOpen.load()) {                    // the menu key also closes an open list
            CloseModelSwap(); Log("[model] model swap closed (menu key).");
        } else if (g_trkOpen.load()) {
            CloseTrackManager(); Log("[trklib] track manager closed (menu key).");
        } else if (g_swOpen.load()) {
            CloseSwitcher(); Log("[switch] switcher closed (menu key).");
        } else if (g_dcOpen.load()) {
            CloseDirectConnect(); Log("[connect] direct connect closed (menu key).");
        } else if (g_petMove.load()) {                   // the menu key keeps Pip's new spot
            KeepPetMove();
        } else if (g_scrMove.load()) {                   // and the screen's
            KeepScrMove();

        } else {
            bool open = !g_menuOpen.load();
            g_menuOpen.store(open);
            char mk[48]; MenuKeyName(mk, sizeof(mk));
            if (open) Log("[menu] opened (press a number; Esc/%s to close)", mk);
            else      Log("[menu] closed");
        }
    }
    prevMenuKey = menuKeyDown || (prevMenuKey && (GetAsyncKeyState(menuKey.vk) & 0x8000) != 0);
    if (g_menuOpen.load()) {
        // With a combination menu key (Ctrl+K) held, its key is the menu key, not the row.
        const bool chordHeld = (menuKey.ctrl || menuKey.shift || menuKey.alt) &&
                               (ctrlDown || shiftDown || altDown);
        const bool rowsLive = !g_menuKeyCapture.load() && !chordHeld;
        for (int i = 0; i < MenuCount(); ++i) {              // a row's key -> its action
            const int d = kMenu[i].key;                      // a digit or an upper-case letter
            if (!((d >= '0' && d <= '9') || (d >= 'A' && d <= 'Z'))) continue;
            bool k = (GetAsyncKeyState(d) & 0x8000) != 0;   // VK code == the character
            if (rowsLive && k && !prevKey[d]) MenuAction(kMenu[i].action);
            prevKey[d] = k;
        }
        // The tabs from the keyboard too: Tab / Right next, Shift+Tab / Left back.
        static bool prevTab = false, prevLeft = false, prevRight = false;
        const bool tabDown   = (GetAsyncKeyState(VK_TAB) & 0x8000) != 0;
        const bool leftDown  = (GetAsyncKeyState(VK_LEFT) & 0x8000) != 0;
        const bool rightDown = (GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0;
        int step = 0;
        if (tabDown && !prevTab) step = shiftDown ? -1 : 1;
        if (rightDown && !prevRight) step = 1;
        if (leftDown && !prevLeft) step = -1;
        if (rowsLive && step) g_menuTab.store((g_menuTab.load() + step + kMenuTabs) % kMenuTabs);
        prevTab = tabDown; prevLeft = leftDown; prevRight = rightDown;
        if (!g_menuKeyCapture.load() && escDown && !prevEsc) g_menuOpen.store(false);
        prevEsc = escDown;
    }

    // Track manager (F8 > 2): modal keyboard list with two sub-modes.
    //   NAV (default): Up/Down move the cursor over the *filtered* view (held-key repeat so
    //     a long list scrolls); Space toggles the cursor row's staged state; A selects /
    //     unselects ALL rows in the current view; F (or '/') opens the search box; Enter
    //     applies (moves the .pkz + reloads, closing the list); Esc closes.
    //   SEARCH (after F / '/'): typed letters/digits/space build g_trkQuery and the list
    //     filters live; Backspace deletes; Enter commits (back to NAV, filter kept); Esc
    //     clears the query and returns to NAV.
    // One prevKey[] edge table serves both modes. Enter/Esc are polled in both branches so
    // a key held across a mode switch can't double-fire (it must be released + pressed
    // again). Its state is mutually exclusive with the menu above (opening it clears
    // g_menuOpen), so the two input blocks never fight.
    if (g_trkOpen.load()) {
        static bool prevKey[256] = {false};
        static ULONGLONG upNext = 0, downNext = 0;
        const ULONGLONG now = GetTickCount64();
        auto keyDown = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
        // Fresh press since last frame (always updates prevKey so mode switches stay clean).
        auto edge = [&](int vk) { bool k = keyDown(vk); bool e = k && !prevKey[vk]; prevKey[vk] = k; return e; };
        // Edge, then auto-repeat while held: initial 350ms delay, 90ms cadence.
        auto repeat = [&](int vk, ULONGLONG& nextAt) {
            bool k = keyDown(vk), fire = false;
            if (k && !prevKey[vk])       { nextAt = now + 350; fire = true; }
            else if (k && now >= nextAt) { nextAt = now + 90;  fire = true; }
            prevKey[vk] = k; return fire;
        };
        const int vn = (int)g_trkView.size();

        if (g_trkSearch) {                                    // ---- SEARCH: build the query
            bool changed = false;
            for (int vk = 'A'; vk <= 'Z'; ++vk) if (edge(vk)) { g_trkQuery.push_back((char)(vk + 32)); changed = true; }
            for (int vk = '0'; vk <= '9'; ++vk) if (edge(vk)) { g_trkQuery.push_back((char)vk);         changed = true; }
            if (edge(VK_SPACE))                        { g_trkQuery.push_back(' '); changed = true; }
            if (edge(VK_BACK) && !g_trkQuery.empty())  { g_trkQuery.pop_back();      changed = true; }
            if (edge(VK_RETURN)) {                            // commit; keep the filter
                g_trkSearch = false;
                Log("[trklib] search committed: \"%s\" (%d matches).", g_trkQuery.c_str(), vn);
            } else if (edge(VK_ESCAPE)) {                     // cancel; drop the filter
                g_trkSearch = false;
                if (!g_trkQuery.empty()) { g_trkQuery.clear(); changed = true; }
            }
            if (changed) RebuildTrackView();
        } else {                                             // ---- NAV: move / toggle / apply
            if (vn) {
                if (repeat(VK_UP,   upNext))   g_trkCursor = (g_trkCursor - 1 + vn) % vn;   // wraps
                if (repeat(VK_DOWN, downNext)) g_trkCursor = (g_trkCursor + 1)      % vn;
            }
            if (edge(VK_SPACE) && vn) {                        // toggle the cursor row
                TrackEntry& e = g_trk[g_trkView[g_trkCursor]]; e.staged = !e.staged;
            }
            if (edge('A') && vn) {                             // select / unselect all in view
                bool allStaged = true;
                for (int vi = 0; vi < vn; ++vi) if (!g_trk[g_trkView[vi]].staged) { allStaged = false; break; }
                const bool target = !allStaged;               // all staged -> clear; else set all
                for (int vi = 0; vi < vn; ++vi) g_trk[g_trkView[vi]].staged = target;
                Log("[trklib] %s all %d shown track(s).", target ? "selected" : "unselected", vn);
            }
            const bool find = edge('F'), slash = edge(VK_OEM_2);  // both, so prevKey stays fresh
            if (find || slash) { g_trkSearch = true; Log("[trklib] search: type to filter, Enter=done, Esc=clear."); }
            if (edge(VK_RETURN))      ApplyTrackChanges();    // moves + reload; closes the manager
            else if (edge(VK_ESCAPE)) { CloseTrackManager(); Log("[trklib] track manager closed (Esc)."); }
        }
    }

    // Moving Pip (F8 > P): arrows nudge (held-key repeat), Shift+arrows go further, P walks
    // the quick spots, Backspace puts Pip back. The menu key (above) or riding on keeps it.
    // The first frame latches held keys so the P that picked the row doesn't also jump a spot.
    if (g_petMove.load()) {
        static bool pmPrev[256] = {false};
        static ULONGLONG pmNext[4] = {0, 0, 0, 0};
        auto keyDown = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
        if (!g_petMovePrimed) {
            for (int vk = 0; vk < 256; ++vk) pmPrev[vk] = keyDown(vk);
            g_petMovePrimed = true;
        }
        const ULONGLONG now = GetTickCount64();
        auto edge = [&](int vk) { bool k = keyDown(vk); bool e = k && !pmPrev[vk]; pmPrev[vk] = k; return e; };
        auto repeat = [&](int vk, ULONGLONG& nextAt) {
            bool k = keyDown(vk), fire = false;
            if (k && !pmPrev[vk])        { nextAt = now + 300; fire = true; }
            else if (k && now >= nextAt) { nextAt = now + 40;  fire = true; }
            pmPrev[vk] = k; return fire;
        };
        const float step = shiftDown ? 0.03f : 0.005f;
        const float aspect = g_screenAspect.load();
        petride::Corner c = (petride::Corner)g_petCorner.load();
        float dx = 0, dy = 0;
        if (repeat(VK_LEFT,  pmNext[0])) dx -= step * 9.0f / 16.0f;   // the same distance both ways
        if (repeat(VK_RIGHT, pmNext[1])) dx += step * 9.0f / 16.0f;
        if (repeat(VK_UP,    pmNext[2])) dy -= step;
        if (repeat(VK_DOWN,  pmNext[3])) dy += step;
        if (dx != 0 || dy != 0) {
            petride::Nudge(&c, &g_petLook, aspect, dx * (16.0f / 9.0f) / aspect, dy);
            g_petCorner.store(c);
        }
        if (edge('P')) { petride::NextSpot(&c, &g_petLook); g_petCorner.store(c); }
        if (edge(VK_BACK)) CancelPetMove();
    }

    // Placing the floating screen (F8 > V), the same way: arrows move it across and up, PgUp/PgDn
    // ahead and back, T/G tip it up and down, Y/H turn it, +/- size, Q the quick spots, O on/off.
    if (g_scrMove.load()) {
        static bool smPrev[256] = {false};
        static ULONGLONG smNext[14] = {};
        auto keyDown = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
        if (!g_scrMovePrimed) {
            for (int vk = 0; vk < 256; ++vk) smPrev[vk] = keyDown(vk);
            g_scrMovePrimed = true;
        }
        const ULONGLONG now = GetTickCount64();
        auto edge = [&](int vk) { bool k = keyDown(vk); bool e = k && !smPrev[vk]; smPrev[vk] = k; return e; };
        auto repeat = [&](int vk, ULONGLONG& nextAt) {
            bool k = keyDown(vk), fire = false;
            if (k && !smPrev[vk])        { nextAt = now + 300; fire = true; }
            else if (k && now >= nextAt) { nextAt = now + 40;  fire = true; }
            smPrev[vk] = k; return fire;
        };
        const float m = shiftDown ? 0.03f : 0.005f, deg = shiftDown ? 10.0f : 2.0f, sz = shiftDown ? 0.03f : 0.005f;
        floatscreen::Place p = floatscreen::Active(g_scr);
        const struct { int vk; float* v; float by; } keys[] = {
            {VK_LEFT, &p.right, -m}, {VK_RIGHT, &p.right, m}, {VK_UP, &p.up, m}, {VK_DOWN, &p.up, -m},
            {VK_PRIOR, &p.ahead, m}, {VK_NEXT, &p.ahead, -m}, {'T', &p.pitch, deg}, {'G', &p.pitch, -deg},
            {'Y', &p.yaw, deg}, {'H', &p.yaw, -deg}, {VK_OEM_PLUS, &p.width, sz}, {VK_ADD, &p.width, sz},
            {VK_OEM_MINUS, &p.width, -sz}, {VK_SUBTRACT, &p.width, -sz}};
        bool moved = false;
        for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i)
            if (repeat(keys[i].vk, smNext[i])) *keys[i].v += keys[i].by, moved = true;
        if (moved) floatscreen::Active(g_scr) = floatscreen::Clamped(p, !g_scr.bike), g_scrSpot = -1;
        if (edge('Q')) {
            int n = 0;
            const floatscreen::Place* spots = floatscreen::Spots(&n, !g_scr.bike);
            g_scrSpot = (g_scrSpot + 1) % n;
            floatscreen::Active(g_scr) = spots[g_scrSpot];
        }
        if (edge('A')) g_scr.bike = !g_scr.bike, g_scrSpot = -1;
        if (edge('O')) { g_scr.on = !g_scr.on; g_scrOn.store(g_scr.on); }
        if (edge(VK_BACK)) CancelScrMove();
    }
    // \ (next to ] and [, the screen's own keys): the mouse on the screen, and back to riding.
    {
        static bool prevUse = false;
        const bool down = (GetAsyncKeyState(VK_OEM_5) & 0x8000) != 0;
        if (down && !prevUse && (g_scr.on || g_tabOn.load()) && !g_smFocus.load()) {
            const bool use = !g_scrUse.load();
            g_scrUse.store(use);
            SetStatus(use ? (g_scr.on ? "video screen: click it, drag the bar to move, the corner to size, right-drag to tilt (\\ to ride)"
                                      : "tablet: click it (\\ to ride)")
                      : "video screen: riding", use ? 5000 : 2000);
            Log("[screen] %s", use ? "using it with the mouse" : "riding");
        }
        if (!g_scr.on && !g_tabOn.load()) g_scrUse.store(false);
        if (!g_scrUse.load()) g_smFocus.store(false);
        prevUse = down;
    }

    // Track switcher (F8 > 3): Up/Down move (held-key repeat), Enter loads the
    // highlighted track into the localhost session, Esc cancels.
    if (g_swOpen.load()) {
        static bool sUp = false, sDown = false, sEnter = false, sEsc = false;
        static ULONGLONG sUpNext = 0, sDownNext = 0;
        const int n = (int)g_swNames.size();
        const ULONGLONG now = GetTickCount64();
        bool up    = (GetAsyncKeyState(VK_UP)     & 0x8000) != 0;
        bool down  = (GetAsyncKeyState(VK_DOWN)   & 0x8000) != 0;
        bool enter = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
        bool esc   = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        auto step = [&](bool held, bool prev, ULONGLONG& nextAt) -> bool {
            if (held && !prev)         { nextAt = now + 350; return true; }
            if (held && now >= nextAt) { nextAt = now + 90;  return true; }
            return false;
        };
        if (n) {
            if (step(up,   sUp,   sUpNext))   g_swCursor = (g_swCursor - 1 + n) % n;
            if (step(down, sDown, sDownNext)) g_swCursor = (g_swCursor + 1)     % n;
        }
        if (enter && !sEnter && n) { int idx = g_swCursor; CloseSwitcher(); LoadTrackByIndex(idx); }
        else if (esc && !sEsc)     { CloseSwitcher(); Log("[switch] switcher closed (Esc)."); }
        sUp = up; sDown = down; sEnter = enter; sEsc = esc;
    }

    // Direct connect (F8 > 6): one-line IP:port text box. Digits (top row + numpad),
    // '.', and ':' build g_dcInput; Backspace deletes; Enter parses + connects; Esc
    // cancels. On the first frame we latch the currently-held keys so the '6' that
    // opened the box (handled by the menu digit block) isn't captured as input.
    if (g_dcOpen.load()) {
        static bool dcPrev[256] = {false};
        auto keyDown = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
        if (!g_dcPrimed) {
            for (int vk = 0; vk < 256; ++vk) dcPrev[vk] = keyDown(vk);
            g_dcPrimed = true;
        }
        auto edge = [&](int vk) { bool k = keyDown(vk); bool e = k && !dcPrev[vk]; dcPrev[vk] = k; return e; };
        bool changed = false;
        auto emit = [&](char c) { if (g_dcInput.size() < kDcMax) { g_dcInput.push_back(c); changed = true; } };

        for (int vk = '0'; vk <= '9'; ++vk)                 if (edge(vk)) emit((char)vk);
        for (int vk = VK_NUMPAD0; vk <= VK_NUMPAD9; ++vk)   if (edge(vk)) emit((char)('0' + (vk - VK_NUMPAD0)));
        const bool dot1 = edge(VK_OEM_PERIOD), dot2 = edge(VK_DECIMAL);   // both, so dcPrev stays fresh
        if (dot1 || dot2) emit('.');
        if (edge(VK_OEM_1)) emit(':');                       // ';:' key -> port separator
        if (edge(VK_BACK) && !g_dcInput.empty()) { g_dcInput.pop_back(); changed = true; }

        const bool enter = edge(VK_RETURN), esc = edge(VK_ESCAPE);   // both, so dcPrev stays fresh
        if (changed) g_dcError.clear();                      // editing clears the last error
        if (enter)     AttemptDirectConnect();               // parse + connect (keeps box open on error)
        else if (esc) { CloseDirectConnect(); Log("[connect] direct connect closed (Esc)."); }
    }

    HandleChangeKeys();
    HandleCamKeys();
    PollChange();

    // Bike model swap (F8 > 3): two-level list. Up/Down move (held-key repeat); Enter picks
    // a bike (level 0 -> level 1) or swaps the highlighted variant (level 1); Esc backs out
    // one level, or closes from the bike list. State touched only here + the draw paths.
    if (g_msOpen.load()) {
        static bool mUp = false, mDown = false, mEnter = false, mEsc = false;
        static ULONGLONG mUpNext = 0, mDownNext = 0;
        const ULONGLONG now = GetTickCount64();
        const bool lvl1 = (g_msLevel == 1);
        const int  n = (int)(lvl1 ? g_msVars.size() : g_msBikes.size());
        int& cursor = lvl1 ? g_msVarCursor : g_msBikeCursor;
        bool up    = (GetAsyncKeyState(VK_UP)     & 0x8000) != 0;
        bool down  = (GetAsyncKeyState(VK_DOWN)   & 0x8000) != 0;
        bool enter = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
        bool esc   = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        auto step = [&](bool held, bool prev, ULONGLONG& nextAt) -> bool {
            if (held && !prev)         { nextAt = now + 350; return true; }
            if (held && now >= nextAt) { nextAt = now + 90;  return true; }
            return false;
        };
        if (n) {
            if (step(up,   mUp,   mUpNext))   cursor = (cursor - 1 + n) % n;
            if (step(down, mDown, mDownNext)) cursor = (cursor + 1)     % n;
        }
        if (enter && !mEnter) {
            if (!lvl1) {                                     // level 0: enter the chosen bike
                if (n) {
                    g_msBike = g_msBikes[g_msBikeCursor];
                    MsScanVariants(g_msBike);
                    g_msLevel = 1;
                    Log("[model] bike '%s' - %zu variant(s) (active='%s').",
                        g_msBike.c_str(), g_msVars.size(), g_msVars.empty() ? "" : g_msVars[0].c_str());
                }
            } else if (n) {                                  // level 1: swap the highlighted variant
                MsApply(g_msBike, g_msVars[g_msVarCursor]);   // owns its own reload + status
            }
        } else if (esc && !mEsc) {
            if (lvl1) g_msLevel = 0;                          // back to the bike list
            else { CloseModelSwap(); Log("[model] model swap closed (Esc)."); }
        }
        mUp = up; mDown = down; mEnter = enter; mEsc = esc;
    }

    // If --dump-serverlist is active, auto-dump the blob whenever it changes - so
    // just opening the online browser captures it, no key press / console focus.
    // Also print a periodic status line so we can see WHY it stays empty: does the
    // handler ever fire, does the master state advance, are masters configured?
    if (g_origMpMsg) {
        static ULONGLONG lastCheck = 0, lastStatus = 0;
        ULONGLONG now = GetTickCount64();
        if (now - lastCheck > 1000) { lastCheck = now; DumpServerListBlob(false); }
        if (now - lastStatus > 3000) {
            lastStatus = now;
            int st = SafeReadInt((const int*)(g_base + mxb::RVA_MP_STATE));
            int ep = SafeReadInt((const int*)(g_base + mxb::RVA_MP_ENDPOINT_CNT));
            Log("[srvlist] status: handlerCalls=%d mpState=%d masterEndpoints=%d blobHead=%zuB",
                g_mpCalls.load(), st, ep, BlobHeadBytes());
        }
    }

    // Same, driven from the frostmod.exe console (R = reload).
    if (g_reloadEvent && WaitForSingleObject(g_reloadEvent, 0) == WAIT_OBJECT_0) {
        Log("[event] reload signal received from frostmod.exe");
        RequestReload();
    }
    if (g_dumpEvent && WaitForSingleObject(g_dumpEvent, 0) == WAIT_OBJECT_0) {
        Log("[srvlist] manual dump (D)"); DumpServerListBlob(true);
    }
    // MXB App command (bike id + verb in %TEMP%\frostmod_cmd.json).
    if (g_cmdEvent && WaitForSingleObject(g_cmdEvent, 0) == WAIT_OBJECT_0) {
        HandleFrostModCommand();
    }
    // The same command channel for an app that can't pulse an event at us — MXB App on
    // Linux, which is outside the Wine prefix we're running in. Rate-limited internally.
    PollCommandFiles();
    GfxWatchTick();   // gfxwatch=1 only: a saved bike gfx.cfg goes straight onto the bike

    DrainGameThreadTasks();
    DrainPendingRefresh();   // a refresh that waited out a chooser page, once it has closed
    AdvanceReload();   // run at most one reload step, so a frame presents between steps
    TickLookRefresh();   // an outfit MXB App applied, once the reload before it is done
}

// gdi32!SwapBuffers (what MX Bikes calls) presents through opengl32!wglSwapBuffers, so both
// hooks run for one frame. One Tick per present: the wgl hook skips its own inside this one.
static thread_local bool t_inGdiSwap = false;
BOOL WINAPI hkSwapBuffers(HDC hdc) {
    Tick();
    t_inGdiSwap = true;
    const BOOL r = g_origSwapBuffers(hdc);
    t_inGdiSwap = false;
    return r;
}
// ===========================================================================
// PIP3D: Pip riding on the bike itself (petbike=1..3), a low-poly 3D chicken drawn into the
// game's 3D view at swap time (src/pip3d.h has the mesh, the pose and the bike frame).
//
// The camera: the plugin API has none, so it is read off the game's own fixed-function GL calls
// the way MXB Coach does (coachline.h). MX Bikes bakes the view into every GL_MODELVIEW load
// (view * model, one per object); the track and terrain are loaded with an identity model, so
// their load *is* the view, and its eye sits next to the bike. Every rigid modelview load of
// the main 3D pass (the perspective projection with the window's shape) is offered to
// coachline::ModelviewOffer against the bike's telemetry position; the nearest wins the frame,
// and the GL <-> telemetry axes must win coachline::kLockFrames frames running before anything
// is drawn (coachline::AxesLock). Only hooked while petbike= is set; read-only toward the game.
// ===========================================================================
namespace pip3dgl {
using glMatrixMode_t   = void(WINAPI*)(GLenum);
using glLoadMatrixf_t  = void(WINAPI*)(const GLfloat*);
using glLoadMatrixd_t  = void(WINAPI*)(const GLdouble*);
using glMultMatrixf_t  = void(WINAPI*)(const GLfloat*);
using glMultMatrixd_t  = void(WINAPI*)(const GLdouble*);
using glLoadIdentity_t = void(WINAPI*)();
using glFrustum_t      = void(WINAPI*)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble);
using glOrtho_t        = void(WINAPI*)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble);
using glUseProgram_t   = void(APIENTRY*)(GLuint);
using glActiveTexture_t = void(APIENTRY*)(GLenum);
static glMatrixMode_t   o_mode = nullptr;
static glLoadMatrixf_t  o_loadf = nullptr;
static glLoadMatrixd_t  o_loadd = nullptr;
static glMultMatrixf_t  o_multf = nullptr;
static glMultMatrixd_t  o_multd = nullptr;
static glLoadIdentity_t o_identity = nullptr;
static glFrustum_t      o_frustum = nullptr;
static glOrtho_t        o_ortho = nullptr;
static glUseProgram_t   p_useProgram = nullptr;
static glActiveTexture_t p_activeTexture = nullptr;

static bool   g_tried = false, g_ok = false;
static DWORD  g_thread = 0;          // the thread that presents frames
static bool   g_own = false;         // our own GL calls, not the game's
static GLenum g_mode = GL_MODELVIEW;
static bool   g_world = false;       // in the main 3D pass (after its frustum, before an ortho)
static coachline::Mat4 g_proj, g_extra;            // the projection being built: frustum * extra
static coachline::ModelviewPick g_best;            // this frame's best modelview camera
static coachline::Mat4 g_bestProj, g_bestExtra;    // the projection in effect at that pick
static coachline::AxesLock g_lock;
static float  g_bike[3] = {NAN, NAN, NAN};         // the bike, as of the last swap
static float  g_aspect = 16.0f / 9.0f;
static unsigned g_offers = 0, g_picks = 0, g_drawn = 0;
// Every modelview load of the main 3D pass this frame (view * model): the bike's own is found
// among them at the swap, and Pip is drawn on it. pip3ddebug=1 also logs the objects drawn near
// the bike every 2 s (their pose against the telemetry's).
static bool g_diag = false;
static int  g_diagLevel = 0;                  // 2: no depth test (where is Pip at all?)
static GLint g_worldDepthFunc = 0;            // the depth test of the main 3D pass, as last asked
static std::vector<coachline::Mat4> g_frameLoads;
static std::vector<coachline::Mat4> g_frameProjs;   // the projection (frustum * extra) in effect at each
static unsigned g_onBike = 0, g_onTele = 0;
static std::atomic<bool> g_barsReset{false};   // a new event: maybe another bike, find its bars again

// The bike, from the telemetry thread.
static std::mutex          g_mu;
static pip3d::BikeSample   g_sample;
static float               g_turn = 0;               // heading change, rad/s, smoothed
static float               g_lastHeading = NAN;
static uint64_t            g_lastSampleMs = 0;

inline bool Mine() { return !g_own && g_thread != 0 && GetCurrentThreadId() == g_thread; }

static void Offer(const float* m) {
    if (!g_world || !std::isfinite(g_bike[0])) return;
    coachline::Mat4 a;
    std::memcpy(a.m, m, sizeof(a.m));
    ++g_offers;
    if (g_frameLoads.size() < 8192) { g_frameLoads.push_back(a); g_frameProjs.push_back(coachline::Mul(g_proj, g_extra)); }
    // MX Bikes' GL world is its telemetry's (x, y, z; measured, pip3ddebug=1). Searching all 48
    // axes let a mirrored y win whenever the bike stands at height ~0, where flipping y moves it by
    // a centimetre, so the axes are fixed, and the lock below only asks for 30 frames of camera.
    if (coachline::ModelviewOffer(g_best, a, g_bike[0], g_bike[1], g_bike[2], 0))
        g_bestProj = g_proj, g_bestExtra = g_extra;
}
static void ProjectionStart(const coachline::Mat4& p) {
    g_proj  = p;
    g_extra = coachline::Mat4{};
    g_world = coachline::ValidProjection(p) && coachline::AspectMatches(p, g_aspect);
}
static void WINAPI hkMode(GLenum m) { if (Mine()) g_mode = m; o_mode(m); }
static void WINAPI hkLoadf(const GLfloat* m) {
    if (m && Mine()) {
        if (g_mode == GL_MODELVIEW) Offer(m);
        else if (g_mode == GL_PROJECTION) {
            coachline::Mat4 a; std::memcpy(a.m, m, sizeof(a.m));
            if (coachline::ValidProjection(a)) ProjectionStart(a); else g_world = false;
        }
    }
    o_loadf(m);
}
static void WINAPI hkLoadd(const GLdouble* m) {
    if (m && Mine() && (g_mode == GL_MODELVIEW || g_mode == GL_PROJECTION)) {
        float f[16];
        for (int i = 0; i < 16; ++i) f[i] = (float)m[i];
        if (g_mode == GL_MODELVIEW) Offer(f);
        else {
            coachline::Mat4 a; std::memcpy(a.m, f, sizeof(a.m));
            if (coachline::ValidProjection(a)) ProjectionStart(a); else g_world = false;
        }
    }
    o_loadd(m);
}
static void Mult(const float* m) {
    coachline::Mat4 a; std::memcpy(a.m, m, sizeof(a.m));
    g_extra = coachline::Mul(g_extra, a);
}
static void WINAPI hkMultf(const GLfloat* m) { if (m && Mine() && g_mode == GL_PROJECTION) Mult(m); o_multf(m); }
static void WINAPI hkMultd(const GLdouble* m) {
    if (m && Mine() && g_mode == GL_PROJECTION) { float f[16]; for (int i = 0; i < 16; ++i) f[i] = (float)m[i]; Mult(f); }
    o_multd(m);
}
static void WINAPI hkIdentity() { if (Mine() && g_mode == GL_PROJECTION) g_world = false; o_identity(); }
static void WINAPI hkFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    if (Mine() && g_mode == GL_PROJECTION) {
        coachline::Mat4 p;
        if (coachline::Frustum(l, r, b, t, n, f, p)) ProjectionStart(p); else g_world = false;
        static ULONGLONG askMs = 0;   // the world pass's depth test, asked once a second
        if (g_world && GetTickCount64() - askMs >= 1000) { askMs = GetTickCount64(); g_own = true; glGetIntegerv(GL_DEPTH_FUNC, &g_worldDepthFunc); g_own = false; }
    }
    o_frustum(l, r, b, t, n, f);
}
static void WINAPI hkOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    if (Mine() && g_mode == GL_PROJECTION) g_world = false;
    o_ortho(l, r, b, t, n, f);
}

static void Install() {
    g_tried = true;
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    if (!gl) { Log("[pip3d] opengl32 not loaded - Pip stays off the bike"); return; }
    struct H { const char* n; void* d; void** o; } hs[] = {
        {"glMatrixMode", (void*)&hkMode, (void**)&o_mode},       {"glLoadMatrixf", (void*)&hkLoadf, (void**)&o_loadf},
        {"glLoadMatrixd", (void*)&hkLoadd, (void**)&o_loadd},    {"glMultMatrixf", (void*)&hkMultf, (void**)&o_multf},
        {"glMultMatrixd", (void*)&hkMultd, (void**)&o_multd},    {"glLoadIdentity", (void*)&hkIdentity, (void**)&o_identity},
        {"glFrustum", (void*)&hkFrustum, (void**)&o_frustum},    {"glOrtho", (void*)&hkOrtho, (void**)&o_ortho}};
    for (const H& h : hs) {
        void* t = (void*)GetProcAddress(gl, h.n);
        if (!t || !InstallHook(t, h.d, h.o, h.n)) { Log("[pip3d] could not hook %s - Pip stays off the bike", h.n); return; }
    }
    {
        char cp[MAX_PATH]; OverlaySettingsPath(cp, sizeof(cp));
        FILE* f = nullptr;
        if (cp[0] && !fopen_s(&f, cp, "r") && f) {
            char line[128]; int v;
            while (fgets(line, sizeof(line), f)) if (sscanf_s(line, "pip3ddebug=%d", &v) == 1) g_diag = v >= 1, g_diagLevel = v;
            fclose(f);
        }
        if (g_diag) Log("[pip3d] debug: logging the objects drawn near the bike every 2 s");
    }
    p_useProgram    = (glUseProgram_t)wglGetProcAddress("glUseProgram");
    p_activeTexture = (glActiveTexture_t)wglGetProcAddress("glActiveTexture");
    g_ok = true;
    Log("[pip3d] camera hooks in: Pip rides %s, video screen %s", PipOnBike() ? pip3d::MountName(pip3d::MountFromCfg(g_petBike.load())) : "off",
        g_scrOn.load() ? "on" : "off");
}

/// The telemetry thread: the bike's pose, its forward axis learnt, and how fast it turns.
static void Telemetry(const void* data, int size) {
    pip3d::BikeSample b;
    if (!pip3d::ReadBike(data, size, &b)) return;
    const uint64_t now = GetTickCount64();
    std::lock_guard<std::mutex> lk(g_mu);
    const float sp = std::sqrt(b.vel[0] * b.vel[0] + b.vel[2] * b.vel[2]);
    if (sp > 1.5f) {
        const float h = std::atan2(b.vel[2], b.vel[0]);
        if (std::isfinite(g_lastHeading) && g_lastSampleMs && now > g_lastSampleMs) {
            float d = h - g_lastHeading;
            while (d > 3.14159265f) d -= 6.2831853f;
            while (d < -3.14159265f) d += 6.2831853f;
            const float rate = d / ((float)(now - g_lastSampleMs) / 1000.0f);
            if (std::isfinite(rate)) g_turn += (std::fmax(-3.0f, std::fmin(3.0f, rate)) - g_turn) * 0.3f;
        }
        g_lastHeading = h;
    } else {
        g_turn *= 0.7f;
        g_lastHeading = NAN;
    }
    g_lastSampleMs = now;
    g_sample = b;
}

static coachline::Mat4 AxesMatrix(const coachline::Axes& ax) {
    coachline::Mat4 m;
    for (float& v : m.m) v = 0;
    for (int i = 0; i < 3; ++i) m.m[ax.src[i] * 4 + i] = ax.sgn[i];
    m.m[15] = 1;
    return m;
}

// Where PipSwap put the screen (or, with it off, FROST_VIDEO's tablet) on the bike this frame, if it drew the bike.
static coachline::Mat4 g_scrBikeProj, g_scrBikeMv;
static bool g_scrBikeLive = false;
static bool g_swapFbo = false;   // the frame goes to an offscreen target: draw nothing into it

/// At the swap, before the game's own: pick this frame's camera, then draw Pip through it.
static void PipSwap(HDC hdc) {
    static ULONGLONG aspectMs = 0, checkMs = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - aspectMs >= 1000) {
        aspectMs = now;
        RECT rc{};
        const HWND wnd = WindowFromDC(hdc);
        if (wnd && GetClientRect(wnd, &rc) && rc.bottom > rc.top) g_aspect = float(rc.right - rc.left) / float(rc.bottom - rc.top);
    }
    // Drawn into the window only, never an offscreen target (asked once a second).
    if (now - checkMs >= 1000) {
        checkMs = now;
        GLint fb = 0;
        glGetIntegerv(0x8CA6 /* GL_DRAW_FRAMEBUFFER_BINDING */, &fb);
        g_swapFbo = fb != 0;
        while (glGetError() != GL_NO_ERROR) {}
    }
    const bool fbo = g_swapFbo;

    pip3d::BikeSample bike;
    float turn = 0;
    uint64_t age = ~0ull;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        bike = g_sample; turn = g_turn;
        age = g_lastSampleMs ? now - g_lastSampleMs : ~0ull;
    }
    // This frame's camera, then the next frame's search starts again.
    const coachline::ModelviewPick pick = g_best;
    const coachline::Mat4 proj = g_bestProj, extra = g_bestExtra;
    g_best = coachline::ModelviewPick{};
    g_world = false;
    // Paused (no telemetry, no bike drawn), the screen stays where the bike last was: g_bike keeps
    // the last position so the camera is still found among the track's loads, and the screen is
    // drawn on the bike's last world pose (held below) through it.
    const bool live = bike.ok && age < 2000;
    static coachline::Mat4 heldWorld, heldProj;   // the bike's GL world pose and projection, last ridden frame
    static bool held = false;
    if (live) { g_bike[0] = bike.pos[0], g_bike[1] = bike.pos[1], g_bike[2] = bike.pos[2]; }
    else {
        g_pet3dNameOk.store(false);
        if (!held || !g_scr.on || !g_scr.bike) { g_bike[0] = NAN; return; }   // in the view it needs no bike
    }
    if (pick.ok) ++g_picks;
    if (g_lock.vote(pick.ok ? pick.axes : -1))
        Log("[pip3d] camera locked: GL = telemetry %s, eye %.2f m from the bike", coachline::AxesName(coachline::AxesAt(pick.axes)).c_str(), pick.dist);
    const int locked = g_lock.locked();
    static ULONGLONG diagMs = 0;
    if (g_diag && locked >= 0 && pick.ok && pick.axes == locked && now - diagMs >= 2000) {
        diagMs = now;
        coachline::Mat4 vi;
        const coachline::Axes ax = coachline::AxesAt(locked);
        if (coachline::Inverse(pick.view, vi)) {
            GLint sw = 0; glGetIntegerv(GL_DEPTH_FUNC, &sw);
            GLfloat dr[2] = {0, 0}; glGetFloatv(GL_DEPTH_RANGE, dr);
            Log("[pip3d.dbg] depth func world 0x%x swap 0x%x range %.2f..%.2f bikeLoadSearch", (unsigned)g_worldDepthFunc, (unsigned)sw, dr[0], dr[1]);
            Log("[pip3d.dbg] tele pos %.3f %.3f %.3f vel %.2f %.2f %.2f rot %.3f %.3f %.3f | %.3f %.3f %.3f | %.3f %.3f %.3f loads %zu eye %.2f",
                bike.pos[0], bike.pos[1], bike.pos[2], bike.vel[0], bike.vel[1], bike.vel[2], bike.rot[0], bike.rot[1], bike.rot[2],
                bike.rot[3], bike.rot[4], bike.rot[5], bike.rot[6], bike.rot[7], bike.rot[8], g_frameLoads.size(), pick.dist);
            float gx, gy, gz; ax.apply(bike.pos[0], bike.pos[1], bike.pos[2], gx, gy, gz);
            int n = 0;
            for (size_t i = 0; i < g_frameLoads.size() && n < 24; ++i) {
                const coachline::Mat4 mw = coachline::Mul(vi, g_frameLoads[i]);   // model -> GL world
                const float dx = mw.m[12] - gx, dy = mw.m[13] - gy, dz = mw.m[14] - gz;
                const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (!(d < 2.5f)) continue;
                ++n;
                Log("[pip3d.dbg]  #%zu d %.3f off(GL) %.3f %.3f %.3f X %.3f %.3f %.3f Y %.3f %.3f %.3f Z %.3f %.3f %.3f", i, d, dx, dy, dz,
                    mw.m[0], mw.m[1], mw.m[2], mw.m[4], mw.m[5], mw.m[6], mw.m[8], mw.m[9], mw.m[10]);
            }
        }
    }
    if (locked < 0 || !pick.ok || pick.axes != locked) { g_frameLoads.clear(); g_frameProjs.clear(); g_pet3dNameOk.store(false); return; }
    const coachline::Axes ax = coachline::AxesAt(locked);
    const pip3d::Frame frame = pip3d::BikeFrame(bike.rot);

    // The bike's own model matrix as the game drew it this frame: the load whose object sits
    // nearest the telemetry position (within 3 m: the render can trail the physics) with the
    // bike's orientation (pip3d::BikeAxes, whatever axes the model was exported with). Drawn
    // through it, Pip stays on the bike the screen shows, with no lag; the telemetry only says
    // which object.
    int bikeLoad = -1;
    float bikeFix[16];
    // The rider's hands in the bike's model space, once found (below): they also tell the bike
    // from another part that sits as near and lines up the same way (a part 0.3 m up and forward
    // of the bike's origin won every other block of frames at speed, moving the video screen off).
    static pip3d::V3 hands{NAN, NAN, NAN};
    static float handHalf = 0;
    if (live) {
        coachline::Mat4 vi;
        if (coachline::Inverse(pick.view, vi)) {
            float gx, gy, gz, ux, uy, uz, fx, fy, fz;
            ax.apply(bike.pos[0], bike.pos[1], bike.pos[2], gx, gy, gz);
            ax.apply(frame.up.x, frame.up.y, frame.up.z, ux, uy, uz);
            ax.apply(frame.fwd.x, frame.fwd.y, frame.fwd.z, fx, fy, fz);
            float best = 3.0f, bestFit = INFINITY;
            for (size_t i = 0; i < g_frameLoads.size(); ++i) {
                const float* L = g_frameLoads[i].m;
                const float* V = vi.m;
                auto col = [&](int c, float w, float* o) {   // vi * (L column c)
                    for (int r = 0; r < 3; ++r)
                        o[r] = V[0 * 4 + r] * L[c * 4 + 0] + V[1 * 4 + r] * L[c * 4 + 1] + V[2 * 4 + r] * L[c * 4 + 2] + V[3 * 4 + r] * w;
                };
                float o[3]; col(3, 1.0f, o);
                const float d = std::sqrt((o[0] - gx) * (o[0] - gx) + (o[1] - gy) * (o[1] - gy) + (o[2] - gz) * (o[2] - gz));
                if (!(d < best)) continue;
                pip3d::V3 axis[3];
                for (int c = 0; c < 3; ++c) { float a[3]; col(c, 0.0f, a); axis[c] = {a[0], a[1], a[2]}; }
                coachline::Mat4 fix;
                if (!pip3d::BikeAxes(axis, {ux, uy, uz}, {fx, fy, fz}, fix.m)) continue;
                if (std::isfinite(hands.y)) {
                    // The bike is the one that puts a hand where a glove is drawn.
                    const coachline::Mat4 m = coachline::Mul(g_frameLoads[i], fix);
                    const float hx = hands.x + handHalf;
                    float h[3];
                    for (int r = 0; r < 3; ++r) h[r] = m.m[r] * hx + m.m[4 + r] * hands.y + m.m[8 + r] * hands.z + m.m[12 + r];
                    float fit = INFINITY;
                    for (const coachline::Mat4& l : g_frameLoads) {
                        const float e = (l.m[12] - h[0]) * (l.m[12] - h[0]) + (l.m[13] - h[1]) * (l.m[13] - h[1]) + (l.m[14] - h[2]) * (l.m[14] - h[2]);
                        if (e < fit) fit = e;
                    }
                    if (!(fit < bestFit)) continue;
                    bestFit = fit;
                } else {
                    best = d;
                }
                bikeLoad = (int)i;
                std::memcpy(bikeFix, fix.m, sizeof(bikeFix));
            }
        }
    }

    const bool pipOn = live && PipOnBike();
    // Pip's pose: the 2D Pip's mood plus the 3D extras.
    static petride::Mood mood;
    static pip3d::Motion motion;
    static ULONGLONG lastMs = 0;
    const float dt = lastMs ? (float)(now - lastMs) / 1000.0f : 0.0f;
    lastMs = now;
    static std::vector<pip3d::Tri> tris;
    tris.clear();
    if (pipOn) {
        petride::Sample ps;
        { std::lock_guard<std::mutex> lk(g_petMutex); ps = g_petSample; }
        mood.step(ps, RidingNow(), dt);
        // Turned round on the bars and the rear fender: its right is the bike's left there.
        const float turnPip = pip3d::FacesBack(pip3d::MountFromCfg(g_petBike.load())) ? -turn : turn;
        const pip3d::Pose pose = motion.step(mood, turnPip, ps.speed, dt);
        pip3d::BuildMesh(tris, g_petLook, pose);
    }

    const pip3d::Mount mount = pip3d::MountFromCfg(g_petBike.load());
    const bool barsPip = pipOn && mount == pip3d::BARS;
    // The modelview Pip is drawn with: on the bike's own matrix when found, else from the
    // telemetry (the view, the axes, the bike's pose). The screen only ever on the bike's own.
    coachline::Mat4 mv;
    const bool scrBike = g_scr.on && g_scr.bike;
    const bool tablet = !g_scr.on && g_scrUse.load();
    // The projection: the one the bike itself was drawn with (the cockpit has its own near and far
    // planes, so only its depth matches the bike's), else the camera's.
    coachline::Mat4 drawProj = coachline::Mul(proj, extra);
    if (bikeLoad >= 0) {
        drawProj = g_frameProjs[(size_t)bikeLoad];
        float local[16];
        pip3d::ModelToBike(mount, g_petLook.size, local);
        coachline::Mat4 fix; std::memcpy(fix.m, bikeFix, sizeof(fix.m));
        const coachline::Mat4 bikeMv = coachline::Mul(g_frameLoads[(size_t)bikeLoad], fix);
        // On the bars: in the middle, kBarsAhead in front of the rider's hands (pip3d::Grips), on
        // top of whatever is there. The top is probed once, from a near view, up that line through
        // the depth buffer (pip3d::SeatUp): a fixed spot sat inside one bike's crossbar pad. The
        // screen is placed from the hands too.
        static float seat = NAN;
        static ULONGLONG probeMs = 0;
        static std::vector<pip3d::V3> around;
        coachline::Mat4 toBike;
        if ((barsPip || scrBike || tablet) && coachline::Inverse(bikeMv, toBike)) {
            around.clear();
            for (const coachline::Mat4& l : g_frameLoads) {
                const float* B = toBike.m;
                float q[3];
                for (int r = 0; r < 3; ++r) q[r] = B[r] * l.m[12] + B[4 + r] * l.m[13] + B[8 + r] * l.m[14] + B[12 + r];
                around.push_back({q[0], q[1], q[2]});
            }
            if (g_barsReset.exchange(false)) hands = pip3d::V3{NAN, NAN, NAN}, seat = NAN, held = false;
            // Kept for the event: a frame where the hands aren't a clean pair (steering, leaning)
            // finds only a lower pair, which must not move Pip. A higher pair can only be the hands.
            pip3d::V3 g;
            float half = 0;
            if (pip3d::Grips(around, &g, &half) && !(g.y < hands.y + 0.05f)) {
                hands = g, handHalf = half, seat = NAN;
                Log("[pip3d] bars: grips %.3f m up, Pip %.3f m forward", hands.y, -(hands.z - pip3d::kBarsAhead));
            }
            const pip3d::V3 grip{hands.x, hands.y, hands.z - pip3d::kBarsAhead};   // Pip's spot
            if (barsPip && std::isfinite(grip.y) && !std::isfinite(seat) && pick.dist < 2.5f && !fbo && now - probeMs >= 1000) {
                probeMs = now;
                GLint vp[4] = {0, 0, 0, 0};
                glGetIntegerv(GL_VIEWPORT, vp);
                const bool reversed = g_worldDepthFunc == GL_GREATER || g_worldDepthFunc == GL_GEQUAL;
                const coachline::Mat4 pm = coachline::Mul(drawProj, bikeMv);
                const float* P = pm.m;
                const float lo = grip.y - 0.2f, step = 0.01f;
                std::vector<bool> seen;
                for (int k = 0; k <= 40; ++k) {
                    const float y = lo + step * (float)k;
                    float c[4];
                    for (int r = 0; r < 4; ++r) c[r] = P[4 + r] * y + P[8 + r] * grip.z + P[12 + r];
                    if (!(c[3] > 0)) { seen.clear(); break; }
                    const int px = vp[0] + (int)((c[0] / c[3] * 0.5f + 0.5f) * vp[2]), py = vp[1] + (int)((c[1] / c[3] * 0.5f + 0.5f) * vp[3]);
                    if (px < vp[0] || py < vp[1] || px >= vp[0] + vp[2] || py >= vp[1] + vp[3]) { seen.clear(); break; }
                    GLfloat d = 1;
                    glReadPixels(px, py, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &d);
                    const float z = c[2] / c[3] * 0.5f + 0.5f;
                    seen.push_back(reversed ? z >= d - 1e-5f : z <= d + 1e-5f);
                }
                while (glGetError() != GL_NO_ERROR) {}
                seat = pip3d::SeatUp(seen, lo, step);
                if (std::isfinite(seat)) Log("[pip3d] bars: Pip sits %.3f m up (grips %.3f m)", seat, grip.y);
            }
            if (barsPip && std::isfinite(grip.y)) local[12] = 0, local[13] = std::isfinite(seat) ? seat : grip.y, local[14] = grip.z;
            if (scrBike && std::isfinite(hands.y)) {
                coachline::Mat4 sm;
                floatscreen::ModelMatrix(g_scr.at, hands.x, hands.y, hands.z, sm.m);
                g_scrBikeMv = coachline::Mul(bikeMv, sm), g_scrBikeProj = drawProj;
                g_scrBikeLive = true;
                coachline::Mat4 vi;
                if (coachline::Inverse(pick.view, vi)) heldWorld = coachline::Mul(vi, bikeMv), heldProj = drawProj, held = true;
            } else if (tablet) {
                // The tablet is drawn with the steer object's own matrix (turned with the bars): the
                // load that sits on the steering head. Its picture's corners are in that space.
                int steer = -1;
                float best = 0.08f * 0.08f;
                for (size_t i = 0; i < g_frameLoads.size(); ++i) {
                    const coachline::Mat4 at = coachline::Mul(toBike, g_frameLoads[i]);
                    float d = 0;
                    for (int k = 0; k < 3; ++k) d += (at.m[12 + k] - floatscreen::kTabletSteer[k]) * (at.m[12 + k] - floatscreen::kTabletSteer[k]);
                    if (d < best) best = d, steer = (int)i;
                }
                if (steer >= 0) {
                    coachline::Mat4 fm;
                    floatscreen::FaceMatrix(floatscreen::kTabletTL, floatscreen::kTabletTR, floatscreen::kTabletBL, fm.m);
                    g_scrBikeMv = coachline::Mul(g_frameLoads[(size_t)steer], fm), g_scrBikeProj = g_frameProjs[(size_t)steer];
                    g_scrBikeLive = true;
                }
            }
        }
        coachline::Mat4 lm; std::memcpy(lm.m, local, sizeof(lm.m));
        mv = coachline::Mul(bikeMv, lm);
        if (pipOn) ++g_onBike;
    } else if (!live && std::isfinite(hands.y)) {
        coachline::Mat4 sm;
        floatscreen::ModelMatrix(g_scr.at, hands.x, hands.y, hands.z, sm.m);
        g_scrBikeMv = coachline::Mul(coachline::Mul(pick.view, heldWorld), sm), g_scrBikeProj = heldProj;
        g_scrBikeLive = true;
    } else if (pipOn) {
        float model[16];
        pip3d::ModelToWorld(bike.pos, frame, mount, g_petLook.size, model);
        coachline::Mat4 mm; std::memcpy(mm.m, model, sizeof(mm.m));
        mv = coachline::Mul(coachline::Mul(pick.view, AxesMatrix(ax)), mm);
        ++g_onTele;
    }
    g_frameLoads.clear();
    g_frameProjs.clear();

    // Its name on screen, for the Draw() list (BuildPetDrawList): the point above its head
    // (1.35 Pip heights up, in Pip's own units) through the same matrices.
    if (pipOn) {
        const float* M = mv.m;
        const float hx = 0, hy = 1.35f, hz = 0;
        const float ex = M[0] * hx + M[4] * hy + M[8] * hz + M[12], ey = M[1] * hx + M[5] * hy + M[9] * hz + M[13],
                    ez = M[2] * hx + M[6] * hy + M[10] * hz + M[14];
        coachline::Screen sc = coachline::Project(drawProj, coachline::Mat4{}, ex, ey, ez);
        g_pet3dNameOk.store(sc.ok && sc.x > 0 && sc.x < 1 && sc.y > 0 && sc.y < 1);
        g_pet3dNameX.store(sc.x); g_pet3dNameY.store(sc.y);
    }
    if (!pipOn) return;

    if (fbo) return;
    if (g_diag && pipOn) {   // the depth buffer under Pip's middle against Pip's own depth there
        static ULONGLONG dMs = 0;
        if (now - dMs >= 2000) {
            dMs = now;
            const float* M = mv.m; const float* P = drawProj.m;
            const float hy = 0.5f;
            const float e[4] = {M[4] * hy + M[12], M[5] * hy + M[13], M[6] * hy + M[14], 1};
            float c[4];
            for (int r = 0; r < 4; ++r) c[r] = P[0 * 4 + r] * e[0] + P[1 * 4 + r] * e[1] + P[2 * 4 + r] * e[2] + P[3 * 4 + r] * e[3];
            GLint vp[4] = {0, 0, 0, 0}; glGetIntegerv(GL_VIEWPORT, vp);
            GLint bits = 0; glGetIntegerv(GL_DEPTH_BITS, &bits);
            if (c[3] > 0) {
                const float nx = c[0] / c[3], ny = c[1] / c[3], nz = c[2] / c[3];
                const int px = vp[0] + (int)((nx * 0.5f + 0.5f) * vp[2]), py = vp[1] + (int)((ny * 0.5f + 0.5f) * vp[3]);
                GLfloat d = -1; glReadPixels(px, py, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &d);
                Log("[pip3d.dbg] depth at Pip (%d,%d): buffer %.6f pip %.6f (w %.3f m) bits %d vp %d %d %d %d", px, py, d, nz * 0.5f + 0.5f, c[3], bits, vp[0], vp[1], vp[2], vp[3]);
            }
            while (glGetError() != GL_NO_ERROR) {}
        }
    }

    g_own = true;
    GLint prog = 0, depthFunc = GL_LEQUAL, activeTex = 0x84C0;
    glGetIntegerv(0x8B8D /* GL_CURRENT_PROGRAM */, &prog);
    glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    if (p_activeTexture) glGetIntegerv(0x84E0 /* GL_ACTIVE_TEXTURE */, &activeTex);
    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_POLYGON_BIT | GL_LIGHTING_BIT |
                 GL_CURRENT_BIT | GL_TEXTURE_BIT | GL_TRANSFORM_BIT);
    if (p_useProgram) p_useProgram(0);
    if (p_activeTexture)
        for (int u = 3; u >= 0; --u) { p_activeTexture(0x84C0 + u); glDisable(GL_TEXTURE_2D); }
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING); glDisable(GL_CULL_FACE); glDisable(GL_FOG); glDisable(GL_ALPHA_TEST);
    glDisable(GL_BLEND); glDisable(GL_STENCIL_TEST); glDisable(GL_SCISSOR_TEST);
    if (g_diagLevel == 2) glDisable(GL_DEPTH_TEST); else glEnable(GL_DEPTH_TEST);
    // The game's depth test, reversed or not, so the bike and the rider cover Pip where they should.
    glDepthFunc(depthFunc == GL_GREATER || depthFunc == GL_GEQUAL ? GL_GEQUAL : GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1.0f, -4.0f);   // a hair toward the camera: never lost in the bar it stands on
    o_mode(GL_PROJECTION); glPushMatrix(); o_loadf(drawProj.m);
    o_mode(GL_MODELVIEW);  glPushMatrix(); o_loadf(mv.m);
    if (pipOn) {
        glBegin(GL_TRIANGLES);
        for (const pip3d::Tri& t : tris) {
            glColor3ub((GLubyte)(t.rgb >> 16), (GLubyte)(t.rgb >> 8), (GLubyte)t.rgb);
            glVertex3f(t.a.x, t.a.y, t.a.z); glVertex3f(t.b.x, t.b.y, t.b.z); glVertex3f(t.c.x, t.c.y, t.c.z);
        }
        glEnd();
    }
    o_mode(GL_MODELVIEW);  glPopMatrix();
    o_mode(GL_PROJECTION); glPopMatrix();
    glPopAttrib();
    if (p_activeTexture) p_activeTexture((GLenum)activeTex);
    if (p_useProgram) p_useProgram((GLuint)prog);
    g_own = false;
    if (pipOn && (++g_drawn % 600) == 1)
        Log("[pip3d] drawn %u frames (%u on the bike's own matrix, %u from telemetry; %u camera picks), %zu triangles, eye %.2f m",
            g_drawn, g_onBike, g_onTele, g_picks, tris.size(), pick.dist);
}

/// The floating screen, after Pip: fixed in the view (its own projection, so it is there on every
/// camera and on the pause screen, over everything), or on the bike where PipSwap put it this
/// frame (behind what is nearer).
static void ScreenSwap(HDC hdc) {
    const bool view = !g_scr.bike;
    coachline::Mat4 proj, mv;
    if (view) {
        // The game's own world frustum (coachline.h) at the window's shape.
        coachline::Frustum(-0.010 * g_aspect, 0.010 * g_aspect, -0.010, 0.010, 0.023, 100, proj);
        floatscreen::ViewMatrix(g_scr.view, mv.m);
    } else {
        proj = g_scrBikeProj, mv = g_scrBikeMv;
    }
    const bool placed = view || g_scrBikeLive;
    if (g_scrMove.load() || g_scrUse.load()) {
        if (placed) ScrMouse(coachline::Mul(proj, mv), false); else g_smHover.store(false);
    }
    if (!placed || g_swapFbo) return;
    // On the bike it fades out as the eye comes into it (leaning forward), never cut through.
    coachline::Mat4 eye;
    const float fade = view || !coachline::Inverse(mv, eye) ? 1.0f : floatscreen::NearFade(eye.m[12], eye.m[13], eye.m[14], g_scr.at.width);
    if (!(fade > 0)) return;
    auto A = [fade](int a) { return (GLubyte)(a * fade); };
    const ULONGLONG now = GetTickCount64();
    g_own = true;
    GLint prog = 0, depthFunc = GL_LEQUAL, activeTex = 0x84C0;
    glGetIntegerv(0x8B8D /* GL_CURRENT_PROGRAM */, &prog);
    glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    if (p_activeTexture) glGetIntegerv(0x84E0 /* GL_ACTIVE_TEXTURE */, &activeTex);
    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_POLYGON_BIT | GL_LIGHTING_BIT |
                 GL_CURRENT_BIT | GL_TEXTURE_BIT | GL_TRANSFORM_BIT);
    if (p_useProgram) p_useProgram(0);
    if (p_activeTexture)
        for (int u = 3; u >= 0; --u) { p_activeTexture(0x84C0 + u); glDisable(GL_TEXTURE_2D); }
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING); glDisable(GL_CULL_FACE); glDisable(GL_FOG); glDisable(GL_ALPHA_TEST);
    glDisable(GL_BLEND); glDisable(GL_STENCIL_TEST); glDisable(GL_SCISSOR_TEST);
    if (view) glDisable(GL_DEPTH_TEST); else glEnable(GL_DEPTH_TEST);
    glDepthFunc(depthFunc == GL_GREATER || depthFunc == GL_GEQUAL ? GL_GEQUAL : GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1.0f, -4.0f);   // a hair toward the camera, as Pip is
    o_mode(GL_PROJECTION); glPushMatrix(); o_loadf(proj.m);
    o_mode(GL_MODELVIEW);  glPushMatrix();
    // Channel 5 into the screen's own texture, only when MXB App has drawn a new frame (and
    // not while the game has an unpack buffer bound, asked once a second like the faces do).
    static GLuint tex = 0;
    static uint32_t seq = ~0u;
    static int tw = 0, th = 0;
    static std::vector<uint8_t> px;
    static ULONGLONG pboMs = 0;
    static GLint pbo = 0;
    if (now - pboMs >= 1000) { pboMs = now; glGetIntegerv(0x88EF /*GL_PIXEL_UNPACK_BUFFER_BINDING*/, &pbo); }
    if (p_activeTexture) p_activeTexture(0x84C0);
    if (!tex) glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    int w = 0, h = 0;
    uint8_t* dv = DfView();
    uint32_t got = dv && pbo == 0 ? displayfeed::Read(dv, displayfeed::kBytes, floatscreen::kChannel, seq, px, w, h) : 0;
    if (!got && seq == ~0u && pbo == 0) {   // nothing on the channel yet: say which one feeds it
        static laptimer::Image idle;
        laptimer::RenderCustomIdle(idle, displayfeed::kMaxW, displayfeed::kMaxH, floatscreen::kChannel);
        px = idle.px, w = idle.w, h = idle.h, got = 0, seq = 0;
        tw = th = 0;
    }
    if (w > 0 && h > 0) {
        glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        if (w != tw || h != th) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F /*CLAMP_TO_EDGE*/);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
            (g_mdoTexImage2D ? g_mdoTexImage2D : glTexImage2D)(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                                                               GL_UNSIGNED_BYTE, px.data());
            tw = w, th = h;
        } else {
            (g_mdoTexSub2D ? g_mdoTexSub2D : glTexSubImage2D)(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE,
                                                              px.data());
        }
        glPopClientAttrib();
        if (got) seq = got;
    }
    o_loadf(mv.m);
    // A floating window: rounded corners, a soft shadow, a thin frosted-glass rim, the picture
    // crisp in the middle and a small grab bar under it.
    const float width = floatscreen::Active(g_scr).width;
    const float hw = width / 2, hh = width / 4, r = width * 0.07f, rim = 0.006f;
    static constexpr int kArc = 6, kPts = 4 * (kArc + 1);
    auto outline = [](float w, float h, float rad, float (*xy)[2]) {
        const float cx[4] = {w - rad, -w + rad, -w + rad, w - rad}, cy[4] = {h - rad, h - rad, -h + rad, -h + rad};
        for (int c = 0, i = 0; c < 4; ++c)
            for (int k = 0; k <= kArc; ++k, ++i) {
                const float a = (c * 90.0f + k * 90.0f / kArc) * 0.017453293f;
                xy[i][0] = cx[c] + rad * std::cos(a), xy[i][1] = cy[c] + rad * std::sin(a);
            }
    };
    float pane[kPts][2], glass[kPts][2], halo[kPts][2];
    outline(hw, hh, r, pane);
    outline(hw + rim, hh + rim, r + rim, glass);
    outline(hw + rim + 0.02f, hh + rim + 0.02f, r + rim + 0.02f, halo);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    glBegin(GL_TRIANGLE_STRIP);   // the shadow, fading out from the rim, a little low and behind
    for (int i = 0; i <= kPts; ++i) {
        const int j = i % kPts;
        glColor4ub(0, 0, 0, A(90));  glVertex3f(glass[j][0], glass[j][1] - 0.004f, -0.004f);
        glColor4ub(0, 0, 0, 0);   glVertex3f(halo[j][0], halo[j][1] - 0.008f, -0.004f);
    }
    glEnd();
    glBegin(GL_TRIANGLE_FAN);     // the frosted glass the picture sits in
    glColor4ub(226, 232, 242, A(80)); glVertex3f(0, 0, -0.001f);
    for (int i = 0; i <= kPts; ++i) glVertex3f(glass[i % kPts][0], glass[i % kPts][1], -0.001f);
    glEnd();
    glBegin(GL_LINE_LOOP);        // its bright edge
    glColor4ub(255, 255, 255, A(120));
    for (int i = 0; i < kPts; ++i) glVertex3f(glass[i][0], glass[i][1], -0.0008f);
    glEnd();
    float bar[kPts][2];
    outline(width * 0.12f, 0.004f, 0.004f, bar);
    glBegin(GL_TRIANGLE_FAN);     // the grab bar
    glColor4ub(255, 255, 255, A(150)); glVertex3f(0, -hh - rim - 0.014f, 0);
    for (int i = 0; i <= kPts; ++i) glVertex3f(bar[i % kPts][0], bar[i % kPts][1] - hh - rim - 0.014f, 0);
    glEnd();
    if (g_scrUse.load()) {         // the corner handle that sizes it
        glLineWidth(3);
        glBegin(GL_LINE_STRIP);
        glColor4ub(255, 255, 255, A(170));
        for (int k = 0; k <= kArc; ++k) {
            const float a = (270.0f + k * 90.0f / kArc) * 0.017453293f, rr = r + rim + 0.006f;
            glVertex3f(hw - r + rr * std::cos(a), -hh + r + rr * std::sin(a), 0);
        }
        glEnd();
        glLineWidth(1);
    }
    glDepthMask(GL_TRUE);
    if (fade >= 1) glDisable(GL_BLEND);
    if (tw > 0) {
        glEnable(GL_TEXTURE_2D);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    }
    if (tw > 0) glColor4ub(255, 255, 255, A(255)); else glColor4ub(18, 18, 20, A(255));
    glBegin(GL_TRIANGLE_FAN);     // rows come top first
    glTexCoord2f(0.5f, 0.5f); glVertex3f(0, 0, 0);
    for (int i = 0; i <= kPts; ++i) {
        const float x = pane[i % kPts][0], y = pane[i % kPts][1];
        glTexCoord2f((x + hw) / (2 * hw), (hh - y) / (2 * hh)); glVertex3f(x, y, 0);
    }
    glEnd();
    glDisable(GL_TEXTURE_2D);
    static unsigned drawn = 0;
    if ((++drawn % 600) == 1) Log("[screen] drawn %u frames, channel %d frame %u (%dx%d)", drawn, floatscreen::kChannel, seq, tw, th);
    if (g_scrMove.load() || g_scrUse.load()) {   // the cursor, drawn here: the game hides its own while riding
        GLint vp[4] = {0, 0, 1, 1};
        glGetIntegerv(GL_VIEWPORT, vp);
        const float x = g_smNx.load(), y = g_smNy.load(), r = 0.016f, a = vp[3] > 0 ? (float)vp[2] / vp[3] : 1.0f;
        const coachline::Mat4 id;
        o_mode(GL_PROJECTION); o_loadf(id.m);
        o_mode(GL_MODELVIEW);  o_loadf(id.m);
        glDisable(GL_DEPTH_TEST);
        glBegin(GL_TRIANGLE_FAN);
        glColor3ub(255, 255, 255); glVertex2f(x, y);
        for (int k = 0; k <= 16; ++k) glVertex2f(x + r / a * std::cos(k * 0.3926991f), y + r * std::sin(k * 0.3926991f));
        glEnd();
        glBegin(GL_LINE_LOOP);
        glColor3ub(g_smHover.load() ? 40 : 20, g_smHover.load() ? 140 : 20, g_smHover.load() ? 255 : 20);
        for (int k = 0; k < 16; ++k) glVertex2f(x + r / a * std::cos(k * 0.3926991f), y + r * std::sin(k * 0.3926991f));
        glEnd();
    }
    o_mode(GL_MODELVIEW);  glPopMatrix();
    o_mode(GL_PROJECTION); glPopMatrix();
    glPopAttrib();
    if (p_activeTexture) p_activeTexture((GLenum)activeTex);
    if (p_useProgram) p_useProgram((GLuint)prog);
    g_own = false;
}

static void Swap(HDC hdc) {
    if (!g_tried) Install();
    if (!g_ok) return;
    if (!g_thread) g_thread = GetCurrentThreadId();
    if (GetCurrentThreadId() != g_thread) return;
    g_scrBikeLive = false;
    PipSwap(hdc);
    if (g_scr.on) ScreenSwap(hdc);
    else if (g_scrUse.load() && g_scrBikeLive) ScrMouse(coachline::Mul(g_scrBikeProj, g_scrBikeMv), true);   // FROST_VIDEO's tablet
    else g_smHover.store(false);
}
}  // namespace pip3dgl

static void Pip3dTelemetry(const void* data, int size) { pip3dgl::Telemetry(data, size); }

BOOL WINAPI hkWglSwapBuffers(HDC hdc) {
    if (!t_inGdiSwap) Tick();
    // Draw the GL overlay only when the sanctioned Draw() path is NOT feeding the
    // engine this frame. On track the game calls Draw() every frame (g_drawCalls
    // advances) -> skip GL, no double image. In menus / injected mode Draw() never
    // fires (count is stable) -> GL draws the overlay as before.
    static uint64_t lastDraw = 0;
    uint64_t now = g_drawCalls.load(std::memory_order_relaxed);
    // The screen's shape, for Pip's square pixels in Draw()'s 0..1 space. Asked every 64th
    // frame, and only while Pip is on: glGetIntegerv waits on the driver.
    static unsigned aspAge = 0;
    if (g_petCorner.load() != 0 && (aspAge++ & 63) == 0) {
        GLint vp[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_VIEWPORT, vp);
        if (vp[2] > 0 && vp[3] > 0) g_screenAspect.store((float)vp[2] / (float)vp[3]);
    }
    // The screen's hold on the keyboard and mouse exists only while it is placed or used: the
    // window's messages through ScrWndProc, the game's DirectInput keyboard through the gate.
    const bool scrMouse = g_scrMove.load() || g_scrUse.load();
    if (scrMouse && !g_smHwnd) {
        if (HWND w = WindowFromDC(hdc)) g_smHwnd = w, g_smOrig = (WNDPROC)SetWindowLongPtrW(w, GWLP_WNDPROC, (LONG_PTR)ScrWndProc);
    } else if (!scrMouse && g_smHwnd) {
        // Undone only while ours is on top: under someone else's it stays, passing everything on.
        if (!IsWindow(g_smHwnd) || (WNDPROC)GetWindowLongPtrW(g_smHwnd, GWLP_WNDPROC) == ScrWndProc) {
            if (IsWindow(g_smHwnd)) SetWindowLongPtrW(g_smHwnd, GWLP_WNDPROC, (LONG_PTR)g_smOrig);
            g_smHwnd = nullptr;
        }
    }
    static bool diOn = false;
    if ((g_scrUse.load() || g_menuOpen.load()) != diOn) {
        diOn = !diOn;
        for (void* t : g_diHooked)
            if (t) diOn ? MH_EnableHook(t) : MH_DisableHook(t);
    }
    while (!g_diTyped.empty() && GetTickCount64() - g_diTyped.front().second > 2000) {
        displayinput::Wipe(DiView(), g_diTyped.front().first);
        g_diTyped.pop_front();
    }
    if (PipOnBike() || g_scrOn.load() || g_scrUse.load()) pip3dgl::Swap(hdc);   // Pip on the bike, the screen: part of the world
    su::GradePass();   // grade=1 only (with shaders=1): before our overlay, so the overlay stays ungraded
    if (now == lastDraw) DrawOverlay(hdc);
    lastDraw = now;
    gimenu::Frame(hdc);   // the F8 menu: drawn here on track too, where Draw() carries the rest
    return g_origWglSwapBuffers(hdc);
}

// ---------------------------------------------------------------------------
// signature (AOB) validation - is offsets.h actually correct for THIS build?
//
// offsets.h ships RVAs recovered from one specific mxbikes.exe. A game update
// shifts them, and blindly hooking a stale address hooks the wrong code (or
// crashes). So instead of trusting the RVA, we verify the bytes at that RVA
// against the known signature; if they don't match we scan the module's
// executable sections for the pattern and use whatever we find. All of this is
// logged, so the console tells you plainly whether offsets.h fits your build.
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// Stage A (opt-in --bikecap): OBSERVE the bike APPLY loader to RE the in-garage
// bike switcher.
//
// fcn.1400E4550 (RVA_BIKE_APPLY) is the bike/session APPLY loader: it re-derives
// the selected index by name-matching entry+0x00 against a name held in the
// descriptor (rdx), builds "%sbikes\<name>\<name>.cfg" and loads the machine.
// Hooking it and, per apply, logging:
//   * the caller return address (to tell the garage caller from the on-track one),
//   * a hex/ASCII dump of the descriptor (rdx) + a pointer-probe of it, so we can
//     see WHERE the picked bike's name sits (inline or by pointer),
//   * once: the whole bike ARRAY (index -> entry+0x00 / entry+0x4C0 names) and a
//     full byte dump of entry[0] (to find the [data] cat/class offset - it's ASCII).
// Read-only; performs NO swap. Off unless frostmod_bikecap.flag is present.
//
// WHY THERE IS NO REPLAY HERE ANY MORE (v0.9.11; it shipped in v0.9.9 and was
// removed):
//
// v0.9.9 kept the last apply's (rcx, rdx) and replayed that call to make the garage
// re-read a just-swapped model from disk, instead of the class-switch away-and-back.
// It crashed the game - not at the swap, but at the NEXT bike the player picked by
// hand, which is what made it hard to attribute. The approach cannot be rescued by
// checking harder:
//
//   * The descriptor is a caller temporary we do not own. The liveness test asked
//     whether the captured bike name was still somewhere in its 0x140 bytes - and a
//     frame that has returned but not yet been overwritten still holds that name.
//     The check passed in exactly the case it existed to catch.
//   * `rcx`, the object the loader writes its result into, was never checked at all.
//   * The surgical content reload rebuilds the very arrays the loader indexes, so
//     after a swap the capture describes a world that no longer exists. The replay
//     WAITED for that reload to finish and then went ahead anyway.
//   * Wrapping the call in __try/__except made it worse, not safer: an access
//     violation inside a half-finished machine swap was swallowed and the game kept
//     running on the wreckage, turning an immediate, attributable crash into a
//     delayed one.
//
// Doing this properly means building a descriptor WE own, which needs what Stage A
// was always meant to settle: which field holds the picked bike's name, and which
// call site is the garage one. Until a --bikecap run on Windows answers both, a
// swapped model needs a category switch away and back in the garage, and both swap
// paths say so.
// ---------------------------------------------------------------------------
using BikeApply_t = int64_t(__fastcall*)(void*, void*);
BikeApply_t g_origBikeApply = nullptr;
std::atomic<int>  g_bikeCapShots{0};
std::atomic<bool> g_bikeArrayLogged{false};

// Hex+ASCII dump of a (possibly bogus) region to frostmod.log, SEH-guarded via
// SafeReadBytes. `len` capped to the local buffer.
static void LogHexDump(const char* tag, const void* base, size_t len) {
    char raw[0x540];
    if (len > sizeof(raw)) len = sizeof(raw);
    size_t got = SafeReadBytes(reinterpret_cast<const char*>(base), raw, len);
    for (size_t off = 0; off < got; off += 16) {
        std::string hex, asc;
        char b[8];
        for (size_t i = 0; i < 16; ++i) {
            if (off + i < got) {
                unsigned char c = (unsigned char)raw[off + i];
                _snprintf_s(b, sizeof(b), _TRUNCATE, "%02x ", c);
                hex += b;
                asc += (c >= 0x20 && c < 0x7f) ? (char)c : '.';
            } else {
                hex += "   ";
            }
        }
        Log("[bikecap] %s +%03zx  %s %s", tag, off, hex.c_str(), asc.c_str());
    }
}

// Some descriptor fields may hold the bike name by POINTER rather than inline;
// resolve each aligned qword and log any that point at a plausible name string.
static void LogDescStrings(void* desc) {
    char raw[0x140];
    size_t got = SafeReadBytes(reinterpret_cast<const char*>(desc), raw, sizeof(raw));
    for (size_t off = 0; off + 8 <= got; off += 8) {
        uintptr_t q;
        memcpy(&q, raw + off, sizeof(q));
        if (q < 0x10000) continue;                 // not a plausible pointer
        std::string s = SafeStr((void*)q);
        bool printable = s.size() >= 2 && s.size() <= 48;
        for (char c : s)
            if ((unsigned char)c < 0x20 || (unsigned char)c >= 0x7f) printable = false;
        if (printable) Log("[bikecap] desc+0x%03zx -> ptr '%s'", off, s.c_str());
    }
}

// Enumerate the in-game bike array: index -> entry+0x00 / entry+0x4C0 names.
static void LogBikeArray() {
    int count = SafeReadInt(reinterpret_cast<const int*>(g_base + mxb::RVA_BIKE_COUNT));
    uintptr_t arr = 0;
    SafeReadBytes(reinterpret_cast<const char*>(g_base + mxb::RVA_BIKE_LIST),
                  reinterpret_cast<char*>(&arr), sizeof(arr));
    Log("[bikecap] bike array: count=%d ptr=%p stride=0x%x", count, (void*)arr, mxb::BIKE_STRIDE);
    if (!arr || count <= 0 || count > 100000) return;
    int lim = count < 128 ? count : 128;
    for (int i = 0; i < lim; ++i) {
        uintptr_t e = arr + (uintptr_t)i * mxb::BIKE_STRIDE;
        Log("[bikecap]   [%d] +0x00='%s'  +0x4C0='%s'", i,
            SafeStr((void*)(e + mxb::BIKE_FOLDER)).c_str(),
            SafeStr((void*)(e + mxb::BIKE_CFGNAME)).c_str());
    }
    // entry[0] full bytes once: the [data] cat/class field is ASCII in this dump.
    LogHexDump("entry0", (void*)arr, 0x520);
}

// Observation only. Nothing is recorded for later use: v0.9.9 kept every apply's
// (rcx, rdx) so it could replay one, and replaying a call we don't own is what
// crashed the game (see the block comment above). The hook is installed ONLY under
// frostmod_bikecap.flag now, so a normal player's bike selection runs through
// nothing of ours at all.
int64_t __fastcall hkBikeApply(void* rcx, void* rdx) {
    int shot = g_bikeCapShots.fetch_add(1);
    if (shot < 24) {
        uintptr_t crva = (uintptr_t)_ReturnAddress() - g_base;
        Log("[bikecap] --- APPLY 0xE4550 #%d  rcx=%p rdx=%p  caller=0x%zx%s",
            shot, rcx, rdx, (size_t)crva, (crva < 0x1000000) ? "" : "(ext)");
        if (rdx) { LogHexDump("desc", rdx, 0x140); LogDescStrings(rdx); }
        if (!g_bikeArrayLogged.exchange(true)) LogBikeArray();
    }
    return g_origBikeApply(rcx, rdx);
}

// Tell the player their swapped model needs the category-switch dance, and say so in
// the log for whoever reads it afterwards. This is all a model swap does to the running
// game now: the files on disk have changed and the content catalogs have been
// rebuilt, but the live machine is left strictly alone. Safe from any thread.
//
// It has to be a category switch away and back. Re-selecting the same bike leaves the
// model as it was - the mesh is cached by identity (confirmed in play; the [edf] capture
// below was built to settle exactly this).
//
// v0.9.9 tried to spare the player this step by replaying the game's own bike-apply
// call; that is what crashed the game at the next hand-picked bike. Until the apply can
// be driven from a descriptor we build ourselves, the dance IS the feature.
void NoteModelNeedsCategorySwitch(const char* bikeId, const char* why) {
    std::string bike = bikeId ? bikeId : "";
    if (bike.empty()) return;
    Log("[bikefresh] '%s' swapped (%s) - switch bike category away and back in the garage "
        "to load the new model; re-selecting the same bike does NOT re-read it. (Live "
        "re-apply was removed in v0.9.11: it crashed the game.)",
        bike.c_str(), why ? why : "");
    g_modelSwapped = true;   // said again when the reload that goes with the swap is done
    SetStatus("model swapped - switch bike category away and back", 6000);
}

// ===========================================================================
// LIVE BIKE GFX.CFG (F8 -> G watches; the reload_bike_gfx verb applies once)
//
// Tuning a model swap's grips, levers and chain used to be edit, restart, look, repeat.
// The game parses gfx.cfg into a descriptor inside the vehicle record (vehicle +0x274, a
// bike part and a cockpit part) and its frame code reads those fields again every frame, so
// writing the new numbers there is all it takes: the next frame draws them. src/gfxcfg.h has
// the RE, the key -> offset table and the parser; docs/GFX_CFG.md has the keys for modders.
//
// What is written is what the game's own parser would have written for the same text, into
// the same fields, from the render thread the game draws on. Nothing is allocated or rebuilt.
// Before the first write every instruction the offsets came from is compared with the
// running exe; one difference and the feature stays off.
//
// Names, files, textures and the exhaust are not carried: they are handles and objects the
// parse made once. Those need the game to build the vehicle again (a rejoin).
// ===========================================================================
static int g_gfxSitesOk = -1;   // -1 not checked yet, 0 this build differs, 1 matches

static bool GfxSupported() {
    if (g_game != &GAME_MXB || !g_game->offsets_complete || !g_base) return false;
    if (g_gfxSitesOk < 0) {
        int bad = 0;
        for (int i = 0; i < gfxcfg::kSiteCount; ++i) {
            const gfxcfg::Site& s = gfxcfg::kSites[i];
            if (!CodeMatches(s.rva, s.bytes, (size_t)s.len)) {
                if (bad++ < 3) Log("[gfx] code at 0x%zx differs from beta21e", (size_t)s.rva);
            }
        }
        g_gfxSitesOk = bad ? 0 : 1;
        Log(bad ? "[gfx] live gfx.cfg off: %d of %d checked instructions differ (game updated?)"
                : "[gfx] live gfx.cfg ready: %d of %d checked instructions match",
            bad ? bad : gfxcfg::kSiteCount, gfxcfg::kSiteCount);
    }
    return g_gfxSitesOk == 1;
}

// One 4-byte field of a live descriptor: the old value out, the new one in. POD only (SEH).
static bool GfxStore(uintptr_t addr, uint32_t bits, uint32_t* old) {
    __try {
        *old = *(volatile uint32_t*)addr;
        if (*old != bits) *(volatile uint32_t*)addr = bits;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool GfxFileExists(const std::string& p) {
    const DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// The gfx.cfg the game read for this bike folder, if it is a loose file. 0x45020 builds the
// path as "%sbikes\%s\gfx.cfg" from the bike entry's root (+0x4C0) and folder (+0x00). The
// mods folder is the fallback for a root this process cannot resolve. "" = packed in a .pkz.
static std::string GfxCfgPath(const char* folder) {
    const int idx = BikeIndexOf(folder);
    uintptr_t arr = ReadPtr(mxb::RVA_BIKE_LIST);
    if (idx >= 0 && arr) {
        char root[MAX_PATH] = {0};
        if (SafeCopyStr((void*)(arr + (uintptr_t)idx * mxb::BIKE_STRIDE + mxb::BIKE_CFGNAME), root, sizeof(root))) {
            std::string p = std::string(root) + "bikes\\" + folder + "\\gfx.cfg";
            if (GfxFileExists(p)) return p;
        }
    }
    if (g_modsPath[0]) {
        std::string p = std::string(g_modsPath) + "\\bikes\\" + folder + "\\gfx.cfg";
        if (GfxFileExists(p)) return p;
    }
    return std::string();
}

static bool GfxReadText(const std::string& path, std::string& out) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    out.clear();
    char buf[4096];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0 && out.size() < (1u << 20)) out.append(buf, got);
    fclose(f);
    return true;
}

// Last text seen per path, so a save can say which of its changes need a rejoin.
static std::map<std::string, gfxcfg::Flat> g_gfxLast;

// Put one descriptor's writes in. Returns how many fields changed; logs each one.
static int GfxApplyDesc(int slot, uintptr_t desc, const std::vector<gfxcfg::Write>& writes, bool* fault) {
    int changed = 0;
    for (const gfxcfg::Write& w : writes) {
        uint32_t old = 0;
        if (!GfxStore(desc + (uintptr_t)w.off, w.bits, &old)) { *fault = true; return changed; }
        if (old == w.bits) continue;
        ++changed;
        if (w.field->kind == gfxcfg::Kind::Float) {
            float a, b;
            memcpy(&a, &old, 4); memcpy(&b, &w.bits, 4);
            Log("[gfx] slot %d %s: %g -> %g", slot, w.key.c_str(), a, b);
        } else {
            Log("[gfx] slot %d %s: %u -> %u", slot, w.key.c_str(), old, w.bits);
        }
    }
    return changed;
}

// Read the gfx.cfg of every loaded bike (or only `onlyBike`) and put the live keys onto it.
// False when a file could not be read (an editor still holding it) or a write faulted: the
// watch tries that save again.
bool GfxApply(const char* onlyBike, const char* why) {
    if (!GfxSupported()) {
        Log("[gfx] %s: not applied, this game build is not supported", why);
        SetStatus("gfx.cfg: game version not supported", 4000);
        return true;   // nothing a retry would change
    }
    std::map<std::string, gfxcfg::Flat> read;     // path -> parsed, once per call
    std::vector<std::string> notLive;
    int bikes = 0, changed = 0, noFile = 0;
    bool fault = false, readFail = false;
    for (int i = 0; i < mxb::VEHICLE_MAX && !fault; ++i) {
        const uintptr_t v = VehicleAt(i);
        if (SafeReadInt((const int*)v) == 0) continue;
        char bike[32] = {0};
        if (!SafeCopyStr((void*)(v + mxb::VEH_BIKE), bike, sizeof(bike)) || !bike[0]) continue;
        if (onlyBike && onlyBike[0] && _stricmp(onlyBike, bike) != 0) continue;
        const uintptr_t blk = v + gfxcfg::kVehGfx;
        // Built: the chassis and steer models are loaded, so 0x45020 has filled the block.
        if (SafeReadInt((const int*)(blk + gfxcfg::kChassisModel)) <= 0 ||
            SafeReadInt((const int*)(blk + gfxcfg::kSteerModel)) <= 0) continue;
        const std::string path = GfxCfgPath(bike);
        if (path.empty()) { ++noFile; Log("[gfx] slot %d %s: no loose gfx.cfg", i, bike); continue; }
        auto it = read.find(path);
        if (it == read.end()) {
            std::string text;
            if (!GfxReadText(path, text)) {
                readFail = true;
                Log("[gfx] %s: cannot read", path.c_str());
                continue;
            }
            it = read.emplace(path, gfxcfg::Parse(text)).first;
            auto last = g_gfxLast.find(path);
            if (last != g_gfxLast.end()) {
                for (auto& k : gfxcfg::NotLive(last->second, it->second)) notLive.push_back(k);
            }
            g_gfxLast[path] = it->second;
        }
        std::vector<std::string> bad;
        changed += GfxApplyDesc(i, blk, gfxcfg::Plan(it->second, "", &bad), &fault);
        if (!fault && SafeReadInt((const int*)(blk + gfxcfg::kCockpitParsed)) == 1)
            changed += GfxApplyDesc(i, blk + gfxcfg::kCockpitDesc,
                                    gfxcfg::Plan(it->second, "cockpit/", &bad), &fault);
        for (const auto& k : bad) Log("[gfx] %s: '%s' has a value the game cannot use, skipped", bike, k.c_str());
        ++bikes;
    }
    for (const auto& k : notLive) Log("[gfx] %s changed: needs a rejoin to show", k.c_str());
    Log("[gfx] %s: %d bike(s), %d value(s) changed, %d without a loose gfx.cfg%s", why, bikes,
        changed, noFile, fault ? ", stopped on a fault" : "");
    if (fault)                      SetStatus("gfx.cfg: write failed", 4000);
    else if (!bikes && readFail)    SetStatus("gfx.cfg: file busy", 3000);
    else if (!bikes && noFile)      SetStatus("gfx.cfg: no loose file for this bike", 4000);
    else if (!bikes)                SetStatus("gfx.cfg: no bike loaded", 3000);
    else if (!notLive.empty())      SetStatus("gfx.cfg applied, some keys need a rejoin", 4000);
    else                            SetStatus("gfx.cfg applied", 2500);
    return !fault && !readFail;
}

// The watch: every half second, the loose gfx.cfg of each loaded bike is stat'ed, and a new
// write time or size re-applies that bike. A file is only recorded the first time it is seen,
// so turning the watch on never changes anything by itself. A save that could not be applied
// (file still locked) is tried again on the next polls, up to kGfxRetries times.
struct GfxSeen { uint64_t time; uint64_t size; int tries; };
static const int kGfxRetries = 6;
static std::map<std::string, GfxSeen> g_gfxSeen;

void GfxWatchToggle() {
    const bool on = !g_gfxWatch.load();
    g_gfxWatch.store(on);
    g_gfxSeen.clear();
    SaveOverlaySettings();
    if (on && !GfxSupported()) SetStatus("gfx.cfg: game version not supported", 4000);
    else SetStatus(on ? "gfx.cfg watch: on" : "gfx.cfg watch: off", 2000);
    Log("[gfx] watch %s", on ? "on" : "off");
}

void GfxWatchTick() {
    if (!g_gfxWatch.load()) return;
    static uint64_t next = 0;
    const uint64_t now = GetTickCount64();
    if (now < next) return;
    next = now + 500;
    if (!GfxSupported()) return;
    std::set<std::string> bikes;
    for (int i = 0; i < mxb::VEHICLE_MAX; ++i) {
        const uintptr_t v = VehicleAt(i);
        if (SafeReadInt((const int*)v) == 0) continue;
        char bike[32] = {0};
        if (SafeCopyStr((void*)(v + mxb::VEH_BIKE), bike, sizeof(bike)) && bike[0]) bikes.insert(bike);
    }
    for (const std::string& bike : bikes) {
        const std::string path = GfxCfgPath(bike.c_str());
        if (path.empty()) continue;
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &fa)) continue;
        const GfxSeen s{((uint64_t)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime,
                        ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow, 0};
        auto it = g_gfxSeen.find(path);
        if (it == g_gfxSeen.end()) {
            g_gfxSeen[path] = s;
            std::string text;
            if (GfxReadText(path, text)) g_gfxLast[path] = gfxcfg::Parse(text);
            Log("[gfx] watching %s", path.c_str());
            continue;
        }
        const bool fresh = it->second.time != s.time || it->second.size != s.size;
        if (!fresh && it->second.tries == 0) continue;            // seen and applied
        const int tries = fresh ? 1 : it->second.tries + 1;
        const bool done = GfxApply(bike.c_str(), "gfx.cfg saved");
        it->second = s;
        it->second.tries = (done || tries >= kGfxRetries) ? 0 : tries;
    }
}

// ---------------------------------------------------------------------------
// COMMAND CHANNEL from MXB App.
//
// The reload event carries no payload, so anything that needs an argument (a bike
// id) gets its own channel: MXB App writes %TEMP%\frostmod_cmd.json, then pulses
// Local\FrostModCommand. We read the file on wake and dispatch. Fire-and-forget -
// the app doesn't get a result back, so every refusal is logged HERE.
// The on-disk contract is mirrored in mxb-app's src-tauri/src/frostmod.rs; keep the
// verb names in sync with swap_command_json / refresh_command_json there.
//
// The file is also read WITHOUT an event, on a poll, and that is what makes any of
// this reachable from Linux. There the game runs under Proton and so do we, but MXB
// App is a native Linux process outside the Wine prefix: Local\FrostModCommand is a
// Wine kernel object it cannot open, and %TEMP% is a path it cannot resolve. What it
// can do is write a file into the folder it installed us into - one directory on disk,
// seen from both sides - and wait for us to notice. So on Windows the event still
// arrives and nothing about that path changes; on Linux the write alone is the signal.
// ---------------------------------------------------------------------------

using frostmod::JsonStringField;   // the flat-JSON field reader, in cmdchannel.h

static std::string CommandFilePath() {
    char tmp[MAX_PATH] = {0};
    DWORD n = GetTempPathA(sizeof(tmp), tmp);
    if (!n || n >= sizeof(tmp)) return std::string();
    return std::string(tmp) + "frostmod_cmd.json";
}

// The other place a command can land: our own folder, the one MXB App installed us into
// and the one it can address from outside the prefix. Same folder frostmod_mods.txt and
// the log already live in.
static std::string CommandFilePathBesideUs() {
    // FrostMod's folder: the log's, which is the one frostmod.dir names when there is one.
    char p[MAX_PATH] = {0};
    strcpy_s(p, g_logPath);
    if (!p[0]) return std::string();
    char* slash = strrchr(p, '\\');
    if (!slash) return std::string();
    *(slash + 1) = 0;
    return std::string(p) + "frostmod_cmd.json";
}

// Both, %TEMP% first: that is where every MXB App on Windows has always written, and an
// event means "that file is the fresh one". A dll that can't resolve its own folder - or
// one that lives in %TEMP% - must not contribute the same path twice.
static std::vector<std::string> CommandFilePaths() {
    std::vector<std::string> paths;
    std::string temp = CommandFilePath();
    if (!temp.empty()) paths.push_back(temp);
    std::string beside = CommandFilePathBesideUs();
    if (!beside.empty() && beside != temp) paths.push_back(beside);
    return paths;
}

static bool ReadCommandFile(const std::string& path, std::string& out) {
    FILE* f;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    out.clear();
    char buf[1024];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, got);
    fclose(f);
    return true;
}

// What has already been acted on, so one command runs exactly once however it reached us
// — the event path and the poll read the same files. The rules live in cmdchannel.h and
// are tested there; this is only ever touched on the render thread.
static frostmod::CommandInbox g_inbox;

// Every command file that exists right now.
static frostmod::CommandInbox::Snapshot ReadCommandFiles() {
    frostmod::CommandInbox::Snapshot files;
    for (const std::string& path : CommandFilePaths()) {
        std::string doc;
        if (ReadCommandFile(path, doc)) files.emplace_back(path, doc);
    }
    return files;
}

// Remember what is already lying around without acting on it. A command file survives the
// session that wrote it, and re-running yesterday's reload the moment the game loads is
// at best a surprise. Called from Init.
void SeedCommandFiles() {
    auto files = ReadCommandFiles();
    for (const auto& file : files)
        Log("[cmd] ignoring the command already in %s (left from an earlier run)",
            file.first.c_str());
    g_inbox.Seed(files);
}

// Act on one command document. `path` names where it came from, for the log.
static void DispatchCommand(const std::string& doc, const std::string& path) {
    std::string verb, bikeId;
    if (!JsonStringField(doc, "verb", verb)) {
        Log("[cmd] no 'verb' in %s - ignoring.", path.c_str());
        return;
    }
    JsonStringField(doc, "bikeId", bikeId);
    Log("[cmd] verb='%s' bikeId='%s'", verb.c_str(), bikeId.c_str());

    if (verb == "reload_mods") {
        // MXB App's Reload button, arriving as a file rather than as the reload event it
        // would rather pulse - see the header. Same work either way.
        Log("[cmd] reload requested by MXB App");
        RequestReload();
    } else if (verb == "race_filter") {
        // MXB App's Auto race mode wrote (or deleted) frostmod_racemode.txt: re-read it and
        // run the full reload so the game's lists match it - a join from the in-game
        // browser gets slimmed mid-session. No file clears the filter.
        Log("[cmd] race mode mod list changed - re-reading it and reloading");
        RaceFilterLoad("race_filter");
        RaceFilterEnsureHooks();
        RequestReload();
    } else if (verb == "refresh_tracks") {
        // MXB App: only tracks changed (installed, removed, unlocked).
        Log("[cmd] track refresh requested by MXB App");
        RequestTrackRefresh();
    } else if (verb == "refresh_bikes") {
        // MXB App: a bike changed - its list, the series and the bike paints rebuild.
        Log("[cmd] bike refresh requested by MXB App");
        RequestBikeRefresh();
    } else if (verb == "refresh_gear") {
        Log("[cmd] gear refresh requested by MXB App");
        RequestGearRefresh();
    } else if (verb == "set_rider_looks") {
        std::string encoded;
        if (!JsonStringField(doc, "looks", encoded)) return;
        std::vector<frostmod::RiderLook> looks;
        int skipped = 0;
        frostmod::ParseRiderLooks(encoded, looks, &skipped);
        Log("[cmd] set_rider_looks: %zu riders (%d skipped)", looks.size(), skipped);
        RiderLooksSet(std::move(looks));
    } else if (verb == "refresh_look") {
        // MXB App wrote the rider's outfit into profile.ini. bikeId is set when the same apply
        // swapped that bike's model: one command carries both, because a second one would
        // overwrite the first in the one command file.
        Log("[cmd] look refresh requested by MXB App");
        RequestLookRefresh(bikeId.c_str());
    } else if (verb == "refresh_paints") {
        // MXB App's paint sync has written or removed .pnt files. The paint refresh rebuilds
        // only the paint lists, and its live-paints pass applies whatever riders on track
        // were missing (see LIVE PAINTS). MXB App sends this only to v0.39.0 and later.
        Log("[cmd] paint refresh requested by MXB App");
        RequestPaintRefresh();
    } else if (verb == "reload_bike_gfx") {
        // MXB App / Frost's Studio saved a bike's gfx.cfg: put its grips, levers, chain and
        // rider offset onto the bike now (LIVE BIKE GFX.CFG). bikeId narrows it to that bike
        // folder; without one every loaded bike is re-read.
        (void)GfxApply(bikeId.c_str(), "MXB App");
    } else if (verb == "refresh_bike_model") {
        // Honoured as a notice, not as a re-apply: v0.9.9 acted on this by replaying a
        // captured bike-apply call, which crashed the game at the next hand-picked bike
        // (see the bike-apply block). MXB App v0.7.1+ withholds the verb from anything
        // below v0.9.11, so reaching here means an older app - answer it truthfully.
        NoteModelNeedsCategorySwitch(bikeId.c_str(), "MXB App model swap");
    } else if (verb == "reset_server_browser") {
        // The manual half of the server-browser fix: FrostMod clears this by itself when it
        // recognises the wedge (see WorldWatch), and this is the button for when it declines
        // to — a run that never logged in, or one that has used up its automatic resets.
        // Enqueued rather than run here so the bus call lands on the render thread, which is
        // the thread the game's own browser code runs on.
        EnqueueGameThreadTask([] { ResetServerBrowser("MXB App", true); });
    } else if (verb == "swap_bike") {
        // Stage B (whole-bike in-garage switch) isn't built yet. Say so instead of
        // silently doing nothing - MXB App's garage_swap_bike sends this today.
        Log("[cmd] 'swap_bike' is not implemented yet (in-garage switcher = Stage B); ignoring.");
    } else {
        Log("[cmd] unknown verb '%s' - ignoring.", verb.c_str());
    }
}

// Read + dispatch the command file. Called from the render thread when the command event
// fires.
void HandleFrostModCommand() {
    for (const std::string& path : CommandFilePaths()) {
        std::string doc;
        if (!ReadCommandFile(path, doc)) continue;
        // The event says this file is fresh, so it is dispatched whatever it holds — but
        // the poll has to be told, or it would run the same command again a moment later.
        g_inbox.Note(path, doc);
        DispatchCommand(doc, path);
        return;
    }
    Log("[cmd] command event fired but no command file is readable.");
}

// Notice a command that arrived with no event to announce it. Cheap enough to sit in the
// frame loop: two reads of a file well under a kilobyte, five times a second, on a thread
// that is already drawing. A file that turns up after Init was written by a running app,
// so it is acted on; one that was there at Init was seeded above and is not.
void PollCommandFiles() {
    static ULONGLONG lastPoll = 0;
    ULONGLONG now = GetTickCount64();
    if (g_standalone || now - lastPoll < 200) return;
    lastPoll = now;

    for (const auto& [path, doc] : g_inbox.Fresh(ReadCommandFiles()))
        DispatchCommand(doc, path);
}

// ---------------------------------------------------------------------------
// setup
// ---------------------------------------------------------------------------
// ---- model-sync byte checks (the crash guards own their copies in guards.cpp) ---------
/// The data cell a rip-relative operand we have already matched names, if it is in the image.
static void* SsgCell(const uint8_t* insn, uintptr_t rva, size_t dispAt, size_t len, size_t bytes) {
    const uintptr_t cell = sessionguards::RipTarget(insn, rva, dispAt, len);
    auto* dos = (IMAGE_DOS_HEADER*)g_base;
    auto* nt  = (IMAGE_NT_HEADERS*)(g_base + dos->e_lfanew);
    if (cell < 0x1000 || cell + bytes > nt->OptionalHeader.SizeOfImage) return nullptr;
    return (void*)(g_base + cell);
}

static bool SsgMxbOnly(const char* tag) {
    if (g_game == &GAME_MXB) return true;
    Log("[%s] guard off for %s - the offsets are MX Bikes' only.", tag, g_game->display);
    return false;
}

// ---- per-rider bike model sync builders -------------------------------------------
// Only the bike index passed to gfx construction changes. The vehicle record, physics bike
// index and collision objects are never written, so this remains a visual substitution.
using BmsBuild_t = int64_t(__fastcall*)(void*, int, uint64_t, uint64_t, uint64_t, uint64_t,
    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
using BmsDeferred_t = int64_t(__fastcall*)(void*, int, int, void*, uint64_t, uint64_t,
    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
using BmsPaintLookup_t = int64_t(__fastcall*)(void*, int, const char*, int*);
static BmsBuild_t g_origBmsBuild = nullptr;
static BmsDeferred_t g_origBmsDeferred = nullptr;
static BmsPaintLookup_t g_origBmsPaintLookup = nullptr;
static LONG g_bmsLoggedKey[64]{};
static LONG g_bmsLoggedValid[64]{};

// Kept as a POD/SEH function: a malformed block or bike table can only make this builder use
// the game's original index. The table overload writes a fixed stack buffer, so this hot path
// does not allocate.
static int RemapBikeIndex(void* block, int bikeIdx) {
    int result = bikeIdx;
    bool held = false;
    __try {
        if (!g_rsOn.load(std::memory_order_relaxed)) return bikeIdx;
        const int slot = frostmod::bikesync::SlotOfBlock((uintptr_t)block,
            g_base + mxb::RVA_VEHICLES, mxb::VEHICLE_STRIDE, mxb::VEH_GFX, mxb::VEHICLE_MAX);
        if (slot < 0 || slot == SafeReadInt((const int*)(g_base + mxb::RVA_OWN_VEHICLE)) - 1)
            return bikeIdx;
        const int key = SafeReadInt((const int*)(VehicleAt(slot) + mxb::VEH_KEY));
        char shadow[64] = {0};
        AcquireSRWLockShared(&g_bmsTableLock); held = true;
        const bool found = g_bmsTable.Lookup(slot, key, shadow, sizeof(shadow));
        ReleaseSRWLockShared(&g_bmsTableLock); held = false;
        if (!found) return bikeIdx;
        const int shadowIdx = BikeIndexOf(shadow);
        const uintptr_t entry = BmsBikeEntry(shadowIdx);
        if (shadowIdx < 0 || !BmsGfxLoaded(entry)) return bikeIdx;
        result = shadowIdx;
        const bool first = InterlockedCompareExchange(&g_bmsLoggedValid[slot], 1, 0) == 0;
        const LONG previousKey = InterlockedExchange(&g_bmsLoggedKey[slot], key);
        if (first || previousKey != key)
            Log("[modelsync] slot %d key %d: visual bike '%s' (index %d instead of %d)",
                slot, key, shadow, shadowIdx, bikeIdx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (held) ReleaseSRWLockShared(&g_bmsTableLock);
        return bikeIdx;
    }
    return result;
}

static int64_t __fastcall hkBmsBuild(void* block, int bike, uint64_t a2, uint64_t a3,
    uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8, uint64_t a9,
    uint64_t a10, uint64_t a11, uint64_t a12, uint64_t a13, uint64_t a14,
    uint64_t a15, uint64_t a16, uint64_t a17, uint64_t a18) {
    const int idx = RemapBikeIndex(block, bike);
    return g_origBmsBuild(block, idx, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11,
                          a12, a13, a14, a15, a16, a17, a18);
}

static int64_t __fastcall hkBmsDeferred(void* block, int bike, int a2, void* a3,
    uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8, uint64_t a9,
    uint64_t a10, uint64_t a11, uint64_t a12, uint64_t a13, uint64_t a14,
    uint64_t a15, uint64_t a16, uint64_t a17, uint64_t a18, uint64_t a19, uint64_t a20) {
    const int idx = RemapBikeIndex(block, bike);
    return g_origBmsDeferred(block, idx, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11,
                             a12, a13, a14, a15, a16, a17, a18, a19, a20);
}

static int64_t __fastcall hkBmsPaintLookup(void* block, int bike, const char* paint, int* out) {
    const int idx = RemapBikeIndex(block, bike);
    return g_origBmsPaintLookup(block, idx, paint, out);
}

static void InstallBikeModelSync() {
    if (!g_rsOn.load() || g_origBmsBuild || g_unloading.load()) return;
    if (!SsgMxbOnly("modelsync")) return;
    static const uint8_t build[] = {0x4C,0x8B,0xDC,0x55,0x48,0x81,0xEC,0x90,0x03,0x00,0x00};
    static const uint8_t deferred[] = {0x48,0x89,0x5C,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57};
    static const uint8_t paint[] = {0x55,0x56,0x41,0x54,0x41,0x55,0x41,0x56,0x48,0x81,0xEC,0x90,0x03,0x00,0x00};
    static const uint8_t load[] = {0x48,0x89,0x5C,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x57};
    if (!CodeMatches(mxb::RVA_BIKE_BUILD, build, sizeof(build)) ||
        !CodeMatches(mxb::RVA_BIKE_BUILD_DEFERRED, deferred, sizeof(deferred)) ||
        !CodeMatches(mxb::RVA_BIKE_PAINT_LOOKUP, paint, sizeof(paint)) ||
        !CodeMatches(mxb::RVA_BIKE_GFX_LOAD, load, sizeof(load))) {
        Log("[modelsync] hooks not installed: beta21e builder/load bytes do not match (game updated?)");
        return;
    }
    const bool a = InstallHook((void*)(Code(mxb::RVA_BIKE_BUILD)), (void*)&hkBmsBuild,
                               (void**)&g_origBmsBuild, "modelSyncBikeBuild(0x4D8C0)");
    const bool b = InstallHook((void*)(Code(mxb::RVA_BIKE_BUILD_DEFERRED)), (void*)&hkBmsDeferred,
                               (void**)&g_origBmsDeferred, "modelSyncDeferred(0x45020)");
    const bool c = InstallHook((void*)(Code(mxb::RVA_BIKE_PAINT_LOOKUP)), (void*)&hkBmsPaintLookup,
                               (void**)&g_origBmsPaintLookup, "modelSyncPaintLookup(0x455C0)");
    g_bmsHooksReady.store(a && b && c);
    Log("[modelsync] visual bike builders %s (%d/3 hooks)", a && b && c ? "on" : "incomplete",
        (int)a + (int)b + (int)c);
}

// ===========================================================================
// PROTECTION  -  what the guards caught, kept for MXB App (src/protection.h)
//
// Each guard calls ProtCatch() where it already notes the catch in the crash trail. Once a
// frame ProtTick() writes each kind that fired, once per session, as a line of
// frostmod-protection.jsonl beside the crash reports. MXB App turns that into the home card,
// the note after a session and the Crash protection page. A session is the track and server
// the crash context holds (both copies of FrostMod see it, the plugin copy directly and the
// injected one through MirrorPluginSession), so a new event, a track change or going back to
// the menus starts one.
// ===========================================================================
static protection::Ledger g_prot;
static std::string        g_protKey;          // inSession|track|server, the session it last saw
static bool               g_protTrimmed = false;

static void ProtCatch(protection::Kind k) { g_prot.Catch(k); }

static bool ProtPath(char* out, size_t n) {
    const char* dir = frostmod::crash::ReportDir();
    if (!dir || !dir[0]) return false;   // the session plugin's copy writes nothing
    _snprintf_s(out, n, _TRUNCATE, "%s\frostmod-protection.jsonl", dir);
    return true;
}

static void ProtTrim(const char* path) {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") || !f) return;
    std::string text;
    char buf[8192];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, got);
    fclose(f);
    const std::string kept = protection::KeepNewest(text, protection::kMaxLines);
    if (kept.size() == text.size()) return;
    if (fopen_s(&f, path, "wb") || !f) return;
    fwrite(kept.data(), 1, kept.size(), f);
    fclose(f);
}

static void ProtTick() {
    char path[MAX_PATH];
    if (g_standalone || !ProtPath(path, sizeof(path))) return;
    if (!g_protTrimmed) { g_protTrimmed = true; ProtTrim(path); }
    auto& ctx = frostmod::crash::TheContext();
    // Read the session the catches belong to before deciding whether a new one began: what
    // fired since the last frame happened in the session we last saw.
    const uint32_t mask = g_prot.Take();
    if (mask) {
        FILE* f = nullptr;
        if (!fopen_s(&f, path, "ab") && f) {
            const int64_t now = (int64_t)_time64(nullptr);
            for (int i = 0; i < protection::kKinds; ++i) {
                if (!(mask & (1u << i))) continue;
                const auto k = (protection::Kind)i;
                const std::string line = protection::Line(k, now, ctx.track, ctx.server, FROSTMOD_VERSION);
                fwrite(line.data(), 1, line.size(), f);
                Log("[protection] caught: %s (%s) - counted once for this session.",
                    protection::Info(k).name, protection::Info(k).site);
            }
            fclose(f);
        }
    }
    std::string key = ctx.inSession.load(std::memory_order_relaxed) ? "1|" : "0|";
    key += ctx.track; key += '|'; key += ctx.server;
    if (key != g_protKey) { g_protKey = key; g_prot.NewSession(); }
}

// ===========================================================================
// NANTRAP  -  where the physics NaN is made (opt-in: nantrap=1 in frostmod_radar.cfg)
//
// The terrain guard above refuses a NaN position; it cannot say where the NaN came from,
// because by then the code that made it has returned. This can. Around each call of the sim
// step it unmasks only the invalid-operation exception, so the first 0/0, inf-inf or
// sqrt(-x) in the step faults on the instruction that did it. src/nantrap.cpp records that
// instruction, the registers and the stack, masks the exception again and resumes the same
// instruction, which then gives the same NaN a stock game gets. One report per session (or
// nantrapmax=N distinct sites), then the trap disarms and the step runs as stock.
//
// Default off. Nothing here runs, and the step is not hooked, unless the file says nantrap=1.
// ===========================================================================
using SimStepFn = int32_t (*)(int32_t, float);
static SimStepFn g_origSimStep = nullptr;

static void TlAfterStep(int32_t slot, float dt);
static bool NtSpawnStep(int32_t slot);
static std::atomic<bool> g_tlOn{false};
static int32_t hkSimStep(int32_t slot, float dt) {
    const bool nr = guards::NanRecoverLive();
    // A NaN put into a bike between steps (by anything but the step) is reset before the bike
    // code reads it.
    if (nr) guards::NanRecoverCheck(slot, true);
    // A bike's first steps run stock: the game's own throwaway 0 * inf there is not the NaN we
    // want, and it would use up the report (tyrelog::kSpawnSettle).
    if (!nantrap::Armed() || NtSpawnStep(slot)) {
        const int32_t rc = g_origSimStep(slot, dt);
        if (g_tlOn.load(std::memory_order_relaxed)) TlAfterStep(slot, dt);
        if (nr) guards::NanRecoverCheck(slot, false);
        return rc;
    }
    const uint32_t saved = nantrap::Enter();
    const int32_t rc = g_origSimStep(slot, dt);
    nantrap::Restore(saved);   // the game's MXCSR, exactly as it was
    // The ring takes this step before a trap report goes out, so the report's CSV ends on the
    // step that made the NaN. The reset comes after both, so they show the NaN, not the fix.
    if (g_tlOn.load(std::memory_order_relaxed)) TlAfterStep(slot, dt);
    nantrap::Flush();          // a pending report, if the step trapped; nothing otherwise
    if (nr) guards::NanRecoverCheck(slot, false);
    return rc;
}

// ===========================================================================
// TYRELOG  -  the last ~2 s of the bike's tyres, for the NaN (nantrap=1; tyrelog=0 drops it)
//
// After each sim step returns, copy the player's bike's wheel spin, tyre sample radius,
// first sample point and ground gap, and its chassis position and velocities, into a
// 1,000-step ring (src/tyrelog.h). The player's bike is the one whose handle is in their own
// vehicle record; when that is not known, up to 4 active bikes go in, each tagged. Write the
// ring out as frostmod-nan-ring-*.csv when the trap fires, when the first NaN height query is
// refused, and on a crash; the crash and trap
// reports name it as "nanRing". Read-only: plain loads, nothing written to the game, no hook
// of its own. Every offset is checked against the exe's bytes before it turns on.
// ===========================================================================
static tyrelog::Ring<tyrelog::kRows> g_tlRing;   // 2 s, up to 4 bikes a step
static const uint8_t* g_tlWorlds = nullptr;    // the world slot array the sim step indexes
static uint64_t g_tlSteps = 0;
static bool g_tlRefusalDumped = false;
static std::atomic<int> g_tlDumps{0};
static constexpr int kTlMaxDumps = 6;          // a session's worth: refusal, trap(s), crash
static constexpr int kTlKeepFiles = 12;        // ring CSVs kept in the folder, newest first
static constexpr unsigned kTlTimedSteps = 5000;

// No C++ objects with destructors in here: the caller wraps it in __try.
static void TlSampleRaw(int32_t slot, float dt) {
    if (slot < 1 || slot > 3 || !g_tlWorlds) return;
    const uint8_t* world = g_tlWorlds + (size_t)(slot - 1) * tyrelog::kWorldStride;
    const uint8_t* list = nullptr;
    memcpy(&list, world + tyrelog::kWorldBikeList, sizeof(list));
    const int n = tyrelog::ListCount(list);
    if (n <= 0 || n > tyrelog::kMaxBikes) return;
    // The player's bike handle, from their own vehicle record (0 when there is none).
    int32_t own = 0;
    int32_t ownRec = 0;
    memcpy(&ownRec, (const void*)(g_base + mxb::RVA_OWN_VEHICLE), 4);
    if (ownRec >= 1 && ownRec <= mxb::VEHICLE_MAX)
        memcpy(&own, (const void*)(VehicleAt(ownRec - 1) + tyrelog::kVehicleBikeHandle), 4);
    const uint8_t* bikes[tyrelog::kMaxBikes];
    int32_t handles[tyrelog::kMaxBikes];
    bool active[tyrelog::kMaxBikes];
    for (int i = 0; i < n; ++i) {
        bikes[i] = tyrelog::ListItem(list, i);
        int32_t on = 0;
        handles[i] = 0;
        if (bikes[i]) {
            memcpy(&on, bikes[i] + tyrelog::kBikeActive, 4);
            memcpy(&handles[i], bikes[i] + tyrelog::kBikeHandle, 4);
        }
        active[i] = bikes[i] && on != 0;
    }
    int pick[tyrelog::kMaxTagged];
    bool local = false;
    const int k = tyrelog::PickBikes(handles, active, n, own, pick, &local);
    if (k == 0) return;
    const uint64_t step = ++g_tlSteps;
    for (int j = 0; j < k; ++j) {
        const int i = pick[j];
        const uint8_t* body = nullptr;
        memcpy(&body, bikes[i] + tyrelog::kBikeChassis, sizeof(body));
        tyrelog::Step& s = g_tlRing.Next();
        s.step = step;
        s.dt = dt;
        s.slot = (int16_t)slot;
        s.bikes = (int16_t)n;
        s.index = (int16_t)i;
        s.handle = handles[i];
        s.local = local ? 1 : 0;
        tyrelog::ReadBike(bikes[i], body, s);
        g_tlRing.Commit();
    }
}

// Whether any active bike in this world slot is in its first steps (tyrelog::JustSpawned).
// Needs the world array, so it only works with the ring's byte checks passed (tyrelog on, the
// default); without it every step is armed, as before. No C++ objects: wrapped in __try below.
static bool NtSpawnStepRaw(int32_t slot) {
    if (slot < 1 || slot > 3 || !g_tlWorlds) return false;
    const uint8_t* world = g_tlWorlds + (size_t)(slot - 1) * tyrelog::kWorldStride;
    const uint8_t* list = nullptr;
    memcpy(&list, world + tyrelog::kWorldBikeList, sizeof(list));
    const int n = tyrelog::ListCount(list);
    if (n <= 0 || n > tyrelog::kMaxBikes) return false;
    for (int i = 0; i < n; ++i) {
        const uint8_t* bike = tyrelog::ListItem(list, i);
        if (!bike) continue;
        int32_t on = 0;
        float t = 0;
        memcpy(&on, bike + tyrelog::kBikeActive, 4);
        memcpy(&t, bike + tyrelog::kBikeTime, 4);
        if (on != 0 && tyrelog::JustSpawned(t)) return true;
    }
    return false;
}

static bool NtSpawnStep(int32_t slot) {
    bool spawn = false;
    __try {
        spawn = NtSpawnStepRaw(slot);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        spawn = false;
    }
    static std::atomic<bool> said{false};
    if (spawn && !said.exchange(true))
        Log("[nantrap] a bike's first %.0f ms run untrapped (the game's own 0*inf on a new bike "
            "is not the crash NaN). Trap stays armed for the rest.", tyrelog::kSpawnSettle * 1000.0f);
    return spawn;
}

static bool TlSample(int32_t slot, float dt) {
    __try {
        TlSampleRaw(slot, dt);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void TlPrune() {
    const char* dir = frostmod::crash::ReportDir();
    if (!dir || !dir[0]) return;
    struct Found { char name[MAX_PATH]; FILETIME when; };
    static Found found[64];
    int n = 0;
    char pattern[MAX_PATH];
    _snprintf_s(pattern, sizeof(pattern), _TRUNCATE, "%s\\frostmod-nan-ring-*.csv", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (n < 64) { strcpy_s(found[n].name, fd.cFileName); found[n].when = fd.ftLastWriteTime; ++n; }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    while (n > kTlKeepFiles) {
        int oldest = 0;
        for (int i = 1; i < n; ++i)
            if (CompareFileTime(&found[i].when, &found[oldest].when) < 0) oldest = i;
        char path[MAX_PATH];
        _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\%s", dir, found[oldest].name);
        DeleteFileA(path);
        found[oldest] = found[--n];
    }
}

// crash::RingWriter: the trap report, the crash filter and the refusal below all come here.
// Names the file it wrote (a leaf) in `name`. No logging: the crash filter calls it.
static bool TlWrite(const char* reason, char* name, size_t n) {
    if (!g_tlOn.load(std::memory_order_relaxed) || !name || !n) return false;
    name[0] = 0;
    if (g_tlRing.Count() == 0) return false;
    if (g_tlDumps.fetch_add(1) >= kTlMaxDumps) return false;
    const char* dir = frostmod::crash::ReportDir();
    if (!dir || !dir[0]) return false;
    SYSTEMTIME local, utc;
    GetLocalTime(&local);
    GetSystemTime(&utc);
    tyrelog::FileName(local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute,
                      local.wSecond, reason, name, n);
    char path[MAX_PATH], whenUtc[32];
    _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\%s", dir, name);
    _snprintf_s(whenUtc, sizeof(whenUtc), _TRUNCATE, "%04d-%02d-%02dT%02d:%02d:%02dZ", utc.wYear,
                utc.wMonth, utc.wDay, utc.wHour, utc.wMinute, utc.wSecond);
    FILE* fp = nullptr;
    if (fopen_s(&fp, path, "wb") != 0 || !fp) { name[0] = 0; return false; }
    setvbuf(fp, nullptr, _IOFBF, 1 << 16);
    tyrelog::Meta m;
    m.reason = reason;
    m.version = frostmod::crash::Version();
    m.whenUtc = whenUtc;
    m.track = frostmod::crash::TheContext().track;   // the folder name; no rider, no server
    tyrelog::WriteCsv(g_tlRing, m,
                      [](void* user, const char* line) {
                          std::fputs(line, (FILE*)user);
                          std::fputc('\n', (FILE*)user);
                      },
                      fp);
    std::fclose(fp);
    TlPrune();
    return true;
}

static void TlAfterStep(int32_t slot, float dt) {
    // The cost, measured on the player's own machine: the first few thousand samples are
    // timed and the mean goes in the log once.
    static unsigned timed = 0;
    static long long ticks = 0;
    LARGE_INTEGER a{}, b{};
    const bool timing = timed < kTlTimedSteps;
    if (timing) QueryPerformanceCounter(&a);
    const bool ok = TlSample(slot, dt);
    if (timing) {
        QueryPerformanceCounter(&b);
        ticks += b.QuadPart - a.QuadPart;
        if (++timed == kTlTimedSteps) {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            const double ns =
                f.QuadPart ? (double)ticks * 1e9 / (double)f.QuadPart / kTlTimedSteps : 0.0;
            Log("[tyrelog] sampling costs %.0f ns a step (mean of %u steps; a step is 2 ms).", ns,
                kTlTimedSteps);
        }
    }
    if (!ok) {
        g_tlOn.store(false, std::memory_order_relaxed);
        Log("[tyrelog] a read faulted - the ring is off for the rest of this session.");
        return;
    }
    // The first refused NaN height query: the ring now ends a step or so after it.
    if (!g_tlRefusalDumped && guards::TerrainGuardedCount() > 0) {
        g_tlRefusalDumped = true;
        char name[MAX_PATH];
        if (TlWrite("refusal", name, sizeof(name)))
            Log("[tyrelog] first refused NaN height query: the last %zu steps are in %s",
                g_tlRing.Count(), name);
    }
}

// After the sim-step hook is in. `fn` is the sim step as found.
static void TlInstall(const uint8_t* fn) {
    if (!tyrelog::Enabled(g_ntCfg.on, g_tlCfg)) {
        Log("[tyrelog] off (tyrelog=0): the trap runs without the tyre ring.");
        return;
    }
    for (const tyrelog::Check& c : tyrelog::kChecks) {
        if (!CodeMatches(c.rva, c.bytes, (size_t)c.len)) {
            Log("[tyrelog] off: %s does not match at RVA 0x%zx (game updated?). The trap still "
                "runs.", c.what, (size_t)c.rva);
            return;
        }
    }
    // The world slot array, off the sim step's own lea.
    int32_t rel = 0;
    memcpy(&rel, fn + tyrelog::kSimStepLeaAt + 3, 4);
    const uint8_t* worlds = fn + tyrelog::kSimStepLeaAt + 7 + rel;
    auto dos = (const IMAGE_DOS_HEADER*)g_base;
    auto nt = (const IMAGE_NT_HEADERS*)((const uint8_t*)g_base + dos->e_lfanew);
    const uint8_t* lo = (const uint8_t*)g_base;
    const uint8_t* hi = lo + nt->OptionalHeader.SizeOfImage;
    if (worlds < lo || worlds + 3 * tyrelog::kWorldStride > hi) {
        Log("[tyrelog] off: the world array the sim step points at is outside the exe.");
        return;
    }
    g_tlWorlds = worlds;
    frostmod::crash::SetRingWriter(&TlWrite);
    g_tlOn.store(true, std::memory_order_release);
    Log("[tyrelog] ON (with nantrap=1): the last %zu physics steps of your bike's tyre spin, "
        "sample radius, sample point and chassis speed are kept and written to frostmod-nan-ring-*.csv on the "
        "trap, the first refused NaN height query, or a crash. Read-only.", tyrelog::kSteps);
}

// nantrap= / nantrapmax= straight from the file: the hook goes in before LoadOverlaySettings.
static void NtReadCfg() {
    char p[MAX_PATH]; OverlaySettingsPath(p, sizeof(p)); if (!p[0]) return;
    FILE* f = nullptr; if (fopen_s(&f, p, "r") || !f) return;
    char line[128];
    int v = 0;
    while (fgets(line, sizeof(line), f)) {
        if (nantrap::ParseCfgLine(line, g_ntCfg)) continue;
        if (tyrelog::ParseCfgLine(line, g_tlCfg)) continue;
        if (sscanf_s(line, "nanrecover=%d", &v) == 1) guards::nanrecover_on.store(v != 0);
    }
    fclose(f);
}

// The sim step hook carries two things: nantrap=1 (off by default) and nanrecover (on by
// default). Either one puts it in; with both off the step is not touched.
static void InstallNanTrap() {
    NtReadCfg();
    bool trap = g_ntCfg.on;
    bool rec = guards::nanrecover_on.load();
    if (!rec) Log("[nanrecover] off by config (nanrecover=0)");
    if (!trap && !rec) return;   // no hook, no handler, nothing
    if (!g_game->offsets_complete || g_game != &GAME_MXB) {
        Log("[nantrap] off for %s - the sim step is MX Bikes' and has no twin here.", g_game->display);
        return;
    }
    const uint8_t* fn = guards::ResolveSimStep("nantrap");
    if (!fn) return;
    // Before the hook: every byte the reset relies on, and the world array it walks.
    if (rec) rec = guards::NanRecoverInstall(fn);
    // Handler first, then the hook: a step must never run armed with nothing to catch it.
    if (trap) {
        nantrap::Install([](const char* line) { Log("%s", line); }, g_ntCfg);
        trap = nantrap::Armed();
    }
    if (!trap && !rec) return;
    if (!guards::InstallSimStepHook(fn, (void*)&hkSimStep, (void**)&g_origSimStep)) {
        if (trap) nantrap::Uninstall();
        return;
    }
    if (rec) {
        guards::NanRecoverSetLive(true);
        Log("[nanrecover] ON: after every physics step each bike's bodies, wheels and suspension "
            "are checked for a value that is not a number. One that is gets the game's own "
            "reset (place-bike 0x%zx) where it was a moment before, instead of the crash. A "
            "finite bike is never touched. nanrecover=0 turns it off.",
            (size_t)nanrecover::kRvaReset);
    }
    if (trap) {
        Log("[nantrap] ON (nantrap=1): the first invalid FP op in the sim step is logged and "
            "sent as nan_first_fault, up to %d site(s) this session. The game computes the "
            "same values it does without it.", g_ntCfg.max);
        TlInstall(fn);
    }
}

DWORD WINAPI Init(LPVOID) {
    // __DATE__/__TIME__ = when THIS dll was compiled. If this timestamp isn't
    // recent, you're running a stale frostmod.dll (rebuild failed to overwrite it,
    // usually because the game had it locked). Close the game before rebuilding.
    Log("=============== Game integration v" FROSTMOD_VERSION " loading (dll built " __DATE__ " " __TIME__ ") ===============");
    {
        char self[MAX_PATH] = {0};
        if (g_selfModule) GetModuleFileNameA(g_selfModule, self, sizeof(self));
        const char* name = strrchr(self, '\\') ? strrchr(self, '\\') + 1 : self;
        const size_t nl = strlen(name);
        const bool plugin = nl > 4 && _stricmp(name + nl - 4, ".dlo") == 0;
        Log("[init] mode: %s (%s)", plugin ? "game plugin - loaded by the game, nothing injected"
                                           : "injected by frostmod.exe", name);
        if (g_baseNote[0]) Log("%s", g_baseNote);
        if (g_standalone)
            Log("[init] game integration on its own (gi.dlo, no MXB App): settings in gi.ini beside it; "
                "the session block, Game SDK feed, command files, master list and protection log stay off");
        LogPathNote();
    }

    // Before anything else that could fault, so a crash during our own setup is reported
    // rather than being another log that simply stops.
    InstallCrashReports();
    frostmod::crash::Note("FrostMod v" FROSTMOD_VERSION " loaded");

    LogHostGame();
    g_base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));  // the game exe
    hookutil::SetLog(&Log);
    hookutil::SetUnloadingFlag(&g_unloading);
    hookutil::SetGameContext(g_base, g_game);
    Log("[init] %s - module base = %p", g_game->display, (void*)g_base);
    if (!g_game->offsets_complete)
        Log("[init] NOTE: %s for %s. The server browser filter and anything else needing "
            "the un-ported groups stays off.",
            g_game->content_derived() ? "only the content-load offsets are ported"
                                      : "NO offsets are derived - the plugin API only",
            g_game->display);

    if (MH_Initialize() != MH_OK) { Log("[init] MinHook init failed"); return 1; }

    // MXB App -> FrostMod commands (payload file + this event); see HandleFrostModCommand.
    if (!g_standalone) {
        g_cmdEvent = CreateEventA(nullptr, FALSE /*auto-reset*/, FALSE, "Local\\FrostModCommand");
        if (!g_cmdEvent) Log("[init] note: could not create command event (%lu)", GetLastError());
        // Whatever command file is already on disk belongs to a previous session. Record it
        // so the poll doesn't open this one by running it.
        SeedCommandFiles();
    }

    // triggers shared with frostmod.exe: R = reload, D = dump server list.
    g_reloadEvent = CreateEventA(nullptr, FALSE /*auto-reset*/, FALSE, "Local\\FrostModReload");
    g_dumpEvent   = CreateEventA(nullptr, FALSE /*auto-reset*/, FALSE, "Local\\FrostModDumpNow");
    if (!g_reloadEvent) Log("[init] note: could not create reload event (%lu)", GetLastError());
    // The event is auto-reset and outlives the game while frostmod.exe (or MXB App) holds it,
    // so a pulse sent while no game was running - a paint sync, the mods watcher - is still
    // set when the next game starts. Consumed on the first frame, it ran the full 21-step
    // reload at every game start (seen in a player's log: 40 of 41 sessions, 7-11 s each
    // with the mods on another drive), right while the game loads or joins. The game reads
    // the mods folder itself at startup, so a signal from before now asks for nothing.
    if (g_reloadEvent && WaitForSingleObject(g_reloadEvent, 0) == WAIT_OBJECT_0)
        Log("[init] ignoring a reload signal sent before this game started (the game's own "
            "startup scan already reads the mods folder)");
    if (g_game->content_derived())
        Log("[init] reload = re-run content load (fcn.1400ef210); press R / the menu key to trigger.");

    // CONTENT hooks first and ASAP - they're timing-critical: we must be hooked
    // before the game's one-time startup mods scan. Wait for the code to be
    // decrypted (SteamStub), then hook.
    uintptr_t scanAddr = WaitForScanner(30000 /*ms*/);
    guards::Configure({&Log, g_base, g_game, &ProtCatch});
    if (scanAddr) {
        // Race mode's list has to be in place before the startup scan, like the hook itself.
        RaceFilterLoad("startup");
        RaceFilterEnsureHooks();
        InstallHook((void*)scanAddr, &hkScan, (void**)&g_origScan, "scanFolder");

        // Resolve the content-load routine (fcn.1400ef210) - the reload target - and only
        // accept it if it still calls every step of the table (see StepsCalledFrom): a
        // reload with a stale step crashes the game.
        if (!g_game->content_init) {
            // Not an error: this title's addresses have not been derived, and the scan
            // hook installed just above is what collects them.
            Log("[init] %s has no content-load RVA yet - reload stays off, capture is on.",
                g_game->display);
        } else {
            uintptr_t ci = Code(g_game->content_init);
            uint8_t *cb, *ce;
            if (ci && GetExecRange(g_base, &cb, &ce) && (uint8_t*)ci >= cb && (uint8_t*)ci < ce) {
                const size_t len = (size_t)(ce - (uint8_t*)ci) < 0x1000 ? (size_t)(ce - (uint8_t*)ci) : 0x1000;
                if (StepsCalledFrom((const uint8_t*)ci, len, ci - g_base,
                                    g_game->reload_steps, g_game->reload_count)) {
                    g_contentInit = (ContentInit_t)ci;
                    Log("[init] content-load routine @ RVA 0x%zx - reload ready (R / the menu key).",
                        (size_t)(ci - g_base));
                } else {
                    Log("[init] content-load routine @ RVA 0x%zx does not call every reload step "
                        "- this game build is not the one the table is for; reload disabled.",
                        (size_t)(ci - g_base));
                }
            } else {
                Log("[init] WARNING: content-load RVA 0x%zx outside .text; reload disabled.",
                    (size_t)g_game->content_init);
            }
        }

        // The registry reset is hooked only if its prologue (mxb::SIG_REGISTRY_RESET) is
        // where its pattern was found.
        //
        // MX Bikes only: RVA_REGISTRY_RESET has no twin derived for other titles, and it
        // is a capture-only diagnostic. Splicing a detour at that address in another
        // binary writes a jmp into whatever happens to live there, so it stays off until
        // the address is derived for that title.
        if (g_game->offsets_complete) {
            uint8_t* resetAt = (uint8_t*)Code(mxb::RVA_REGISTRY_RESET);
            if (resetAt && MatchAt(resetAt, mxb::SIG_REGISTRY_RESET, mxb::SIG_REGISTRY_RESET_MASK))
                InstallHook(resetAt, &hkReset, (void**)&g_origReset, "registryReset");
            else
                Log("[sig] registryReset isn't the function offsets.h names - not hooked.");
            guards::InstallGhsGuard();
            guards::InstallTerrainGuard();
            guards::InstallTrainerGuard();
            guards::InstallTyreFallback();
            InstallNanTrap();   // nantrap=1 only (frostmod_radar.cfg): diagnostic
        } else {
            Log("[init] registryReset capture off for %s - that RVA is MX Bikes' and has "
                "no twin here.", g_game->display);
        }

        // OPT-IN PROBE: if frostmod.exe --probe-mount left the flag next to us, hook
        // the real .pkz-mount function (0x15a9e0) to log how it's
        // called - so we can learn which arg is the path and build a real reload.
        char probe[MAX_PATH] = {0};
        if (g_logPath[0]) {
            strcpy_s(probe, g_logPath);
            if (char* s = strrchr(probe, '\\')) { *(s + 1) = 0; strcat_s(probe, "frostmod_probe.flag"); }
        }
        if (probe[0] && GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES) {
            if (uintptr_t mountAddr = Code(mxb::RVA_MOUNT_ONE_PKZ)) {
                Log("[probe] --probe-mount active: hooking pkz-mount @ RVA 0x%zx to log its args.",
                    (size_t)(mountAddr - g_base));
                InstallHook((void*)mountAddr, &hkMount, (void**)&g_origMount, "mountPkz(0x15a9e0)");
            }
        }
    } else {
        Log("[init] content hooks NOT installed - reload is unavailable on this build "
            "until offsets.h is updated. (mods listing + logs still work.)");
    }

    // RENDER hooks (drive Tick: F8, the reload-event check, and running reloads on
    // the game thread). Not timing-critical for capture, so we can wait for
    // opengl32 to load - when injecting early it isn't mapped yet. gdi32 is always
    // present. Reload only runs much later (when you press R), by which point
    // these are installed.
    if (HMODULE gdi = GetModuleHandleA("gdi32.dll"))
        if (auto p = GetProcAddress(gdi, "SwapBuffers"))
            InstallHook((void*)p, &hkSwapBuffers,
                        (void**)&g_origSwapBuffers, "gdi32!SwapBuffers");

    HMODULE gl = nullptr;
    for (int i = 0; i < 3000 && !(gl = GetModuleHandleA("opengl32.dll")); ++i) Sleep(10);
    if (gl) {
        if (auto p = GetProcAddress(gl, "wglSwapBuffers"))
            InstallHook((void*)p, &hkWglSwapBuffers,
                        (void**)&g_origWglSwapBuffers, "opengl32!wglSwapBuffers");
    } else {
        Log("[init] note: opengl32 not loaded; relying on gdi32!SwapBuffers for the tick.");
    }
    DiInstallKeyboardGate();
    MdInstallCore();   // memdiag=1 only (frostmod_radar.cfg): GL upload accounting

    // OPT-IN (frostmod.exe --dump-serverlist): hook the master opcode handler
    // (signature-validated, clean prologue) and dump the server-list blob once per
    // completed list, to learn its record format. Safe; off by default.
    {
        char flag[MAX_PATH] = {0};
        if (g_logPath[0]) {
            strcpy_s(flag, g_logPath);
            if (char* s = strrchr(flag, '\\')) { *(s + 1) = 0; strcat_s(flag, "frostmod_dumplist.flag"); }
        }
        bool armed = flag[0] && GetFileAttributesA(flag) != INVALID_FILE_ATTRIBUTES;
        // MX Bikes only. The handler itself is signature-validated, but the blob it dumps
        // (RVA_MP_LIST_BLOB) and the state counters beside it are fixed MX RVAs, so on
        // another title this would report whatever memory happens to sit there.
        if (armed && !g_game->offsets_complete) {
            Log("[srvlist] flag present but ignored: the master-protocol offsets are "
                "MX Bikes' and have not been derived for %s.", g_game->display);
            armed = false;
        }
        if (armed) {
            uint8_t* target = (uint8_t*)Code(mxb::RVA_MP_MSG_HANDLER);
            if (target && !MatchAt(target, mxb::SIG_MP_MSG_HANDLER, mxb::SIG_MP_MSG_HANDLER_MASK))
                target = nullptr;
            if (target) InstallHook((void*)target, &hkMpMsg, (void**)&g_origMpMsg, "masterMsg(0x2A10E0)");
            else        Log("[srvlist] master handler signature not found; not hooking.");
        }
    }

    // Always on: ws2_32!sendto, for the one thing the announcement feed needs and cannot
    // get any other way - the address of the server the player joined. The detour reads the
    // destination and nothing else; the payload logging below stays opt-in.
    if (HMODULE ws = LoadLibraryA("ws2_32.dll")) {
        if (auto p = GetProcAddress(ws, "sendto"))
            InstallHook((void*)p, &hkSendto, (void**)&g_origSendto, "ws2_32!sendto");
    }

    // OPT-IN (frostmod.exe --capture-master): sniff the master protocol to RE the
    // login / GETLIST / REGISTER / HOSTED wire format before we build the mimic
    // master. Hooks the ws2_32 exports and logs only master (UDP 54200 / resolved
    // master IP) traffic as [cap]/[cap.hex]/[cap.str]. Read-only. Off by default.
    {
        char flag[MAX_PATH] = {0};
        if (g_logPath[0]) {
            strcpy_s(flag, g_logPath);
            if (char* s = strrchr(flag, '\\')) { *(s + 1) = 0; strcat_s(flag, "frostmod_capture.flag"); }
        }
        if (flag[0] && GetFileAttributesA(flag) != INVALID_FILE_ATTRIBUTES) {
            if (HMODULE ws = LoadLibraryA("ws2_32.dll")) {
                // sendto is already hooked above, for the announcement feed.
                if (auto p = GetProcAddress(ws, "recvfrom"))
                    InstallHook((void*)p, &hkRecvfrom, (void**)&g_origRecvfrom, "ws2_32!recvfrom");
                if (auto p = GetProcAddress(ws, "getaddrinfo"))
                    InstallHook((void*)p, &hkGetaddrinfo, (void**)&g_origGetaddrinfo, "ws2_32!getaddrinfo");
                Log("[cap] --capture-master ARMED (UDP %u). Open the online browser (client) and/or run "
                    "`mxbikes.exe --dedicated`, then send frostmod.log back. If you see a [cap] getaddrinfo "
                    "line but no SEND/RECV, the game uses WSASendTo/WSARecvFrom - tell me and I'll add those.",
                    (unsigned)kMasterPort);
            } else {
                Log("[cap] --capture-master: could not load ws2_32.dll; capture not installed.");
            }
        }
    }

    // OPT-IN (create an empty frostmod_edfcap.flag next to frostmod.log): log every
    // bike-model (.edf) file the game opens, WITH its call stack, to RE the garage
    // bike-preview reload path: which loader re-reads model.edf from disk. A plain
    // re-select does not - only a category switch away and back. See the hkCreateFileW/A
    // capture hooks above. Read-only; off by default.
    {
        char flag[MAX_PATH] = {0};
        if (g_logPath[0]) {
            strcpy_s(flag, g_logPath);
            if (char* s = strrchr(flag, '\\')) { *(s + 1) = 0; strcat_s(flag, "frostmod_edfcap.flag"); }
        }
        if (flag[0] && GetFileAttributesA(flag) != INVALID_FILE_ATTRIBUTES) {
            if (HMODULE k32 = GetModuleHandleA("kernel32.dll")) {
                if (auto p = GetProcAddress(k32, "CreateFileW"))
                    InstallHook((void*)p, &hkCreateFileW, (void**)&g_origCreateFileW, "kernel32!CreateFileW");
                if (auto p = GetProcAddress(k32, "CreateFileA"))
                    InstallHook((void*)p, &hkCreateFileA, (void**)&g_origCreateFileA, "kernel32!CreateFileA");
                Log("[edf] --edfcap ARMED. In the GARAGE: (A) swap a bike's model then RE-SELECT the SAME "
                    "bike (no class change) - if NO new [edf] line appears, the mesh is cached by identity. "
                    "(B) switch bike CLASS away then back - the new [edf] line's stack names the loader (top "
                    "mxbikes.exe RVA) and the selection caller above it. Then send frostmod.log back.");
            } else {
                Log("[edf] --edfcap: could not get kernel32; capture not installed.");
            }
        }
    }

    // Bike APPLY loader (fcn.1400E4550). OPT-IN again (frostmod_bikecap.flag), as it was
    // before v0.9.9: nothing in a normal session needs it now that the instant model
    // refresh is gone, and hooking it for everyone put our detour - and its speculative
    // scan of the descriptor - in the path of every bike a player selects. Its Stage-A
    // diagnostics (descriptor dump + bike array, to pin the descriptor's name field, the
    // [data] cat/class offset and the garage caller for the future in-garage SWITCHER)
    // are the only reason to install it, and they're verbose.
    {
        char flag[MAX_PATH] = {0};
        if (g_logPath[0]) {
            strcpy_s(flag, g_logPath);
            if (char* s = strrchr(flag, '\\')) { *(s + 1) = 0; strcat_s(flag, "frostmod_bikecap.flag"); }
        }
        bool armed = flag[0] && GetFileAttributesA(flag) != INVALID_FILE_ATTRIBUTES;
        // MX Bikes only: RVA_BIKE_APPLY and the bike array (RVA_BIKE_LIST / RVA_BIKE_COUNT
        // that LogBikeArray reads) are MX's, so arming this elsewhere would splice a detour
        // at a wild address and dump whatever memory happens to sit at those RVAs.
        if (armed && !g_game->offsets_complete) {
            Log("[bikecap] flag present but ignored: the bike-apply and bike-array offsets "
                "are MX Bikes' and have not been derived for %s.", g_game->display);
            armed = false;
        }
        if (armed) {
            if (uintptr_t applyAddr = Code(mxb::RVA_BIKE_APPLY))
                InstallHook((void*)applyAddr, &hkBikeApply, (void**)&g_origBikeApply,
                            "bikeApply(0xE4550)");
            Log("[bikecap] Stage-A diagnostics ARMED. In the GARAGE, pick a few bikes (across "
                "classes). frostmod.log will show the apply caller, the descriptor dump (find the "
                "picked bike's name offset), the bike array, and entry[0] bytes (find the [data] "
                "cat/class offset). Then send the log back. NO swap is performed.");
        }
    }

    // Track library (F10): learn the mods folder from frostmod_mods.txt (the launcher
    // writes it next to us) and derive the inactive-tracks store as a sibling of mods,
    // OUTSIDE the scanned tree so deactivated tracks are never loaded.
    {
        char info[MAX_PATH] = {0};
        if (g_logPath[0]) {
            strcpy_s(info, g_logPath);
            if (char* s = strrchr(info, '\\')) { *(s + 1) = 0; strcat_s(info, "frostmod_mods.txt"); }
        }
        if (info[0]) {
            if (FILE* f; fopen_s(&f, info, "r") == 0 && f) {
                if (fgets(g_modsPath, sizeof(g_modsPath), f)) {
                    size_t L = strlen(g_modsPath);
                    while (L && (g_modsPath[L-1] == '\n' || g_modsPath[L-1] == '\r' ||
                                 g_modsPath[L-1] == ' '  || g_modsPath[L-1] == '\t')) g_modsPath[--L] = 0;
                }
                fclose(f);
            }
        }
        // No launcher wrote that file (gi.dlo, or frostmod.dlo installed by hand): mods\ is in
        // the game's save folder, which Startup() hands us.
        if (!g_modsPath[0] && g_savePath[0]) {
            strcpy_s(g_modsPath, g_savePath);
            const size_t L = strlen(g_modsPath);
            if (L && g_modsPath[L - 1] != '\\') strcat_s(g_modsPath, "\\");
            strcat_s(g_modsPath, "mods");
        }
        if (g_modsPath[0]) {
            strcpy_s(g_inactivePath, g_modsPath);
            if (char* s = strrchr(g_inactivePath, '\\')) *s = 0;   // strip trailing "\mods"
            strcat_s(g_inactivePath, g_standalone ? "\\GI Inactive Tracks" : "\\FrostMod Inactive Tracks");
            Log("[trklib] mods=%s", g_modsPath);
            Log("[trklib] inactive store=%s (menu > 2 opens the track manager)", g_inactivePath);
        } else {
            Log("[trklib] mods path unknown yet (run frostmod.exe so it writes frostmod_mods.txt).");
        }
    }

    // Server-browser spam filter: load rules from <dll folder>\frostmod_serverfilter.yaml
    // (created with docs on first run). The actual hook that feeds entries in is
    // wired once the server-list function is RE'd - see the SERVER FILTER block above.
    {
        const char* rules = g_standalone ? frostmod::standalone::kFilterFileName : "frostmod_serverfilter.yaml";
        std::string cfg = g_logPath;
        if (size_t s = cfg.find_last_of("\\/"); s != std::string::npos)
            cfg = cfg.substr(0, s + 1) + rules;
        else
            cfg = rules;
        frostmod::serverfilter::Init(cfg, &SfLog);
        // The app may attach before or after us, so the block exists from the moment we
        // load rather than from the moment someone asks for it.
        if (g_standalone) {
            // No app to read it.
        } else if (SessionInit()) {
            Log("[session] block ready for MXB App");
        } else {
            Log("[session] block unavailable - MXB App cannot see this session");
        }
        LoadOverlaySettings();  // restore radar / outline toggles, range, overlay size
        StartNvThread();        // NVIDIA DRS can take ~100 ms; never make the game thread wait
        // Shadows must exist before the game's first bike scan; when the feature is off this
        // same point removes only folders carrying our marker from an earlier launch.
        BikeSyncMaterialize();
        // Now that the saved limit is known, put the rider-visibility patch in. Before any
        // session exists, so the playback path it sits in is not running while we write.
        if (g_afOn.load()) AfApply(g_afLimit);
        else Log("[antifreeze] off by config; distant riders will vanish as the game ships");
        // Same moment, same reason. Off unless MXB App (or the cfg) says aussiemode=1.
        if (g_auOn.load()) AuApply();
        // Same moment, same reason: the saved setting is known. The flush it guards may already
        // be drawing the loading screen; the unmap call is written before the map call, so a
        // flush in between still pairs the game's own map with the game's own unmap.
        guards::InstallMapGuard();
        // Same moment: shockguard=0 is known now. One call instruction, in the physics step.
        guards::InstallShockGuard();
        // Same moment: their keys are known now. Two detours and two mid-function jumps,
        // each byte-checked; MinHook holds the game's threads while it writes.
        guards::InstallSessionGuards();
        InstallBikeModelSync();
        // shaders=1 only: the wglGetProcAddress hook, before the game makes its GL context.
        SuInstall();

        // OPT-IN (frostmod.exe --filter-servers): install the loop-top filter that logs
        // every server row and skips (hides) the ones matching the rules BEFORE the row
        // is created. Mid-function hook, so gated behind a flag. Scope is cheat/ad ghosts
        // by default (serverfilter config v4, YAML); see SB_SuppressRow.
        char fflag[MAX_PATH] = {0};
        if (g_logPath[0]) {
            strcpy_s(fflag, g_logPath);
            if (char* s = strrchr(fflag, '\\')) { *(s + 1) = 0; strcat_s(fflag, "frostmod_filter.flag"); }
        }
        if (!g_game->offsets_complete)
            // Every RVA_SB_*/RVA_MP_* constant is MX Bikes'; on another title they point
            // at unrelated code, and the hook writes a jump at one of them.
            Log("[filter] not available on %s - the server browser offsets are MX Bikes' "
                "and have not been ported.", g_game->display);
        else if (g_standalone ? g_filterOn : fflag[0] && GetFileAttributesA(fflag) != INVALID_FILE_ATTRIBUTES)
            InstallServerFilterHook();
        else if (g_standalone)
            Log("[filter] off (filter=0 in gi.ini)");
        else
            Log("[filter] rules loaded (inert). Run frostmod.exe --filter-servers to "
                "install the read-only dump hook and preview the server list ([srv]).");
    }

    // Per-row server-list dump: opt-in via frostmod_srvdebug.flag (--srv-debug). Off by
    // default because it is the single loudest thing this DLL can do - see g_srvVerbose.
    {
        char vflag[MAX_PATH] = {0};
        if (g_logPath[0]) {
            strcpy_s(vflag, g_logPath);
            if (char* s = strrchr(vflag, '\\')) { *(s + 1) = 0; strcat_s(vflag, "frostmod_srvdebug.flag"); }
        }
        g_srvVerbose = vflag[0] && GetFileAttributesA(vflag) != INVALID_FILE_ATTRIBUTES;
        if (g_srvVerbose)
            Log("[srv] per-row dump ARMED (--srv-debug) - this writes a line per server per "
                "repaint and will make the log very large.");
    }

    // Track switcher live-load: opt-in via frostmod_trackswitch.flag (--switch-live),
    // because calling fcn.1400BB510 outside the testing menu crashes. Default off ->
    // the switcher is a safe field preview.
    {
        char sflag[MAX_PATH] = {0};
        if (g_logPath[0]) {
            strcpy_s(sflag, g_logPath);
            if (char* s = strrchr(sflag, '\\')) { *(s + 1) = 0; strcat_s(sflag, "frostmod_trackswitch.flag"); }
        }
        g_swLiveLoad = sflag[0] && GetFileAttributesA(sflag) != INVALID_FILE_ATTRIBUTES;
        Log("[switch] live load %s.", g_swLiveLoad ? "ARMED (--switch-live) - try from the testing menu"
                                                   : "off (safe preview) - arm with --switch-live");
    }

    // Unconfirmed reload tables: opt-in via frostmod_unsafe_reload.flag (--unsafe-reload).
    // Says its piece at load, not at the first F8, so a log shows which mode the session
    // ran in even if the reload was never pressed.
    {
        char uflag[MAX_PATH] = {0};
        if (g_logPath[0]) {
            strcpy_s(uflag, g_logPath);
            if (char* s = strrchr(uflag, '\\')) { *(s + 1) = 0; strcat_s(uflag, "frostmod_unsafe_reload.flag"); }
        }
        g_unsafeReload = uflag[0] && GetFileAttributesA(uflag) != INVALID_FILE_ATTRIBUTES;
        if (g_unsafeReload) {
            // Contents are optional: empty (every build before this one) means step 1.
            if (FILE* f = nullptr; fopen_s(&f, uflag, "r") == 0 && f) {
                int n = 0;
                if (fscanf_s(f, "%d", &n) == 1 && n > 1) g_unsafeReloadFrom = n;
                fclose(f);
            }
            // Clamp here rather than at the call site, so the [reload] line below and the
            // step loop can never disagree about where this run actually starts.
            if (g_unsafeReloadFrom > g_game->reload_count)
                g_unsafeReloadFrom = g_game->reload_count;
        }
        if (g_game->reload_verified)
            Log("[reload] %s's step table is confirmed - reload is ON (R / the menu key).", g_game->display);
        else if (g_unsafeReload && g_unsafeReloadFrom > 1)
            Log("[reload] ARMED UNSAFELY from step %d of %d (--unsafe-reload-from): steps "
                "1..%d are SKIPPED on %s. If the rest complete, the skipped step is the "
                "culprit; if step %d dies the same way, the call site is.",
                g_unsafeReloadFrom, g_game->reload_count, g_unsafeReloadFrom - 1,
                g_game->display, g_unsafeReloadFrom);
        else if (g_unsafeReload)
            Log("[reload] ARMED UNSAFELY (--unsafe-reload): %s's step table has NOT been "
                "confirmed on this title and has crashed it. Each step is logged before it "
                "runs - the last [reload] step line in this file names the one that faults.",
                g_game->display);
        else
            Log("[reload] OFF for %s - its step table is derived but unconfirmed, and "
                "crashed the game in a reporter's log. Arm with --unsafe-reload only to "
                "collect a step-level log.", g_game->display);
    }

    MsgFeedStart();

    Log("[init] ready%s. If loaded as a plugin (or injected before launch) watch for a "
        "[capture] scan line with ext='pkz' - that's the mods scan we need.",
        g_savePath[0] ? " (plugin mode)" : "");
    return 0;
}

// Start Init exactly once, whether we got here via DllMain (injected) or via the
// PiBoSo Startup() export (plugin). Guarded so the two paths can't double-init.
// One FrostMod per game. The plugin (frostmod.dlo) and an injected frostmod.dll are two
// modules, each with its own g_initStarted, and two copies installing the same hooks is
// how a game goes down. So the first copy to get here takes a per-process name and the
// second stands down: no Init, no hooks, and its plugin callbacks answer nothing.
static std::atomic<bool> g_standDown{false};
static bool ClaimProcess() {
    char name[64];
    sprintf_s(name, "Local\\FrostModActive-%lu", GetCurrentProcessId());
    HANDLE h = CreateMutexA(nullptr, FALSE, name);
    if (!h) return true;                        // cannot tell: behave as before
    if (GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(h); return false; }
    return true;                                // held for the life of the process
}
// Keep this module mapped until the process ends. The game FreeLibrary()s the plugin right
// after Shutdown(), and Shutdown() cannot prove that no game thread is still inside one of our
// detours (a blocking recvfrom, a CreateFileW) - it can only stop new entries. Pinned, such a
// call returns into code that is still there. Hooks still come out at Shutdown; this only
// covers the calls already in flight.
static void PinSelf() {
    HMODULE h = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&PinSelf), &h))
        Log("[unload] could not pin the module (error %lu)", GetLastError());
}

// ---- teardown (src/unload.h has the order and why) -------------------------------------------
static void TdStopThreads(bool canBlock) {
    MsgFeedStop(canBlock);   // no-op in the plugin copy, which never started one
    HangWatchStop(canBlock);
    MdStop(canBlock);
    if (g_nvThread && canBlock) {
        if (WaitForSingleObject(g_nvThread, 2000) != WAIT_OBJECT_0)
            Log("[nvthread] worker still running during unload");
        CloseHandle(g_nvThread);
        g_nvThread = nullptr;
    }
    // The model index checks g_unloading between files, so shutdown can join it promptly.
    if (g_rsIndexThread && canBlock) {
        if (WaitForSingleObject(g_rsIndexThread, 2000) != WAIT_OBJECT_0)
            Log("[unload] model index thread still running");
        CloseHandle(g_rsIndexThread);
        g_rsIndexThread = nullptr;
    }
    // Init can sit up to 30 s waiting for the scanner; g_unloading already stops it hooking.
    if (g_initThread && canBlock) {
        if (WaitForSingleObject(g_initThread, 2000) != WAIT_OBJECT_0)
            Log("[unload] init thread still running; it can install nothing from here on");
        CloseHandle(g_initThread);
        g_initThread = nullptr;
    }
}
// Every MinHook hook: the ~25 InstallHook() targets and the server-filter loop-top. Each target
// gets its original bytes back. Trampolines stay allocated (no MH_Uninitialize): a thread that
// is inside a detour right now still calls through one on its way out.
static void TdDisableHooks(bool) {
    const MH_STATUS st = MH_DisableHook(MH_ALL_HOOKS);
    if (st != MH_OK && st != MH_ERROR_NOT_INITIALIZED)
        Log("[unload] MH_DisableHook(all) failed: %s", MH_StatusToString(st));
    if (gimenu::hook) UnhookWindowsHookEx(gimenu::hook);   // the F8 menu's message hook
}
static void TdRevertPatches(bool) {
    guards::RevertTyreFallback(); // jumps into a stub that calls this dll
    guards::RevertLookupGuard(); // 48 sites that jump into stubs that jump back into the game
    AfRevert();             // points at our cell, not our code, but the game gets its bytes back
    AuRevert();             // same shape as antifreeze
    guards::RevertMapGuard(); // two calls into stubs that jump into this dll
    guards::RevertShockGuard(); // one call into a stub that jumps back into the game
    SwapNetEvent(false);    // the game's net-event pointer
    if (g_smHwnd && IsWindow(g_smHwnd)) SetWindowLongPtrW(g_smHwnd, GWLP_WNDPROC, (LONG_PTR)g_smOrig);   // ScrWndProc
}
static void TdRemoveHandlers(bool) {
    nantrap::Uninstall();
    frostmod::crash::Uninstall();
}

static unload::Teardown& TheTeardown() {
    static unload::Teardown t;
    static bool built = false;
    if (!built) {
        built = true;
        t.Add(unload::Stage::Threads,  "threads",  &TdStopThreads);
        t.Add(unload::Stage::Hooks,    "minhook",  &TdDisableHooks);
        t.Add(unload::Stage::Patches,  "patches",  &TdRevertPatches);
        t.Add(unload::Stage::Handlers, "handlers", &TdRemoveHandlers);
    }
    return t;
}

static void RunTeardown(bool canBlock, const char* why) {
    g_unloading.store(true);
    guards::SetUnloading(true);
    const int ran = TheTeardown().Run(canBlock);
    if (ran) Log("[unload] %s: threads stopped, hooks disabled, patches reverted, handlers removed", why);
}

void EnsureInit() {
    bool expected = false;
    if (!g_initStarted.compare_exchange_strong(expected, true)) return;
    if (g_besideApp) {
        g_standDown.store(true);
        Log("[init] gi.dlo sits beside MXB App's frostmod.dlo: the app's copy runs the game integration "
            "in this game, so this one stands down (no hooks, no overlay). Delete gi.dlo to keep only the app's.");
        return;
    }
    if (!ClaimProcess()) {
        g_standDown.store(true);
        char self[MAX_PATH] = {0};
        if (g_selfModule) GetModuleFileNameA(g_selfModule, self, sizeof(self));
        Log("[init] another FrostMod is already running in this game (Local\\FrostModActive-%lu is "
            "taken) - this copy (%s) stands down (no hooks, no overlay). Remove one of frostmod.dlo / "
            "the injector.", GetCurrentProcessId(), self[0] ? self : "?");
        return;
    }
    PinSelf();   // hooks are about to point into this module
    g_initThread = CreateThread(nullptr, 0, Init, nullptr, 0, nullptr);
    if (!g_initThread) Log("[init] could not start the init thread (error %lu) - FrostMod stops here: no hooks, "
             "no overlay, no filter.", GetLastError());
}

} // namespace

// ---------------------------------------------------------------------------
// DLL entry - runs on ANY load (injected by frostmod.exe, or LoadLibrary'd by
// the game when we're a plugin). We kick off Init here so the injector path
// works with no plugin support on the game's side.
// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        g_selfModule = hModule;
        g_sessionOnly = ModuleIsSessionPlugin(hModule);
        if (char path[MAX_PATH] = {0}; GetModuleFileNameA(hModule, path, sizeof(path))) {
            char* name = strrchr(path, '\\');
            if (name) {
                *name++ = 0;
                const auto mode = frostmod::standalone::Decide(name, [&](const char* file) {
                    char f[MAX_PATH];
                    sprintf_s(f, "%s\\%s", path, file);
                    return GetFileAttributesA(f) != INVALID_FILE_ATTRIBUTES;
                });
                g_standalone = mode == frostmod::standalone::Mode::Standalone;
                g_besideApp  = mode == frostmod::standalone::Mode::StandDown;
            }
        }
        InitLogPath(hModule);   // resolve <dll folder>\frostmod.log before we log
        // No Init in session-only mode, and that is the whole design: the injected copy
        // owns the hooks, the overlay and the offsets, and two copies installing the same
        // hooks in one process is how a plugin takes the game down. Everything this mode
        // does waits for `Startup`, which the game calls on its own thread.
        if (!g_sessionOnly) EnsureInit();
    } else if (reason == DLL_PROCESS_DETACH && unload::DetachIsUnload(reserved)) {
        // FreeLibrary without Shutdown() first. A copy that installed anything is pinned and
        // never gets here; this is the backstop. Loader lock: threads are signalled, not joined.
        RunTeardown(false, "unload");
    }
    return TRUE;
}

// ---------------------------------------------------------------------------
// PiBoSo plugin interface. Placing frostmod.dlo in the game's plugins folder makes the
// game load it at STARTUP and call these - which gets our hooks installed before the
// one-time mods scan, no injector needed. The game validates the plugin via GetModID plus
// the two version numbers, and DROPS it without a word if any disagrees with its own
// build - so these three must answer for whichever title is hosting us, not for the one
// FrostMod grew up in. (Until v0.15 they answered "mxbikes"/8 to every host, which is why
// plugin mode worked on MX Bikes and did nothing at all on GP Bikes.) The per-title values
// come from PiBoSo's published examples and live in offsets.h.
//
// We also implement the optional Draw() callback as the sanctioned overlay path
// (on track/spectate/replay); other data/telemetry callbacks are omitted, and the
// game only calls the exports that exist. See docs/PLUGIN.md.
// ---------------------------------------------------------------------------
extern "C" {

__declspec(dllexport) char* GetModID() {
    // The game keeps this pointer, so it outlives the call.
    static char id[32] = {0};
    if (!id[0]) strncpy_s(id, sizeof(id), HostGame()->plugin_id, _TRUNCATE);
    return id;
}
__declspec(dllexport) int GetModDataVersion()   { return HostGame()->plugin_data_version; }
// The callback table's own ABI, and the one number all three titles agree on.
__declspec(dllexport) int GetInterfaceVersion() { return kPluginInterfaceVersion; }

// Called once at game startup. _szSavePath is the game's save/data folder.
// Return value = requested telemetry rate (3 = 10Hz); we don't use telemetry,
// but must return a valid rate to stay loaded. We (re)ensure our hooks are up.
__declspec(dllexport) int Startup(char* _szSavePath) {
    if (_szSavePath) strncpy_s(g_savePath, sizeof(g_savePath), _szSavePath, _TRUNCATE);
    if (g_selfModule) InitLogPath(g_selfModule);
    Log("=============== Game integration %s plugin Startup()%s savePath='%s' ===============",
        FROSTMOD_VERSION, g_sessionOnly ? " [session only: no hooks, no overlay]" : "",
        g_savePath[0] ? g_savePath : "<null>");
    LogPathNote();
    if (g_standDown.load() && !g_besideApp)
        Log("[init] this copy is standing down: another FrostMod already runs in this game (see the "
            "[init] line above). Remove one of frostmod.dlo / the injector.");
    if (g_sessionOnly) {
        // This copy never runs Init, so it would otherwise have no crash filter at all -
        // and it is the copy the game delivers the event callbacks to, which makes it the
        // one that knows where the rider was. Its report goes to its own log.
        PinSelf();   // the crash filter is about to point into this module
        InstallCrashReports();
        frostmod::crash::Note("session plugin loaded");
        // Mapped here rather than in DllMain: it only has to exist before the first
        // `EventInit`, and the loader lock is not the place to be creating one.
        Log("[session] %s", SessionInit()
                ? "plugin block ready for MXB App"
                : "plugin block unavailable - MXB App cannot name this server");
        Log("[gamefeed] %s", FeedInit(HostGame()) ? "Game SDK feed ready for MXB App"
                                         : "Game SDK feed unavailable");
        // 50 Hz: the Game SDK feed passes the telemetry on (gamefeed.h). Nothing else in this
        // copy reads it.
        return frostmod::gamefeed::kTelemetryRate;
    }
    EnsureInit();
    if (!g_standalone && !g_standDown.load())
        Log("[gamefeed] %s", FeedInit(HostGame()) ? "Game SDK feed ready for MXB App" : "Game SDK feed unavailable");
    return 3;
}

__declspec(dllexport) void Shutdown() {
    Log("[plugin] Shutdown() requested by game.");
    // The game FreeLibrary()s us next. Nothing may point into this dll after that.
    RunTeardown(true, "Shutdown");
}

// The font the on-track panel's text is drawn with. SPluginString_t::m_iFont indexes the font
// table this plugin hands back from DrawInit (names relative to the plugins folder); before
// v0.54 FrostMod registered none, so on track the engine dropped every string and only the
// panel's boxes showed: an empty dark bar where "Game Integration - F8" should have been.
// The .fnt is embedded (resource 200, Coach's font) and written beside the .dlo here, the one
// moment it is certain to be on disk before the game reads it.
static char g_fontName[64] = {0};   // handed to the game; must outlive DrawInit

__declspec(dllexport) int DrawInit(int* _piNumSprites, char** _pszSpriteName, int* _piNumFonts,
                                   char** _pszFontName) {
    if (_piNumSprites) *_piNumSprites = 0;
    if (_pszSpriteName) *_pszSpriteName = nullptr;
    if (_piNumFonts) *_piNumFonts = 0;
    if (_pszFontName) *_pszFontName = nullptr;
    if (!_piNumFonts || !_pszFontName || !g_selfModule) return -1;
    char dir[MAX_PATH];
    if (!GetModuleFileNameA(g_selfModule, dir, sizeof(dir))) return -1;
    char* slash = strrchr(dir, '\\');
    if (!slash) return -1;
    slash[1] = 0;
    HRSRC   res  = FindResourceA(g_selfModule, MAKEINTRESOURCEA(200), MAKEINTRESOURCEA(10));
    HGLOBAL data = res ? LoadResource(g_selfModule, res) : nullptr;
    const void* p = data ? LockResource(data) : nullptr;
    const DWORD n = res ? SizeofResource(g_selfModule, res) : 0;
    if (!p || n == 0) { Log("[overlay] DrawInit: no embedded font - on-track text will not show"); return -1; }
    // Standalone, everything of ours but gi.dlo and gi.ini is in plugins\gi\.
    const char* sub = g_standalone ? frostmod::standalone::kFolderName : "frostmod_data";
    std::string folder = std::string(dir) + sub;
    CreateDirectoryA(folder.c_str(), nullptr);
    sprintf_s(g_fontName, "%s\\%s", sub, g_standalone ? "gi.fnt" : "frostmod.fnt");
    FILE* f = nullptr;
    if (fopen_s(&f, (std::string(dir) + g_fontName).c_str(), "wb") || !f) {
        Log("[overlay] DrawInit: could not write %s%s", dir, g_fontName);
        return -1;
    }
    const size_t wrote = fwrite(p, 1, n, f);
    fclose(f);
    if (wrote != n) return -1;
    *_piNumFonts  = 1;
    *_pszFontName = g_fontName;
    Log("[overlay] DrawInit: font %s (%lu bytes)", g_fontName, (unsigned long)n);
    return 0;
}

// Optional. Called each frame while on track (0), spectating (1), or in a replay
// (2) - NOT in menus. We build our overlay as quads+strings and hand the engine
// the (persistent) arrays to render. Bumping g_drawCalls tells the swap hook the
// sanctioned path is live so it skips the GL fallback (no double image). The
// out-arrays stay valid after return because they are static.
__declspec(dllexport) void Draw(int _iState, int* _piNumQuads, void** _ppQuad,
                                int* _piNumString, void** _ppString) {
    if (g_standDown.load()) {                                    // another FrostMod owns this game
        if (_piNumQuads)  *_piNumQuads  = 0;
        if (_piNumString) *_piNumString = 0;
        return;
    }
    // The overlay belongs to the injected copy, which built the lists this would hand over.
    if (g_sessionOnly) {
        if (_piNumQuads)  *_piNumQuads  = 0;
        if (_piNumString) *_piNumString = 0;
        return;
    }
    g_drawCalls.fetch_add(1, std::memory_order_relaxed);
    g_drawState.store(_iState, std::memory_order_relaxed);
    // The one signal that says where the player was when the game died: the game only
    // calls Draw() on track, spectating or in a replay, and it hands us which.
    {
        auto& ctx = frostmod::crash::TheContext();
        ctx.where.store(_iState, std::memory_order_relaxed);
        ctx.lastDrawMs.store(frostmod::crash::ElapsedMs(), std::memory_order_relaxed);
    }
    BuildOverlayDrawLists();
    if (_piNumQuads)  *_piNumQuads  = g_nDrawQuads;
    if (_ppQuad)      *_ppQuad      = g_drawQuads;
    if (_piNumString) *_piNumString = g_nDrawStrs;
    if (_ppString)    *_ppString    = g_drawStrs;
}

// ---- radar / rider-outline data feed (all read-only; see the RADAR section) --
// RunTelemetry: our own bike pose. Startup() returned rate 3, so the game calls
// this and we keep the latest world position (used to identify "me" among the
// track-position entries).
__declspec(dllexport) void RunTelemetry(void* _pData, int _iDataSize, float _fTime, float _fPos) {
    if (g_standDown.load()) return;   // another FrostMod owns this game
    g_feed.Telemetry(_pData, _iDataSize, _fTime, _fPos);
    if (g_sessionOnly) return;
    LogCallbackOnce("RunTelemetry", _iDataSize);
    RadStoreTelemetry(_pData, _iDataSize);
    g_lastTeleMs.store(GetTickCount64());
    LtSample(_fTime, _fPos);
    CamTelemetry(_pData, _iDataSize);
    petride::Sample ps;
    if (petride::Read(_pData, _iDataSize, &ps)) { std::lock_guard<std::mutex> lk(g_petMutex); g_petSample = ps; }
    if (PipOnBike() || g_scrOn.load() || g_scrUse.load()) Pip3dTelemetry(_pData, _iDataSize);
}
// Every vehicle's live world position + yaw, once per update. The radar + outlines.
__declspec(dllexport) void RaceTrackPosition(int _iNumVehicles, void* _pArray, int _iElemSize) {
    if (g_standDown.load()) return;   // another FrostMod owns this game
    g_feed.RaceTrackPosition(_iNumVehicles, _pArray, _iElemSize);
    if (g_sessionOnly) return;
    LogCallbackOnce("RaceTrackPosition", _iElemSize);
    RadStoreTrackPositions(_iNumVehicles, _pArray, _iElemSize);
}
// _pRaceData: floats, the start/finish line's distance along the centreline first.
__declspec(dllexport) void TrackCenterline(int _iNumSegments, void* _pasSegment, void* _pRaceData) {
    if (g_standDown.load()) return;   // another FrostMod owns this game
    g_feed.TrackCenterline(_iNumSegments, _pasSegment, static_cast<const float*>(_pRaceData));
    LogCallbackOnce("TrackCenterline", _iNumSegments);
}
__declspec(dllexport) void RaceAddEntry(void* _pData, int _iDataSize) {
    if (g_standDown.load()) return;   // another FrostMod owns this game
    g_feed.RaceAddEntry(_pData, _iDataSize);
    if (g_sessionOnly) return;
    LogCallbackOnce("RaceAddEntry", _iDataSize);
    RadAddEntry(_pData, _iDataSize);
}
__declspec(dllexport) void RaceRemoveEntry(void* _pData, int _iDataSize) {
    if (g_standDown.load()) return;   // another FrostMod owns this game
    g_feed.RaceRemoveEntry(_pData, _iDataSize);
    if (g_sessionOnly) return;
    RadRemoveEntry(_pData, _iDataSize);
}
// Classification carries laps-done per race number -> the lap-status coloring.
__declspec(dllexport) void RaceClassification(void* _pData, int _iDataSize, void* _pArray, int _iElemSize) {
    if (g_standDown.load()) return;   // another FrostMod owns this game
    // KRP's header has an extra m_iSessionSeries ahead of the count, so both the minimum
    // size and where the count sits are this title's, not MX Bikes'.
    int n = (_pData && _iDataSize >= g_abi->cls_hdr_size)
            ? *(const int*)((const char*)_pData + g_abi->cls_num_entries) : 0;
    g_feed.RaceClassification(_pData, _iDataSize, _pArray, n, _iElemSize);
    if (g_sessionOnly) return;
    RadStoreClassification(_pArray, n, _iElemSize);
    if (g_ltLive.load(std::memory_order_relaxed) && _pArray && _iElemSize >= g_abi->cls_entry_size && n > 0) {
        if (n > 64) n = 64;
        int myNum = -1;
        {
            std::lock_guard<std::mutex> lk(g_radMutex);
            const int me = RadFindMe();
            if (me >= 0) myNum = g_radRiders[me].raceNum;
        }
        int best = 0, pos = 0;
        for (int k = 0; k < n; ++k) {
            const char* c = (const char*)_pArray + (size_t)k * _iElemSize;
            const int num = *(const int*)c, lap = *(const int*)(c + 8);   // m_iRaceNum, m_iBestLap
            if (lap > 0 && (best == 0 || lap < best)) best = lap;
            if (num == myNum) pos = k + 1;
        }
        LtClassification(*(const int*)_pData, best, pos, n);
    }
}
// On MX Bikes, EventInit is where the client learns which server it joined. RaceEvent --
// the obvious candidate -- does not reach the client there; it is a *race*-session
// callback, confirmed firing on the dedicated server (see FROSTSERVER.md) and observed
// never firing here. This one carries the server name, the track and our own GUID, which
// is more than we need and all in one place.
//
// GP Bikes' and Kart Racing Pro's events carry none of those three, as published -- so on
// those titles the room key comes from RaceEvent instead (see below), and whether that
// callback reaches the client at all is the first thing their capture log answers.
//
// The server name is what MXB App keys a voice room on. It is the only identifier every
// rider on a server has: an address reaches only the ones whose app launched the game, and
// a room half the grid cannot compute is a room that quietly splits in two.
__declspec(dllexport) void EventInit(void* _pData, int _iDataSize) {
    if (g_standDown.load()) return;   // another FrostMod owns this game
    g_feed.EventInit(_pData, _iDataSize);
    if (!g_sessionOnly) LtReset(true);   // a new event: last and best start over
    LogCallbackOnce("EventInit", _iDataSize);
    const PluginAbi* abi = g_abi;
    if (!_pData || _iDataSize < abi->ev_size) {
        Log("[session] EventInit payload too small (%d < %d per %s) - server unknown",
            _iDataSize, abi->ev_size, abi->sdk);
        return;
    }
    const char* d = (const char*)_pData;
    // Fixed-size char arrays, not guaranteed NUL-terminated. Every field is read at THIS
    // title's offset: KRP's event is a different struct, not a shorter one, so a driver
    // name read at MX Bikes' track offset is a plausible-looking wrong answer.
    char server[65] = {0}, track[101] = {0}, guid[101] = {0}, rider[101] = {0};
    memcpy(rider, d + abi->ev_rider, 100);
    memcpy(track, d + abi->ev_track, 100);
    if (abi->ev_server >= 0) memcpy(server, d + abi->ev_server, 64);
    // The bike id follows the rider name in MX Bikes' and GP Bikes' event (not KRP's).
    char bike[101] = {0};
    if (strcmp(abi->sdk, "krp_example.c") != 0) memcpy(bike, d + abi->ev_rider + 100, 100);
    g_tabOn.store(strcmp(bike, floatscreen::kTabletBike) == 0);
    if (!g_sessionOnly && g_ltOn.load())   // not g_ltLive: the event can open before the GL hooks are in
        LtPbLoad(std::string(track) + "|" + bike);
    pip3dgl::g_barsReset = true;
    if (abi->ev_guid   >= 0) memcpy(guid,   d + abi->ev_guid,   100);

    // A title's published example can lag its shipped build: MX Bikes' still describes the
    // struct from before data version 8 appended the server name, GUID and server type,
    // and FrostMod reads them anyway because production proved they are there. So if a
    // title we credit with no server name hands us MORE bytes than its example describes,
    // that tail is very likely the same fields - which is worth a log line and a look, not
    // a guess at the offsets. See tasks/kart-racing-pro-port.md.
    if (abi->ev_server < 0 && _iDataSize > abi->ev_size)
        Log("[session] NOTE: %s describes a %d-byte event; %s handed us %d. The extra %d "
            "bytes may be the server-name tail MX Bikes has - worth deriving.",
            abi->sdk, abi->ev_size, g_game->display, _iDataSize, _iDataSize - abi->ev_size);

    if (auto* block = g_sessionBlock) {
        frostmod::session::BeginWrite(*block);
        frostmod::session::SetField(block->serverName, server);
        frostmod::session::SetField(block->trackId, track);
        frostmod::session::SetField(block->guid, guid);
        frostmod::session::SetField(block->riderName, rider);
        frostmod::session::EndWrite(*block);
    }
    Log("[session] rider='%s' server='%s' track='%s' guid=%s",
        rider, server[0] ? server : "<none in this title's event>", track,
        guid[0] ? "yes" : "no");
    {
        auto& ctx = frostmod::crash::TheContext();
        ctx.SetTrack(track);
        ctx.SetServer(server);
        ctx.SetRider(rider);
        ctx.inSession.store(true, std::memory_order_relaxed);
    }
    frostmod::crash::Note("event opened: track='%s' server='%s'", track,
                          server[0] ? server : "<none>");
}
__declspec(dllexport) void EventDeinit() {
    if (g_standDown.load()) return;   // another FrostMod owns this game
    g_feed.EventDeinit();
    Log("[session] event closed");
    frostmod::crash::Note("event closed");
    {
        auto& ctx = frostmod::crash::TheContext();
        ctx.SetTrack(""); ctx.SetServer("");
        ctx.where.store((int)frostmod::crash::Where::Unknown, std::memory_order_relaxed);
        ctx.riders.store(-1, std::memory_order_relaxed);
        ctx.inSession.store(false, std::memory_order_relaxed);
    }
    SessionClear();
}
// On MX Bikes this is kept for the track half only: a server on a rotation changes track
// without a new event, and this is confirmed to carry it. The server name set by EventInit
// survives, which is what keeps a voice room together across a track change.
//
// On a title whose EventInit carries no server name at all (GP Bikes and Kart Racing Pro,
// as published), m_szName here is the only string that names the session, so it becomes
// the room key. A replay (type -1) names no session and is skipped: keying a room on a
// replay would put a rider watching one into a room with strangers watching another.
__declspec(dllexport) void RaceEvent(void* _pData, int _iDataSize) {
    if (g_standDown.load()) return;   // another FrostMod owns this game
    LogCallbackOnce("RaceEvent", _iDataSize);
    g_feed.RaceEvent(_pData, _iDataSize);
    if (!_pData || _iDataSize < (int)sizeof(sdk::RaceEvent)) return;
    const auto* e = (const sdk::RaceEvent*)_pData;
    char track[101] = {0}, name[101] = {0};
    memcpy(track, e->m_szTrackName, 100);
    memcpy(name,  e->m_szName,      100);
    const bool takeServerName = (g_abi->ev_server < 0) && name[0] && e->m_iType != -1;
    if (auto* block = g_sessionBlock) {
        frostmod::session::BeginWrite(*block);
        frostmod::session::SetField(block->trackId, track);
        if (takeServerName) frostmod::session::SetField(block->serverName, name);
        frostmod::session::EndWrite(*block);
    }
    if (takeServerName) Log("[session] server='%s' (from RaceEvent), track now '%s'", name, track);
    else                Log("[session] track now '%s'", track);
    frostmod::crash::TheContext().SetTrack(track);
    if (takeServerName) frostmod::crash::TheContext().SetServer(name);
    frostmod::crash::Note("track now '%s'", track);
}
__declspec(dllexport) void RaceSession(void* _pData, int _iDataSize)  { if (g_standDown.load()) return;
    g_feed.RaceSession(_pData, _iDataSize);
    if (g_sessionOnly) return;
    int session = -1, state = -1;
    sessionlog::ReadSession(_pData, _iDataSize, &session, &state);
    const char* name = sessionlog::SessionName(session);
    frostmod::crash::Note("session changed to %s (%d), state %d", name, session, state);
    int riders = 0;
    {
        std::lock_guard<std::mutex> lk(g_radMutex);
        riders = g_radNEntries;
    }
    Log("[session] session now %s (%d), state %d, %d rider(s) on the list before the reset",
        name, session, state, riders);
    RadResetRace();
}
__declspec(dllexport) void RaceDeinit() {
    if (g_standDown.load()) return;
    g_feed.RaceDeinit();
    if (!g_sessionOnly) RadResetRace();
}

// The rest of the plugin API, for the Game SDK feed only. Nothing else in FrostMod reads these;
// each hands its payload to the feed and returns.
__declspec(dllexport) void RunInit(void* _pData, int _iDataSize) {
    if (g_standDown.load()) return;
    g_feed.RunInit(_pData, _iDataSize);
    if (!g_sessionOnly) LtReset(false);   // on track again: no lap until the line; last/best stay
}
__declspec(dllexport) void RunDeinit()  { g_simRunning.store(false); if (!g_standDown.load()) g_feed.RunDeinit(); }
__declspec(dllexport) void RunStart()   { g_simRunning.store(true);  if (!g_standDown.load()) g_feed.RunStart(); }
__declspec(dllexport) void RunStop()    { g_simRunning.store(false); if (!g_standDown.load()) g_feed.RunStop(); }
__declspec(dllexport) void RunLap(void* _pData, int _iDataSize) {
    if (g_standDown.load()) return;
    g_feed.RunLap(_pData, _iDataSize);
    if (!g_sessionOnly) LtLap(_pData, _iDataSize);
}
__declspec(dllexport) void RunSplit(void* _pData, int _iDataSize) {
    if (!g_standDown.load()) g_feed.RunSplit(_pData, _iDataSize);
}
__declspec(dllexport) void RaceSessionState(void* _pData, int _iDataSize) {
    if (g_standDown.load()) return;
    g_feed.RaceSessionState(_pData, _iDataSize);
    if (g_sessionOnly) return;
    int session = -1, state = -1;
    if (!sessionlog::ReadSession(_pData, _iDataSize, &session, &state)) return;
    static int lastSession = INT_MIN;
    static int lastState = INT_MIN;
    if (session == lastSession && state == lastState) return;
    lastSession = session;
    lastState = state;
    Log("[session] state now %d (session %s)", state, sessionlog::SessionName(session));
}
__declspec(dllexport) void RaceLap(void* _pData, int _iDataSize) {
    if (!g_standDown.load()) g_feed.RaceLap(_pData, _iDataSize);
}
__declspec(dllexport) void RaceSplit(void* _pData, int _iDataSize) {
    if (!g_standDown.load()) g_feed.RaceSplit(_pData, _iDataSize);
}
__declspec(dllexport) void RaceCommunication(void* _pData, int _iDataSize) {
    if (!g_standDown.load()) g_feed.RaceCommunication(_pData, _iDataSize);
}

} // extern "C"
