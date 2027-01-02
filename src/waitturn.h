// waitturn.h - when the game integration may start changing the game's code beside VMX-Lock.
//
// VMX-Lock (plugins\vmxl.dlo, for content sold locked on MXB Shop) finds the places it needs in the
// game by their bytes, and leaves a feature off where "another plugin" has changed them. The game
// loads plugins one after the other before its menu, by all we have seen in the order of their names,
// so ours came first: with the game integration in, the Swap list of VMX-Lock went missing.
//
// So with vmxl.dlo in the plugins folder we touch nothing until the game is in its menu, which is when
// every plugin has been started. Our own byte checks then see what VMX-Lock changed, and the feature of
// ours that needs the same place stays off. Nothing of VMX-Lock is read, changed or called.
//
// Plugins are loaded after the game's own scan of the content folders, so waiting misses no scan.
//
// The rules are pure, so tests/waitturn_test.cpp runs anywhere. WaitForTurn below is the Win32 half.
#pragma once

namespace waitturn {

constexpr char kOtherPlugin[] = "vmxl.dlo";

constexpr unsigned kLookEveryMs = 250;
constexpr int      kSteadyLooks = 8;       // two seconds of a window that answers: the menu runs
constexpr unsigned kGiveUpMs    = 60000;   // a plugin before us may wait for its own service

enum class Turn {
    Wait,
    Ours,       // the menu runs and VMX-Lock is in the game
    NotThere,   // the menu runs and the game did not take vmxl.dlo
    GaveUp,     // the game never got there
};

struct Look {
    bool     loaded;       // vmxl.dlo is mapped into the game
    bool     started;      // the game has called our Startup
    bool     answers;      // the game's window handles messages, so its loop runs
    unsigned waited_ms;    // since the first look
};

class Waiter {
public:
    Turn Next(const Look& now) {
        steady_ = now.started && now.answers ? steady_ + 1 : 0;
        if (steady_ >= kSteadyLooks) return now.loaded ? Turn::Ours : Turn::NotThere;
        return now.waited_ms >= kGiveUpMs ? Turn::GaveUp : Turn::Wait;
    }
private:
    int steady_ = 0;
};

}  // namespace waitturn

#ifdef _WIN32
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>

namespace waitturn {

// The game's own thread, which is the one that calls Startup. 0 until it has.
inline std::atomic<DWORD> g_gameThread{0};
inline void OnStartup() { g_gameThread.store(GetCurrentThreadId()); }

inline bool WindowAnswers(DWORD thread) {
    HWND window = nullptr;
    EnumThreadWindows(thread, [](HWND h, LPARAM out) -> BOOL {
        if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
        *reinterpret_cast<HWND*>(out) = h;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&window));
    DWORD_PTR result = 0;
    return window && SendMessageTimeoutA(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, &result);
}

// `other` is where VMX-Lock would be. Returns false when the plugin is unloading.
template <class LogFn>
bool WaitBeside(const char* other, const std::atomic<bool>& unloading, LogFn&& log) {
    if (GetFileAttributesA(other) == INVALID_FILE_ATTRIBUTES) return true;
    log("[turn] VMX-Lock is in the plugins folder: nothing in the game is changed until it has started");
    const ULONGLONG from = GetTickCount64();
    Waiter waiter;
    for (;;) {
        if (unloading.load()) return false;
        const DWORD thread = g_gameThread.load();
        const unsigned waited = static_cast<unsigned>(GetTickCount64() - from);
        const Turn turn = waiter.Next({GetModuleHandleA(kOtherPlugin) != nullptr, thread != 0,
                                       thread != 0 && WindowAnswers(thread), waited});
        if (turn != Turn::Wait) {
            char line[200];
            sprintf_s(line, "[turn] %s after %.1f s, starting now",
                      turn == Turn::Ours       ? "the game is in its menu and VMX-Lock is in"
                      : turn == Turn::NotThere ? "the game is in its menu and did not load VMX-Lock"
                                               : "the game did not get to its menu", waited / 1000.0);
            log(line);
            return true;
        }
        Sleep(kLookEveryMs);
    }
}

// On our own thread, before the first change to the game. `self` is this plugin. Returns false when the
// plugin is unloading. Without VMX-Lock beside us it returns at once and says nothing.
template <class LogFn>
bool WaitForTurn(HMODULE self, const std::atomic<bool>& unloading, LogFn&& log) {
    char path[MAX_PATH] = {0};
    const DWORD n = self ? GetModuleFileNameA(self, path, sizeof(path)) : 0;
    char* name = n && n < sizeof(path) ? std::strrchr(path, '\\') : nullptr;
    if (!name) return true;
    ++name;
    // Injected into a running game: no plugin start to wait for.
    const size_t len = std::strlen(name);
    if (len < 4 || _stricmp(name + len - 4, ".dlo") != 0) return true;
    if (strcpy_s(name, sizeof(path) - (name - path), kOtherPlugin) != 0) return true;
    return WaitBeside(path, unloading, log);
}

}  // namespace waitturn
#endif
