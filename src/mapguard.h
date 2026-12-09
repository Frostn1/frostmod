// mapguard.h - the quad-batch renderer no longer writes through a bad vertex-buffer pointer.
//
// THE CRASH, as a player sees it. On a supercross track the game goes to desktop mid-session:
// an access violation WRITING at mxbikes.exe+0x24085C. Seen on one setup again and again
// (RTX 5080, driver 616.92, ReShade 6.8 as opengl32.dll with heavy GI shaders) and nowhere
// else so far.
//
// WHERE. The game's dynamic quad batcher keeps ten batches of up to 4000 quads (16000
// vertices). Each flush (0x2409D0) gets a pointer to that batch's vertex data through
// 0x22AC50, called at 0x240A9C, adds four fixed offsets to it - positions, texcoords,
// colours, normals - and starts writing. Nothing checks the pointer. The writes end in
// 0x22ACC0, called at 0x240D1E; the draw follows at 0x238340. The faulting store at
// 0x24085C (in the batch walker 0x240790) is `mov [r10-0x30], eax` with
// r10 = batch->positions + 12 * batch->vertexCount + 0x30, i.e. the map result itself on
// the first quad.
//
// 0x22AC50 has three paths, picked by two globals and the record's GL name:
//   gl-map    kRvaGlOk && name && kRvaUseMap: orphan with glBufferData(NULL) and return
//             glMapBuffer(GL_ARRAY_BUFFER, GL_WRITE_ONLY). 0x22ACC0 does glUnmapBuffer.
//   ram       kRvaGlOk && name && !kRvaUseMap: return the record's own RAM shadow
//             ([rec+0x10]). 0x22ACC0 binds and uploads that RAM with glBufferSubData.
//   no-buffer !kRvaGlOk || !name: return NULL. 0x22ACC0 returns 1 and touches nothing.
//
// WHAT THE DUMPS SAY. The four earlier dumps and the three 0.49.17 dumps of 2026-10-27 all
// fault on the first store of a batch (vertexCount 0, worked out from r10/r11/rdx/rcx), at
// the map result itself: 0x14304790, 0x83E64820, 0x6B8E5830, 0xEF3DEFA0, then 0xA23FE7C0,
// 0x9FA80220, 0x9C330080. All non-NULL, below 4 GB, 16-byte aligned - a stale or truncated
// pointer. On 0.49.17 the guard was installed and still did not stand in, so the game was
// NOT on the gl-map path: it was on the ram path, and the RAM shadow pointer is what went
// bad. The log only ever showed "NULL" because one rate limit covered every kind of fire,
// and the NULLs (up to 196k a run) used up the lines before the junk pointer came along.
// Those NULL fires never crashed: a batch with nothing in it writes nothing (the walker and
// the item loop both exit before the first store), so every NULL seen must have been an empty
// batch - inferred, since a full one would fault near address 0 and none ever has.
//
// WHAT THIS DOES. Two call instructions are repointed, nothing else: the map call at
// 0x240A9C and the unmap call at 0x240D1E, each to a 12-byte stub that jumps into FrostMod.
// The map side calls the game's own 0x22AC50 and looks at the result. A pointer that is
// committed and writable for the whole buffer is returned untouched - the normal path writes
// one byte per page under SEH (guards.cpp MgPagesWritable); VirtualQuery only describes a
// failure. A NULL, an unmapped or a read-only pointer is replaced by a scratch
// buffer FrostMod owns, of the size the game asked for, on every path. What the matching
// unmap does with it depends on the path (UnmapFor below):
//   gl-map    close the GL mapping if GL still has one, then glBufferSubData our copy.
//   ram       glBufferSubData our copy (instead of the game's bad RAM pointer).
//   no-buffer call the game's own unmap, which does nothing here; the writes just land in
//             our scratch instead of near address 0.
// The game's unmap is skipped on the first two. Either way the batch is drawn, from our
// copy, instead of the game crashing. Logging is rate-limited per (path, verdict), so a new
// kind of fire is always logged even after a flood of another kind.
//
// Every other caller of 0x22AC50 / 0x22ACC0 (there are a dozen) is left alone, and
// glMapBuffer itself is not hooked.
//
// WHAT IT DOES NOT FIX. A junk pointer that happens to land in committed, writable memory
// passes the check, and the game then writes 576000 bytes over whatever lives there. That
// cannot be told apart from a good pointer without trusting the thing that failed. Why the
// RAM shadow goes bad is upstream and still open.
//
// No Win32 here, so tests/mapguard_test.cpp runs anywhere.
#pragma once
#include <cstddef>
#include <cstdint>

