// frostmod_fixes.dlo, loaded the way the game loads it.
//
// The game compares GetModID, GetModDataVersion and GetInterfaceVersion with its own and drops a
// plugin that differs without a word. This one answered "frostmod_fixes" up to v0.66.4 and never
// ran, and a test that only asked whether the exports exist could not see it. So: the values,
// written out here as PiBoSo's mxb_example.c has them, and then Startup() itself, in a folder laid
// out as plugins\ is, by what it writes in its log.
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

static int g_fail = 0;
#define CHECK(cond, ...)                                                 \
    do {                                                                 \
        if (!(cond)) {                                                   \
            ++g_fail;                                                    \
            std::printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);  \
            std::printf(__VA_ARGS__);                                    \
            std::printf("\n");                                           \
        }                                                                \
    } while (0)

// While the plugin still has it open, as Notepad would during a game.
static std::string ReadAll(const std::string& path) {
    std::string text;
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return text;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got) text.append(buf, got);
    CloseHandle(h);
    return text;
}

static void Touch(const std::string& path) {
    FILE* f = nullptr;
    if (!fopen_s(&f, path.c_str(), "w") && f) fclose(f);
}

struct Plugin {
    std::string dir;
    HMODULE module = nullptr;
    template <class Fn> Fn Get(const char* name) const { return reinterpret_cast<Fn>(GetProcAddress(module, name)); }
    std::string Log() const { return ReadAll(dir + "\\frostmod_fixes.log"); }
};

// A copy in a folder of its own, so each case is a module that has not started yet.
static Plugin Load(const std::string& dlo, const char* name) {
    Plugin p;
    const std::string root = dlo.substr(0, dlo.find_last_of("\\/")) + "\\fixes_load_test";
    p.dir = root + "\\" + name;
    CreateDirectoryA(root.c_str(), nullptr);
    CreateDirectoryA(p.dir.c_str(), nullptr);
    for (const char* f : {"frostmod_fixes.log", "frostmod_fixes.cfg", "gi.dlo", "frostmod.dlo", "mxbfix.dlo"})
        DeleteFileA((p.dir + "\\" + f).c_str());
    const std::string copy = p.dir + "\\frostmod_fixes.dlo";
    CHECK(CopyFileA(dlo.c_str(), copy.c_str(), FALSE), "%s: copy failed (%lu)", name, GetLastError());
    p.module = LoadLibraryA(copy.c_str());
    CHECK(p.module, "%s: LoadLibrary failed (%lu)", name, GetLastError());
    return p;
}

static int Start(const Plugin& p) {
    char save[] = "C:\\";
    auto startup = p.Get<int (*)(char*)>("Startup");
    return startup ? startup(save) : -100;
}

static void Stop(const Plugin& p) {
    if (auto shutdown = p.Get<void (*)()>("Shutdown")) shutdown();
}

static bool Has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::string dlo = argv[1];
    for (char& c : dlo) if (c == '/') c = '\\';

    // On its own. The game's own checks first, in the game's order.
    Plugin alone = Load(dlo, "alone");
    if (!alone.module) return 3;
    auto id = alone.Get<const char* (*)()>("GetModID");
    auto data = alone.Get<int (*)()>("GetModDataVersion");
    auto iface = alone.Get<int (*)()>("GetInterfaceVersion");
    CHECK(id && data && iface && alone.Get<void*>("Startup") && alone.Get<void*>("Shutdown"), "an export is missing");
    if (!id || !data || !iface) return 4;
    CHECK(id() && std::strcmp(id(), "mxbikes") == 0, "GetModID is '%s': the game drops the plugin", id() ? id() : "(null)");
    CHECK(data() == 8, "GetModDataVersion is %d: the game drops the plugin", data());
    CHECK(iface() == 9, "GetInterfaceVersion is %d: the game drops the plugin", iface());

    CHECK(Start(alone) == 3, "Startup's telemetry rate");
    CHECK(Start(alone) == 3, "a second Startup changes nothing");
    CHECK(Has(alone.Log(), "FrostMod Fixes v"), "Startup writes the log beside the plugin: '%s'", alone.Log().c_str());
    CHECK(!Has(alone.Log(), "stays off"), "nothing else is there, so it runs: '%s'", alone.Log().c_str());
    int quads = 7, strings = 7;
    void* list = nullptr;
    if (auto draw = alone.Get<void (*)(int, int*, void**, int*, void**)>("Draw")) draw(0, &quads, &list, &strings, &list);
    CHECK(quads == 0 && strings == 0, "Draw draws nothing");
    Stop(alone);
    CHECK(Has(alone.Log(), "Shutdown complete"), "Shutdown came back: '%s'", alone.Log().c_str());

    // Beside each full copy. Both are found by name: the game starts this plugin before gi.dlo.
    for (const char* full : {"gi.dlo", "frostmod.dlo"}) {
        Plugin p = Load(dlo, full[0] == 'g' ? "beside_gi" : "beside_frostmod");
        Touch(p.dir + "\\" + full);
        CHECK(p.module && Start(p) == 3, "beside %s", full);
        CHECK(Has(p.Log(), full) && Has(p.Log(), "stays off"), "stands down beside %s: '%s'", full, p.Log().c_str());
        Stop(p);
    }

    // An injected copy has no file here, only the name it takes in the process.
    char name[64];
    sprintf_s(name, "Local\\FrostModActive-%lu", GetCurrentProcessId());
    HANDLE running = CreateMutexA(nullptr, FALSE, name);
    Plugin late = Load(dlo, "injected");
    CHECK(late.module && Start(late) == 3, "with an injected copy running");
    CHECK(Has(late.Log(), "already active") && Has(late.Log(), "stays off"), "stands down: '%s'", late.Log().c_str());
    Stop(late);
    if (running) CloseHandle(running);

    if (g_fail) return 1;
    std::printf("fixesexports: all checks passed\n");
    return 0;
}
