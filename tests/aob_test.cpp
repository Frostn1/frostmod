// aob.h and the generated aob_sites.h.
//
// Three things. The matcher semantics, on made-up bytes. That every beta21g RVA FrostMod hands
// to hookutil::Code / CodeMatches falls inside a generated site: one that does not is a hook
// that stays off in every build, which only shows as a log line in game. And, with
// MXB_EXE_DIR set, every site looked for in each mxbikes.exe there the way hookutil does it at
// runtime - that run prints the per-build table in the PR. The builds are your own copies and
// never committed, so CI runs the first two only.

#include "../src/aob_sites.h"
#include "../src/antifreeze.h"
#include "../src/aussie.h"
#include "../src/fairsend.h"
#include "../src/gfxcfg.h"
#include "../src/lookupguard.h"
#include "../src/replayguard.h"
#include "../src/crashguards.h"
#include "../src/spillmem.h"
#include "../src/mapguard.h"
#include "../src/nanrecover.h"
#include "../src/offsets.h"
#include "../src/ridercheck.h"
#include "../src/serverrejoin.h"
#include "../src/sessionguards.h"
#include "../src/setupguard.h"
#include "../src/shockguard.h"
#include "../src/tyrefallback.h"
#include "../src/tyrelog.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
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

static void Covered(const char* what, uintptr_t rva) {
    CHECK(aob::SiteOf(aob::kSites, std::size(aob::kSites), rva), "%s 0x%zx has no site in tools/aob/sites.txt",
          what, (size_t)rva);
}

static void Semantics() {
    using aob::Sig;
    const uint8_t mem[] = {0x10, 0x48, 0x8B, 0x05, 0xAA, 0xBB, 0xCC, 0xDD, 0x90, 0x48, 0x8B, 0x05, 0x11, 0x22};
    const Sig lea = {"t", 1, "\x48\x8B\x05\x00\x00", "xxx??"};
    int hits = 0;
    CHECK(!aob::FindUnique(mem, mem + sizeof(mem), lea, &hits) && hits == 2,
          "two matches is ambiguous, not the first one");
    CHECK(aob::FindUnique(mem, mem + 8, lea, &hits) == mem + 1 && hits == 1, "one match is found");
    const Sig none = {"n", 0, "\xCC\xCC", "xx"};
    CHECK(!aob::FindUnique(mem, mem + sizeof(mem), none, &hits) && hits == 0, "no match is not found");
    CHECK(aob::Find(mem, mem, mem + sizeof(mem), lea, &hits) == mem + 1 && hits == 1,
          "a match at the beta21g RVA settles it without a sweep");
    const Sig moved = {"m", 9, "\x10\x48", "xx"};
    CHECK(aob::Find(mem, mem, mem + sizeof(mem), moved, &hits) == mem && hits == 1,
          "a miss at the beta21g RVA falls back to the sweep");

    const aob::Site sites[] = {{{"a", 0x100, "", ""}, 0x180, 0, 2}, {{"b", 0x200, "", ""}, 0x210, 2, 0}};
    const uint32_t fix[] = {0x3, 0x10};
    CHECK(aob::SiteOf(sites, 2, 0x100) == &sites[0] && aob::SiteOf(sites, 2, 0x17F) == &sites[0],
          "a site covers [start, end)");
    CHECK(!aob::SiteOf(sites, 2, 0x180) && !aob::SiteOf(sites, 2, 0xFF) && !aob::SiteOf(sites, 2, 0x210),
          "the gaps between sites and the ends are covered by none");
    CHECK(aob::SiteOf(sites, 2, 0x20F) == &sites[1], "the last site is found");
    CHECK(!aob::Moves(sites[0], fix, 2) && aob::Moves(sites[0], fix, 3) && aob::Moves(sites[0], fix, 6) &&
          !aob::Moves(sites[0], fix, 7) && aob::Moves(sites[0], fix, 0x13) && !aob::Moves(sites[0], fix, 0x14),
          "a fixup covers its four bytes and no more");
    CHECK(!aob::Moves(sites[1], fix, 3), "a site sees only its own fixups");
}

