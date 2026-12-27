// crashguards.h - the crashes on beta21g that had no guard, each found in the reports.
//
// One entry per crash: what the game does, what makes it go wrong, and the one path the guard
// takes instead. Every one of them ends on a path the game already has (its own "not found",
// "not played", "nothing to do" answer), never on a skipped instruction.
//
// 1. THE KNOCKOUT START ORDER (+0x104A30, racesortfix). Straight Rhythm and the other
//    head-to-head formats sort their riders before a round. The last sort's inner loop walks the
//    riders after the current one, but tests the outer counter where it should test its own
//    (`cmp r15d, r8d` at +0x104A4B; nothing in the loop moves r15d). With three or more riders
//    it never ends: it runs up the stack swapping 16-byte entries until it meets memory it
//    cannot write. Both reports are Straight Rhythm online with exactly three riders in.
//    The fix ends the loop at the last rider. The order it leaves is the one the loop was
//    written to make: the rider the first one met longest ago, or never, comes next.
//
// 2. THE RIDER PREVIEW'S CLOCK (+0xE80B8, crashguard). The gear page plays the rider's menu
//    animation at `time % length`. A rider model whose ui animation is missing or empty has
//    length 0, and the division closes the game. Length 0 now plays phase 0, the first frame.
//
// 3. AN ANIMATION LOOKED UP ON A MODEL WITHOUT ANY (+0x21C9D9, crashguard). The lookup finds the
//    model, then reads its animation list ([model+0x1F0]) without checking there is one. No
//    list now gives the answer for a name that is not in the list.
//
// 4. WEATHER WITH NO EVENT (+0x1BB0CD, crashguard). The world is handed the event's weather and
//    copies it. The event can already be gone, and then the pointer is NULL. NULL now gives the
//    function's own "no such world" answer: the weather stays as it was.
//
// 5. AN IMAGE THE GAME HAD NO MEMORY FOR (+0x142750, +0x144DA8, textureguard). The texture
//    compressor reads its source and writes its blocks with neither pointer checked; the
//    allocator has returned NULL for one of them. With no destination there is nothing to do.
//    With no source the blocks are cleared, so the texture is black instead of random.
//
// 6. PLAYING A SOUND WITH NO CHANNELS (+0x288C40, soundguard). The play job takes the first entry
//    of the channel list without looking at the count. The list is empty when Windows gives the
//    game no sound channels (or max_sounds is 0), and it is freed memory when the game reopens
//    its audio after a display change and no device answers: the close frees the list and the
//    channels but keeps their count and both pointers. With no channels the sound now takes the
//    job's own "nothing free" path, and the close leaves an empty list behind it.
//
// 7. A CUT-SHORT TEXTURE CACHE (+0x231F6E, textureguard). A cached texture is a chain of
//    {size, blocks}, one per mip level. The game reads it back without checking how much it got
//    and the upload walks the sizes without checking one of them, so a cache file that lost its
//    end (a full disk, a crash while writing) sends it off into memory. Two checks:
//      - when the cache is read: an entry whose chain does not add up is dropped and the game
//        takes its own "not in the cache" path: it loads the original and caches it again;
//      - when it is uploaded: a chain that breaks part way is uploaded up to its last good
//        level, and one with nothing good in it becomes a plain grey texture.
//
// 8. A MENU MODEL WITH FEWER NODES THAN ITS MAP SAYS (+0x2453A6, crashguard). The menu copies a
//    model node by node and asks a map which node of the source each one comes from. The map can
//    come from another version of the model and name a node past the source's last one. Such a node
//    now takes the map's own "no matching node" path.
//
// 9. A GAME CONTROLLER THAT IS GONE (+0x295A68, crashguard). The input loop polls every device it
//    counted at the start; one of them can be NULL. It now takes the loop's own "this device did
//    not answer" path.
//
// 10. A DASH PICTURE THAT IS NOT IN ITS SHEET (+0x21E1E0, crashguard). A script's sprite call names
//    a frame of a picture strip and nobody checks that the strip is that long; Wolf Creek Mx does
//    this in every report. A frame outside the strip is not drawn.
//
// 11. A BIKE WITH MORE PICTURES THAN ROOM (+0x1D360, crashguard). Leaving a track the game lets go of
//    each bike's pictures; the list holds 20, and a count over that runs off the record. The loop
//    now stops at 20.
//
// 12. TRACK LINES THAT ARE NOT LOADED (+0x1EC68F, +0x1EE3A5, +0x1F338D, crashguard). Three lookups on
//    the track's line trust a slot that is still empty. The first two now answer what they answer
//    for a bad number, the third answers the origin.
//
// 13. A POSITION THAT IS NOT A NUMBER (+0x1EED1C, +0x263815, +0x246C3B, positionguard). The groove
//    under a wheel, the ground's height map and the track's light grid turn a position into an
//    index. NaN gets past every "is it inside" test (all comparisons with it are false) and becomes
//    index -2147483648. Those now answer "outside", which all three already have an answer for.
//
// 14. A PIECE OF GROUND THAT IS NOT THERE (+0x1F6460, crashguard). A server sends the shape of a piece
//    of the track; it can arrive for a track that was just closed, or name a piece the track does
//    not have. It is then ignored, which is what the game does with an empty one.
//
// 15. TEXT THAT IS GONE (+0x20A2EC and MSVCR90+0x3EC13 from +0x1FD43F, textguard). Seconds after
//    leaving a server the menu draws or searches a list whose text is being replaced. The two text
//    functions now work on a copy of the string, taken with care: text that cannot be read is
//    drawn as nothing. The search answers "not in the list".
//
// 16. AN IMAGE THAT WAS NEVER UNPACKED (+0x2697E0, textureguard). The game had no memory for it and
//    shrinks it anyway. The small one is black instead.
//
// No Win32 here, so tests/crashguards_test.cpp runs anywhere.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>

#include "lookupguard.h"

