// spillmem.h - the game asks Windows for memory, gets none, and closes. This finds it some.
//
// THE CRASHES. MX Bikes takes all its memory through three small functions (malloc +0x15AE80,
// realloc +0x15AEA0, free +0x15AED0; over 600 callers) and hardly any caller looks at the answer.
// When Windows has no more to give, malloc returns NULL and the next line writes to address 0:
//   MSVCR90.dll+0x1E359   memcpy/memset into the block (reading a file, a model, a texture)
//   mxbikes.exe+0x257EF6  the first write into a new texture's chain
//   mxbikes.exe+0x25619F, +0x256170, +0x142750, +0x144DA8   other steps of the same texture load
//   mxbikes.exe+0x2697E0  shrinking an image that was never unpacked
// What runs out is not RAM but the "commit" limit: RAM plus page file. A PC with a small or
// switched-off page file and a big track or a folder of 4K bikes gets there with RAM to spare.
//
// WHAT THIS DOES. Only when the game's own malloc or realloc has just failed:
//   1. the block is taken from a temporary file mapped into memory. Windows does not count those
//      pages against the limit, because they have a file of their own to go to. Small blocks share
//      one 64 MB file, a big one gets its own. The files are deleted by Windows when they are
//      closed, also when the game is killed. A drive that would be left with under 2 GB is not used.
//   2. if that does not work either, the game waits a moment and asks again, a few times: a
//      browser or an antivirus often gives memory back within a second.
// Free and realloc know the blocks that came from here. A game that never runs out runs exactly
// the code it ran before, plus one test of a counter per free.
//
// What it does not do: a PC with no commit left and no disk space left still closes the game, and
// a DLL the game loads (the graphics driver, a plugin) has its own allocator.
//
// OFF unless `memguard=1`. Its game test (Dec 27, a memory limit on the whole game) failed: at the
// limit the temporary file could not always be opened, and when it could, the graphics driver ran
// out next and the game hung instead of closing. No Win32 here: tests/spillmem_test.cpp runs the whole thing on a fake.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace spillmem {

constexpr uint32_t kMallocFn = 0x15AE80, kReallocFn = 0x15AEA0, kFreeFn = 0x15AED0;
constexpr uint8_t kMallocWin[] = {
    0x89, 0x4c, 0x24, 0x08,                    // mov [rsp+8], ecx        int size
    0x48, 0x83, 0xec, 0x28,                    // sub rsp, 0x28
    0x48, 0x63, 0x4c, 0x24, 0x30,              // movsxd rcx, dword [rsp+0x30]
    0xe8, 0x86, 0x02, 0x15, 0x00,              // call malloc
};
constexpr uint8_t kReallocWin[] = {
    0x89, 0x54, 0x24, 0x10,                    // mov [rsp+0x10], edx     int size
    0x48, 0x89, 0x4c, 0x24, 0x08,              // mov [rsp+8], rcx
    0x48, 0x83, 0xec, 0x28,                    // sub rsp, 0x28
    0x48, 0x63, 0x54, 0x24, 0x38,              // movsxd rdx, dword [rsp+0x38]
    0x48, 0x8b, 0x4c, 0x24, 0x30,              // mov rcx, [rsp+0x30]
    0xe8, 0xf2, 0x06, 0x15, 0x00,              // call realloc
};
constexpr uint8_t kFreeWin[] = {
    0x48, 0x89, 0x4c, 0x24, 0x08,              // mov [rsp+8], rcx
    0x48, 0x83, 0xec, 0x28,                    // sub rsp, 0x28
    0x48, 0x8b, 0x4c, 0x24, 0x30,              // mov rcx, [rsp+0x30]
    0xe8, 0x2f, 0x02, 0x15, 0x00,              // call free
};

constexpr size_t   kChunk      = 64u << 20;    // the file small blocks share
constexpr size_t   kHead       = 16;           // before each block: its size
constexpr int      kMaxFiles   = 64;
constexpr uint64_t kKeepFree   = 2ull << 30;   // what must stay free on the drive
constexpr int      kTries      = 10;
constexpr uint32_t kWaitMs     = 50;
constexpr uint32_t kWaitBudget = 5000;         // waited in vain this long: stop waiting until memory is back

inline bool DiskOk(uint64_t freeBytes, uint64_t want) { return freeBytes >= kKeepFree && freeBytes - kKeepFree >= want; }

/// The game's allocator with somewhere else to go. `Os` supplies:
///   void* Malloc(int), Realloc(void*, int); void Free(void*)     the game's own
///   size_t Size(void*)                                           of a block of its heap, 0 if unknown
///   void* Map(size_t bytes, int slot); void Unmap(void*, int slot)   a mapped temporary file
///   void Lock(), Unlock(); void Sleep(uint32_t ms)
template <class Os>
class Allocator {
public:
    explicit Allocator(Os& os) : os_(os) {}

