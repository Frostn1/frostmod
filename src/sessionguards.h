// sessionguards.h - four crashes at the end of a session, and one at random, each turned into
// the path the game already has for "nothing here".
//
// All four are on thomas4f's mxbmrp3 known-crash list for beta21e (build 0x6A21833D). Each
// section below says where the fault is, why it happens as far as the code shows, and what the
// guard does instead. Every guard checks its exact bytes before it writes, stays off on a
// mismatch, logs once when it arms, and has its own key in frostmod_radar.cfg.
//
//   +0x45B0    bike list read with an index that is not a bike      bikelistguard=0 turns it off
//   +0x3B940   wake effect update after the track freed its list    wakeguard=0
//   +0x1FED9E  list box line naming an item it does not have        listboxguard=0
//   +0x2A42F0  stack pointer passed through 32 bits (job 863)       ptr64fix=0
//   +0x7A860   host copies a rider's lists that were never filled    riderinfoguard=0
//   +0x255F1F  mipmap level built from a NULL allocation             mipmapguard=0
//   +0x715F3   event settings read with no event set                 eventcfgguard=0
//   +0x157080  pkz lookup of a path longer than its stack buffers    pathguard=0
//
// No Win32 here, so tests/sessionguards_test.cpp runs anywhere.
#pragma once
#include <cstddef>
#include <cstdint>

