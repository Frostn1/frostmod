// setupfix.cpp - "FrostServer setup fix": the beta21f "Cheat - Bike Setup" fix for a stock
// MX Bikes DEDICATED server, delivered as dinput8.dll.
//
// WHY A dinput8.dll. A dedicated server (mxbikes.exe -dedicated <port>) never loads
// plugins\*.dlo: the game scans for plugins in its client start-up (event 0), and -dedicated runs
// the server start-up (event 45) instead. So frostserver.dlo cannot reach a dedicated server.
// mxbikes.exe does import DINPUT8.dll (DirectInput8Create, one function), and Windows looks for
// it beside the exe first. This file is that dinput8.dll: it forwards DirectInput8Create to the
// system's dinput8.dll untouched, and in a -dedicated process it installs FrostServer's server
// fixes: the setup guard (setupguard.h), the rejoin fix (serverrejoin.h), the rider-info crash
// guard (sessionguards.h, riderinfo) and fair send (fairsend.h).
//
// In a normal game (no -dedicated) it does nothing but forward. FrostMod covers players who host
// from the game, since the game does load plugins.
//
// The hooks go in from a background thread once the game's code is final (it is not while
// DllMain runs). Each fix finds its code by beta21g's pattern (hookutil::Code), checks the bytes
// there against beta21g's and beta21f's and goes in only on an exact match; on any other build it
// logs that and stays out. The log is setupfix.log beside
// this file, rewritten each start.
#include <windows.h>
#include <intrin.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "MinHook.h"
#include "fairsend.h"
#include "hookutil.h"
#include "offsets.h"
#include "serverrejoin.h"
#include "sessionguards.h"
#include "setupguard.h"
#include "version.h"

namespace {

HMODULE g_self = nullptr;
char    g_logPath[MAX_PATH] = {0};
CRITICAL_SECTION g_logLock;

void Log(const char* fmt, ...) {
    if (!g_logPath[0]) return;
    char msg[1200];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, ap);
    va_end(ap);
    SYSTEMTIME t;
    GetLocalTime(&t);
    EnterCriticalSection(&g_logLock);
    FILE* f = nullptr;
    if (!fopen_s(&f, g_logPath, "a") && f) {
        fprintf(f, "[%02d:%02d:%02d] %s\n", t.wHour, t.wMinute, t.wSecond, msg);
        fclose(f);
    }
    LeaveCriticalSection(&g_logLock);
}

bool IsDedicated() {
    const char* cmd = GetCommandLineA();
    if (!cmd) return false;
    for (const char* p = cmd; *p; ++p)
        if ((p == cmd || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '"') && _strnicmp(p, "-dedicated", 10) == 0 &&
            (p[10] == 0 || p[10] == ' ' || p[10] == '\t' || p[10] == '"'))
            return true;
    return false;
}

bool IsMxBikes() {
    char exe[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, exe, sizeof(exe));
    const char* leaf = strrchr(exe, '\\');
    return _stricmp(leaf ? leaf + 1 : exe, "mxbikes.exe") == 0;
}