    void* Malloc(int n) {
        void* p = os_.Malloc(n);
        return p || n <= 0 ? p : Rescue(n);
    }

    void* Realloc(void* old, int n) {
        const size_t mine = SizeOf(old);
        if (!mine) {
            void* p = os_.Realloc(old, n);
            if (p || n <= 0) return p;          // n 0 frees it; a negative size is the game's mistake, not a shortage
            if (!old) return Rescue(n);
            const size_t had = os_.Size(old);   // realloc failed: `old` is still there
            if (!had) return nullptr;
            void* to = Rescue(n);
            if (!to) return nullptr;
            std::memcpy(to, old, had < (size_t)n ? had : (size_t)n);
            os_.Free(old);
            return to;
        }
        if (n <= 0) { if (n == 0) Free(old); return nullptr; }
        if ((size_t)n <= mine) return old;
        void* to = Malloc(n);
        if (!to) return nullptr;
        std::memcpy(to, old, mine);
        Free(old);
        return to;
    }

    void Free(void* p) {
        if (!live_.load(std::memory_order_acquire) || !Release(p)) os_.Free(p);
    }

    /// The size a block of ours was asked for; 0 when it is not ours.
    size_t SizeOf(void* p) {
        if (!p || !live_.load(std::memory_order_acquire)) return 0;
        os_.Lock();
        size_t n = 0;
        if (Find(p) >= 0) std::memcpy(&n, (uint8_t*)p - kHead, sizeof(n));
        os_.Unlock();
        return n;
    }

    // For the log, read from the frame tick.
    uint32_t Spilled() const { return spilled_.load(std::memory_order_relaxed); }
    uint32_t Waited()  const { return waited_.load(std::memory_order_relaxed); }
    uint32_t Failed()  const { return failed_.load(std::memory_order_relaxed); }
    uint32_t Live()    const { return live_.load(std::memory_order_relaxed); }
    uint64_t Mapped()  const { return mapped_.load(std::memory_order_relaxed); }
    int      LastSize() const { return last_.load(std::memory_order_relaxed); }

private:
    struct File { uint8_t* base; size_t cap, used; uint32_t live; };

    void* Rescue(int n) {
        last_.store(n, std::memory_order_relaxed);
        if (void* p = Spill((size_t)n)) {
            spilled_.fetch_add(1, std::memory_order_relaxed);
            return p;
        }
        for (int i = 0; i < kTries && inVain_.load(std::memory_order_relaxed) < kWaitBudget; ++i) {
            os_.Sleep(kWaitMs);
            if (void* p = os_.Malloc(n)) {
                inVain_.store(0, std::memory_order_relaxed);
                waited_.fetch_add(1, std::memory_order_relaxed);
                return p;
            }
            inVain_.fetch_add(kWaitMs, std::memory_order_relaxed);
        }
        failed_.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }

    void* Spill(size_t n) {
        const size_t need = kHead + ((n + 15) & ~(size_t)15);
        os_.Lock();
        int at = -1, spare = -1;
        for (int i = 0; i < kMaxFiles && at < 0; ++i) {
            const File& f = files_[i];
            if (!f.base) { if (spare < 0) spare = i; }
            else if (f.cap - f.used >= need) at = i;
        }
        if (at < 0 && spare >= 0) {
            const size_t cap = need > kChunk ? need : kChunk;
            if (void* base = os_.Map(cap, spare)) {
                files_[spare] = File{(uint8_t*)base, cap, 0, 0};
                mapped_.fetch_add(cap, std::memory_order_relaxed);
                at = spare;
            }
        }
        uint8_t* p = nullptr;
        if (at >= 0) {
            File& f = files_[at];
            p = f.base + f.used + kHead;
            std::memcpy(p - kHead, &n, sizeof(n));
            f.used += need;
            ++f.live;
            live_.fetch_add(1, std::memory_order_release);
        }
        os_.Unlock();
        return p;
    }

    int Find(const void* p) const {
        const uint8_t* b = (const uint8_t*)p;
        for (int i = 0; i < kMaxFiles; ++i)
            if (files_[i].base && b >= files_[i].base + kHead && b < files_[i].base + files_[i].used) return i;
        return -1;
    }

    bool Release(void* p) {
        os_.Lock();
        const int i = p ? Find(p) : -1;
        if (i >= 0) {
            File& f = files_[i];
            live_.fetch_sub(1, std::memory_order_release);
            if (--f.live == 0) {                 // the last block in it: the file goes, and its disk space
                mapped_.fetch_sub(f.cap, std::memory_order_relaxed);
                os_.Unmap(f.base, i);
                f = File{};
            }
        }
        os_.Unlock();
        return i >= 0;
    }

    Os& os_;
    File files_[kMaxFiles] = {};
    std::atomic<uint32_t> live_{0}, spilled_{0}, waited_{0}, failed_{0}, inVain_{0};
    std::atomic<uint64_t> mapped_{0};
    std::atomic<int> last_{0};
};

}  // namespace spillmem