namespace mapguard {

// ---- RVAs in mxbikes.exe (image base 0x140000000) -------------------------------------
constexpr uintptr_t kRvaMapCall    = 0x240D1C;   // call 0x22AC50 in the quad-batch flush
constexpr uintptr_t kRvaUnmapCall  = 0x240F9E;   // call 0x22ACC0 in the same function
constexpr uintptr_t kRvaMapFn      = 0x22AED0;   // void* map(vb): orphan + glMapBuffer
constexpr uintptr_t kRvaUnmapFn    = 0x22AF40;   // int unmap(vb, first, count)
constexpr uintptr_t kRvaBindFn     = 0x229640;   // bind(vb): glBindBuffer through the game's cache
constexpr uintptr_t kRvaGlOk       = 0x58482C;   // int: vertex buffers usable at all
constexpr uintptr_t kRvaUseMap     = 0x57CC04;   // int: fill by glMapBuffer (else SubData from RAM)
constexpr uintptr_t kRvaGlBufferSubData = 0x398F30;  // the game's resolved GL entry points
constexpr uintptr_t kRvaGlMapBuffer     = 0x398F38;
constexpr uintptr_t kRvaGlUnmapBuffer   = 0x398F40;

// The vertex-buffer record 0x22AC50 takes (rcx = batch + 0xA8).
constexpr size_t kVbCount  = 0x00;   // int, vertices the buffer holds
constexpr size_t kVbStride = 0x04;   // int, bytes per vertex over all four arrays
constexpr size_t kVbRam    = 0x10;   // void*, the RAM shadow the ram path hands out
constexpr size_t kVbGlName = 0x18;   // int, GL buffer name; 0 = no buffer

constexpr uint32_t kGlArrayBuffer = 0x8892;   // GL_ARRAY_BUFFER
constexpr uint32_t kGlBufferMapped = 0x88BC;  // GL_BUFFER_MAPPED

// ---- the bytes we require before writing anything ------------------------------------
// The call sites, with the instructions that set up their argument, so a build that moved
// either call refuses rather than gets a rel32 written into the middle of something else.
constexpr uintptr_t kRvaMapWin   = 0x240D09;   // lea r13,[tbl]; mov rcx,[r13+rdi*8]; add rcx,0xA8; call
constexpr size_t    kMapWinLen   = 24;
constexpr uint8_t   kMapWin[kMapWinLen] = {
    0x4c, 0x8d, 0x2d, 0x90, 0x08, 0x34, 0x00, 0x49, 0x8b, 0x4c, 0xfd, 0x00,
    0x48, 0x81, 0xc1, 0xa8, 0x00, 0x00, 0x00, 0xe8, 0xaf, 0xa1, 0xfe, 0xff,
};
constexpr uintptr_t kRvaUnmapWin = 0x240F8C;   // mov rax,[r13+rdi*8]; xor edx,edx; mov r8d,[rax+0x78]; lea rcx,[rax+0xA8]; call
constexpr size_t    kUnmapWinLen = 23;
constexpr uint8_t   kUnmapWin[kUnmapWinLen] = {
    0x49, 0x8b, 0x44, 0xfd, 0x00, 0x33, 0xd2, 0x44, 0x8b, 0x40, 0x78, 0x48,
    0x8d, 0x88, 0xa8, 0x00, 0x00, 0x00, 0xe8, 0x9d, 0x9f, 0xfe, 0xff,
};
// And the two functions themselves, since the thunks lean on what they do: which flags pick
// the glMapBuffer path, where the size comes from, and which GL pointers they call.
constexpr size_t  kMapFnLen = 106;   // 0x22AC50 .. 0x22ACBA (through the RAM path's ret)
constexpr uint8_t kMapFnBytes[kMapFnLen] = {
    0x48, 0x83, 0xec, 0x28, 0x83, 0x3d, 0x51, 0x99, 0x35, 0x00, 0x00, 0x75, 0x07, 0x33, 0xc0, 0x48,
    0x83, 0xc4, 0x28, 0xc3, 0x83, 0x79, 0x18, 0x00, 0x74, 0xf3, 0x83, 0x3d, 0x13, 0x1d, 0x35, 0x00,
    0x00, 0x74, 0x3e, 0x48, 0x89, 0x5c, 0x24, 0x20, 0x8b, 0x59, 0x04, 0x0f, 0xaf, 0x19, 0xe8, 0x3d,
    0xe7, 0xff, 0xff, 0x41, 0xb9, 0xe0, 0x88, 0x00, 0x00, 0x41, 0x8d, 0x49, 0xb2, 0x48, 0x63, 0xd3,
    0x45, 0x33, 0xc0, 0xff, 0x15, 0x0f, 0xe0, 0x16, 0x00, 0xba, 0xb9, 0x88, 0x00, 0x00, 0x8d, 0x4a,
    0xd9, 0x48, 0x8b, 0x5c, 0x24, 0x20, 0x48, 0x83, 0xc4, 0x28, 0x48, 0xff, 0x25, 0x07, 0xe0, 0x16,
    0x00, 0x48, 0x8b, 0x41, 0x10, 0x48, 0x83, 0xc4, 0x28, 0xc3,
};
constexpr size_t  kUnmapFnLen = 110; // 0x22ACC0 .. 0x22AD2E (through the RAM path's SubData)
constexpr uint8_t kUnmapFnBytes[kUnmapFnLen] = {
    0x40, 0x53, 0x56, 0x57, 0x48, 0x83, 0xec, 0x30, 0x83, 0x3d, 0xdd, 0x98, 0x35, 0x00, 0x00, 0x41,
    0x8b, 0xf0, 0x8b, 0xda, 0x48, 0x8b, 0xf9, 0x75, 0x0d, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x48, 0x83,
    0xc4, 0x30, 0x5f, 0x5e, 0x5b, 0xc3, 0x83, 0x79, 0x18, 0x00, 0x74, 0xed, 0x83, 0x3d, 0x91, 0x1c,
    0x35, 0x00, 0x00, 0x74, 0x15, 0xb9, 0x92, 0x88, 0x00, 0x00, 0xff, 0x15, 0xC0, 0xdf, 0x16, 0x00,
    0x33, 0xc0, 0x48, 0x83, 0xc4, 0x30, 0x5f, 0x5e, 0x5b, 0xc3, 0x44, 0x3b, 0x01, 0x75, 0x29, 0x8b,
    0x59, 0x04, 0x0f, 0xaf, 0xde, 0xe8, 0xa6, 0xe6, 0xff, 0xff, 0x4c, 0x8b, 0x4f, 0x10, 0x4c, 0x63,
    0xc3, 0x33, 0xd2, 0xb9, 0x92, 0x88, 0x00, 0x00, 0xff, 0x15, 0x82, 0xdf, 0x16, 0x00,
};

// Where in those windows the patched call sits (the E8), and the call length.
constexpr size_t kCallLen = 5;
constexpr size_t kMapCallInWin   = kRvaMapCall - kRvaMapWin;      // 19
constexpr size_t kUnmapCallInWin = kRvaUnmapCall - kRvaUnmapWin;  // 18

inline bool Matches(const uint8_t* p, const uint8_t* want, size_t n) {
    if (!p) return false;
    for (size_t i = 0; i < n; ++i)
        if (p[i] != want[i]) return false;
    return true;
}

/// Where the `call rel32` at `siteVa` goes, decoded from its own bytes; 0 if it is not one.
inline uintptr_t CallTarget(uintptr_t siteVa, const uint8_t* site) {
    if (!site || site[0] != 0xE8) return 0;
    int32_t d = 0;
    for (int i = 0; i < 4; ++i) d |= (int32_t)((uint32_t)site[1 + i] << (8 * i));
    return (uintptr_t)((int64_t)(siteVa + kCallLen) + d);
}

/// The five bytes of `call rel32` from `siteVa` to `targetVa`. False when out of reach.
inline bool BuildCall(uintptr_t siteVa, uintptr_t targetVa, uint8_t out[kCallLen]) {
    if (!out || !siteVa || !targetVa) return false;
    const int64_t d = (int64_t)targetVa - (int64_t)(siteVa + kCallLen);
    if (d < INT32_MIN || d > INT32_MAX) return false;
    out[0] = 0xE8;
    for (int i = 0; i < 4; ++i) out[1 + i] = (uint8_t)((uint32_t)(int32_t)d >> (8 * i));
    return true;
}

/// The stub a patched call lands on: `mov rax, fn; jmp rax`. The game's call pushed its own
/// return address, so `fn` is entered exactly as 0x22AC50 / 0x22ACC0 would have been and
/// returns straight to the game. rax is volatile and carries the return value anyway.
constexpr size_t kStubLen = 12;
inline size_t BuildStub(uint8_t* s, uint64_t fn) {
    size_t o = 0;
    s[o++] = 0x48; s[o++] = 0xB8;
    for (int i = 0; i < 8; ++i) s[o++] = (uint8_t)(fn >> (8 * i));
    s[o++] = 0xFF; s[o++] = 0xE0;
    return o;
}

/// Bytes the buffer holds, as 0x22AC50 computes it (count * stride), or 0 when the record
/// does not describe a buffer we would copy. The quad batch is 16000 * 36 = 576000; the cap
/// is far above that and far below anything a junk record could ask us to allocate.
constexpr size_t kMaxBytes = 64u << 20;
inline size_t BufferBytes(int32_t count, int32_t stride) {
    if (count <= 0 || stride <= 0) return 0;
    const uint64_t n = (uint64_t)(uint32_t)count * (uint64_t)(uint32_t)stride;
    return n > kMaxBytes ? 0 : (size_t)n;
}

// ---- is this pointer something the game can write `size` bytes to? ------------------
// What VirtualQuery says about one region. Kept as plain numbers so the rule is testable.
struct Region {
    uintptr_t base;
    uint64_t  size;
    uint32_t  state;     // MEM_COMMIT = 0x1000
    uint32_t  protect;   // PAGE_*
};
constexpr uint32_t kMemCommit = 0x1000;
constexpr uint32_t kPageGuard = 0x100;

// The low byte is the access; PAGE_NOCACHE / PAGE_WRITECOMBINE above it are fine (driver
// mappings are often write-combined). PAGE_GUARD is not: the first touch faults.
inline bool ProtectWritable(uint32_t protect) {
    if (protect & kPageGuard) return false;
    switch (protect & 0xFF) {
    case 0x04:   // PAGE_READWRITE
    case 0x08:   // PAGE_WRITECOPY
    case 0x40:   // PAGE_EXECUTE_READWRITE
    case 0x80:   // PAGE_EXECUTE_WRITECOPY
        return true;
    default:
        return false;
    }
}

enum class Verdict : int { Ok = 0, Null, NotCommitted, NotWritable, Forced };

inline const char* VerdictName(Verdict v) {
    switch (v) {
    case Verdict::Ok:           return "ok";
    case Verdict::Null:         return "NULL";
    case Verdict::NotCommitted: return "not committed memory";
    case Verdict::NotWritable:  return "not writable";
    case Verdict::Forced:       return "forced by mapguardtest";
    default:                    return "?";
    }
}

/// Walk the regions covering [p, p + size). `query(addr, Region*)` is VirtualQuery in the
/// game and a table in the test; false from it means "nothing there". Bounded: a buffer of
/// kMaxBytes spans a handful of regions, never 64. `bad` (may be null) gets the region that
/// failed, for the log.
template <class Query>
inline Verdict Classify(uintptr_t p, size_t size, Query query, Region* bad = nullptr) {
    if (!p) return Verdict::Null;
    if (size == 0) return Verdict::Ok;
    const uintptr_t end = p + size;
    if (end < p) return Verdict::NotCommitted;     // wraps the address space
    uintptr_t a = p;
    for (int i = 0; i < 64 && a < end; ++i) {
        Region r{};
        if (!query(a, &r) || r.size == 0 || a < r.base || a >= r.base + r.size) {
            if (bad) *bad = r;
            return Verdict::NotCommitted;
        }
        if (r.state != kMemCommit) { if (bad) *bad = r; return Verdict::NotCommitted; }
        if (!ProtectWritable(r.protect)) { if (bad) *bad = r; return Verdict::NotWritable; }
        a = (uintptr_t)(r.base + r.size);
    }
    return a >= end ? Verdict::Ok : Verdict::NotCommitted;
}

/// ---- which of 0x22AC50's three paths the game is on ----------------------------------
enum class Path : int { GlMap = 0, Ram, NoBuffer };
constexpr int kPaths = 3;
constexpr int kVerdicts = 5;

/// The branch 0x22AC50 / 0x22ACC0 take, from the same three ints they test.
inline Path PathOf(int32_t glOk, int32_t useMap, int32_t glName) {
    if (glOk == 0 || glName == 0) return Path::NoBuffer;
    return useMap != 0 ? Path::GlMap : Path::Ram;
}

inline const char* PathName(Path p) {
    switch (p) {
    case Path::GlMap:    return "gl-map path";
    case Path::Ram:      return "ram path";
    case Path::NoBuffer: return "no-buffer path";
    default:             return "?";
    }
}

/// What MgUnmap does with a scratch it lent at the map.
///   Game            call the game's own 0x22ACC0 (no-buffer: it returns 1, touches no GL).
///   CloseThenUpload glUnmapBuffer if GL still has the buffer mapped, then glBufferSubData.
///   Upload          glBufferSubData our copy; the game's unmap would upload its bad pointer.
/// `atMap` is the path when the scratch was lent, `now` the path at the unmap; they only
/// differ if a flag flips mid-flush, and then the buffer may be mapped from the map side.
enum class UnmapAction : int { Game = 0, CloseThenUpload, Upload };
inline UnmapAction UnmapFor(Path atMap, Path now) {
    if (now == Path::NoBuffer) return UnmapAction::Game;
    if (now == Path::GlMap || atMap == Path::GlMap) return UnmapAction::CloseThenUpload;
    return UnmapAction::Upload;
}

/// The value 0x22ACC0 would have returned on the path we stood in for (0 = uploaded).
inline int UnmapResult(UnmapAction a, int gameResult) { return a == UnmapAction::Game ? gameResult : 0; }

/// Bytes MgUnmap uploads from a scratch of `lent` bytes when the flush says it wrote `count`
/// vertices. An empty batch wrote nothing, and the game's own unmap uploads count * stride =
/// 0 bytes for it, so neither do we; the NULL fires (up to 196k a run) are exactly those.
/// Anything else goes up whole: the four arrays sit at fixed offsets across all of it.
inline size_t UploadBytes(size_t lent, int count) { return count > 0 ? lent : 0; }

/// One rate-limit counter per (path, verdict): a flood of one kind must not hide another.
inline int KindIndex(Path p, Verdict v) {
    const int pi = (int)p, vi = (int)v;
    if (pi < 0 || pi >= kPaths || vi < 0 || vi >= kVerdicts) return 0;
    return pi * kVerdicts + vi;
}
constexpr int kKinds = kPaths * kVerdicts;

// mapguardtest=N: pretend every Nth map at this site failed, so the fallback can be driven
/// in game on a machine where nothing is wrong. `n` counts maps from 1.
inline bool ForceThis(uint64_t n, int every) { return every > 0 && n > 0 && n % (uint64_t)every == 0; }

/// Rate limit for the log: the first three in full, then on each power of two (4, 8, 16 ...),
/// so a guard firing every frame for an hour is ~25 lines, not 200000.
inline bool ShouldLog(uint64_t n) { return n > 0 && (n <= 3 || (n & (n - 1)) == 0); }

// Scratch buffers kept, one per vertex-buffer record. The quad batcher has ten.
constexpr int kMaxSlots = 16;

// ---- the second line: a store that faults anyway ------------------------------------
// v0.51.0 still crashed at +0x24085C (449 of its 1003 beta21e reports, 2026-11-12), every one
// after the map check above had passed the pointer, and every one in the tree walker
// 0x240790 (via 0x2409A9 / 0x240B23), never in the flat loop. So the pointer the map handed
// back was good when checked and bad by the first store, or the store is not where the check
// looked; the reports carry no registers to say which. Rather than guess, the walker's own
// stores are caught: a write fault on one of them moves the batch onto FrostMod's scratch
// and the same store runs again there.
//
// The walker's quad loop (0x240850 .. 0x24096D) keeps four write cursors, one per array:
//   r10 positions  (batch+0x80, map result + [batch+0xC8])
//   r11 texcoords  (batch+0x88, + [batch+0xD8])
//   rdx colours    (batch+0x90, + [batch+0xD0])
//   rcx normals    (batch+0x98, + [batch+0xF8])
// and rsi is the batch. Each recursion level reloads the cursors from the batch's four
// pointers, so rewriting those four and the live frame's four registers moves every write
// still to come. A cursor keeps its distance from its array's base, whichever adds of the
// quad have already run, so the move is a rebase: new = cursor - oldBase + newBase.
constexpr uintptr_t kRvaWalker     = 0x240A10;   // void walk(batch, node, frustum)
constexpr uintptr_t kRvaWalkLoLoop = 0x240AD0;   // first instruction of the quad loop
constexpr uintptr_t kRvaWalkHiLoop = 0x240BF0;   // `add [rsi+0x78], 4`, after the last store
constexpr uintptr_t kRvaWalkExit   = 0x240C33;   // xor eax,eax; restore rdi/rbx/rbp; pop rsi; ret
constexpr uintptr_t kRvaBatchTable = 0x5815A0;   // ten batch pointers (the flush's lea r13)
constexpr int       kBatches       = 10;
constexpr size_t    kBatchArrays   = 0x80;       // four pointers: pos, tex, col, nor
constexpr size_t    kBatchVb       = 0xA8;       // the vertex-buffer record 0x22AC50 takes
constexpr size_t    kBatchCount    = 0x78;       // vertices written this flush
constexpr size_t    kBatchTris     = 0xA0;       // triangles (2 per quad); 0 = no draw
constexpr size_t    kArrayOffs[4]  = {0xC8, 0xD8, 0xD0, 0xF8};   // dword offsets into the buffer

// 0x240850 .. 0x24085F: the loop head through the first store, and the epilogue we jump to.
constexpr size_t  kWalkHeadLen = 16;
constexpr uint8_t kWalkHead[kWalkHeadLen] = {
    0x41, 0x8b, 0x41, 0x04,               // mov eax, [r9+4]
    0x49, 0x83, 0xc2, 0x30,               // add r10, 0x30
    0x49, 0x83, 0xc3, 0x20,               // add r11, 0x20
    0x41, 0x89, 0x42, 0xd0,               // mov [r10-0x30], eax   <- +0x24085C
};
constexpr size_t  kWalkExitLen = 23;
constexpr uint8_t kWalkExit[kWalkExitLen] = {
    0x33, 0xc0, 0x48, 0x8b, 0x7c, 0x24, 0x30, 0x48, 0x8b, 0x5c, 0x24, 0x38,
    0x48, 0x8b, 0x6c, 0x24, 0x40, 0x48, 0x83, 0xc4, 0x20, 0x5e, 0xc3,
};

/// The fault is one of the walker's stores (rip as an RVA).
inline bool InWalkerStores(uintptr_t ripRva) {
    return ripRva >= kRvaWalkLoLoop && ripRva < kRvaWalkHiLoop;
}

/// Where a cursor goes when its array moves from `oldBase` to `newBase`.
inline uint64_t Rebase(uint64_t cursor, uint64_t oldBase, uint64_t newBase) {
    return cursor - oldBase + newBase;
}

/// Whether a scratch of `cap` bytes holds the buffer as the batch lays it out: every array
/// offset inside it. A record whose offsets point past its own size is not one we move.
inline bool OffsetsFit(const uint32_t offs[4], size_t cap) {
    if (cap == 0) return false;
    for (int k = 0; k < 4; ++k)
        if ((size_t)offs[k] >= cap) return false;
    return true;
}

/// What the fault handler does.
///   Move  the batch is on the game's memory: move it onto our scratch and run the store again
///   Stop  it is already on our scratch (so the walk ran off the end of a whole buffer), or
///         it cannot be moved: leave this walker frame through its own epilogue; the frames
///         above fault in turn and leave the same way, and the draw takes only whole quads
///   Pass  not ours: the batch is not one of the ten, or the guard is not installed
enum class FaultAction : int { Pass = 0, Move, Stop };
inline FaultAction OnWalkerFault(bool knownBatch, bool onScratch, bool canMove) {
    if (!knownBatch) return FaultAction::Pass;
    if (onScratch || !canMove) return FaultAction::Stop;
    return FaultAction::Move;
}

/// After a Stop the batch may say it wrote more than the buffer holds. The draw is clamped to
/// the vertices that fit (whole quads) and two triangles per quad.
inline void ClampDraw(int32_t* count, int32_t* tris, int32_t capVerts) {
    if (capVerts < 0) capVerts = 0;
    capVerts -= capVerts % 4;
    if (*count > capVerts) *count = capVerts;
    if (*count < 0) *count = 0;
    if (*tris > *count / 2) *tris = *count / 2;
    if (*tris < 0) *tris = 0;
}

}  // namespace mapguard
