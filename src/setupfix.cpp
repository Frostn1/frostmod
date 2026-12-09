// setupfix.cpp - dinput8.dll: all of FrostServer on a stock MX Bikes DEDICATED server.
//
// WHY A dinput8.dll. A dedicated server (mxbikes.exe -dedicated <port>) never loads
// plugins\*.dlo: the game scans for plugins in its client start-up (event 0), and -dedicated runs
// the server start-up (event 45) instead. So frostserver.dlo cannot reach a dedicated server.
// mxbikes.exe does import DINPUT8.dll (DirectInput8Create, one function), and Windows looks for
// it beside the exe first. This file is that dinput8.dll: it forwards DirectInput8Create to the
// system's dinput8.dll untouched, and in a -dedicated process it runs FrostServer
// (frostserver.cpp, built in with FROSTSERVER_SHIM): frostserver.yaml beside this file with an
// on/off key per fix, the HTTP API with the declared physics profile, and the server fixes
// (setup guard, rejoin fix, rider-info crash guard, fair send). The log is setupfix-<game port>.log
// beside this file, rewritten each start.
//
// In a normal game (no -dedicated) it does nothing but forward: no config is written, no port is
// opened. FrostMod covers players who host from the game, since the game does load plugins.
#include <windows.h>
#include <cstdlib>
#include <cstring>

void FrostServerShimMain(HMODULE self, int gamePort);   // frostserver.cpp

namespace {

// The server's game port from `-dedicated [<port>]`, 54210 (the game's own default) when it has
// none; 0 when this is not a dedicated server.
int DedicatedPort() {
    const char* cmd = GetCommandLineA();
    if (!cmd) return 0;
    for (const char* p = cmd; *p; ++p)
        if ((p == cmd || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '"') && _strnicmp(p, "-dedicated", 10) == 0 &&
            (p[10] == 0 || p[10] == ' ' || p[10] == '\t' || p[10] == '"')) {
            const char* q = p + 10;
            while (*q == ' ' || *q == '\t' || *q == '"') ++q;
            const int port = atoi(q);
            return port > 0 && port < 65536 ? port : 54210;
        }
    return 0;
}

bool IsMxBikes() {
    char exe[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, exe, sizeof(exe));
    const char* leaf = strrchr(exe, '\\');
    return _stricmp(leaf ? leaf + 1 : exe, "mxbikes.exe") == 0;
}

// ---- the dinput8 forward ---------------------------------------------------------------
using DI8CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
DI8CreateFn RealDI8Create() {
    static DI8CreateFn fn = nullptr;
    if (!fn) {
        char path[MAX_PATH];
        const UINT n = GetSystemDirectoryA(path, MAX_PATH);
        if (n == 0 || n > MAX_PATH - 16) return nullptr;
        strcat_s(path, "\\dinput8.dll");
        HMODULE m = LoadLibraryA(path);
        if (m) fn = reinterpret_cast<DI8CreateFn>(GetProcAddress(m, "DirectInput8Create"));
    }
    return fn;
}

}  // namespace

extern "C" __declspec(dllexport) HRESULT WINAPI DirectInput8Create(HINSTANCE inst, DWORD version, REFIID riid,
                                                                   LPVOID* out, LPUNKNOWN outer) {
    const DI8CreateFn fn = RealDI8Create();
    if (!fn) { if (out) *out = nullptr; return E_FAIL; }
    return fn(inst, version, riid, out, outer);
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(h);
    static int port = DedicatedPort();
    if (!port || !IsMxBikes()) return TRUE;   // a normal game: forward only
    // Nothing more under the loader lock: FrostServer starts winsock and waits for the game's code.
    HANDLE t = CreateThread(nullptr, 0, [](void* self) -> DWORD {
        FrostServerShimMain(static_cast<HMODULE>(self), port);
        return 0;
    }, h, 0, nullptr);
    if (t) CloseHandle(t);
    return TRUE;
}