namespace sessionguards {

inline bool Matches(const uint8_t* p, const uint8_t* want, size_t n) {
    if (!p || !want) return false;
    for (size_t i = 0; i < n; ++i)
        if (p[i] != want[i]) return false;
    return true;
}

inline int32_t Disp32(const uint8_t* p) {
    int32_t d = 0;
    for (int i = 0; i < 4; ++i) d |= (int32_t)((uint32_t)p[i] << (8 * i));
    return d;
}

/// The RVA a rip-relative operand names: instruction at `rva`, `len` bytes, disp32 at `at`.
inline uintptr_t RipTarget(const uint8_t* insn, uintptr_t rva, size_t at, size_t len) {
    return (uintptr_t)((int64_t)(rva + len) + Disp32(insn + at));
}

/// Rate limit for the log: the first three in full, then on each power of two.
inline bool ShouldLog(uint64_t n) { return n > 0 && (n <= 3 || (n & (n - 1)) == 0); }

// =====================================================================================
// +0x45B0  -  BIKE LIST INDEX
//
// 0x4580 is `int f(int bike, int* cat)`: does bike `bike` share a name with category `*cat`?
// The bike list (bikes\*.ini, loaded at 0x2884) is an array of 0x4334-byte records at
// [0x140F4EDE8], count at [0x140F48218]; each record keeps a count at +0x20 and 32-byte names
// from +0x24. The function reads the record's count first:
//   0x45A1  movsxd rbp, ecx
//   0x45A9  imul   rbp, rbp, 0x4334
//   0x45B0  cmp    [r9 + rbp + 0x20], esi        ; <- the fault
//   0x45B5  jle    0x462E                        ; no names: return 1
// It never checks `bike`. The callers (0x43E0, 0x4730, 0x8EF3E; reached from the menu code that
// user32 and dinput8 call into) pass whatever bike index their screen holds. thomas4f's dump has
// rbp = 0xFFFFE3B7BCF4AA80, which is exactly -1807526624 * 0x4334: the index itself was garbage,
// read after three Race Deinits while the rider sat in the menus. Where that index went stale is
// upstream in a screen we have not traced.
//
// The guard: a detour on 0x4580 that returns 1 - what the function returns for a bike with no
// names - when the bike index is outside [0, count), the list is not allocated, or the category
// index is outside its own list. A real bike goes straight to the game's code.
// =====================================================================================
namespace bikelist {

constexpr uintptr_t kRvaFn    = 0x4580;
constexpr uintptr_t kRvaFault = 0x45B0;
constexpr size_t    kRecBytes = 0x4334;   // one bike
constexpr size_t    kCatBytes = 0x234;    // one category
constexpr int       kEmpty    = 1;        // 0x462E: mov eax, 1 - "no names in common"

// 0x4580 .. 0x45BE: the prologue MinHook moves, the two table loads, the record read that
// faults and its jle to `return 1`, and the category table load.
constexpr size_t  kFnLen = 0x3E;
constexpr uint8_t kFn[kFnLen] = {
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18,
    0x48, 0x89, 0x7c, 0x24, 0x20, 0x41, 0x54, 0x48, 0x83, 0xec, 0x20,
    0x4c, 0x8b, 0x0d, 0x47, 0xa8, 0xf4, 0x00,          // 0x459A mov r9, [bike list]
    0x48, 0x63, 0xe9,                                  // 0x45A1 movsxd rbp, ecx
    0x33, 0xf6,                                        //        xor esi, esi
    0x48, 0x8b, 0xfa,                                  //        mov rdi, rdx (cat*)
    0x48, 0x69, 0xed, 0x34, 0x43, 0x00, 0x00,          // 0x45A9 imul rbp, rbp, 0x4334
    0x41, 0x39, 0x74, 0x29, 0x20,                      // 0x45B0 cmp [r9+rbp+0x20], esi
    0x7e, 0x77,                                        // 0x45B5 jle 0x462E (return 1)
    0x4c, 0x8b, 0x05, 0x7a, 0x95, 0xf3, 0x00,          // 0x45B7 mov r8, [category list]
};
constexpr size_t kBikeTableAt = 0x1A, kCatTableAt = 0x37, kLoadLen = 7, kLoadDisp = 3;
constexpr size_t kFaultInFn = kRvaFault - kRvaFn;      // 0x30

// Where the counts live, proved by an instruction that reads the count next to one that reads
// the same table (the loader's lookup loop, and 0x43E0's category loop).
constexpr uintptr_t kRvaBikeCount = 0x2D51;   // mov eax, [bike count]
constexpr uint8_t   kBikeCount[6] = {0x8b, 0x05, 0xc1, 0x54, 0xf4, 0x00};
constexpr uintptr_t kRvaBikeTable = 0x2D72;   // add rcx, [bike list]
constexpr uint8_t   kBikeTable[7] = {0x48, 0x03, 0x0d, 0x6f, 0xc0, 0xf4, 0x00};
constexpr uintptr_t kRvaCatCount  = 0x44E1;   // cmp [category count], ebx
constexpr uint8_t   kCatCount[6]  = {0x39, 0x1d, 0xb1, 0x97, 0xf3, 0x00};
constexpr uintptr_t kRvaCatTable  = 0x44FF;   // add rcx, [category list]
constexpr uint8_t   kCatTable[7]  = {0x48, 0x03, 0x0d, 0x32, 0x96, 0xf3, 0x00};

// The data RVAs those decode to in beta21e (the install decodes; the test checks these).
constexpr uintptr_t kRvaBikeListPtr  = 0xF4EDE8;
constexpr uintptr_t kRvaBikeCountVar = 0xF48218;
constexpr uintptr_t kRvaCatListPtr   = 0xF3DB38;
constexpr uintptr_t kRvaCatCountVar  = 0xF3DC98;

/// Whether the game's own code may run: both indices name an entry of an allocated list.
inline bool Admit(int32_t bike, int32_t bikeCount, bool bikeList,
                  const int32_t* cat, int32_t catCount, bool catList) {
    if (!bikeList || bike < 0 || bike >= bikeCount) return false;
    if (!cat || !catList || *cat < 0 || *cat >= catCount) return false;
    return true;
}

}  // namespace bikelist

// =====================================================================================
// +0x3B940  -  WAKE EFFECTS AFTER THE TRACK IS GONE
//
// The water wake effect (effects\wake.tga) keeps 400 slots of 0x58 bytes at [0x140E85CD8] and
// a 400-slot vertex buffer at [0x140E8E9B8], both allocated by 0x3B1C0 when a track loads.
// Each frame 0x5A3C0 calls 0x3B8E0(dt), which zeroes the live count at [0x140EBAA28] and walks
// the slots:
//   0x3B8E4  mov rcx, [wake list]
//   0x3B91D  add rcx, 0x4C
//   0x3B940  cmp [rcx - 0x4C], r11d              ; <- the fault: slot 0's "alive" flag
// The track teardown 0x4F7E0 (from 0x71F48, 0x88701, 0xBCCB5) frees both blocks and zeroes both
// pointers. A frame that runs after it finds the list NULL: thomas4f's dump has rcx = 0x4C and
// a zeroed register file, which is the NULL list plus the 0x4C the loop adds. The mswsock
// frames in that dump are what was left on the stack by the network teardown of the same race
// end; the faulting code is the effect update.
//
// The guard: a detour on 0x3B8E0 that, when either block is NULL, stores 0 in the live count
// (the first thing the function does) and returns 0 (what it returns) without walking the slots.
// The count matters: 0x5AA50 uploads that many vertices from the (now NULL) buffer.
// If the teardown runs on another thread and frees the list between the check and the walk,
// this does not catch it; the dump shows the pointer already NULL, which this does.
// =====================================================================================
namespace wake {

constexpr uintptr_t kRvaFn    = 0x3B7D0;
constexpr uintptr_t kRvaFault = 0x3B830;
constexpr int       kSlots    = 400;
constexpr size_t    kSlotBytes = 0x58;

// 0x3B8E0 .. 0x3B8F2: sub rsp; the two pointer loads the guard reads.
constexpr size_t  kHeadLen = 18;
constexpr uint8_t kHead[kHeadLen] = {
    0x48, 0x83, 0xec, 0x58,                            // sub rsp, 0x58
    0x48, 0x8b, 0x0d, 0xfd, 0xa4, 0xe4, 0x00,          // 0x3B8E4 mov rcx, [wake list]
    0x48, 0x8b, 0x15, 0xd6, 0x31, 0xe5, 0x00,          // 0x3B8EB mov rdx, [wake vertices]
};
constexpr size_t kListAt = 4, kVertsAt = 11;
// 0x3B924: mov [live count], r11d (r11d = 0), the store the guard repeats.
constexpr uintptr_t kRvaCountStore = 0x3B814;
constexpr uint8_t   kCountStore[7] = {0x44, 0x89, 0x1d, 0x0d, 0xf2, 0xe7, 0x00};
// 0x3B937 .. 0x3B94A: 400 slots, and the read that faults.
constexpr uintptr_t kRvaLoop = 0x3B827;
constexpr size_t    kLoopLen = 19;
constexpr uint8_t   kLoop[kLoopLen] = {
    0x41, 0xb9, 0x90, 0x01, 0x00, 0x00,                // mov r9d, 400
    0x0f, 0x1f, 0x00,                                  // nop
    0x44, 0x39, 0x59, 0xb4,                            // 0x3B940 cmp [rcx-0x4C], r11d
    0x0f, 0x84, 0xb2, 0x01, 0x00, 0x00,                // je 0x3BAFC (slot not alive)
};

constexpr uintptr_t kRvaListPtr  = 0xE85CD8;
constexpr uintptr_t kRvaVertsPtr = 0xE8E9B8;
constexpr uintptr_t kRvaCountVar = 0xEBAA28;

/// Whether the game's update may walk the slots: both blocks are still allocated.
inline bool Admit(const void* list, const void* verts) { return list && verts; }

}  // namespace wake

// =====================================================================================
// +0x1FED9E  -  LIST BOX LINE NAMING AN ITEM IT DOES NOT HAVE
//
// The game's list box keeps, at [obj+0x88]:
//   +0x4C4  bytes of text used       +0x4E0  text buffer: per item, a dword length + the string
//   +0x4C8  item count               +0x4F0  int offs[item]  (where item i's text starts)
//   +0x4F8  line count               +0x500  int line[l]     (which item line l shows)
// Every writer keeps line[l] < item count and offs[i] < text used (add 0x1FD010, clear 0x1FD2B0,
// reset 0x1FD51E, filter 0x1FD690). The draw at 0x1FEC90 trusts both:
//   0x1FED8C  mov rax, [rbx+0x500]
//   0x1FED93  movsxd rdx, [rax+rbp]              ; item = line[l]
//   0x1FED97  mov rax, [rbx+0x4F0]
//   0x1FED9E  mov r8d, [rax+rdx*4]               ; <- the fault: offs[item]
// thomas4f's dump has item = 0x3AEC0280 (985 million) at the end of an online race, so line[]
// held something no writer puts there. One sample; what wrote it is not established. The add
// grows both arrays with realloc, so a list filled on one thread while another draws it would
// read a freed block - consistent with the dump, not proven by it.
//
// The guard: the 22 bytes at 0x1FED8C jump (MinHook, threads frozen while it writes) to a stub
// that does the same two reads with two checks - item < item count, offs[item] < text used -
// and continues at 0x1FEDA2 when both hold. Otherwise it counts the line and goes to 0x1FEE30,
// the game's own "this line is above the scroll position" path: that line is not drawn this
// frame and the loop moves on. The frame tick logs the count.
// =====================================================================================
namespace listbox {

constexpr uintptr_t kRvaDraw  = 0x1FEF10;
constexpr uintptr_t kRvaSite  = 0x1FF00C;   // hooked here
constexpr uintptr_t kRvaBack  = 0x1FF022;   // the instruction after the two reads
constexpr uintptr_t kRvaSkip  = 0x1FF0B0;   // inc edi: the next line, nothing drawn
constexpr uintptr_t kRvaFault = 0x1FF01E;

constexpr int32_t kTextUsed  = 0x4C4;
constexpr int32_t kItemCount = 0x4C8;
constexpr int32_t kOffs      = 0x4F0;
constexpr int32_t kLines     = 0x500;

// 0x1FED74 .. 0x1FEDA2: the loop head (rows left, scroll position) and the two reads.
constexpr uintptr_t kRvaWin = 0x1FEFF4;
constexpr size_t    kWinLen = 46;
constexpr uint8_t   kWin[kWinLen] = {
    0x3b, 0xb3, 0xd0, 0x03, 0x00, 0x00,                // cmp esi, [rbx+0x3D0] (rows)
    0x0f, 0x8d, 0xc2, 0x00, 0x00, 0x00,                // jge 0x1FEE42
    0x3b, 0xbb, 0xcc, 0x04, 0x00, 0x00,                // cmp edi, [rbx+0x4CC] (scroll)
    0x0f, 0x8c, 0xa4, 0x00, 0x00, 0x00,                // jl  0x1FEE30 (skip)
    0x48, 0x8b, 0x83, 0x00, 0x05, 0x00, 0x00,          // 0x1FED8C mov rax, [rbx+0x500]
    0x48, 0x63, 0x14, 0x28,                            //          movsxd rdx, [rax+rbp]
    0x48, 0x8b, 0x83, 0xf0, 0x04, 0x00, 0x00,          //          mov rax, [rbx+0x4F0]
    0x44, 0x8b, 0x04, 0x90,                            // 0x1FED9E mov r8d, [rax+rdx*4]
};
constexpr size_t kSiteInWin = kRvaSite - kRvaWin;      // 24
constexpr size_t kSkipJlAt  = 18;                       // the jl to kRvaSkip
// 0x1FEE2E .. 0x1FEE3C: the end of a drawn line (inc esi) and the skip target (inc edi ...).
constexpr uintptr_t kRvaTail = 0x1FF0AE;
constexpr uint8_t   kTail[14] = {0xff, 0xc6, 0xff, 0xc7, 0x48, 0x83, 0xc5, 0x04,
                                 0x3b, 0xbb, 0xf8, 0x04, 0x00, 0x00};
// 0x1FD100 .. 0x1FD121: the add, which proves the two bounds: offs[count] = used, and the
// arrays it writes.
constexpr uintptr_t kRvaAdd = 0x1FD380;
constexpr size_t    kAddLen = 33;
constexpr uint8_t   kAdd[kAddLen] = {
    0x48, 0x63, 0x93, 0xc8, 0x04, 0x00, 0x00,          // movsxd rdx, [rbx+0x4C8] (count)
    0x8b, 0x83, 0xc4, 0x04, 0x00, 0x00,                // mov eax, [rbx+0x4C4]    (used)
    0x48, 0x8b, 0x8b, 0xf0, 0x04, 0x00, 0x00,          // mov rcx, [rbx+0x4F0]
    0x48, 0x8b, 0x6c, 0x24, 0x38,
    0x48, 0x8b, 0x74, 0x24, 0x40,
    0x89, 0x04, 0x91,                                  // offs[count] = used
};

// The stub page: code, then what the frame tick reads.
constexpr size_t kCountOff = 0x68;   // uint32, lines skipped
constexpr size_t kItemOff  = 0x6C;   // uint32, the last bad item index
constexpr size_t kTextOff  = 0x70;   // uint32, its text offset (0 when the item was the bad part)
constexpr size_t kObjOff   = 0x78;   // uint64, the list box
constexpr size_t kPageBytes = 0x80;
constexpr size_t kStubLen  = 97;

// Offsets inside the stub, for the test.
constexpr size_t kJae1At = 20, kJae2At = 40, kBackJmpAt = 42, kBadAt = 56, kSkipJmpAt = 83;

/// The stub (runs at `stubVa`). Same reads as the game, two bounds checks, then back to
/// `backVa` or to `skipVa`. Clobbers rax, rdx, r8 and the flags, as the original does (r8 and
/// the flags are written by the game's next instructions before anything reads them).
inline size_t BuildStub(uint8_t* s, uintptr_t stubVa, uint64_t backVa, uint64_t skipVa) {
    size_t o = 0;
    auto b = [&](uint8_t x) { s[o++] = x; };
    auto d32 = [&](int32_t v) { for (int i = 0; i < 4; ++i) b((uint8_t)((uint32_t)v >> (8 * i))); };
    auto q64 = [&](uint64_t v) { for (int i = 0; i < 8; ++i) b((uint8_t)(v >> (8 * i))); };
    auto rip = [&](size_t end, size_t target) {   // disp32 for a field at `target` in the page
        d32((int32_t)((int64_t)(stubVa + target) - (int64_t)(stubVa + end)));
    };
    b(0x45); b(0x33); b(0xc0);                              // xor r8d, r8d (for the log)
    b(0x48); b(0x8b); b(0x83); d32(kLines);                 // mov rax, [rbx+0x500]
    b(0x48); b(0x63); b(0x14); b(0x28);                     // movsxd rdx, [rax+rbp]
    b(0x3b); b(0x93); d32(kItemCount);                      // cmp edx, [rbx+0x4C8]
    b(0x73); b((uint8_t)(kBadAt - (kJae1At + 2)));          // jae bad (negative is huge)
    b(0x48); b(0x8b); b(0x83); d32(kOffs);                  // mov rax, [rbx+0x4F0]
    b(0x44); b(0x8b); b(0x04); b(0x90);                     // mov r8d, [rax+rdx*4]
    b(0x44); b(0x3b); b(0x83); d32(kTextUsed);              // cmp r8d, [rbx+0x4C4]
    b(0x73); b((uint8_t)(kBadAt - (kJae2At + 2)));          // jae bad
    b(0xff); b(0x25); d32(0); q64(backVa);                  // jmp [rip] -> back
    // bad:
    b(0xf0); b(0xff); b(0x05); rip(o + 4, kCountOff);       // lock inc dword [count]
    b(0x89); b(0x15); rip(o + 4, kItemOff);                 // mov [item], edx
    b(0x44); b(0x89); b(0x05); rip(o + 4, kTextOff);        // mov [text], r8d
    b(0x48); b(0x89); b(0x1d); rip(o + 4, kObjOff);         // mov [obj], rbx
    b(0xff); b(0x25); d32(0); q64(skipVa);                  // jmp [rip] -> skip
    return o;
}

/// What the stub decides, in C: the text offset to draw, or -1 for "skip this line".
inline int64_t Decide(const int32_t* line, const int32_t* offs, int32_t l,
                      int32_t itemCount, int32_t textUsed) {
    const int32_t item = line[l];
    if ((uint32_t)item >= (uint32_t)itemCount) return -1;
    const int32_t off = offs[item];
    if ((uint32_t)off >= (uint32_t)textUsed) return -1;
    return off;
}

}  // namespace listbox

// =====================================================================================
// +0x2A42F0  -  A STACK POINTER PASSED THROUGH 32 BITS
//
// The game routes ~970 calls through one varargs dispatcher, 0x120CC0(job, ...). It spills rdx
// to its home slot, [rsp+0x2D8] once its frame is set up, and each job reads its arguments
// from there. Job 863 (0x35F) has one caller, 0x6C7BA, which passes `lea rdx, [rsp+0x20]` - a
// pointer to a { count, int[8] } on its stack - and the job hands it to 0x2A42F0, which reads
// it with `mov edx, [rcx]`. But the job loads it as an int:
//   0x127109  lea rax, [rsp+0x2D8]
//   0x127111  mov ecx, [rax]                     ; 8B 08 - its neighbours have 48 8B 08
//   0x127113  call 0x2A42F0
// When Windows puts the main thread's stack below 4 GB the top half is zero and nothing goes
// wrong. When it lands above (high-entropy ASLR, some launches), the read at +0x2A42F0 goes to
// the low half alone, unmapped memory. thomas4f's dump shows exactly that: rcx = 0x64BFD130,
// the real pointer 0x000000D364BFD130, rsp 0x000000D364BFCE38.
//
// The fix is the 64-bit load the job meant. 0x127109 jumps (MinHook, threads frozen) to a stub
// that does `mov rcx, [rsp+0x2D8]`, sets rax as the lea did, and goes on to the call. On a
// launch with the stack below 4 GB the value is bit-for-bit what the game passed before. A
// launch above 4 GB is counted (the pointer had a top half), and the frame tick logs it once.
// This is the only fix in this file that changes a value the game sees, and it changes it from
// a wrong pointer to the right one.
// =====================================================================================
namespace ptr64 {

constexpr uintptr_t kRvaSite   = 0x127109;   // hooked here
constexpr uintptr_t kRvaBack   = 0x127113;   // the call
constexpr uintptr_t kRvaCallee = 0x2A4570;
constexpr uintptr_t kRvaFault  = 0x2A4570;
constexpr uintptr_t kRvaCallee21e = 0x2A42F0;   // where kSite's call lands: kSite is beta21e's
constexpr int       kJob       = 863;
constexpr int32_t   kSlot      = 0x2D8;      // rdx's home, from the job's frame

// 0x127109 .. 0x127118: the job's whole body before its jmp to the dispatcher's exit.
constexpr size_t  kSiteLen = 15;
constexpr uint8_t kSite[kSiteLen] = {
    0x48, 0x8d, 0x84, 0x24, 0xd8, 0x02, 0x00, 0x00,    // lea rax, [rsp+0x2D8]
    0x8b, 0x08,                                        // mov ecx, [rax]   <- 32 bits
    0xe8, 0xd8, 0xd1, 0x17, 0x00,                      // call 0x2A42F0
};
constexpr size_t kCallInSite = 10;
// 0x2A42F0: it dereferences what it is given.
constexpr uint8_t kCallee[7] = {0x8b, 0x11, 0xb8, 0x08, 0x00, 0x00, 0x00};   // mov edx,[rcx]; mov eax,8
// 0x120CC0 .. 0x120CE5: the dispatcher's prologue. rdx goes to [entry rsp + 0x10]; 8 pushes and
// sub rsp, 0x288 later that is [rsp + 0x2D8].
constexpr uintptr_t kRvaDispatch = 0x120C40;
constexpr size_t    kDispatchLen = 37;
constexpr uint8_t   kDispatch[kDispatchLen] = {
    0x48, 0x8b, 0xc4,                                  // mov rax, rsp
    0x89, 0x48, 0x08,                                  // mov [rax+8], ecx
    0x48, 0x89, 0x50, 0x10,                            // mov [rax+0x10], rdx  (all 64 bits)
    0x4c, 0x89, 0x40, 0x18,
    0x4c, 0x89, 0x48, 0x20,
    0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,   // 8 pushes
    0x48, 0x81, 0xec, 0x88, 0x02, 0x00, 0x00,          // sub rsp, 0x288
};
// The jump table the dispatcher indexes (`mov eax, [r9 + rax*4 + 0x128048]`, r9 = image base).
constexpr uintptr_t kRvaJumpTable = 0x128048;

// beta21f fixed this in the game. The job is now 864 (a job was inserted below it) and it loads
// the whole pointer itself:
//   0x127099  lea rcx, [rsp+0x2D8]
//   0x1270A1  mov rcx, [rcx]                     ; 48 8B 09 - 64 bits
//   0x1270A4  call 0x2A4530
// When the table sends job 864 to exactly that, there is nothing to fix and nothing is patched.
// kRvaSite/kSite above stay the beta21e shape, so a build that still has the bug is recognised.
constexpr uintptr_t kRvaFixedSite = 0x127099;
constexpr int       kFixedJob     = 864;
constexpr size_t    kFixedLen     = 16;
constexpr uint8_t   kFixedSite[kFixedLen] = {
    0x48, 0x8d, 0x8c, 0x24, 0xd8, 0x02, 0x00, 0x00,    // lea rcx, [rsp+0x2D8]
    0x48, 0x8b, 0x09,                                  // mov rcx, [rcx]   <- 64 bits
    0xe8, 0xC7, 0xd4, 0x17, 0x00,                      // call 0x2A4530
};

// The stub page.
constexpr size_t kCountOff  = 0x40;   // uint32, calls whose pointer had a top half
constexpr size_t kLastOff   = 0x48;   // uint64, the last such pointer
constexpr size_t kPageBytes = 0x50;
constexpr size_t kStubLen   = 53;
constexpr size_t kJzAt = 15, kLeaAt = 31, kJmpAt = 39;

/// The stub (runs at `stubVa`): the 64-bit load, a count when the top half is set, the lea the
/// game did, then on to `backVa` (the call). Clobbers rax and the flags, which 0x2A42F0 sets
/// before it reads them.
inline size_t BuildStub(uint8_t* s, uintptr_t stubVa, uint64_t backVa) {
    size_t o = 0;
    auto b = [&](uint8_t x) { s[o++] = x; };
    auto d32 = [&](int32_t v) { for (int i = 0; i < 4; ++i) b((uint8_t)((uint32_t)v >> (8 * i))); };
    auto q64 = [&](uint64_t v) { for (int i = 0; i < 8; ++i) b((uint8_t)(v >> (8 * i))); };
    auto rip = [&](size_t end, size_t target) {
        d32((int32_t)((int64_t)(stubVa + target) - (int64_t)(stubVa + end)));
    };
    b(0x48); b(0x8b); b(0x8c); b(0x24); d32(kSlot);         // mov rcx, [rsp+0x2D8]
    b(0x48); b(0x89); b(0xc8);                              // mov rax, rcx
    b(0x48); b(0xc1); b(0xe8); b(0x20);                     // shr rax, 32
    b(0x74); b((uint8_t)(kLeaAt - (kJzAt + 2)));            // jz lea (below 4 GB)
    b(0xf0); b(0xff); b(0x05); rip(o + 4, kCountOff);       // lock inc dword [count]
    b(0x48); b(0x89); b(0x0d); rip(o + 4, kLastOff);        // mov [last], rcx
    b(0x48); b(0x8d); b(0x84); b(0x24); d32(kSlot);         // lea rax, [rsp+0x2D8]
    b(0xff); b(0x25); d32(0); q64(backVa);                  // jmp [rip] -> the call
    return o;
}

/// What the callee is handed: stock passes the low half, the fix the whole pointer.
inline uint64_t Passed(uint64_t slot, bool fixed) { return fixed ? slot : (uint64_t)(uint32_t)slot; }
/// Whether stock would have handed over a different (and unmapped) pointer.
inline bool StockWouldTruncate(uint64_t slot) { return (slot >> 32) != 0; }

}  // namespace ptr64


// =====================================================================================
// +0x7A860 / +0x7A8E0  -  THE HOST COPIES A RIDER'S LISTS THAT WERE NEVER FILLED
//
// The top host-side crash in the reports: 376 of 17,537 beta21e reports (2026-09-17 ..
// 2026-11-12), 204 riders, every one "in the menus" - the player is hosting from the game's
// own menu and someone is connecting. Both sites are the same byte copy, `movzx eax, [rcx]`
// reading past the top of the stack.
//
// 0x787C0 is the host's handler for a connecting client (reached from on_connection 0x299220
// via 0x299828). At 0x7A80B it asks job 0x279 (633) for a rider's details, into a 0x4E84-byte
// struct on its own stack at rsp+0x160:
//   0x7A806  mov ecx, 0x279 ; edx = id ; r8 = rsp+0x160
//   0x7A80B  call [dispatcher]          ; the return value is never looked at
//   0x7A811  mov eax, [rsp+0x305C]      ; list 1 count (struct +0x2EFC), room for 25
//   0x7A850  ... copy count strings of 0x64 bytes        <- +0x7A860 faults
//   0x7A88F  mov eax, [rsp+0x3A88]      ; list 2 count (struct +0x3928), room for 25
//   0x7A8D0  ... the same copy                           <- +0x7A8E0 faults
// Job 0x279 is 0x1B44C0: look the id up in the rider list; if it is not there, return 1 and
// write nothing. Only a found rider goes on to 0x19A7A0, which fills the whole struct and
// returns 0. So an id that is not (or no longer) in the list leaves both counts as whatever was
// on the stack, and the copy walks until it leaves the stack. The fault addresses fit: reads
// at 0xF08000, 0xFE4000 - page edges just above a thread stack.
//
// The guard: a detour on 0x1B44C0. A miss still returns 1, but the struct is zeroed first, so
// every list in it is empty, as for a rider with nothing selected. A hit is untouched.
// =====================================================================================
namespace riderinfo {

constexpr uintptr_t kRvaFn      = 0x1B4530;   // int job633(int id, void* out)
constexpr uintptr_t kRvaFill    = 0x19A850;   // the fill a found rider gets; returns 0
constexpr uintptr_t kRvaCase    = 0x12514A;   // the dispatcher's case for job 0x279
constexpr uintptr_t kRvaCaller  = 0x7A7BB;    // the call in the host's connection handler
constexpr uintptr_t kRvaFault   = 0x7A810;
constexpr uintptr_t kRvaFault2  = 0x7A890;
constexpr uintptr_t kRvaJumpTable = 0x128048; // the dispatcher's table (image-relative i32s)
constexpr int       kJob        = 0x27A;      // 0x279 in beta21e: beta21f inserted a job below it
constexpr size_t    kOutBytes   = 0x4E84;     // last store of 0x19A7A0 is [r8+0x4E80]
constexpr size_t    kList1Count = 0x2EFC, kList2Count = 0x3928;
constexpr int       kListRoom   = 25;
constexpr int       kMiss       = 1;

constexpr size_t  kFnLen = 0x39;
constexpr uint8_t kFn[kFnLen] = {
    0x40, 0x53, 0x48, 0x83, 0xec, 0x20,               // push rbx; sub rsp, 0x20
    0x48, 0x8b, 0xda, 0x8b, 0xd1,                     // rbx = out; edx = id
    0x48, 0x8b, 0x0d, 0x86, 0x56, 0x3c, 0x00,         // mov rcx, [rider list]
    0xe8, 0x89, 0x77, 0xfa, 0xff,                     // call 0x15C270 (find)
    0x48, 0x85, 0xc0, 0x75, 0x0b,                     // test rax, rax; jne found
    0xb8, 0x01, 0x00, 0x00, 0x00,                     // mov eax, 1      <- miss, out untouched
    0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3,
    0x4c, 0x8b, 0xc3, 0x33, 0xd2, 0x48, 0x8b, 0xc8,   // r8 = out; edx = 0; rcx = rider
    0x48, 0x83, 0xc4, 0x20, 0x5b,
    0xe9, 0xe7, 0x62, 0xfe, 0xff,                     // jmp 0x19A7A0 (fill)
};
constexpr size_t kTailJmpAt = 0x34;
// The case: rdx = args; ecx = id; rdx = out; call 0x1B44C0.
constexpr size_t  kCaseLen = 0x13;
constexpr uint8_t kCase[kCaseLen] = {
    0x48, 0x8d, 0x94, 0x24, 0xd8, 0x02, 0x00, 0x00, 0x8b, 0x0a, 0x48, 0x8b, 0x52, 0x08,
    0xe8, 0xD3, 0xf3, 0x08, 0x00,
};
// The caller that crashes: the dispatcher call, then the first count load.
constexpr size_t  kCallerLen = 13;
constexpr uint8_t kCaller[kCallerLen] = {
    0xff, 0x15, 0x87, 0xc4, 0x4e, 0x00, 0x8b, 0x84, 0x24, 0x5c, 0x30, 0x00, 0x00,
};

// beta21f: the function and the fill sit 0x40 lower; the case, the caller, the table and the
// job are where they are above. kFn differs in the rider list's disp and the find call, and
// kCase in its call to kFn.
constexpr uintptr_t kRvaFn21f   = 0x1B44F0;
constexpr uintptr_t kRvaFill21f = 0x19A810;
constexpr uint8_t kFn21f[kFnLen] = {
    0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xda, 0x8b, 0xd1, 0x48, 0x8b, 0x0d, 0xc6, 0x56,
    0x3c, 0x00, 0xe8, 0xc9, 0x77, 0xfa, 0xff, 0x48, 0x85, 0xc0, 0x75, 0x0b, 0xb8, 0x01, 0x00, 0x00,
    0x00, 0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3, 0x4c, 0x8b, 0xc3, 0x33, 0xd2, 0x48, 0x8b, 0xc8, 0x48,
    0x83, 0xc4, 0x20, 0x5b, 0xe9, 0xe7, 0x62, 0xfe, 0xff,
};
constexpr uint8_t kCase21f[kCaseLen] = {
    0x48, 0x8d, 0x94, 0x24, 0xd8, 0x02, 0x00, 0x00, 0x8b, 0x0a, 0x48, 0x8b, 0x52, 0x08, 0xe8, 0x93,
    0xf3, 0x08, 0x00,
};

/// What the detour does after the game's lookup: zero the struct on a miss.
inline bool ShouldClear(int rc, const void* out) { return rc != 0 && out != nullptr; }

}  // namespace riderinfo

// =====================================================================================
// +0x255F1F / +0x255EF0  -  A MIPMAP BUILT FROM MEMORY THAT WAS NEVER ALLOCATED
//
// 329 of 17,543 beta21e reports (2026-09-17 .. 11-12), 113 riders, 315 of them in the menus while
// content loads. Both sites are in 0x255EA0, the 2x2 box filter that makes each smaller mipmap
// level from the one above it:
//   0x255EF0  movzx ecx, [r10 + rbp]       ; read the source row below   <- +0x255EF0
//   0x255F1F  mov   [rsi - 1], al          ; write the averaged texel    <- +0x255F1F
// The mip-chain builders (0x230300, 0x230780, 0x230B30, 0x2573F0) allocate each level with the
// game's allocator 0x15B4F0 and pass the result straight to the filter (0x230478 / 0x2304B1 then
// 0x230555 in 0x230300): nothing checks for NULL. A big texture under memory pressure gets a NULL
// level, and the filter writes to address 0 (+0x255F1F, the reports' target 0x0). A texture whose
// own pixels never arrived is a NULL source: the first read is at NULL + 2 * row, and the reports'
// targets are 0x1000 to 0x10000 (0x4000 and 0x8000 most often) - two rows of a 512- to 8192-wide
// RGBA image.
//
// The guard: detours on the box filter and its two one-texel-wide siblings (0x255DC0 for a
// column, 0x255E30 for a row), which share its arguments (src, dst, w, h, bytes per texel). A NULL
// source or destination returns the 0 every one of them returns, without touching either. That
// level is left as it is; GL accepts a NULL level as "allocate, contents undefined".
// =====================================================================================
namespace mipmap {

constexpr uintptr_t kRvaBox    = 0x256120;   // int box(src, dst, w, h, bpp)
constexpr uintptr_t kRvaColumn = 0x256040;   // the same for a 1-wide level
constexpr uintptr_t kRvaRow    = 0x2560B0;   // the same for a 1-high level
constexpr uintptr_t kRvaFaultWrite = 0x25619F;
constexpr uintptr_t kRvaFaultRead  = 0x256170;
constexpr int       kDone = 0;               // what all three return

constexpr size_t  kHeadLen = 0x18;
constexpr uint8_t kBox[kHeadLen] = {
    0x48, 0x89, 0x5c, 0x24, 0x18, 0x48, 0x89, 0x6c, 0x24, 0x20, 0x56, 0x41,
    0x55, 0x8b, 0x5c, 0x24, 0x38, 0x41, 0x8b, 0xc0, 0x45, 0x8b, 0xe8, 0x48,
};
constexpr uint8_t kColumn[kHeadLen] = {
    0x40, 0x57, 0x48, 0x8b, 0xfa, 0x4c, 0x8b, 0xc1, 0x45, 0x85, 0xc9, 0x7e,
    0x50, 0x44, 0x8b, 0x5c, 0x24, 0x30, 0x48, 0x89, 0x5c, 0x24, 0x10, 0x41,
};
constexpr uint8_t kRow[kHeadLen] = {
    0x40, 0x57, 0x48, 0x8b, 0xfa, 0x4c, 0x8b, 0xc9, 0x45, 0x85, 0xc0, 0x7e,
    0x50, 0x44, 0x8b, 0x5c, 0x24, 0x30, 0x48, 0x89, 0x5c, 0x24, 0x10, 0x41,
};

/// Whether the game's filter may run.
inline bool Admit(const void* src, const void* dst) { return src != nullptr && dst != nullptr; }

}  // namespace mipmap

// =====================================================================================
// +0x715F3  -  EVENT SETTINGS READ WITH NO EVENT SET
//
// 0x5AA80 is `settings* f(int which)`: the settings block for the current event type. It reads
// the event type from [0x14050FEC0] and returns one of four 0x18-byte blocks in .data
// (0x3E7100, +0x18, +0x30, +0x48): type 1 and 4 get the first, type 2 picks by `which` (or the
// current index at [0x14051CCA0] when `which` < 0). Any other type, 0 included, falls to
//   0x5AB31  xor  eax, eax                       ; return NULL
// None of its eight callers (0x612F7, 0x62315, 0x661F4, 0x672AF, 0x6732C, 0x6735E, 0x67C89,
// 0x715E3) tests the result. The one in the reports is the menu at 0x715E3:
//   0x715E3  call 0x5AA80
//   0x715F3  mov  ecx, [rax]                     ; <- the fault, reading 0
//            movss xmm0, [rax+0x10] / [rax+0x14] ; then posts them as bus job 0x39B
// It is reached from the menu right after an event closes (the trails show "event closed"
// seconds before), when the event type has already gone back to 0. 32 reports from 29 riders
// on beta21e (as +0x71643), and it is still there in beta21f.
//
// WHAT THIS DOES. The NULL exit is hooked (MinHook, 0x5AB31, which holds the game's threads
// while it writes) to a stub that returns FrostMod's own 0x18-byte block, zeroed each time:
// the same values the game's four blocks hold before anything fills them. A caller then reads
// zeros instead of address 0. A real event type takes the game's path untouched. The stub
// touches rax, rcx and the flags, all of which the game's own exit writes too.
// =====================================================================================
namespace eventcfg {

constexpr uintptr_t kRvaFn    = 0x5AA80;
constexpr uintptr_t kRvaSite  = 0x5AB31;   // xor eax, eax: the NULL exit (hooked here)
constexpr uintptr_t kRvaBack  = 0x5AB37;   // xor rcx, rsp: after the two instructions we redo
constexpr uintptr_t kRvaFault = 0x715F3;   // the read in the reports
constexpr uintptr_t kRvaCall  = 0x715E3;   // its call
constexpr size_t    kBlockBytes = 0x18;

// The whole function and its seven-entry jump table, 0x5AA80 .. 0x5AB5F.
constexpr size_t  kFnLen = 224;
constexpr uint8_t kFn[kFnLen] = {
    0x48, 0x83, 0xec, 0x18, 0x48, 0x8b, 0x05, 0x15, 0x7e, 0x33, 0x00, 0x48, 0x33, 0xc4, 0x48, 0x89,
    0x04, 0x24, 0x8b, 0x05, 0x28, 0x54, 0x4b, 0x00, 0x83, 0xf8, 0x01, 0x74, 0x2f, 0x83, 0xf8, 0x02,
    0x0f, 0x85, 0x86, 0x00, 0x00, 0x00, 0x85, 0xc9, 0x0f, 0x48, 0x0d, 0xf1, 0x21, 0x4c, 0x00, 0xff,
    0xc9, 0x83, 0xf9, 0x06, 0x77, 0x16, 0x48, 0x8d, 0x15, 0x43, 0x55, 0xfa, 0xff, 0x48, 0x63, 0xc1,
    0x8b, 0x8c, 0x82, 0x44, 0xab, 0x05, 0x00, 0x48, 0x03, 0xca, 0xff, 0xe1, 0x48, 0x8d, 0x05, 0x2d,
    0xc6, 0x38, 0x00, 0x48, 0x8b, 0x0c, 0x24, 0x48, 0x33, 0xcc, 0xe8, 0x01, 0x06, 0x25, 0x00, 0x48,
    0x83, 0xc4, 0x18, 0xc3, 0x48, 0x8d, 0x05, 0x2d, 0xc6, 0x38, 0x00, 0x48, 0x8b, 0x0c, 0x24, 0x48,
    0x33, 0xcc, 0xe8, 0xe9, 0x05, 0x25, 0x00, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0x48, 0x8d, 0x05, 0x2d,
    0xc6, 0x38, 0x00, 0x48, 0x8b, 0x0c, 0x24, 0x48, 0x33, 0xcc, 0xe8, 0xD1, 0x05, 0x25, 0x00, 0x48,
    0x83, 0xc4, 0x18, 0xc3, 0x48, 0x8d, 0x05, 0x2d, 0xc6, 0x38, 0x00, 0x48, 0x8b, 0x0c, 0x24, 0x48,
    0x33, 0xcc, 0xe8, 0xB9, 0x05, 0x25, 0x00, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0x83, 0xf8, 0x04, 0x74,
    0x9b, 0x33, 0xc0, 0x48, 0x8b, 0x0c, 0x24, 0x48, 0x33, 0xcc, 0xe8, 0xA1, 0x05, 0x25, 0x00, 0x48,
    0x83, 0xc4, 0x18, 0xc3, 0xcc, 0xaa, 0x05, 0x00, 0xe4, 0xaa, 0x05, 0x00, 0xe4, 0xaa, 0x05, 0x00,
    0xe4, 0xaa, 0x05, 0x00, 0xfc, 0xaa, 0x05, 0x00, 0x14, 0xab, 0x05, 0x00, 0x14, 0xab, 0x05, 0x00,
};
constexpr size_t kModeLoadAt = 0x12;     // mov eax, [rip+d] (6 bytes): the event type
constexpr size_t kSiteInFn   = kRvaSite - kRvaFn;   // 0xB1

// The call in the reports and the read after it, 0x715E0 .. 0x715FA.
constexpr uintptr_t kRvaCallWin = 0x715E0;
constexpr size_t    kCallWinLen = 27;
constexpr uint8_t   kCallWin[kCallWinLen] = {
    0x83, 0xc9, 0xff,                          // or ecx, -1
    0xe8, 0x98, 0x94, 0xfe, 0xff,              // call 0x5AA80
    0x8b, 0x15, 0xda, 0x27, 0xde, 0x00,        // mov edx, [rip+d]
    0xbd, 0x01, 0x00, 0x00, 0x00,              // mov ebp, 1
    0x8b, 0x08,                                // mov ecx, [rax]   <- +0x715F3
    0x45, 0x33, 0xc9,                          // xor r9d, r9d
    0x44, 0x8b, 0xc5,                          // mov r8d, ebp
};

// The stub page: code, the counter, and the block handed out.
constexpr size_t kCountOff  = 0x60;   // uint32, NULL exits turned into the block
constexpr size_t kBlockOff  = 0x80;   // kBlockBytes, zeroed by the stub on every use
constexpr size_t kPageBytes = 0xC0;
constexpr size_t kStubLen   = 45;

/// The stub (runs at `stubVa`): count, rax = the block, zero it, redo the game's
/// `mov rcx, [rsp]` (the second instruction MinHook's jump covers), and go back to
/// `xor rcx, rsp` at `backVa`.
inline size_t BuildStub(uint8_t* s, uintptr_t stubVa, uint64_t backVa) {
    size_t o = 0;
    auto b = [&](uint8_t x) { s[o++] = x; };
    auto d32 = [&](int32_t v) { for (int i = 0; i < 4; ++i) b((uint8_t)((uint32_t)v >> (8 * i))); };
    auto q64 = [&](uint64_t v) { for (int i = 0; i < 8; ++i) b((uint8_t)(v >> (8 * i))); };
    auto rip = [&](size_t end, size_t target) {
        d32((int32_t)((int64_t)(stubVa + target) - (int64_t)(stubVa + end)));
    };
    b(0xf0); b(0xff); b(0x05); rip(o + 4, kCountOff);       // lock inc dword [count]
    b(0x48); b(0x8d); b(0x05); rip(o + 4, kBlockOff);       // lea rax, [block]
    b(0x31); b(0xc9);                                       // xor ecx, ecx
    b(0x48); b(0x89); b(0x08);                              // mov [rax], rcx
    b(0x48); b(0x89); b(0x48); b(0x08);                     // mov [rax+8], rcx
    b(0x48); b(0x89); b(0x48); b(0x10);                     // mov [rax+0x10], rcx
    b(0x48); b(0x8b); b(0x0c); b(0x24);                     // mov rcx, [rsp]
    b(0xff); b(0x25); d32(0); q64(backVa);                  // jmp [rip] -> back
    return o;
}

}  // namespace eventcfg

// =====================================================================================
// +0x157080  -  A PATH TOO LONG FOR THE PKZ LOOKUP (an endless loop, not a crash)
//
// 0x1572B0 is the game's file open: `int open(void* out, const char* path)`, 37 callers (track,
// bike, tyre, paint and sound loads). It strcpy's the path into a 0x220-byte stack buffer
// (rsp+0x1F0, cookie at rsp+0x410) and tries fopen. When there is no loose file it calls
// 0x157080, which looks for the file inside a `.pkz` higher up the path:
//   0x1570C0  strcpy  buf    = path                ; rsp+0x20,  0x110 bytes
//   loop:     p = strrchr(buf, '/'); *p = 0
//             sprintf(s240, "%s.pkz", buf)         ; rsp+0x240, 0x110 bytes, cookie at rsp+0x350
//             sprintf(s130, "%s/%s", name, path + (p - buf) + 1)   ; rsp+0x130, 0x110 bytes
//             0x159CE0(out, s240, s130)            ; fopen(s240, "rb"); 1 = no such archive
// None of the three copies has a bound. With a path of 269 characters or more, buf runs into
// s130, and every pass rewrites s130 with "name/rest", which puts a '/' back into buf: strrchr
// always finds one and the loop never reaches the root. The game's own code, run offline on the
// beta21g image with a 300- and a 400-character tyres\oem_mx\... path, made over 3.6 million
// fopen calls in 5 s and never returned; 120 and 250 characters return 1 ("not found") after
// 9 and 15. Each pass also writes s240 past the cookie and the return address, so the hang
// report's stack shows path text where the frames should be (frostmod.log 2026-12-12 21:40:35,
// "[hang] #4 0x4F505320524F4854" = "THOR SPO" ... "#10 0x7A6B702E786D" = "mx.pkz"). It never
// returns, so /GS never fires: the game freezes until it is killed.
//
// The guard: a detour on 0x1572B0. A path of kMaxPath characters or more gets the answer a
// missing file gets (out = 0, return 1) without being copied. Nothing that long can be opened
// from disk anyway (MAX_PATH; mxbikes.exe is not long-path aware), and below 269 the lookup is
// safe, so kMaxPath = 260 changes nothing a game could rely on.
//
// The bytes are the same in beta21f (0x6B032CE7) and beta21g (0x6B09C7BA).
// =====================================================================================
namespace pathwalk {

constexpr uintptr_t kRvaOpen   = 0x1572B0;   // int open(void* out, const char* path)
constexpr uintptr_t kRvaWalk   = 0x157080;   // int walk(void* out, const char* path); 1 = not in any pkz
constexpr uintptr_t kRvaCall   = 0x1574A2;   // open's only call to walk
constexpr uintptr_t kRvaNotFound = 0x1573F6; // open's "mov eax, 1" exit
constexpr size_t    kMaxPath   = 260;        // refuse paths of this many characters or more
constexpr size_t    kWalkSafe  = 268;        // longest path the walk survives (buffers of 0x110)
constexpr int       kNotFound  = 1;

// open: four pushes, the frame, the cookie, out -> r12, the 16-byte default, then the strcpy.
constexpr size_t  kOpenLen = 0x6E;
constexpr uint8_t kOpen[kOpenLen] = {
    0x40, 0x53, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56,             // push rbx, r12, r13, r14
    0x48, 0x81, 0xec, 0x28, 0x04, 0x00, 0x00,                   // sub rsp, 0x428
    0x48, 0x8b, 0x05, 0xda, 0xb5, 0x23, 0x00,                   // mov rax, [__security_cookie]
    0x48, 0x33, 0xc4,                                           // xor rax, rsp
    0x48, 0x89, 0x84, 0x24, 0x10, 0x04, 0x00, 0x00,             // mov [rsp+0x410], rax
    0x4c, 0x8b, 0xe1,                                           // mov r12, rcx      (out)
    0x48, 0x8d, 0x8c, 0x24, 0xd8, 0x01, 0x00, 0x00,             // lea rcx, [rsp+0x1D8]
    0x4c, 0x8d, 0x35, 0x1d, 0x8d, 0xea, 0xff,                   // lea r14, [image base]
    0x49, 0x8b, 0x86, 0x68, 0x53, 0x32, 0x00,                   // mov rax, [r14+0x325368]
    0x48, 0x8b, 0xda,                                           // mov rbx, rdx      (path)
    0x48, 0x89, 0x01,                                           // mov [rcx], rax
    0x49, 0x8b, 0x86, 0x70, 0x53, 0x32, 0x00,                   // mov rax, [r14+0x325370]
    0x48, 0x89, 0x41, 0x08,                                     // mov [rcx+8], rax
    0x48, 0x8d, 0x8c, 0x24, 0xf0, 0x01, 0x00, 0x00,             // lea rcx, [rsp+0x1F0]  (0x220 bytes)
    0x48, 0x2b, 0xca,                                           // sub rcx, rdx
    0x66, 0x66, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, // nop
    0x0f, 0xb6, 0x02,                                           // movzx eax, byte [rdx]   <- unbounded strcpy
    0x48, 0xff, 0xc2,                                           // inc rdx
    0x88, 0x44, 0x0a, 0xff,                                     // mov [rdx+rcx-1], al
    0x84, 0xc0, 0x75, 0xf2,                                     // test al, al; jne
};
// walk: the frame (0x360, cookie at 0x350), the call that normalises the path, and the strcpy
// into its 0x110-byte buffer at rsp+0x20.
constexpr size_t  kWalkLen = 0x50;
constexpr uint8_t kWalk[kWalkLen] = {
    0x40, 0x53, 0x55, 0x41, 0x54,                               // push rbx, rbp, r12
    0x48, 0x81, 0xec, 0x60, 0x03, 0x00, 0x00,                   // sub rsp, 0x360
    0x48, 0x8b, 0x05, 0x0d, 0xb8, 0x23, 0x00,                   // mov rax, [__security_cookie]
    0x48, 0x33, 0xc4,
    0x48, 0x89, 0x84, 0x24, 0x50, 0x03, 0x00, 0x00,             // mov [rsp+0x350], rax
    0x4c, 0x8b, 0xe1, 0x48, 0x8b, 0xca, 0x48, 0x8b, 0xea,       // r12 = out; rcx = rbp = path
    0xe8, 0x44, 0x41, 0x00, 0x00,                               // call 0x15B1F0
    0x48, 0x8d, 0x54, 0x24, 0x20,                               // lea rdx, [rsp+0x20]
    0x48, 0x8b, 0xc8,
    0x66, 0x66, 0x66, 0x66, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0f, 0xb6, 0x01, 0x48, 0xff, 0xc2, 0x48, 0xff, 0xc1, 0x88, 0x42, 0xff,   // unbounded strcpy
    0x84, 0xc0, 0x75, 0xf0,
};
// open -> walk, and the check that sends walk's 1 to the not-found exit.
constexpr size_t  kCallLen = 0x0E;
constexpr uint8_t kCall[kCallLen] = {
    0xe8, 0xd9, 0xfb, 0xff, 0xff,                               // call 0x157080
    0x83, 0xf8, 0x01,                                           // cmp eax, 1
    0x0f, 0x84, 0x46, 0xff, 0xff, 0xff,                         // je 0x1573F6
};

/// Length of `path`, but never reads more than `cap` bytes (a path with no terminator in reach
/// counts as `cap`).
inline size_t BoundedLen(const char* path, size_t cap) {
    size_t n = 0;
    while (n < cap && path[n]) ++n;
    return n;
}

/// The detour's question: is this path one the game's lookup must not see?
inline bool Refuse(const char* path) {
    return path != nullptr && BoundedLen(path, kMaxPath) >= kMaxPath;
}

}  // namespace pathwalk

}  // namespace sessionguards