static void Coverage() {
    for (size_t i = 1; i < std::size(aob::kSites); ++i)
        CHECK(aob::kSites[i - 1].end <= aob::kSites[i].sig.rva, "sites sorted and apart (%s)", aob::kSites[i].sig.name);

    Covered("scan_folder", GAME_MXB.scan_folder);
    Covered("content_init", GAME_MXB.content_init);
    for (uintptr_t r : {mxb::RVA_SCAN_FOLDER, mxb::RVA_REGISTRY_RESET, mxb::RVA_MOUNT_ONE_PKZ, mxb::RVA_BIKE_APPLY,
                        mxb::RVA_MP_MSG_HANDLER, mxb::RVA_GHS_CLOSE, mxb::RVA_GHS_LOAD, mxb::RVA_GHS_SAVE,
                        mxb::RVA_TERRAIN_SAMPLE, mxb::RVA_TERRAIN_SAMPLE2, mxb::RVA_SIM_STEP,
                        mxb::RVA_SB_POPULATE_LOOP, mxb::RVA_SB_ROW_SKIP_TGT, mxb::RVA_RIDER_GFX_BUILD,
                        mxb::RVA_TRK_LOAD_ENTER, mxb::RVA_PAINT_APPLY, mxb::RVA_RIDER_RELOAD, mxb::RVA_ATTACH_DROP,
                        mxb::RVA_RIDER_LINK, mxb::RVA_VEHICLE_GFX_FREE, mxb::RVA_VEHICLE_SUBFREE,
                        mxb::RVA_BIKE_GFX_LOAD, mxb::RVA_BIKE_BUILD, mxb::RVA_BIKE_BUILD_DEFERRED,
                        mxb::RVA_BIKE_PAINT_LOOKUP})
        Covered("offsets.h", r);

    for (const auto& c : nanrecover::kChecks) Covered(c.what, c.rva);
    Covered("nanrecover reset", nanrecover::kRvaReset);
    Covered("replayguard seek", replayguard::kRvaSeek);
    Covered("replayguard decoder", replayguard::kRvaDecodeLo);
    for (const auto& c : crashguards::kStubs) {
        Covered(c.tag, c.rva);
        for (const auto& w : c.win) if (w.bytes) Covered(c.tag, w.rva);
        for (const auto& d : c.cell) if (d.rva) Covered(c.tag, d.rva);
    }
    for (uint32_t rva : {crashguards::kWeatherFn, crashguards::kCompressFn,
                         crashguards::kCompressTestAt, crashguards::kAudioCloseFn,
                         crashguards::kAudioFreeListAt, crashguards::kUploadFn, crashguards::kUploadLoopAt,
                         crashguards::kCacheSite, crashguards::kFreadAt, crashguards::kCacheMiss,
                         crashguards::kCacheEntryAt, crashguards::kCacheIndexAt, crashguards::kGrooveFn,
                         crashguards::kHeightFn, crashguards::kLightFn, crashguards::kPieceFn,
                         crashguards::kTextWidthFn, crashguards::kTextLineAt, crashguards::kTextDrawCall,
                         crashguards::kListFindFn, crashguards::kListFindWinAt, crashguards::kListFindLoopAt,
                         crashguards::kShrinkFn, spillmem::kMallocFn, spillmem::kReallocFn, spillmem::kFreeFn})
        Covered("crashguards", rva);
    for (const auto& c : tyrelog::kChecks) Covered(c.what, c.rva);
    for (const auto& s : gfxcfg::kSites) Covered("gfxcfg", s.rva);
    for (const auto& c : lookupguard::kClamps) {
        Covered("lookupguard clamp", c.rva);
        Covered("lookupguard clamp back", c.back);
        if (c.cmpRva) Covered("lookupguard clamp cmp", c.cmpRva);
    }
    {
        using namespace lookupguard;
        for (uintptr_t r : {kAnimWin, kAnimSite, kAnimBack, kNull1Site, kNull1Skip, kNull1Back, kNull1CallRva,
                            kNull2Site, kNull2Fail, kNull2Back, kNull2LoadRva})
            Covered("lookupguard", r);
    }
    {
        using namespace mapguard;
        for (uintptr_t r : {kRvaMapCall, kRvaUnmapCall, kRvaMapFn, kRvaUnmapFn, kRvaBindFn, kRvaMapWin, kRvaUnmapWin,
                            kRvaWalker, kRvaWalkLoLoop, kRvaWalkHiLoop, kRvaWalkExit})
            Covered("mapguard", r);
    }
    {
        using namespace shockguard;
        for (uintptr_t r : {kRvaCurveFn, kRvaFault, kRvaCall, kRvaLenLoad, kRvaStrokeLoad, kRvaWin})
            Covered("shockguard", r);
    }
    for (uintptr_t r : {setupguard::kRvaValidator, setupguard::kRvaSetupJob, setupguard::kRvaHostPoster,
                        serverrejoin::kRvaClientLeft, serverrejoin::kRvaEntityRemove, serverrejoin::kRvaRemoveWalk,
                        fairsend::kRvaWriterInit, fairsend::kRvaBuilderCallRet, fairsend::kRvaCandidatesLea,
                        ridercheck::kRvaHub, ridercheck::kRvaCase, ridercheck::kRvaReadI32, ridercheck::kRvaEject,
                        antifreeze::kRvaSite, aussie::kRvaK, aussie::kRvaY, aussie::kRvaYd,
                        tyrefallback::kRvaSpan, tyrefallback::kRvaJoin, tyrefallback::trainerload::kRvaSpan,
                        tyrefallback::trainerload::kRvaCall})
        Covered("guard", r);
    for (uintptr_t r : tyrefallback::kRvaSites) Covered("tyrefallback site", r);
    for (uintptr_t r : tyrefallback::trainerload::kRvaSites) Covered("trainerload site", r);
    {
        using namespace sessionguards;
        for (uintptr_t r : {bikelist::kRvaFn, bikelist::kRvaBikeCount, bikelist::kRvaBikeTable, bikelist::kRvaCatCount,
                            bikelist::kRvaCatTable, wake::kRvaFn, wake::kRvaCountStore, wake::kRvaLoop,
                            listbox::kRvaDraw, listbox::kRvaSite, listbox::kRvaBack, listbox::kRvaSkip, listbox::kRvaWin,
                            listbox::kRvaTail, listbox::kRvaAdd, ptr64::kRvaSite, ptr64::kRvaBack, ptr64::kRvaCallee,
                            ptr64::kRvaDispatch, ptr64::kRvaJumpTable, ptr64::kRvaFixedSite, riderinfo::kRvaFn,
                            riderinfo::kRvaFill, riderinfo::kRvaCase, riderinfo::kRvaCaller, mipmap::kRvaBox,
                            mipmap::kRvaColumn, mipmap::kRvaRow, eventcfg::kRvaFn, eventcfg::kRvaSite,
                            eventcfg::kRvaBack, eventcfg::kRvaCall, eventcfg::kRvaCallWin, pathwalk::kRvaOpen,
                            pathwalk::kRvaWalk, pathwalk::kRvaCall, pathwalk::kRvaNotFound})
            Covered("sessionguards", r);
    }
}

