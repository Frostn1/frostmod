// Finding the game's profile reader, and when it may run (src/lookrefresh.h). Pure, so CI runs
// it: the image below is made here, no game file is involved.

#include "../src/lookrefresh.h"

#include <cstdio>
#include <string>
#include <vector>

static int g_failures = 0;

#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            ++g_failures;                                                       \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                    \
            std::printf(__VA_ARGS__);                                           \
            std::printf("\n  (%s)\n", #cond);                                   \
        }                                                                       \
    } while (0)

using namespace lookrefresh;

// .text at 0x1000, .rdata at 0x3000, .pdata at 0x4000, unwind info at 0x5000.
struct Fake {
    std::vector<uint8_t> mem = std::vector<uint8_t>(0x6000, 0xCC);
    uint32_t strings = 0x3010, entries = 0;
    Fake() { std::fill(mem.begin() + 0x3000, mem.end(), 0); }
    void u32(uint32_t at, uint32_t v) { std::memcpy(&mem[at], &v, 4); }
    uint32_t str(const char* s) {
        const uint32_t at = strings;
        std::memcpy(&mem[at], s, std::strlen(s) + 1);
        strings += (uint32_t)std::strlen(s) + 1 + 5;
        return at;
    }
    // In begin order, like the linker writes them. `parent` >= 0 chains to that entry.
    void fn(uint32_t begin, uint32_t end, int parent = -1) {
        const uint32_t e = 0x4000 + entries * 12, u = 0x5000 + entries * 0x40;
        u32(e, begin); u32(e + 4, end); u32(e + 8, u);
        mem[u] = parent < 0 ? 0x01 : 0x21;    // version 1, UNW_FLAG_CHAININFO
        mem[u + 2] = 3;                        // three codes: padded to four
        if (parent >= 0) std::memcpy(&mem[u + 4 + 8], &mem[0x4000 + parent * 12], 12);
        ++entries;
    }
    void lea(uint32_t at, uint8_t rex, uint8_t modrm, uint32_t target) {
        mem[at] = rex; mem[at + 1] = 0x8D; mem[at + 2] = modrm;
        u32(at + 3, target - (at + 7));
    }
    Image image() const { return {mem.data(), {0x1000, 0x2000}, {0x3000, 0x1000}, {0x4000, entries * 12}}; }
};

static void the_reader_is_found_by_its_strings() {
    Fake f;
    f.str("%sprofiles\\%s\\profile.ini");   // the writer and others use this one
    const uint32_t backup = f.str(kBackup);
    f.str("directsteer_maxtorque");
    const uint32_t key = f.str("directsteer");
    f.fn(0x1000, 0x1100);
    f.fn(0x1100, 0x1800);
    f.fn(0x1900, 0x1A00, 1);                 // a later chunk of the same function
    f.lea(0x1140, 0x48, 0x15, backup);       // lea rdx
    f.lea(0x1950, 0x4C, 0x05, key);          // lea r8, from the split-off chunk
    CHECK(FindString(f.image(), {0x3000, 0x1000}, kReadKey) == key, "the key, not its longer cousin");
    CHECK(FunctionOf(f.image(), 0x1950) == 0x1100, "a chunk belongs to its function");
    CHECK(FunctionOf(f.image(), 0x1850) == 0, "between functions is nobody's");
    CHECK(FindReader(f.image()) == 0x1100, "got 0x%x", FindReader(f.image()));
}

static void anything_ambiguous_is_refused() {
    {
        Fake f;   // the two strings belong to different functions
        const uint32_t a = f.str(kBackup), b = f.str(kReadKey);
        f.fn(0x1000, 0x1100); f.fn(0x1100, 0x1200);
        f.lea(0x1010, 0x48, 0x15, a); f.lea(0x1110, 0x4C, 0x05, b);
        CHECK(FindReader(f.image()) == 0, "two owners");
    }
    {
        Fake f;   // the backup path is used by two functions
        const uint32_t a = f.str(kBackup), b = f.str(kReadKey);
        f.fn(0x1000, 0x1100); f.fn(0x1100, 0x1200);
        f.lea(0x1010, 0x48, 0x15, a); f.lea(0x1030, 0x4C, 0x05, b); f.lea(0x1110, 0x48, 0x15, a);
        CHECK(FindReader(f.image()) == 0, "used twice");
    }
    {
        Fake f;   // a string that is there twice
        const uint32_t a = f.str(kBackup), b = f.str(kReadKey);
        f.str(kBackup);
        f.fn(0x1000, 0x1100);
        f.lea(0x1010, 0x48, 0x15, a); f.lea(0x1030, 0x4C, 0x05, b);
        CHECK(FindReader(f.image()) == 0, "the string twice");
    }
    {
        Fake f;   // a build without the key
        const uint32_t a = f.str(kBackup);
        f.fn(0x1000, 0x1100);
        f.lea(0x1010, 0x48, 0x15, a);
        CHECK(FindReader(f.image()) == 0, "no key");
    }
}

static void it_runs_once_after_the_reload() {
    Pending p;
    CHECK(p.Step({1000, false, false, true}) == Wait::Idle, "nothing asked");
    p.Ask(1000);
    CHECK(p.Step({1016, false, false, true}) == Wait::Settling, "the reload may not have been seen yet");
    CHECK(p.Step({1100, false, true, true}) == Wait::Settling, "still settling");
    CHECK(p.Step({1500, false, true, true}) == Wait::Reload, "the lists are being rebuilt");
    CHECK(p.Step({9000, false, false, false}) == Wait::Page, "the profile page is open");
    CHECK(p.Step({9100, false, false, true}) == Wait::Run, "now");
    CHECK(p.Step({9200, false, false, true}) == Wait::Idle, "and only once");
}

static void never_inside_an_event() {
    Pending p;
    p.Ask(0);
    for (uint64_t t = kSettleMs; t < 600000; t += 1000)
        CHECK(p.Step({t, true, false, true}) == Wait::Event, "riding at %llu", (unsigned long long)t);
    CHECK(p.Step({600000, true, true, true}) == Wait::Reload, "a reload says its own line first");
    CHECK(p.Step({600000, false, false, true}) == Wait::Run, "off the track");
}

static void what_asks_for_something_is_not_covered() {
    const auto says = [](Look l, bool m, const char* what) {
        return std::string(DoneText(l, m)).find(what) != std::string::npos;
    };
    CHECK(says(Look::None, false, "new mods listed"), "plain reload");
    CHECK(says(Look::Loaded, false, "outfit loaded"), "outfit");
    CHECK(says(Look::None, true, "switch bike category"), "model");
    CHECK(says(Look::Loaded, true, "switch bike category"), "outfit and model");
    CHECK(says(Look::NeedsRestart, false, "restart the game"), "a build without the reader");
    CHECK(says(Look::NeedsRestart, true, "restart the game"), "and a model");
    CHECK(DoneMs(Look::None, false) < DoneMs(Look::None, true), "stays longer");
}

int main() {
    the_reader_is_found_by_its_strings();
    anything_ambiguous_is_refused();
    it_runs_once_after_the_reload();
    never_inside_an_event();
    what_asks_for_something_is_not_covered();
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("lookrefresh: all passed\n");
    return 0;
}