bool ReadCode(uintptr_t base, uintptr_t rva, void* out, size_t n) {
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (rva + n > nt->OptionalHeader.SizeOfImage) return false;
    __try { memcpy(out, reinterpret_cast<const void*>(base + rva), n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool CodeIs(uintptr_t base, uintptr_t rva, const uint8_t* want, size_t n) {
    uint8_t got[64];
    return rva && n <= sizeof(got) && ReadCode(base, rva, got, n) && memcmp(got, want, n) == 0;
}

// The RVA of the code beta21g has at `rva` in this build, found by its pattern; 0 if it is not
// there.
uintptr_t Located(uintptr_t base, uintptr_t rva) {
    const uintptr_t at = hookutil::Code(rva);
    return at ? at - base : 0;
}

// ---- the guard (same rule as FrostServer / FrostMod, setupguard.h) -----------------------
using ValidateFn = int (*)(const uint8_t* def, const uint8_t* setup);
using SetupJobFn = int (*)(int world, const uint8_t* setup);
ValidateFn g_validateOrig = nullptr;
SetupJobFn g_setupJobOrig = nullptr;
thread_local bool t_validatorRan = false;
std::atomic<unsigned long long> g_passed{0}, g_kept{0};

bool ShouldLog(unsigned long long n) { return n <= 20 || (n & (n - 1)) == 0; }

void LogFailures(const setupguard::Failure* f, size_t n, const char* verdict) {
    char line[1024];
    int at = _snprintf_s(line, sizeof(line), _TRUNCATE, "[setup] the game rejected a setup (%s):", verdict);
    for (size_t i = 0; i < n && i < 12 && at > 0 && at < (int)sizeof(line) - 80; ++i) {
        const auto& fd = setupguard::kFields[f[i].field];
        const int w = f[i].gear >= 0
            ? _snprintf_s(line + at, sizeof(line) - at, _TRUNCATE, " gear%d(+0x%X)=%d max %d",
                          f[i].gear, fd.setup + 4 * f[i].gear, f[i].value, f[i].limit)
            : _snprintf_s(line + at, sizeof(line) - at, _TRUNCATE, " %s(+0x%X)=%d max %d [def+0x%X]",
                          fd.name, fd.setup, f[i].value, f[i].limit, fd.limit);
        if (w > 0) at += w;
    }
    Log("%s", line);
}

size_t EvaluateSafely(const uint8_t* def, const uint8_t* setup, setupguard::Failure* f, size_t cap, bool* ok) {
    __try { *ok = true; return setupguard::Evaluate(def, setup, f, cap); }
    __except (EXCEPTION_EXECUTE_HANDLER) { *ok = false; return 0; }
}

int GuardValidate(const uint8_t* def, const uint8_t* setup) {
    t_validatorRan = true;
    const int rc = g_validateOrig(def, setup);
    if (rc == 0 || !def || !setup) return rc;
    setupguard::Failure f[48];
    bool ok = false;
    size_t n = EvaluateSafely(def, setup, f, 48, &ok);
    if (!ok) { Log("[setup] could not read the setup or the bike; the game's ban stands"); return rc; }
    if (n > 48) n = 48;
    if (setupguard::OnlyBroken(f, n)) {
        const unsigned long long k = g_passed.fetch_add(1) + 1;
        if (ShouldLog(k)) LogFailures(f, n, "a beta21f mistake, let through");
        return 0;
    }
    const unsigned long long k = g_kept.fetch_add(1) + 1;
    if (ShouldLog(k)) LogFailures(f, n, n ? "out of range, the game's ban stands" : "no field out of range by our table");
    return rc;
}

int GuardSetupJob(int world, const uint8_t* setup) {
    t_validatorRan = false;
    const int rc = g_setupJobOrig(world, setup);
    // No vehicle for this rider yet: the handle the server passes is 0 until the rider's state and
    // bike are in (re-set every tick), and then the game bans without looking at the setup. On the
    // host's own check that is never a cheat, so it is let through; a setup it does check keeps the
    // rules above.
    if (rc != 0 && !t_validatorRan &&
        setupguard::IsHostSetup(reinterpret_cast<uintptr_t>(setup) - reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)))) {
        Log("[setup] no bike loaded yet for world %d: the game would ban this rider for Bike Setup "
            "without looking at the setup; let through", world);
        return 0;
    }
    return rc;
}

struct SetupSites {
    const char* build;
    const uint8_t* job;
};
constexpr SetupSites kSetupSites[] = {
    {"beta21g", setupguard::kSetupJob},
    {"beta21f", setupguard::kSetupJob21f},
};

const SetupSites* FindSetup(uintptr_t base) {
    using namespace setupguard;
    for (const auto& s : kSetupSites)
        if (CodeIs(base, Located(base, kRvaValidator), kValidator, kValidatorLen) &&
            CodeIs(base, Located(base, kRvaSetupJob), s.job, kSetupJobLen))
            return &s;
    return nullptr;
}

void InstallSetupGuard(uintptr_t base) {
    using namespace setupguard;
    const SetupSites* s = FindSetup(base);
    if (!s) {
        Log("[setup] not applied: the setup check is neither beta21g's nor beta21f's. Nothing patched.");
        return;
    }
    const uintptr_t validator = Located(base, kRvaValidator), job = Located(base, kRvaSetupJob);
    void* v = reinterpret_cast<void*>(base + validator);
    void* j = reinterpret_cast<void*>(base + job);
    if (MH_CreateHook(v, reinterpret_cast<void*>(&GuardValidate), reinterpret_cast<void**>(&g_validateOrig)) != MH_OK ||
        MH_CreateHook(j, reinterpret_cast<void*>(&GuardSetupJob), reinterpret_cast<void**>(&g_setupJobOrig)) != MH_OK ||
        MH_EnableHook(v) != MH_OK || MH_EnableHook(j) != MH_OK) {
        MH_DisableHook(v);
        MH_DisableHook(j);
        Log("[setup] not applied: could not hook +0x%llX / +0x%llX", (unsigned long long)validator,
            (unsigned long long)job);
        return;
    }
    Log("[setup] on (%s): a setup the game rejects is re-checked field by field; only a tyre size checked "
        "against an empty size list on this server is let through (hooks at +0x%llX, +0x%llX)",
        s->build, (unsigned long long)validator, (unsigned long long)job);
}

bool Hook(uintptr_t at, void* detour, void** orig) {
    void* target = reinterpret_cast<void*>(at);
    if (MH_CreateHook(target, detour, orig) != MH_OK) return false;
    if (MH_EnableHook(target) == MH_OK) return true;
    MH_RemoveHook(target);
    return false;
}

// ---- rejoin: a rider who leaves is removed from every screen (serverrejoin.h) ------------
struct RejoinSites {
    const char* build;
    const uint8_t *leftBytes, *removeBytes, *walkBytes;
};
constexpr RejoinSites kRejoinSites[] = {
    {"beta21g", serverrejoin::kLeft, serverrejoin::kRemove, serverrejoin::kRemoveWalk},
    {"beta21f", serverrejoin::kLeft21f, serverrejoin::kRemove21f, serverrejoin::kRemoveWalk21f},
};

const RejoinSites* FindRejoin(uintptr_t base) {
    using namespace serverrejoin;
    const uintptr_t left = Located(base, kRvaClientLeft), remove = Located(base, kRvaEntityRemove),
                    walk = Located(base, kRvaRemoveWalk);
    for (const auto& s : kRejoinSites)
        if (CodeIs(base, left, s.leftBytes, kLeftLen) && CodeIs(base, remove, s.removeBytes, kRemoveLen) &&
            CodeIs(base, walk, s.walkBytes, kRemoveWalkLen) && DecodeTable(s.walkBytes, walk) == kRvaEntities)
            return &s;
    return nullptr;
}

using ClientLeftFn   = int (*)(void* client, int reason, int a, int b);
using EntityRemoveFn = int (*)(int id);
ClientLeftFn   g_clientLeftOrig = nullptr;
EntityRemoveFn g_entityRemove   = nullptr;
uintptr_t      g_entities       = 0;   // VA of record 0's id
std::atomic<unsigned long long> g_rejoinRemoved{0};

int RejoinClientLeft(void* client, int reason, int a, int b) {
    const int rc = g_clientLeftOrig(client, reason, a, b);
    if (!client) return rc;
    const int32_t id = *reinterpret_cast<const int32_t*>(client);
    int32_t owned[serverrejoin::kEntities];
    const int n = serverrejoin::OwnedBy(id, [](int i, int32_t* flag, int32_t* eid, int32_t* owner) {
        const uint8_t* rec = reinterpret_cast<const uint8_t*>(g_entities + (size_t)i * serverrejoin::kEntityStride);
        *flag  = *reinterpret_cast<const int32_t*>(rec - 4);
        *eid   = *reinterpret_cast<const int32_t*>(rec + serverrejoin::kIdAt);
        *owner = *reinterpret_cast<const int32_t*>(rec + serverrejoin::kOwnerAt);
        return true;
    }, owned, serverrejoin::kEntities);
    int removed = 0;
    for (int i = 0; i < n; ++i)
        if (g_entityRemove(owned[i]) == 0) ++removed;
    if (removed) {
        const unsigned long long total = g_rejoinRemoved.fetch_add((unsigned)removed) + removed;
        if (ShouldLog(total))
            Log("[rejoin] client %d left (reason %d): removed %d rider entit%s from every screen (%llu so far)",
                id, reason, removed, removed == 1 ? "y" : "ies", total);
    }
    return rc;
}

void InstallRejoin(uintptr_t base) {
    const RejoinSites* s = FindRejoin(base);
    if (!s) {
        Log("[rejoin] not applied: the departure code is neither beta21g's nor beta21f's. Nothing patched.");
        return;
    }
    const uintptr_t left = Located(base, serverrejoin::kRvaClientLeft);
    g_entities = base + serverrejoin::kRvaEntities;
    g_entityRemove = reinterpret_cast<EntityRemoveFn>(base + Located(base, serverrejoin::kRvaEntityRemove));
    if (!Hook(base + left, reinterpret_cast<void*>(&RejoinClientLeft), reinterpret_cast<void**>(&g_clientLeftOrig))) {
        Log("[rejoin] not applied: could not hook +0x%llX", (unsigned long long)left);
        return;
    }
    Log("[rejoin] on (%s): a rider who leaves is removed from every client's track, not just the rider "
        "list (hook at +0x%llX)", s->build, (unsigned long long)left);
}

// ---- rider info: the host-side crash at +0x7A860 (sessionguards.h, riderinfo) -------------
struct RiderInfoSites {
    const char* build;
    const uint8_t *fnBytes, *caseBytes;
};
constexpr RiderInfoSites kRiderInfoSites[] = {
    {"beta21g", sessionguards::riderinfo::kFn, sessionguards::riderinfo::kCase},
    {"beta21f", sessionguards::riderinfo::kFn21f, sessionguards::riderinfo::kCase21f},
};

const RiderInfoSites* FindRiderInfo(uintptr_t base) {
    using namespace sessionguards::riderinfo;
    const uintptr_t fn = Located(base, kRvaFn), jobCase = Located(base, kRvaCase), caller = Located(base, kRvaCaller);
    // The dispatcher's table must send job 0x27A to the case we check.
    uint8_t entry[4];
    if (!ReadCode(base, kRvaJumpTable + 4 * kJob, entry, sizeof(entry)) ||
        (uint32_t)sessionguards::Disp32(entry) != (uint32_t)jobCase)
        return nullptr;
    for (const auto& s : kRiderInfoSites)
        if (CodeIs(base, fn, s.fnBytes, kFnLen) && CodeIs(base, jobCase, s.caseBytes, kCaseLen) &&
            CodeIs(base, caller, kCaller, kCallerLen))
            return &s;
    return nullptr;
}

using RiderInfoFn = int (*)(int id, void* out);
RiderInfoFn g_riderInfoOrig = nullptr;
std::atomic<unsigned long long> g_riderInfoCleared{0};

int GuardRiderInfo(int id, void* out) {
    const int rc = g_riderInfoOrig(id, out);
    if (!sessionguards::riderinfo::ShouldClear(rc, out)) return rc;
    memset(out, 0, sessionguards::riderinfo::kOutBytes);
    const unsigned long long n = g_riderInfoCleared.fetch_add(1) + 1;
    if (ShouldLog(n))
        Log("[guard] rider %d asked about is not in the list; answered empty instead of the crash at "
            "mxbikes.exe+0x7A860 (%llu so far)", id, n);
    return rc;
}

void InstallRiderInfo(uintptr_t base) {
    const RiderInfoSites* s = FindRiderInfo(base);
    if (!s) {
        Log("[guard] rider-info guard not applied: the bytes are neither beta21g's nor beta21f's. Nothing patched.");
        return;
    }
    const uintptr_t fn = Located(base, sessionguards::riderinfo::kRvaFn);
    if (!Hook(base + fn, reinterpret_cast<void*>(&GuardRiderInfo), reinterpret_cast<void**>(&g_riderInfoOrig))) {
        Log("[guard] rider-info guard not applied: could not hook +0x%llX", (unsigned long long)fn);
        return;
    }
    Log("[guard] on (%s): details asked for a rider who is not in the list come back empty (the crash at "
        "+0x%llX)", s->build, (unsigned long long)sessionguards::riderinfo::kRvaFault);
}

// ---- fair send: keeping a starved rider in the packet (fairsend.h) -----------------------
// The three sites move together: beta21f has them 0x40 below beta21g. The shift is where this
// build has the writer, found by its pattern.
uintptr_t FairSendShift(uintptr_t base) {
    return fairsend::kRvaWriterInit - Located(base, fairsend::kRvaWriterInit);
}

bool FairSendAt(uintptr_t base, uintptr_t shift) {
    using namespace fairsend;
    uint8_t lea[7];
    return CodeIs(base, kRvaWriterInit - shift, kWriterInit, kWriterInitLen) &&
           CodeIs(base, kRvaBuilderCallRet - shift - kCallSiteLen, kCallSite, kCallSiteLen) &&
           ReadCode(base, kRvaCandidatesLea - shift, lea, sizeof(lea)) && lea[0] == 0x48 && lea[1] == 0x8d &&
           (lea[2] & 0xC7) == 0x05 && LeaTarget(lea, kRvaCandidatesLea - shift) == kRvaCandidates;
}

using WriterInitFn = void* (*)(void*, void*, int);
WriterInitFn g_writerInitOrig = nullptr;
uintptr_t    g_builderRet = 0;
uintptr_t    g_candidates = 0;
std::atomic<bool> g_fairSaid{false};

void* FairWriterInit(void* w, void* buf, int cap) {
    if ((uintptr_t)_ReturnAddress() == g_builderRet) {
        auto* recs = reinterpret_cast<fairsend::Record*>(g_candidates);
        const int n = fairsend::CountFilled(recs, (int)fairsend::kMaxRecords);
        // Said once: this runs about thirty times a second per rider.
        if (fairsend::Promote(recs, n, fairsend::kPromoteAtTicks) && !g_fairSaid.exchange(true))
            Log("[fairsend] this server is starving riders on a full gate; keeping them drawn from here on");
    }
    return g_writerInitOrig(w, buf, cap);
}

void InstallFairSend(uintptr_t base) {
    using namespace fairsend;
    const uintptr_t shift = FairSendShift(base);
    if (!FairSendAt(base, shift)) {
        Log("[fairsend] not applied: the packet builder is neither beta21g's nor beta21f's. Nothing patched.");
        return;
    }
    g_builderRet = base + kRvaBuilderCallRet - shift;
    g_candidates = base + kRvaCandidates;
    if (!Hook(base + kRvaWriterInit - shift, reinterpret_cast<void*>(&FairWriterInit),
              reinterpret_cast<void**>(&g_writerInitOrig))) {
        Log("[fairsend] not applied: could not hook +0x%llX", (unsigned long long)(kRvaWriterInit - shift));
        return;
    }
    Log("[fairsend] on (%s): a rider silent for %d ticks goes to the front of the next packet (their game "
        "gives up at %d)", shift == 0 ? "beta21g" : shift == kBeta21fShift ? "beta21f" : "a build that moved it",
        kPromoteAtTicks, kCliffTicks);
}

DWORD WINAPI InstallThread(void*) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    hookutil::SetGameContext(base, &GAME_MXB);
    // The exe's code is not final while DllMain runs: wait for it (up to 60 s), since a pattern
    // looked for before then is not found for good. Its pages turn executable only after the code
    // is written, and MinHook refuses a page that is not (beta21g: read-write for a moment), so
    // wait for that too. Each fix then checks its own bytes and stays out on a build it does not
    // know. hookutil gets no log, so that is all setupfix.log says.
    const uintptr_t scanner = hookutil::WaitForScanner(60000);
    MEMORY_BASIC_INFORMATION page{};
    for (int i = 0; scanner && i < 600 && VirtualQuery(reinterpret_cast<void*>(scanner), &page, sizeof(page)) &&
                    !(page.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
         ++i)
        Sleep(100);
    if (!scanner ||
        !(FindSetup(base) || FindRejoin(base) || FindRiderInfo(base) || FairSendAt(base, FairSendShift(base)))) {
        Log("not applied: this mxbikes.exe is neither beta21g nor beta21f. Nothing patched.");
        return 0;
    }
    if (MH_Initialize() != MH_OK) { Log("not applied: MinHook init failed"); return 0; }
    InstallSetupGuard(base);
    InstallRejoin(base);
    InstallRiderInfo(base);
    InstallFairSend(base);
    return 0;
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
    g_self = h;
    DisableThreadLibraryCalls(h);
    if (!IsDedicated() || !IsMxBikes()) return TRUE;   // a normal game: forward only
    InitializeCriticalSection(&g_logLock);
    char dir[MAX_PATH] = {0};
    if (GetModuleFileNameA(h, dir, MAX_PATH)) {
        char* slash = strrchr(dir, '\\');
        if (slash) {
            slash[1] = 0;
            _snprintf_s(g_logPath, sizeof(g_logPath), _TRUNCATE, "%ssetupfix.log", dir);
            DeleteFileA(g_logPath);
        }
    }
    Log("FrostServer setup fix %s (dinput8.dll) in a dedicated server", FROSTMOD_VERSION);
    HANDLE t = CreateThread(nullptr, 0, InstallThread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
    else Log("[setup] not applied: could not start the install thread");
    return TRUE;
}