// Where hookutil::Code puts beta21g's `rva` in an image laid out as the loader maps it, as an RVA;
// 0 if its pattern is not there.
static uintptr_t Located(const uint8_t* m, uint32_t tb, uint32_t ts, uintptr_t rva) {
    const aob::Site* s = aob::SiteOf(aob::kSites, std::size(aob::kSites), rva);
    int hits = 0;
    const uint8_t* p = aob::Find(m, m + tb, m + tb + ts, s->sig, &hits);
    return p ? (uintptr_t)(p - m) + (rva - s->sig.rva) : 0;
}

// The dinput8 shim's four guards (setupfix.cpp) find their code by pattern. In beta21g and
// beta21f each pattern must land on the RVA the shim's fixed tables had, with the bytes the shim
// checks; in beta21e the bytes there are neither build's, so every guard stays off.
static void ShimGuards(const uint8_t* m, uint32_t tb, uint32_t ts, uint32_t stamp) {
    const bool g = stamp == 0x6B09C7BA, f = stamp == 0x6B032CE7, e = stamp == 0x6A21833D;
    if (!g && !f && !e) return;
    const char* build = g ? "beta21g" : f ? "beta21f" : "beta21e";
    auto at = [&](uintptr_t rva) { return Located(m, tb, ts, rva); };
    auto is = [&](uintptr_t rva, const uint8_t* want, size_t n) { return rva && !std::memcmp(m + rva, want, n); };
    auto lands = [&](const char* what, uintptr_t rva, uintptr_t want21f) {
        if (!e) CHECK(at(rva) == (g ? rva : want21f), "%s: %s at 0x%zx, the table says 0x%zx", build, what,
                      (size_t)at(rva), (size_t)(g ? rva : want21f));
    };
    {
        using namespace setupguard;
        lands("setup validator", kRvaValidator, kRvaValidator21f);
        lands("setup job", kRvaSetupJob, kRvaSetupJob);
        const uintptr_t v = at(kRvaValidator), j = at(kRvaSetupJob);
        const bool on = is(v, kValidator, kValidatorLen) &&
                        (is(j, kSetupJob, kSetupJobLen) || is(j, kSetupJob21f, kSetupJobLen));
        CHECK(on == !e, "%s: setup guard %s", build, on ? "on" : "off");
    }
    {
        using namespace serverrejoin;
        lands("rejoin left", kRvaClientLeft, kRvaClientLeft21f);
        lands("rejoin remove", kRvaEntityRemove, kRvaEntityRemove21f);
        lands("rejoin walk", kRvaRemoveWalk, kRvaRemoveWalk21f);
        const uintptr_t l = at(kRvaClientLeft), r = at(kRvaEntityRemove), w = at(kRvaRemoveWalk);
        const bool on = w && DecodeTable(m + w, w) == kRvaEntities &&
                        ((is(l, kLeft, kLeftLen) && is(r, kRemove, kRemoveLen) && is(w, kRemoveWalk, kRemoveWalkLen)) ||
                         (is(l, kLeft21f, kLeftLen) && is(r, kRemove21f, kRemoveLen) &&
                          is(w, kRemoveWalk21f, kRemoveWalkLen)));
        CHECK(on == !e, "%s: rejoin %s", build, on ? "on" : "off");
    }
    {
        using namespace sessionguards::riderinfo;
        lands("rider-info fn", kRvaFn, kRvaFn21f);
        lands("rider-info case", kRvaCase, kRvaCase);
        lands("rider-info caller", kRvaCaller, kRvaCaller);
        const uintptr_t fn = at(kRvaFn), c = at(kRvaCase);
        const bool on = (uint32_t)sessionguards::Disp32(m + kRvaJumpTable + 4 * kJob) == (uint32_t)c &&
                        is(at(kRvaCaller), kCaller, kCallerLen) &&
                        ((is(fn, kFn, kFnLen) && is(c, kCase, kCaseLen)) ||
                         (is(fn, kFn21f, kFnLen) && is(c, kCase21f, kCaseLen)));
        CHECK(on == !e, "%s: rider-info guard %s", build, on ? "on" : "off");
    }
    {
        using namespace fairsend;
        lands("fairsend writer", kRvaWriterInit, kRvaWriterInit - kBeta21fShift);
        lands("fairsend call", kRvaBuilderCallRet, kRvaBuilderCallRet - kBeta21fShift);
        lands("fairsend lea", kRvaCandidatesLea, kRvaCandidatesLea - kBeta21fShift);
        const uintptr_t shift = kRvaWriterInit - at(kRvaWriterInit), lea = kRvaCandidatesLea - shift;
        const bool on = is(kRvaWriterInit - shift, kWriterInit, kWriterInitLen) &&
                        is(kRvaBuilderCallRet - shift - kCallSiteLen, kCallSite, kCallSiteLen) &&
                        LeaTarget(m + lea, lea) == kRvaCandidates;
        CHECK(on == !e, "%s: fair send %s", build, on ? "on" : "off");
    }
}