namespace crashguards {

using lookupguard::BuildSitePatch;
using lookupguard::Emit;

// A stub is reached by a jump written over whole instructions, runs them (or what they should
// have been) and jumps back. `base` is this build's address of the function minus its RVA in
// beta21g, so every target below is an RVA in the same function.
constexpr size_t kSlot = 0x60;

struct Window { uint32_t rva; const uint8_t* bytes; size_t len; };   // checked before patching
struct Cell { uint32_t rva; uint8_t dispAt, len; bool raw = false; };   // a .data address, decoded from this instruction; raw: the disp32 itself
struct StubSite {
    const char* tag;       // for the log
    const char* crash;     // the crash it stops, as the reports name it
    uint32_t rva;          // first patched byte
    uint8_t  len;          // whole instructions, 5 bytes or more
    Window   win[2];       // bytes that must be there: the site and the paths it relies on
    Cell     cell[2];      // what the stub needs of the game's data
    size_t (*build)(uint8_t* s, uintptr_t stubVa, uint64_t base, uint64_t counter, const uint64_t* cell);
    const char* did;       // what the player got instead, for the log
};

// ---- 1. the knockout start order ------------------------------------------------------------
constexpr uint32_t kSortWin = 0x1049D5;
constexpr uint8_t kSortHead[] = {
    0x44, 0x3b, 0xfb,                    // cmp r15d, ebx           outer counter, riders
    0x7d, 0x76,                          // jge 0x104a50
    0x48, 0x8d, 0x4c, 0x14, 0x70,        // lea rcx, [rsp+rdx+0x70] the entry after this one
    0x90,                                // nop
    0x8b, 0x41, 0x0c,                    // mov eax, [rcx+0xc]      <- the loop
    0x39, 0x44, 0x14, 0x6c,              // cmp [rsp+rdx+0x6c], eax
    0x7d, 0x5e,                          // jge 0x104a47
};
constexpr uint32_t kSortSite = 0x104A47;
constexpr uint8_t kSortTail[] = {
    0x48, 0x83, 0xc1, 0x10,              // add rcx, 0x10
    0x45, 0x3b, 0xf8,                    // cmp r15d, r8d           the wrong counter
    0x7c, 0x90,                          // jl 0x1049e0
    0x41, 0xff, 0xc7,                    // inc r15d                <- 0x104a50
    0x48, 0x83, 0xc2, 0x10,              // add rdx, 0x10
    0x45, 0x3b, 0xf9,                    // cmp r15d, r9d
    0x0f, 0x8c, 0x75, 0xff, 0xff, 0xff,  // jl 0x1049d5
};
constexpr uint32_t kSortLoop = 0x1049E0, kSortNext = 0x104A50;

/// End the loop at entries + riders. rax and r10 are reloaded on both ways out before they are
/// read. The counter counts the rounds the game would have run past the end.
inline size_t BuildSort(uint8_t* s, uintptr_t va, uint64_t base, uint64_t counter, const uint64_t*) {
    Emit e{s, 0, va};
    e.b(0x48); e.b(0x83); e.b(0xc1); e.b(0x10);              // add rcx, 0x10
    e.b(0x44); e.b(0x89); e.b(0xc0);                         // mov eax, r8d
    e.b(0x48); e.b(0xc1); e.b(0xe0); e.b(0x04);              // shl rax, 4
    e.b(0x4c); e.b(0x8d); e.b(0x54); e.b(0x04); e.b(0x60);   // lea r10, [rsp+rax+0x60]
    e.b(0x4c); e.b(0x39); e.b(0xd1);                         // cmp rcx, r10
    const size_t jae = e.o; e.b(0x73); e.b(0);               // jae end
    e.jmpAbs(base + kSortLoop);
    s[jae + 1] = (uint8_t)(e.o - (jae + 2));                 // end:
    e.lockInc(counter);
    e.jmpAbs(base + kSortNext);
    return e.o;
}

// ---- 2. the rider preview's clock -------------------------------------------------------------
constexpr uint32_t kClockSite = 0xE80B4, kClockBack = 0xE80BA;
constexpr uint8_t kClockWin[] = {
    0x99,                                // cdq
    0x0f, 0x5b, 0xc0,                    // cvtdq2ps xmm0, xmm0     (float)length
    0xf7, 0xf9,                          // idiv ecx                <- the crash
    0xb9, 0x85, 0x00, 0x00, 0x00,        // mov ecx, 0x85           <- back
    0x66, 0x0f, 0x6e, 0xca,              // movd xmm1, edx          time % length
};
/// Length 0 (or less): remainder 0 and a divisor of 1, so the phase is 0.
inline size_t BuildClock(uint8_t* s, uintptr_t va, uint64_t base, uint64_t counter, const uint64_t*) {
    Emit e{s, 0, va};
    e.b(0x85); e.b(0xc9);                                    // test ecx, ecx
    const size_t jle = e.o; e.b(0x7e); e.b(0);               // jle none
    for (int i = 0; i < 6; ++i) e.b(kClockWin[i]);           // cdq; cvtdq2ps; idiv
    e.jmpAbs(base + kClockBack);
    s[jle + 1] = (uint8_t)(e.o - (jle + 2));                 // none:
    e.lockInc(counter);
    e.b(0xb8); e.d32(1);                                     // mov eax, 1
    e.b(0x66); e.b(0x0f); e.b(0x6e); e.b(0xc0);              // movd xmm0, eax
    e.b(0x0f); e.b(0x5b); e.b(0xc0);                         // cvtdq2ps xmm0, xmm0
    e.b(0x31); e.b(0xd2);                                    // xor edx, edx
    e.jmpAbs(base + kClockBack);
    return e.o;
}

// ---- 3. an animation looked up on a model without any -----------------------------------------
constexpr uint32_t kAnimListSite = 0x21C9D2, kAnimListBack = 0x21C9D9, kAnimListNone = 0x21CA08;
constexpr uint32_t kAnimListWinAt = 0x21C9CD;
constexpr uint8_t kAnimListWin[] = {
    0x48, 0x85, 0xc0,                          // test rax, rax          the model
    0x74, 0x36,                                // je 0x21ca08
    0x48, 0x8b, 0x80, 0xf0, 0x01, 0x00, 0x00,  // mov rax, [rax+0x1f0]   its animations
    0x39, 0x58, 0x10,                          // cmp [rax+0x10], ebx    <- the crash
    0x7e, 0x2a,                                // jle 0x21ca08
};
constexpr uint8_t kAnimListEnd[] = {0xb8, 0x01, 0x00, 0x00, 0x00};   // mov eax, 1: not found
inline size_t BuildAnimList(uint8_t* s, uintptr_t va, uint64_t base, uint64_t counter, const uint64_t*) {
    Emit e{s, 0, va};
    for (int i = 0; i < 7; ++i) e.b(kAnimListWin[5 + i]);    // mov rax, [rax+0x1f0]
    e.b(0x48); e.b(0x85); e.b(0xc0);                         // test rax, rax
    const size_t jz = e.o; e.b(0x74); e.b(0);                // jz none
    e.jmpAbs(base + kAnimListBack);
    s[jz + 1] = (uint8_t)(e.o - (jz + 2));                   // none:
    e.lockInc(counter);
    e.jmpAbs(base + kAnimListNone);
    return e.o;
}

// ---- 4. weather with no event -------------------------------------------------------------------
constexpr uint32_t kWeatherFn = 0x1BB0A0, kWeatherFault = 0x1BB0CD;   // int (int world, const float* weather)
constexpr uint8_t kWeatherWin[] = {
    0x40, 0x57,                          // push rdi
    0x48, 0x83, 0xec, 0x20,              // sub rsp, 0x20
    0xff, 0xc9,                          // dec ecx
    0x48, 0x8b, 0xfa,                    // mov rdi, rdx
    0x83, 0xf9, 0x02,                    // cmp ecx, 2
    0x0f, 0x87, 0xc1, 0x00, 0x00, 0x00,  // ja 0x1bb175             return 1
};
constexpr int kWeatherNoWorld = 1;       // what +0x1bb175 answers

// ---- 5. an image the game had no memory for ------------------------------------------------------
constexpr uint32_t kCompressFn = 0x142640, kCompressFault = 0x142750, kCompressFault2 = 0x144DA8;
constexpr uint8_t kCompressWin[] = {     // void (const u8* rgba, int w, int h, u8* blocks, int flags)
    0x40, 0x53, 0x56, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,   // push rbx, rsi, r13, r14, r15
    0x48, 0x81, 0xec, 0x80, 0x00, 0x00, 0x00,               // sub rsp, 0x80
};
constexpr uint32_t kCompressTestAt = 0x1426C5;
constexpr uint8_t kCompressTest[] = {0xf6, 0xc1, 0x01};     // test cl, 1: 8-byte blocks, else 16

/// Bytes of blocks the compressor writes for a w x h image. 0 for an empty one. The format bits
/// are the compressor's: 2 and 4 are the 16-byte formats, anything else is taken as 1.
inline size_t BlockBytes(int w, int h, int flags) {
    if (w <= 0 || h <= 0) return 0;
    const int f = flags & 7;
    const size_t block = (f == 2 || f == 4) ? 16 : 8;
    return (size_t)((w - 1) / 4 + 1) * (size_t)((h - 1) / 4 + 1) * block;
}

// ---- 6. a sound with no channels -------------------------------------------------------------------
constexpr uint32_t kSoundSite = 0x288C36, kSoundBack = 0x288C40, kSoundNone = 0x288C94;
constexpr uint8_t kSoundWin[] = {
    0x4c, 0x8b, 0x1d, 0x53, 0x09, 0x11, 0x00,  // mov r11, [the list]
    0x49, 0x8b, 0x33,                          // mov rsi, [r11]          its first channel
    0x83, 0x7e, 0x04, 0x00,                    // cmp dword [rsi+4], 0    <- the crash
    0x75, 0x4e,                                // jne 0x288c94
};
constexpr uint8_t kSoundEnd[] = {              // 0x288c94: not played
    0x83, 0x7b, 0x44, 0x00,                    // cmp dword [rbx+0x44], 0
    0x75, 0x07,                                // jne +7
    0xc7, 0x43, 0x40, 0x00, 0x00, 0x00, 0x00,  // mov dword [rbx+0x40], 0
};
constexpr uint32_t kSoundCountAt = 0x2880FC;   // mov r11d, [channel count]
constexpr uint8_t kSoundCount[] = {0x44, 0x8b, 0x1d, 0x39, 0x15, 0x11, 0x00, 0x33, 0xff, 0x45, 0x85, 0xdb};
/// cell[0] the list, cell[1] the channel count.
inline size_t BuildSound(uint8_t* s, uintptr_t va, uint64_t base, uint64_t counter, const uint64_t* cell) {
    Emit e{s, 0, va};
    e.b(0x8b); e.b(0x05); e.rip(cell[1]);                    // mov eax, [count]
    e.b(0x85); e.b(0xc0);                                    // test eax, eax
    const size_t jle = e.o; e.b(0x7e); e.b(0);               // jle none
    e.b(0x4c); e.b(0x8b); e.b(0x1d); e.rip(cell[0]);         // mov r11, [list]
    e.b(0x4d); e.b(0x85); e.b(0xdb);                         // test r11, r11
    const size_t jz = e.o; e.b(0x74); e.b(0);                // jz none
    e.b(0x49); e.b(0x8b); e.b(0x33);                         // mov rsi, [r11]
    e.jmpAbs(base + kSoundBack);
    s[jle + 1] = (uint8_t)(e.o - (jle + 2));                 // none:
    s[jz + 1]  = (uint8_t)(e.o - (jz + 2));
    e.lockInc(counter);
    e.jmpAbs(base + kSoundNone);
    return e.o;
}

constexpr uint32_t kAudioCloseFn = 0x2875B0;                 // int (); 0 = closed, 1 = there was no OpenAL
constexpr uint8_t kAudioCloseWin[] = {
    0x48, 0x83, 0xec, 0x28,                                  // sub rsp, 0x28
    0x48, 0x83, 0x3d, 0x84, 0x20, 0x11, 0x00, 0x00,          // cmp qword [openal], 0
};
constexpr uint32_t kAudioFreeListAt = 0x2875F6;              // the list is freed last, then return 0
constexpr uint8_t kAudioFreeList[] = {
    0x48, 0x8b, 0x0d, 0x93, 0x1f, 0x11, 0x00,                // mov rcx, [the list]
    0xe8, 0xce, 0x38, 0xed, 0xff,                            // call free
    0x33, 0xc0,                                              // xor eax, eax
    0x48, 0x83, 0xc4, 0x28,                                  // add rsp, 0x28
};
constexpr uint32_t kAudioFreeChansAt = 0x2875EA;             // mov rcx, [the channels]; call free
constexpr uint8_t kAudioFreeChans[] = {0x48, 0x8b, 0x0d, 0xaf, 0x1f, 0x11, 0x00, 0xe8, 0xda, 0x38, 0xed, 0xff};

// ---- 7. a cut-short texture cache ---------------------------------------------------------------------
/// Bytes one mip level takes: whole 4x4 blocks.
inline uint64_t LevelBytes(int w, int h, uint32_t block) {
    return ((uint64_t)(w > 0 ? w : 1) + 3) / 4 * (((uint64_t)(h > 0 ? h : 1) + 3) / 4) * block;
}

// The cache's entry, as the game keeps it (0x98 bytes).
constexpr uint32_t kEntryStride = 0x98, kEntryWidth = 0x64, kEntryHeight = 0x68, kEntrySize = 0x84, kEntryData = 0x88;

/// Whether the `size` bytes at `data` are a chain that adds up for a w x h texture. Lenient about
/// what comes after the 1x1 level and about a chain that stops early at a level boundary (the
/// upload checks that); strict about every size inside, because one wrong size is the crash.
inline bool ChainOk(const uint8_t* data, uint32_t size, int w, int h) {
    if (!data || size < 4 || size > 0x7fffffffu || w <= 0 || h <= 0) return false;
    uint32_t block = 0;
    for (uint64_t at = 0; at < size;) {
        if (at + 4 > size) return false;
        uint32_t n;
        std::memcpy(&n, data + at, 4);
        if (!block) block = n == LevelBytes(w, h, 8) ? 8 : 16;
        if (n != LevelBytes(w, h, block) || at + 4 + n > size) return false;
        at += 4 + (uint64_t)n;
        if (w == 1 && h == 1) return true;
        w = w > 1 ? w >> 1 : 1;
        h = h > 1 ? h >> 1 : 1;
    }
    return true;
}

// The read, in the texture load (0x257670). rdi = the entry's offset, r13 = the cache file's record
// ([+0x110] entries, [+0x118] the entries), r14d = which entry, [rsp+0x5c] a copy of it.
constexpr uint32_t kFreadAt = 0x2579DB;                      // call fread(data, 1, size, file)
constexpr uint8_t kCacheReadWin[] = {
    0x4c, 0x8b, 0xcb,                                        // 0x2579d5 mov r9, rbx
    0x48, 0x8b, 0xd6,                                        // mov rdx, rsi
    0xe8, 0x86, 0x37, 0x05, 0x00,                            // call fread
    0x48, 0x8b, 0xcb,                                        // mov rcx, rbx
    0xe8, 0x60, 0x37, 0x05, 0x00,                            // call fclose
    0x8b, 0x54, 0x24, 0x44,                                  // 0x2579e8 mov edx, [rsp+0x44]
    0x8b, 0x4c, 0x24, 0x54,                                  // mov ecx, [rsp+0x54]
    0x83, 0xc2, 0xf8,                                        // 0x2579f0 add edx, -8
    0x44, 0x8b, 0xc6,                                        // mov r8d, esi
};
constexpr uint32_t kCacheReadWinAt = 0x2579D5;
constexpr uint32_t kCacheSite = 0x2579E8, kCacheBack = 0x2579F0, kCacheMiss = 0x2579FF;
constexpr size_t   kCacheLen = 8;
constexpr uint32_t kCacheEntryAt = 0x257974;                 // where rdi, r13 and r14 mean what we take them for
constexpr uint8_t kCacheEntry[] = {
    0x49, 0x8b, 0x8d, 0x18, 0x01, 0x00, 0x00,                // mov rcx, [r13+0x118]
    0x49, 0x63, 0xfe,                                        // movsxd rdi, r14d
    0x48, 0x69, 0xff, 0x98, 0x00, 0x00, 0x00,                // imul rdi, rdi, 0x98
    0x8b, 0x8c, 0x0f, 0x84, 0x00, 0x00, 0x00,                // mov ecx, [rdi+rcx+0x84]
};
constexpr uint8_t kCacheMissBytes[] = {
    0x41, 0x8b, 0x95, 0x10, 0x01, 0x00, 0x00,                // mov edx, [r13+0x110]
    0x44, 0x3b, 0xf2,                                        // cmp r14d, edx
    0x0f, 0x85, 0x57, 0x04, 0x00, 0x00,                      // jne 0x257e66   found; else make it
};
constexpr uint32_t kCacheIndexAt = 0x2578B1;
constexpr uint8_t kCacheIndex[] = {0x44, 0x89, 0x74, 0x24, 0x5c};   // mov [rsp+0x5c], r14d

/// After the entry was read and the file closed: `check(entry)` says whether it is whole. If not, the
/// index becomes "one past the last", which is what the search leaves for a texture it did not find.
inline size_t BuildCache(uint8_t* s, uintptr_t va, uint64_t base, uint64_t check) {
    Emit e{s, 0, va};
    e.b(0x49); e.b(0x8b); e.b(0x8d); e.d32(0x118);           // mov rcx, [r13+0x118]
    e.b(0x48); e.b(0x01); e.b(0xf9);                         // add rcx, rdi
    e.b(0x48); e.b(0x83); e.b(0xec); e.b(0x20);              // sub rsp, 0x20
    e.b(0x48); e.b(0xb8); e.q64(check);                      // mov rax, check
    e.b(0xff); e.b(0xd0);                                    // call rax
    e.b(0x48); e.b(0x83); e.b(0xc4); e.b(0x20);              // add rsp, 0x20
    e.b(0x85); e.b(0xc0);                                    // test eax, eax
    const size_t jz = e.o; e.b(0x74); e.b(0);                // jz bad
    e.b(0x8b); e.b(0x54); e.b(0x24); e.b(0x44);              // mov edx, [rsp+0x44]
    e.b(0x8b); e.b(0x4c); e.b(0x24); e.b(0x54);              // mov ecx, [rsp+0x54]
    e.jmpAbs(base + kCacheBack);
    s[jz + 1] = (uint8_t)(e.o - (jz + 2));                   // bad:
    e.b(0x45); e.b(0x8b); e.b(0xb5); e.d32(0x110);           // mov r14d, [r13+0x110]
    e.b(0x44); e.b(0x89); e.b(0x74); e.b(0x24); e.b(0x5c);   // mov [rsp+0x5c], r14d
    e.jmpAbs(base + kCacheMiss);
    return e.o;
}

// The upload: 0x231D30(out, w, h, maxW, maxH, data, wrap, mips, format, plain).
constexpr uint32_t kUploadFn = 0x231D30, kUploadFault = 0x231F6E;
constexpr uint8_t kUploadWin[] = {
    0x44, 0x89, 0x4c, 0x24, 0x20,                            // mov [rsp+0x20], r9d
    0x48, 0x89, 0x4c, 0x24, 0x08,                            // mov [rsp+8], rcx
    0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x57,                // push rbx, rsi, rdi, r12, r15
    0x48, 0x83, 0xec, 0x50,                                  // sub rsp, 0x50
};
constexpr uint32_t kUploadLoopAt = 0x231F68;
constexpr uint8_t kUploadLoop[] = {
    0x48, 0x63, 0xc7,                                        // movsxd rax, edi
    0x83, 0xc7, 0x04,                                        // add edi, 4
    0x46, 0x8b, 0x24, 0x30,                                  // mov r12d, [rax+r14]     <- the crash
    0x8b, 0x84, 0x24, 0x98, 0x00, 0x00, 0x00,                // mov eax, [rsp+0x98]     maxW
};

/// Block size of the upload's format, 0 for one it does not know.
inline uint32_t UploadBlock(int format) { return format == 0 || format == 1 ? 8 : format == 2 ? 16 : 0; }

/// Reads 4 bytes; false when they are not there. The live one is under SEH.
using Read32 = bool (*)(const uint8_t* p, uint32_t* out);

struct Upload {
    enum What { Whole, OneLevel, StandIn } what;
    uint64_t at;          // OneLevel: its bytes from `data` (the size field), and its dimensions
    int w, h;
    int badLevel;         // the level that does not add up
};

/// Walks the chain the way the upload does, and says what of it can be uploaded.
inline Upload PlanUpload(const uint8_t* data, int w, int h, int maxW, int maxH, bool mips, uint32_t block, Read32 read) {
    Upload u{Upload::Whole, 0, w, h, -1};
    if (w <= 0 || h <= 0 || !block) return u;                // the upload does nothing, or it is not ours to judge
    bool have = false;
    uint64_t at = 0;
    for (int level = 0, lw = w, lh = h;; ++level) {
        uint32_t n = 0, last = 0;
        const uint64_t want = LevelBytes(lw, lh, block);
        if (!data || !read(data + at, &n) || n != want || !read(data + at + n, &last)) {   // the last 4 bytes of the blocks
            u.badLevel = level;
            u.what = have ? Upload::OneLevel : Upload::StandIn;
            return u;
        }
        const bool fits = (!maxW && !maxH) || (lw <= maxW && lh <= maxH);
        if (fits && !have) { have = true; u.at = at; u.w = lw; u.h = lh; }
        if (!mips || (lw == 1 && lh == 1)) return u;
        at += 4 + want;
        lw = lw > 1 ? lw >> 1 : 1;
        lh = lh > 1 ? lh >> 1 : 1;
    }
}

/// A 4x4 grey texture in the upload's own layout, for a chain with nothing good in it.
inline const uint8_t* StandInData(uint32_t block) {
    static const uint8_t dxt1[] = {8, 0, 0, 0, 0x10, 0x84, 0x10, 0x84, 0, 0, 0, 0};
    static const uint8_t dxt5[] = {16, 0, 0, 0, 0xff, 0xff, 0, 0, 0, 0, 0, 0, 0x10, 0x84, 0x10, 0x84, 0, 0, 0, 0};
    return block == 16 ? dxt5 : dxt1;
}

// ---- 8. a menu model with fewer nodes than its map says ----------------------------------------------
constexpr uint32_t kNodeSite = 0x245390, kNodeBack = 0x245398, kNodeNone = 0x245475;
constexpr uint32_t kNodeWinAt = 0x24538C;
constexpr uint8_t kNodeWin[] = {
    0x4b, 0x63, 0x04, 0x1f,                    // movsxd rax, dword [r15+r11]   the map's answer
    0x85, 0xc0,                                // test eax, eax
    0x0f, 0x88, 0xdd, 0x00, 0x00, 0x00,        // js 0x245475                   -1: no matching node
    0x48, 0x8b, 0xf0,                          // mov rsi, rax
    0x49, 0x8b, 0x45, 0x18,                    // mov rax, [r13+0x18]           the source's nodes
    0x48, 0x69, 0xf6, 0xf8, 0x03, 0x00, 0x00,  // imul rsi, rsi, 0x3f8
    0x0f, 0xba, 0x64, 0x30, 0x64, 0x0a,        // bt dword [rax+rsi+0x64], 0xa  <- the crash
};
constexpr uint8_t kNodeNext[] = {
    0x41, 0xff, 0xc6,                          // inc r14d
    0x49, 0x83, 0xc7, 0x04,                    // add r15, 4
    0x48, 0x81, 0xc3, 0xf8, 0x03, 0x00, 0x00,  // add rbx, 0x3f8
};
inline size_t BuildNode(uint8_t* s, uintptr_t va, uint64_t base, uint64_t counter, const uint64_t*) {
    Emit e{s, 0, va};
    e.b(0x85); e.b(0xc0);                                    // test eax, eax
    const size_t js = e.o; e.b(0x78); e.b(0);                // js none
    e.b(0x4d); e.b(0x85); e.b(0xed);                         // test r13, r13
    const size_t jz = e.o; e.b(0x74); e.b(0);                // jz bad
    e.b(0x41); e.b(0x3b); e.b(0x45); e.b(0x10);              // cmp eax, [r13+0x10]
    const size_t jge = e.o; e.b(0x7d); e.b(0);               // jge bad
    e.b(0x49); e.b(0x83); e.b(0x7d); e.b(0x18); e.b(0);      // cmp qword [r13+0x18], 0
    const size_t je = e.o; e.b(0x74); e.b(0);                // je bad
    e.jmpAbs(base + kNodeBack);
    for (size_t j : {jz, jge, je}) s[j + 1] = (uint8_t)(e.o - (j + 2));   // bad:
    e.lockInc(counter);
    s[js + 1] = (uint8_t)(e.o - (js + 2));                   // none:
    e.jmpAbs(base + kNodeNone);
    return e.o;
}

// ---- 9. a game controller that is gone ---------------------------------------------------------------
constexpr uint32_t kPadSite = 0x295A60, kPadBack = 0x295A68, kPadNext = 0x295C39;
constexpr uint8_t kPadWin[] = {
    0x4a, 0x8b, 0x8c, 0x3f, 0x20, 0xaa, 0x39, 0x00,          // mov rcx, [rdi+r15+devices]
    0x48, 0x8b, 0x01,                                        // mov rax, [rcx]           <- the crash
    0xff, 0x90, 0xc8, 0x00, 0x00, 0x00,                      // call [rax+0xc8]          Poll
};
constexpr uint8_t kPadEnd[] = {
    0x8b, 0x05, 0x01, 0x4a, 0x10, 0x00,                      // mov eax, [device count]
    0x41, 0xff, 0xc6,                                        // inc r14d
    0x48, 0x81, 0xc7, 0x80, 0x07, 0x00, 0x00,                // add rdi, 0x780
};
/// The load is run from the game's own bytes: its displacement is this build's.
inline size_t BuildPad(uint8_t* s, uintptr_t va, uint64_t base, uint64_t counter, const uint64_t* cell) {
    Emit e{s, 0, va};
    e.b(0x4a); e.b(0x8b); e.b(0x8c); e.b(0x3f); e.d32((int32_t)cell[0]);   // mov rcx, [rdi+r15+devices]
    e.b(0x48); e.b(0x85); e.b(0xc9);                         // test rcx, rcx
    const size_t jz = e.o; e.b(0x74); e.b(0);                // jz none
    e.jmpAbs(base + kPadBack);
    s[jz + 1] = (uint8_t)(e.o - (jz + 2));                   // none:
    e.lockInc(counter);
    e.jmpAbs(base + kPadNext);
    return e.o;
}

// ---- 10. a dash picture that is not in its sheet -----------------------------------------------------
constexpr uint32_t kDashSite = 0x21E060, kDashBack = 0x21E069, kDashEnd = 0x21E249;
constexpr uint8_t kDashWin[] = {
    0x44, 0x0f, 0xaf, 0x9c, 0x24, 0x88, 0x00, 0x00, 0x00,    // imul r11d, [rsp+0x88]    frame width x frame
    0x41, 0x2b, 0xca,                                        // sub ecx, r10d
    0x44, 0x2b, 0xc7,                                        // sub r8d, edi
    0xff, 0xc9,                                              // dec ecx
    0x41, 0x0f, 0xaf, 0x4e, 0x08,                            // imul ecx, [r14+8]        the sheet's width
    0x8d, 0x04, 0x0e,                                        // lea eax, [rsi+rcx]
    0x44, 0x03, 0xd8,                                        // add r11d, eax
    0x49, 0x8b, 0x46, 0x18,                                  // mov rax, [r14+0x18]      its pixels
};
constexpr uint8_t kDashDone[] = {
    0x4c, 0x8b, 0x64, 0x24, 0x68,                                       // mov r12, [rsp+0x68]
    0x41, 0xc7, 0x87, 0xb8, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,   // mov dword [r15+0xb8], 1
    0x33, 0xc0,                                                         // xor eax, eax
};
/// Draws when frame >= 0 and (frame + 1) x frame width is inside the sheet. rax and rbp are
/// written before they are read on both ways out.
inline size_t BuildDash(uint8_t* s, uintptr_t va, uint64_t base, uint64_t counter, const uint64_t*) {
    Emit e{s, 0, va};
    e.b(0x48); e.b(0x63); e.b(0x84); e.b(0x24); e.d32(0x88); // movsxd rax, dword [rsp+0x88]
    e.b(0x85); e.b(0xc0);                                    // test eax, eax
    const size_t js = e.o; e.b(0x78); e.b(0);                // js bad
    e.b(0x48); e.b(0xff); e.b(0xc0);                         // inc rax
    e.b(0x49); e.b(0x63); e.b(0xeb);                         // movsxd rbp, r11d
    e.b(0x48); e.b(0x0f); e.b(0xaf); e.b(0xc5);              // imul rax, rbp
    e.b(0x49); e.b(0x63); e.b(0x6e); e.b(0x08);              // movsxd rbp, dword [r14+8]
    e.b(0x48); e.b(0x39); e.b(0xe8);                         // cmp rax, rbp
    const size_t jg = e.o; e.b(0x7f); e.b(0);                // jg bad
    e.b(0x49); e.b(0x83); e.b(0x7e); e.b(0x18); e.b(0);      // cmp qword [r14+0x18], 0
    const size_t je = e.o; e.b(0x74); e.b(0);                // je bad
    for (int i = 0; i < 9; ++i) e.b(kDashWin[i]);            // imul r11d, [rsp+0x88]
    e.jmpAbs(base + kDashBack);
    for (size_t j : {js, jg, je}) s[j + 1] = (uint8_t)(e.o - (j + 2));    // bad:
    e.lockInc(counter);
    e.jmpAbs(base + kDashEnd);
    return e.o;
}

// ---- 11. a bike with more pictures than room ---------------------------------------------------------
constexpr uint32_t kBikePicSite = 0x1D37F, kBikePicLoop = 0x1D360, kBikePicDone = 0x1D389;
constexpr int kBikePicMax = 20;                              // (0x28D8 - 0x2284) / 0x50
constexpr uint8_t kBikePicWin[] = {
    0x8b, 0x94, 0x18, 0x84, 0x22, 0x00, 0x00,                // 0x1d360 mov edx, [rax+rbx+0x2284]   <- the crash
    0xb9, 0xb0, 0x02, 0x00, 0x00,                            // mov ecx, 0x2b0
    0xff, 0x15, 0xd6, 0x98, 0x54, 0x00,                      // call [release]
    0x48, 0x8b, 0x05, 0x6f, 0x1a, 0xf3, 0x00,                // mov rax, [the bikes]
    0xff, 0xc7,                                              // inc edi
    0x48, 0x83, 0xc3, 0x50,                                  // add rbx, 0x50
    0x41, 0x3b, 0xbc, 0x04, 0x80, 0x22, 0x00, 0x00,          // 0x1d37f cmp edi, [r12+rax+0x2280]
    0x7c, 0xd7,                                              // jl 0x1d360
    0x41, 0x8b, 0x94, 0x04, 0xd8, 0x28, 0x00, 0x00,          // 0x1d389 mov edx, [r12+rax+0x28d8]
};
inline size_t BuildBikePic(uint8_t* s, uintptr_t va, uint64_t base, uint64_t counter, const uint64_t*) {
    Emit e{s, 0, va};
    for (int i = 0; i < 8; ++i) e.b(kBikePicWin[31 + i]);    // cmp edi, [r12+rax+0x2280]
    const size_t jge = e.o; e.b(0x7d); e.b(0);               // jge done
    e.b(0x83); e.b(0xff); e.b((uint8_t)kBikePicMax);         // cmp edi, 20
    const size_t jge2 = e.o; e.b(0x7d); e.b(0);              // jge bad
    e.jmpAbs(base + kBikePicLoop);
    s[jge2 + 1] = (uint8_t)(e.o - (jge2 + 2));               // bad:
    e.lockInc(counter);
    s[jge + 1] = (uint8_t)(e.o - (jge + 2));                 // done:
    e.jmpAbs(base + kBikePicDone);
    return e.o;
}

// ---- 12. track lines that are not loaded -------------------------------------------------------------
constexpr uint32_t kLineFn = 0x1EE010, kLineSite = 0x1EE021, kLineNone = 0x1EE02A;
constexpr uint8_t kLineWin[] = {
    0xff, 0xc9,                                              // dec ecx
    0x83, 0xf9, 0x63,                                        // cmp ecx, 0x63
    0x77, 0x13,                                              // ja 0x1ee02a
    0x48, 0x8d, 0x05, 0xe2, 0xbb, 0x38, 0x00,                // lea rax, [the lines]
    0x48, 0x63, 0xc9,                                        // movsxd rcx, ecx
    0x48, 0x8b, 0x0c, 0xc8,                                  // 0x1ee021 mov rcx, [rax+rcx*8]
    0xe9, 0x56, 0xe6, 0xff, 0xff,                            // jmp 0x1ec680             reads [rcx+0x30]
    0xb8, 0x01, 0x00, 0x00, 0x00,                            // 0x1ee02a mov eax, 1
    0xc3,                                                    // ret
};
/// cell[0] the function the lookup ends in.
inline size_t BuildLine(uint8_t* s, uintptr_t va, uint64_t base, uint64_t counter, const uint64_t* cell) {
    Emit e{s, 0, va};
    for (int i = 0; i < 4; ++i) e.b(kLineWin[17 + i]);       // mov rcx, [rax+rcx*8]
    e.b(0x48); e.b(0x85); e.b(0xc9);                         // test rcx, rcx
    const size_t jz = e.o; e.b(0x74); e.b(0);                // jz bad
    e.b(0x48); e.b(0x83); e.b(0x79); e.b(0x30); e.b(0);      // cmp qword [rcx+0x30], 0
    const size_t je = e.o; e.b(0x74); e.b(0);                // je bad
    e.jmpAbs(cell[0]);
    for (size_t j : {jz, je}) s[j + 1] = (uint8_t)(e.o - (j + 2));        // bad:
    e.lockInc(counter);
    e.jmpAbs(base + kLineNone);
    return e.o;
}

constexpr uint32_t kLineIdFn = 0x1EE390;                     // int (int id, int* out); 1 = a bad id
constexpr uint8_t kLineIdWin[] = {
    0xff, 0xc9,                                              // dec ecx
    0x83, 0xf9, 0x63,                                        // cmp ecx, 0x63
    0x77, 0x15,                                              // ja 0x1ee3ac
    0x48, 0x63, 0xc1,                                        // movsxd rax, ecx
    0x48, 0x8d, 0x0d, 0x5f, 0xb8, 0x38, 0x00,                // 0x1ee39a lea rcx, [the lines]
    0x48, 0x8b, 0x04, 0xc1,                                  // 0x1ee3a1 mov rax, [rcx+rax*8]
    0x8b, 0x08,                                              // mov ecx, [rax]           <- the crash
    0x33, 0xc0,                                              // xor eax, eax
    0x89, 0x0a,                                              // mov [rdx], ecx
    0xc3,                                                    // ret
    0xb8, 0x01, 0x00, 0x00, 0x00,                            // 0x1ee3ac mov eax, 1
    0xc3,                                                    // ret
};
constexpr uint32_t kLineIdSite = 0x1EE3A1, kLineIdBack = 0x1EE3A7, kLineIdNone = 0x1EE3AC;
inline size_t BuildLineId(uint8_t* s, uintptr_t va, uint64_t base, uint64_t counter, const uint64_t*) {
    Emit e{s, 0, va};
    for (int i = 0; i < 4; ++i) e.b(kLineIdWin[17 + i]);     // mov rax, [rcx+rax*8]
    e.b(0x48); e.b(0x85); e.b(0xc0);                         // test rax, rax
    const size_t jz = e.o; e.b(0x74); e.b(0);                // jz bad
    e.b(0x8b); e.b(0x08);                                    // mov ecx, [rax]
    e.jmpAbs(base + kLineIdBack);
    s[jz + 1] = (uint8_t)(e.o - (jz + 2));                   // bad:
    e.lockInc(counter);
    e.jmpAbs(base + kLineIdNone);
    return e.o;
}

constexpr uint32_t kCentreSite = 0x1F3387, kCentreBack = 0x1F338D, kCentreOut = 0x1F3401;
constexpr uint8_t kCentreWin[] = {
    0x48, 0x8b, 0x43, 0x08,                                  // mov rax, [rbx+8]         the segments
    0x33, 0xd2,                                              // xor edx, edx
    0xf3, 0x0f, 0x10, 0x40, 0x28,                            // movss xmm0, [rax+0x28]   <- the crash
    0xf3, 0x0f, 0x58, 0x00,                                  // addss xmm0, [rax]
};
constexpr uint8_t kCentreEnd[] = {
    0x48, 0x8b, 0x44, 0x24, 0x70,                            // mov rax, [rsp+0x70]
    0xf3, 0x0f, 0x10, 0x6c, 0x24, 0x50,                      // movss xmm5, [rsp+0x50]   x
    0xf3, 0x0f, 0x10, 0x44, 0x24, 0x54,                      // movss xmm0, [rsp+0x54]   z
};
/// No segments: x and z are 0, through the function's own way out.
inline size_t BuildCentre(uint8_t* s, uintptr_t va, uint64_t base, uint64_t counter, const uint64_t*) {
    Emit e{s, 0, va};
    for (int i = 0; i < 6; ++i) e.b(kCentreWin[i]);          // mov rax, [rbx+8]; xor edx, edx
    e.b(0x48); e.b(0x85); e.b(0xc0);                         // test rax, rax
    const size_t jz = e.o; e.b(0x74); e.b(0);                // jz none
    e.jmpAbs(base + kCentreBack);
    s[jz + 1] = (uint8_t)(e.o - (jz + 2));                   // none:
    e.b(0x48); e.b(0x89); e.b(0x44); e.b(0x24); e.b(0x50);   // mov [rsp+0x50], rax      both are 0
    e.lockInc(counter);
    e.jmpAbs(base + kCentreOut);
    return e.o;
}

// ---- 13. a position that is not a number ----------------------------------------------------------------
template <class T> inline T At(const uint8_t* p, size_t off) { T v; std::memcpy(&v, p + off, sizeof(v)); return v; }
/// Neither NaN nor infinite. On the bits, so no compiler setting can fold it away.
inline bool Finite(float f) { uint32_t u; std::memcpy(&u, &f, 4); return (u & 0x7f800000u) != 0x7f800000u; }
/// cvttss2si: what does not fit is INT32_MIN.
inline int32_t Trunc(float f) { return Finite(f) && f > -2147483904.0f && f < 2147483648.0f ? (int32_t)f : INT32_MIN; }

constexpr uint32_t kGrooveFn = 0x1EECB0, kGrooveFault = 0x1EED1C;   // int (grid*, int*, float x, float z, double*); 1 = outside
constexpr uint8_t kGrooveWin[] = {
    0x40, 0x53,                                              // push rbx
    0x48, 0x83, 0xec, 0x30,                                  // sub rsp, 0x30
    0x48, 0x8b, 0xda,                                        // mov rbx, rdx
    0x48, 0x85, 0xd2,                                        // test rdx, rdx
    0x75, 0x09,                                              // jne +9
    0x8d, 0x42, 0x01,                                        // lea eax, [rdx+1]         return 1
    0x48, 0x83, 0xc4, 0x30,                                  // add rsp, 0x30
    0x5b, 0xc3,                                              // pop rbx; ret
    0xf3, 0x0f, 0x10, 0x09,                                  // movss xmm1, [rcx]        one cell's length
    0x44, 0x8b, 0x41, 0x10,                                  // mov r8d, [rcx+0x10]      cells
    0x0f, 0x28, 0xc2,                                        // movaps xmm0, xmm2
};
/// Whether the groove lookup would leave its cells: the same index, the same one wrap.
inline bool GrooveOutside(const uint8_t* g, float x, float z) {
    const int32_t n = At<int32_t>(g, 0x10);
    if (!Finite(x) || !Finite(z) || n <= 0 || !At<const void*>(g, 0x20)) return true;
    int64_t i = Trunc(x / At<float>(g, 0));
    if (i >= n) i -= n;
    return i < 0 || i >= n;
}

constexpr uint32_t kHeightFn = 0x263750, kHeightFault = 0x263815;   // int (map*, float x, float z, float* out); 1 = outside
constexpr uint8_t kHeightWin[] = {
    0x48, 0x89, 0x5c, 0x24, 0x08,                            // mov [rsp+8], rbx
    0x57,                                                    // push rdi
    0x48, 0x83, 0xec, 0x20,                                  // sub rsp, 0x20
    0x66, 0x0f, 0x6e, 0x41, 0x20,                            // movd xmm0, [rcx+0x20]
    0x4c, 0x63, 0x19,                                        // movsxd r11, dword [rcx]  columns
    0x8b, 0x41, 0x04,                                        // mov eax, [rcx+4]         rows
    0x48, 0x8b, 0x59, 0x10,                                  // mov rbx, [rcx+0x10]      heights
};
inline bool HeightOutside(const uint8_t* m, float x, float z) {
    const int32_t w = At<int32_t>(m, 0), h = At<int32_t>(m, 4);
    if (!Finite(x) || !Finite(z) || w <= 0 || h <= 0 || !At<const void*>(m, 0x10)) return true;
    // Past the last row or column the lookup itself stops at the last one; below the first it does not.
    return Trunc((x - At<float>(m, 0x24)) / At<float>(m, 0x18) * (float)(w - 1)) < 0 ||
           Trunc((z - At<float>(m, 0x2c)) / At<float>(m, 0x1c) * (float)(h - 1)) < 0;
}

constexpr uint32_t kLightFn = 0x246B70, kLightFault = 0x246C3B;     // float (grid*, int at, const float* corner); 0 = dark
constexpr uint8_t kLightWin[] = {
    0x48, 0x89, 0x5c, 0x24, 0x08,                            // mov [rsp+8], rbx
    0x48, 0x89, 0x74, 0x24, 0x10,                            // mov [rsp+0x10], rsi
    0x48, 0x89, 0x7c, 0x24, 0x18,                            // mov [rsp+0x18], rdi
    0xf3, 0x0f, 0x10, 0x51, 0x58,                            // movss xmm2, [rcx+0x58]
    0xf3, 0x0f, 0x10, 0x49, 0x54,                            // movss xmm1, [rcx+0x54]
    0xf3, 0x0f, 0x10, 0x41, 0x50,                            // movss xmm0, [rcx+0x50]
    0x4c, 0x8b, 0xd1,                                        // mov r10, rcx
    0x33, 0xf6,                                              // xor esi, esi
    0x41, 0x8b, 0x7a, 0x1c,                                  // mov edi, [r10+0x1c]
    0x4d, 0x8b, 0x5a, 0x48,                                  // mov r11, [r10+0x48]      the packed cells
};
/// The cell the position is in, by the lookup's own arithmetic. The lookup answers 0 past the last
/// cell by itself; before the first it reads in front of its data.
inline bool LightOutside(const uint8_t* g, const float* corner) {
    if (!At<const void*>(g, 0x48)) return true;
    int64_t c[3];
    for (int i = 0; i < 3; ++i) {
        const float p = At<float>(g, 0x50 + 4 * (size_t)i);
        if (!Finite(p)) return true;
        c[i] = Trunc((p - corner[i]) / At<float>(g, 0x24 + 4 * (size_t)i));
        if (c[i] == INT32_MIN) return true;
    }
    const uint32_t nx = At<uint32_t>(g, 0x18), ny = At<uint32_t>(g, 0x1c);
    const uint32_t cell = (ny * (uint32_t)c[2] + (uint32_t)c[1]) * nx + (uint32_t)c[0];
    return (int32_t)cell < 0;
}

// ---- 14. a piece of ground that is not there -----------------------------------------------------------
constexpr uint32_t kPieceFn = 0x1F6340, kPieceFault = 0x1F6460;     // int (track*, const int* piece, int which); 1 = no piece
constexpr uint8_t kPieceWin[] = {
    0x44, 0x89, 0x44, 0x24, 0x18,                            // mov [rsp+0x18], r8d
    0x48, 0x89, 0x4c, 0x24, 0x08,                            // mov [rsp+8], rcx
    0x57, 0x41, 0x54,                                        // push rdi, r12
    0x48, 0x83, 0xec, 0x28,                                  // sub rsp, 0x28
    0x41, 0x8b, 0xc0,                                        // mov eax, r8d
    0x4c, 0x8b, 0xe2,                                        // mov r12, rdx
    0x48, 0x8b, 0xf9,                                        // mov rdi, rcx
    0x48, 0x85, 0xd2,                                        // test rdx, rdx
    0x75, 0x0b,                                              // jne +11
    0x8d, 0x42, 0x01,                                        // lea eax, [rdx+1]
    0x48, 0x83, 0xc4, 0x28, 0x41, 0x5c, 0x5f, 0xc3,          // return
    0x8b, 0x89, 0x98, 0x07, 0x00, 0x00,                      // mov ecx, [rcx+0x798]     pieces across
};
struct Piece { bool ok; uint64_t first, last; };             // the cells it covers: first and last index
/// Where piece `which` lies in the ground's grid, by the function's own arithmetic. Not ok: the
/// ground has no such piece.
inline Piece FindPiece(const uint8_t* t, int which) {
    const int64_t gridW = At<int32_t>(t, 0x740), gridH = At<int32_t>(t, 0x744);
    const int64_t pw = At<int32_t>(t, 0x790), ph = At<int32_t>(t, 0x794);
    const int64_t across = At<int32_t>(t, 0x798), down = At<int32_t>(t, 0x79c);
    const Piece none{false, 0, 0};
    for (size_t off : {0x7a8, 0x750, 0x748, 0x7b0, 0x7e8}) if (!At<const void*>(t, off)) return none;
    if (which < 0 || across <= 0 || down <= 0 || pw <= 0 || ph <= 0 || which >= across * down) return none;
    const int64_t col = which % across, row = which / across;
    const int64_t w = col == across - 1 ? gridW - pw * col : pw;
    const int64_t h = row == down - 1 ? gridH - ph * row : ph;
    if (w <= 0 || h <= 0 || pw * col + w > gridW || ph * row + h > gridH) return none;
    const uint64_t first = (uint64_t)(ph * row * gridW + pw * col);
    return Piece{true, first, first + (uint64_t)((h - 1) * gridW + w - 1)};
}

// ---- 15. text that is gone --------------------------------------------------------------------------------
constexpr uint32_t kTextWidthFn = 0x20A280, kTextFault = 0x20A2EC;  // int (float* width, int font, float size, const char* text)
constexpr uint8_t kTextWidthWin[] = {
    0x48, 0x89, 0x5c, 0x24, 0x20,                            // mov [rsp+0x20], rbx
    0x55,                                                    // push rbp
    0x48, 0x83, 0xec, 0x30,                                  // sub rsp, 0x30
    0x48, 0x8b, 0xe9,                                        // mov rbp, rcx
    0x48, 0x8b, 0x0d, 0xfc, 0xa5, 0x37, 0x00,                // mov rcx, [fonts]
    0x0f, 0x29, 0x74, 0x24, 0x20,                            // movaps [rsp+0x20], xmm6
    0x49, 0x8b, 0xd9,                                        // mov rbx, r9
    0x0f, 0x28, 0xf2,                                        // movaps xmm6, xmm2
};
// The draw, 0x20A0B0(int font, float x, float y, float size, int colour, const char* text), found
// through the call that follows the width in the menu's text line: the same arguments every caller gives.
constexpr uint32_t kTextLineAt = 0x1F8B93, kTextDrawCall = 0x1F8BAD, kTextDrawFn = 0x20A0B0;
constexpr uint8_t kTextLine[] = {
    0x8b, 0x4b, 0x40,                                        // mov ecx, [rbx+0x40]      font
    0xf3, 0x0f, 0x5c, 0xf0,                                  // subss xmm6, xmm0
    0x41, 0x0f, 0x28, 0xd9,                                  // movaps xmm3, xmm9        size
    0x0f, 0x28, 0xd7,                                        // movaps xmm2, xmm7        y
    0x48, 0x89, 0x7c, 0x24, 0x28,                            // mov [rsp+0x28], rdi      text
    0x0f, 0x28, 0xce,                                        // movaps xmm1, xmm6        x
    0x89, 0x44, 0x24, 0x20,                                  // mov [rsp+0x20], eax      colour
    0xe8, 0xfe, 0x14, 0x01, 0x00,                            // call 0x20a0b0
};
constexpr size_t kTextCopy = 512;                            // a longer text is only checked, not copied
constexpr size_t kTextMax  = 1u << 20;                       // no end in this much: not a text

constexpr uint32_t kListFindFn = 0x1FD3E0;                   // int (list*, const char* name); 1 = not in it
constexpr uint8_t kListFindWin[] = {
    0x48, 0x8b, 0x99, 0x88, 0x00, 0x00, 0x00,                // 0x1fd3fa mov rbx, [rcx+0x88]
    0x33, 0xff,                                              // xor edi, edi
    0x4c, 0x8b, 0xe2,                                        // mov r12, rdx
    0x39, 0xbb, 0xc8, 0x04, 0x00, 0x00,                      // cmp [rbx+0x4c8], edi     items
    0x7e, 0x43,                                              // jle 0x1fd451             return 1
};
constexpr uint32_t kListFindWinAt = 0x1FD3FA, kListFindLoopAt = 0x1FD420;
constexpr uint8_t kListFindLoop[] = {
    0x48, 0x8b, 0x83, 0xf0, 0x04, 0x00, 0x00,                // mov rax, [rbx+0x4f0]     where each text starts
    0x49, 0x8b, 0xcc,                                        // mov rcx, r12
    0x8b, 0x2c, 0x30,                                        // mov ebp, [rax+rsi]
    0x83, 0xc5, 0x04,                                        // add ebp, 4
    0x48, 0x63, 0xd5,                                        // movsxd rdx, ebp
    0x48, 0x03, 0x93, 0xe0, 0x04, 0x00, 0x00,                // add rdx, [rbx+0x4e0]     the texts
};

// ---- 16. an image that was never unpacked -------------------------------------------------------------------
constexpr uint32_t kShrinkFn = 0x269500, kShrinkFault = 0x2697E0;   // void (sw, sh, const u8* from, dw, dh, u8* to, bytes per pixel)
constexpr uint8_t kShrinkWin[] = {
    0x48, 0x8b, 0xc4,                                        // mov rax, rsp
    0x44, 0x89, 0x48, 0x20,                                  // mov [rax+0x20], r9d
    0x89, 0x50, 0x10,                                        // mov [rax+0x10], edx
    0x53, 0x55, 0x56, 0x41, 0x54, 0x41, 0x55, 0x41, 0x57,    // push rbx, rbp, rsi, r12, r13, r15
    0x48, 0x81, 0xec, 0x18, 0x01, 0x00, 0x00,                // sub rsp, 0x118
    0x4c, 0x63, 0xbc, 0x24, 0x80, 0x01, 0x00, 0x00,          // movsxd r15, dword [rsp+0x180]
};
inline size_t ImageBytes(int w, int h, int bytes) {
    return w > 0 && h > 0 && bytes > 0 ? (size_t)w * (size_t)h * (size_t)bytes : 0;
}

// ---- the stub sites --------------------------------------------------------------------------------
constexpr StubSite kStubs[] = {
    {"race order", "mxbikes.exe+0x104A30", kSortSite, 9,
     {{kSortWin, kSortHead, sizeof(kSortHead)}, {kSortSite, kSortTail, sizeof(kSortTail)}},
     {}, BuildSort, "the riders were put in order and the round went on"},
    {"rider preview", "mxbikes.exe+0xE80B8", kClockSite, 6,
     {{kClockSite, kClockWin, sizeof(kClockWin)}, {0, nullptr, 0}},
     {}, BuildClock, "the rider stands at the first frame of its menu animation"},
    {"animation lookup", "mxbikes.exe+0x21C9D9", kAnimListSite, 7,
     {{kAnimListWinAt, kAnimListWin, sizeof(kAnimListWin)}, {kAnimListNone, kAnimListEnd, sizeof(kAnimListEnd)}},
     {}, BuildAnimList, "the model answered that it has no such animation"},
    {"sound", "mxbikes.exe+0x288C40", kSoundSite, 10,
     {{kSoundSite, kSoundWin, sizeof(kSoundWin)}, {kSoundNone, kSoundEnd, sizeof(kSoundEnd)}},
     {{kSoundSite, 3, 7}, {kSoundCountAt, 3, 7}},
     BuildSound, "the game has no sound channels, so that sound was not played"},
    {"menu model", "mxbikes.exe+0x2453A6", kNodeSite, 8,
     {{kNodeWinAt, kNodeWin, sizeof(kNodeWin)}, {kNodeNone, kNodeNext, sizeof(kNodeNext)}},
     {}, BuildNode, "a part the source model does not have was left out"},
    {"controller", "mxbikes.exe+0x295A68", kPadSite, 8,
     {{kPadSite, kPadWin, sizeof(kPadWin)}, {kPadNext, kPadEnd, sizeof(kPadEnd)}},
     {{kPadSite, 4, 8, true}}, BuildPad, "a game controller that is gone was skipped"},
    {"dash picture", "mxbikes.exe+0x21E1E0", kDashSite, 9,
     {{kDashSite, kDashWin, sizeof(kDashWin)}, {kDashEnd, kDashDone, sizeof(kDashDone)}},
     {}, BuildDash, "a picture that is not in its strip was not drawn"},
    {"bike pictures", "mxbikes.exe+0x1D360", kBikePicSite, 10,
     {{kBikePicLoop, kBikePicWin, sizeof(kBikePicWin)}, {0, nullptr, 0}},
     {}, BuildBikePic, "a bike's picture count was more than it has room for"},
    {"track line", "mxbikes.exe+0x1EC68F", kLineSite, 9,
     {{kLineFn, kLineWin, sizeof(kLineWin)}, {0, nullptr, 0}},
     {{kLineSite + 4, 1, 5}}, BuildLine, "the line asked for is not loaded, answered as a bad number"},
    {"track line id", "mxbikes.exe+0x1EE3A5", kLineIdSite, 6,
     {{kLineIdFn, kLineIdWin, sizeof(kLineIdWin)}, {0, nullptr, 0}},
     {}, BuildLineId, "the line asked for is not loaded, answered as a bad number"},
    {"centre line", "mxbikes.exe+0x1F338D", kCentreSite, 6,
     {{kCentreSite, kCentreWin, sizeof(kCentreWin)}, {kCentreOut, kCentreEnd, sizeof(kCentreEnd)}},
     {}, BuildCentre, "a line with no segments answered the origin"},
};
constexpr size_t kStubCount = sizeof(kStubs) / sizeof(kStubs[0]);
constexpr size_t kSortStub = 0, kSoundStub = 3;

constexpr size_t kCountBase = kStubCount * kSlot;            // uint32 per stub
constexpr size_t kPageBytes = kCountBase + kStubCount * 4;

}  // namespace crashguards
