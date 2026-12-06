#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

struct GameOffsets;

namespace hookutil {

using LogFn = void (*)(const char*, ...);

void SetLog(LogFn log);
void SetUnloadingFlag(const std::atomic<bool>* unloading);
void SetGameContext(uintptr_t game_base, const GameOffsets* game);

int SafeReadInt(const int* p);
size_t SafeReadBytes(const char* p, char* out, size_t cap);
bool SafeCopyStr(const void* p, char* out, size_t cap);
bool MatchAt(const uint8_t* p, const char* pat, const char* mask);
bool GetExecRange(uintptr_t base, uint8_t** begin, uint8_t** end);
uint8_t* PatternScan(uint8_t* begin, uint8_t* end, const char* pat, const char* mask);
void* AllocNear(uintptr_t site, size_t size, unsigned long protect);
bool InstallHook(void* target, void* detour, void** original, const char* name);

// Waits for SteamStub to expose the scanner's code and returns where it is, or 0. Call it
// before Code(): no site can be found until then.
uintptr_t WaitForScanner(unsigned long timeout_ms);

// Where code RVA `rva` (offsets.h: beta21g) is in the running build. The function holding it
// is found by its bytes (aob.h) and the RVA keeps its distance from that function's start.
// 0 - logged - when that function is not in this build, or when no line of
// tools/aob/sites.txt covers it: the caller leaves its hook off.
uintptr_t Code(uintptr_t rva);

// Whether the n bytes at code RVA `rva` are `want` (beta21g's bytes there), not counting the
// rel32s, RIP displacements and absolutes, which differ in any build where the code moved.
bool CodeMatches(uintptr_t rva, const void* want, size_t n);

}  // namespace hookutil