// Every site in each image under MXB_EXE_DIR, found the way hookutil::Code finds it.
static void Images(const char* dir) {
    std::printf("| site |");
    std::vector<std::vector<const uint8_t*>> found;
    std::vector<std::vector<uint8_t>> imgs;
    for (const auto& e : std::filesystem::directory_iterator(dir)) {
        if (e.path().extension() != ".exe") continue;
        std::ifstream f(e.path(), std::ios::binary);
        const std::vector<uint8_t> file((std::istreambuf_iterator<char>(f)), {});
        uint32_t pe, stamp, imageSize, headers;
        uint16_t nsec, optLen;
        std::memcpy(&pe, &file[0x3C], 4);
        std::memcpy(&nsec, &file[pe + 6], 2);
        std::memcpy(&stamp, &file[pe + 8], 4);
        std::memcpy(&optLen, &file[pe + 20], 2);
        std::memcpy(&imageSize, &file[pe + 24 + 56], 4);
        std::memcpy(&headers, &file[pe + 24 + 60], 4);
        // Laid out as the loader maps it, so offsets into `m` are RVAs.
        std::vector<uint8_t> m(imageSize);
        std::memcpy(m.data(), file.data(), headers);
        const uint8_t* sec = &file[pe + 24 + optLen];
        uint32_t tb = 0, ts = 0;
        for (int i = 0; i < nsec; ++i, sec += 40) {
            uint32_t vsize, va, rawSize, raw;
            std::memcpy(&vsize, sec + 8, 4);
            std::memcpy(&va, sec + 12, 4);
            std::memcpy(&rawSize, sec + 16, 4);
            std::memcpy(&raw, sec + 20, 4);
            std::memcpy(&m[va], &file[raw], rawSize < vsize ? rawSize : vsize);
            if (!std::memcmp(sec, ".text", 6)) { ts = vsize; tb = va; }
        }
        CHECK(tb, "%s: no .text", e.path().string().c_str());
        if (!tb) continue;
        std::printf(" 0x%08x |", stamp);
        std::vector<const uint8_t*> at;
        for (const auto& s : aob::kSites) {
            int hits = 0;
            at.push_back(aob::Find(m.data(), m.data() + tb, m.data() + tb + ts, s.sig, &hits));
            CHECK(hits < 2, "%s matches more than once in 0x%08x", s.sig.name, stamp);
            if (stamp == 0x6B09C7BA)
                CHECK(at.back() == m.data() + s.sig.rva, "%s is not at its own RVA in beta21g", s.sig.name);
        }
        ShimGuards(m.data(), tb, ts, stamp);
        found.push_back(std::move(at));
        imgs.push_back(std::move(m));
    }
    std::printf("\n|---|");
    for (size_t i = 0; i < imgs.size(); ++i) std::printf("---|");
    std::printf("\n");
    for (size_t k = 0; k < std::size(aob::kSites); ++k) {
        std::printf("| %s |", aob::kSites[k].sig.name);
        for (size_t i = 0; i < imgs.size(); ++i)
            if (found[i][k]) std::printf(" 0x%zx |", (size_t)(found[i][k] - imgs[i].data()));
            else             std::printf(" **not found** |");
        std::printf("\n");
    }
}

int main() {
    Semantics();
    Coverage();
    if (const char* dir = std::getenv("MXB_EXE_DIR")) Images(dir);

    if (g_failures == 0) std::printf("aob_test: all checks passed\n");
    else                 std::printf("aob_test: %d FAILURE(S)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
