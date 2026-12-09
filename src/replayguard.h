// replayguard.h - a replay seek that reads past its recording gets "no such frame".
//
// THE CRASH. Watching a replay, often online right after a burst of riders joined, the game
// goes to desktop: an access violation READING at mxbikes.exe+0x12CD79 or +0x12CDAC (beta21e:
// +0x12CDC9, +0x12CDFC, +0x12CDA0, +0x12CE31, and +0x12C60C..+0x12C874 one call further in).
// 70 reports from 63 riders since 2026-10-15, 68 of them "in a replay" and 59 online, and still
// arriving on 0.63.3. No guard covered it.
//
// WHERE (beta21g). Job 0x12D410 seeks replay `n` (1..10, the slot table at 0xE4B2E0) to a frame:
//   0x12D430  frame < first recorded frame ([obj+0x1B7788]) -> return 1
//   0x12D438  cursor  [obj+0x1B77A8] = saved [obj+0x1B7798]     (byte offset into the recording)
//             frame   [obj+0x1B77AC] = saved [obj+0x1B779C]
//             scratch [obj+0x1B77B0] = saved [obj+0x1B77A0]
//   0x12D461  call 0x12C8F0          ; decode forward from the saved spot to `frame`
//   0x12D466  saved <- cursor, frame; return 0
// The decoder (0x12C8F0, helper 0x12C1A0) walks the recording, base [obj+0x18], one rider
// channel after another ([obj+0x20] riders, 0x8CA0 apart), and every step forward is a count or
// a length read out of the recording itself: `movzx eax, word [cursor]`, then cursor += that.
// None of them is checked against the recording's end ([obj+0x1B777C]) except at frame
// boundaries. One record that does not match the channel it is decoded as sends the cursor off
// into memory, and the next `movzx eax, word [rax+r8]` (0x12CD79) faults. Which record, and why
// it does not match, the reports cannot say: they carry no registers. Riders joining while the
// replay records are the common thread in the trails; that is a lead, not a finding.
//
// WHAT THIS DOES. The seek runs inside a __try. An access violation whose address is in the
// decoder (0x12C1A0 .. 0x12D410, the helper and the decoder, nothing else) is caught; the
// replay's cursor, frame and scratch are put back to the saved spot the seek started from (the
// seek's own first three moves), and the job returns 1, its own answer for a frame it cannot
// give. A replay that faults keeps answering 1 for that frame instead of closing the game. A
// fault anywhere else - memcpy, or code outside the decoder - is not ours and goes on to crash
// as before: unwinding is only safe through frames we know.
//
// What it does not do: the decoder also writes channel slots indexed by values from the
// recording (0x12CD04). A bad record can write before it reads off the end; that is not caught.
//
// Off with `replayguard=0`.
#pragma once
#include <cstddef>
#include <cstdint>
#ifdef _WIN32
#include <windows.h>
#endif

namespace replayguard {

constexpr uint32_t kRvaSeek     = 0x12D410;   // int seek(int replay, int frame, int* out)
constexpr uint32_t kRvaDecodeLo = 0x12C1A0;   // the decoder's helper; the decoder runs on to the seek
constexpr uint32_t kRvaFault    = 0x12CD79;   // movzx eax, word ptr [rax + r8]
constexpr uint32_t kRvaFault2   = 0x12CDAC;   // movzx eax, word ptr [rdx]
constexpr uint32_t kRvaTable    = 0xE4B2E0;   // obj* [10]; the guard decodes it from the seek's lea

constexpr uint32_t kCursor = 0x1B77A8, kFrame = 0x1B77AC, kScratch = 0x1B77B0;
constexpr uint32_t kSaved  = 0x1B7798;        // cursor, frame, scratch as the last seek left them

// 0x12D410 .. 0x12D466: entry to the decoder call.
constexpr uint8_t kSeekBytes[] = {
    0x40, 0x53,                                     // push rbx
    0x48, 0x83, 0xec, 0x20,                         // sub rsp, 0x20
    0xff, 0xc9,                                     // dec ecx
    0x83, 0xf9, 0x09,                               // cmp ecx, 9
    0x77, 0x6b,                                     // ja fail
    0x48, 0x8d, 0x1d, 0xbc, 0xde, 0xd1, 0x00,       // lea rbx, [rip + table]      (+0x0D)
    0x48, 0x63, 0xc1,                               // movsxd rax, ecx
    0x48, 0x8b, 0x1c, 0xc3,                         // mov rbx, [rbx + rax*8]
    0x48, 0x85, 0xdb,                               // test rbx, rbx
    0x74, 0x58,                                     // je fail
    0x3b, 0x93, 0x88, 0x77, 0x1b, 0x00,             // cmp edx, [rbx + 0x1B7788]
    0x7c, 0x50,                                     // jl fail
    0x8b, 0x83, 0x98, 0x77, 0x1b, 0x00,             // mov eax, [rbx + 0x1B7798]
    0x48, 0x8b, 0xcb,                               // mov rcx, rbx
    0x89, 0x83, 0xa8, 0x77, 0x1b, 0x00,             // mov [rbx + 0x1B77A8], eax
    0x8b, 0x83, 0x9c, 0x77, 0x1b, 0x00,             // mov eax, [rbx + 0x1B779C]
    0x89, 0x83, 0xac, 0x77, 0x1b, 0x00,             // mov [rbx + 0x1B77AC], eax
    0x48, 0x8b, 0x83, 0xa0, 0x77, 0x1b, 0x00,       // mov rax, [rbx + 0x1B77A0]
    0x48, 0x89, 0x83, 0xb0, 0x77, 0x1b, 0x00,       // mov [rbx + 0x1B77B0], rax
    0xe8, 0x8a, 0xf4, 0xff, 0xff,                   // call 0x12C8F0
};
constexpr size_t kSeekLen   = sizeof(kSeekBytes);
constexpr size_t kSeekLeaAt = 0x0D;

/// Whether a fault is the one this guard answers: an access violation inside [lo, hi).
inline bool Catches(uint32_t code, uintptr_t at, uintptr_t lo, uintptr_t hi) {
    return code == 0xC0000005u && at >= lo && at < hi;
}

/// The seek's own first moves: cursor, frame and scratch back to the saved spot.
inline void Rewind(uint8_t* obj) {
    for (uint32_t i = 0; i < 16; ++i) obj[kCursor + i] = obj[kSaved + i];
}

#ifdef _WIN32
/// Runs `seek`. An access violation inside [lo, hi) unwinds back here: `*at` gets its address
/// and the answer is 1. Any other exception goes on as if this frame were not here. No C++
/// objects in this frame: SEH unwinds it.
template <class Seek>
int CallCatching(Seek seek, int replay, int frame, int* out, uintptr_t lo, uintptr_t hi, uintptr_t* at) {
    __try {
        return seek(replay, frame, out);
    } __except (Catches(GetExceptionCode(),
                        (uintptr_t)GetExceptionInformation()->ExceptionRecord->ExceptionAddress, lo, hi)
                    ? (*at = (uintptr_t)GetExceptionInformation()->ExceptionRecord->ExceptionAddress,
                       EXCEPTION_EXECUTE_HANDLER)
                    : EXCEPTION_CONTINUE_SEARCH) {
        return 1;
    }
}
#endif

}  // namespace replayguard
