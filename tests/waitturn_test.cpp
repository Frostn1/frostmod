// When the game integration may start changing the game beside VMX-Lock (src/waitturn.h).
#include "../src/waitturn.h"

#include <cstdio>
#ifdef _WIN32
#include <thread>
#endif

using waitturn::Look;
using waitturn::Turn;
using waitturn::Waiter;

static int g_failed = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAILED line %d: %s\n", __LINE__, #c); ++g_failed; } } while (0)

// Looks, one every kLookEveryMs from the first. Returns the first answer that isn't Wait.
struct Game {
    Waiter   waiter;
    unsigned ms = 0;
    Turn For(int looks, bool loaded, bool started, bool answers) {
        for (int i = 0; i < looks; ++i, ms += waitturn::kLookEveryMs) {
            const Turn t = waiter.Next(Look{loaded, started, answers, ms});
            if (t != Turn::Wait) return t;
        }
        return Turn::Wait;
    }
};

#ifdef _WIN32
// The Win32 half, with this program as the game: its window doesn't answer while it loads plugins.
static void TheGameItself() {
    char dir[MAX_PATH] = {0}, other[MAX_PATH] = {0};
    GetTempPathA(sizeof(dir), dir);
    sprintf_s(other, "%swaitturn-%lu.dlo", dir, GetCurrentProcessId());
    std::atomic<bool> unloading{false};
    std::atomic<int>  lines{0};
    const auto log = [&](const char* m) { std::printf("%s\n", m); ++lines; };
    CHECK(waitturn::WaitBeside(other, unloading, log) && lines == 0);   // no VMX-Lock, no wait

    FILE* f = nullptr;
    CHECK(fopen_s(&f, other, "w") == 0 && f);
    if (f) std::fclose(f);
    HWND window = CreateWindowA("STATIC", "waitturn", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 200, 100,
                                nullptr, nullptr, GetModuleHandleA(nullptr), nullptr);
    CHECK(window != nullptr);
    std::atomic<int> result{-1};
    std::thread ours([&] { result = waitturn::WaitBeside(other, unloading, log); });
    waitturn::OnStartup();
    Sleep(3000);            // the other plugins load
    CHECK(result == -1);
    const ULONGLONG menu = GetTickCount64();
    while (result == -1 && GetTickCount64() - menu < 20000) {
        for (MSG m; PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageA(&m);
        Sleep(5);
    }
    CHECK(result == 1 && lines == 2);
    CHECK(GetTickCount64() - menu >= (waitturn::kSteadyLooks - 2) * waitturn::kLookEveryMs);
    ours.join();

    // The game closes while we wait: back at once, and nothing is changed.
    result = -1;
    std::thread late([&] { result = waitturn::WaitBeside(other, unloading, log); });
    Sleep(300);
    unloading = true;
    late.join();            // the window doesn't answer here either
    CHECK(result == 0);
    DestroyWindow(window);
    DeleteFileA(other);
}
#endif

int main() {
#ifdef _WIN32
    TheGameItself();
#endif
    {   // The usual start: our DllMain, our Startup, then VMX-Lock is loaded, then the menu.
        Game g;
        CHECK(g.For(4, false, false, false) == Turn::Wait);
        CHECK(g.For(4, false, true, false) == Turn::Wait);
        CHECK(g.For(4, true, true, false) == Turn::Wait);
        CHECK(g.For(waitturn::kSteadyLooks - 1, true, true, true) == Turn::Wait);
        CHECK(g.For(1, true, true, true) == Turn::Ours);
    }
    {   // Its loader has it in the game before any plugin is started: loaded is not enough.
        Game g;
        CHECK(g.For(40, true, false, false) == Turn::Wait);
        CHECK(g.For(40, true, true, false) == Turn::Wait);
        CHECK(g.For(waitturn::kSteadyLooks, true, true, true) == Turn::Ours);
    }
    {   // A window that answers before our own Startup is not the menu: other plugins are still to come.
        Game g;
        CHECK(g.For(40, true, false, true) == Turn::Wait);
    }
    {   // A plugin that handles messages while it starts makes the window answer now and then.
        Game g;
        for (int i = 0; i < 10; ++i) {
            CHECK(g.For(waitturn::kSteadyLooks - 1, true, true, true) == Turn::Wait);
            CHECK(g.For(1, true, true, false) == Turn::Wait);
        }
    }
    {   // The game would not take vmxl.dlo: nobody to wait for once the menu runs.
        Game g;
        CHECK(g.For(waitturn::kSteadyLooks, false, true, true) == Turn::NotThere);
    }
    {   // A window that never answers doesn't keep the game integration out for good.
        Game g;
        CHECK(g.For(10000, true, true, false) == Turn::GaveUp);
        CHECK(g.ms == waitturn::kGiveUpMs);
    }
    if (!g_failed) std::printf("waitturn: ok\n");
    return g_failed ? 1 : 0;
}
