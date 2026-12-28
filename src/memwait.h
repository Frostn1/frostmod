// memwait.h - the game asks Windows for memory, gets none, and closes. This asks again first.
//
// THE CRASHES. MX Bikes takes most of its memory through two small functions (malloc +0x15AE80,
// realloc +0x15AEA0) and hardly any caller looks at the answer. When Windows has no more to give,
// malloc returns NULL and the next line uses address 0:
//   MSVCR90.dll+0x1E359, +0x1E2ED   memcpy/memset into the block (a file, a model, a texture)
//   mxbikes.exe+0x257EF6  the first write into a new texture's chain
//   mxbikes.exe+0x25619F, +0x256170, +0x142750, +0x144DA8   other steps of the same texture load
//   mxbikes.exe+0x2697E0  shrinking an image that was never unpacked
// What runs out is not RAM but the "commit" limit: RAM plus page file.
//
// WHAT THIS DOES. Windows makes its page file bigger when the limit is reached, but not before the
// request that reached it has already failed. A moment later the same request works. So when the
// game's malloc or realloc has just failed, wait 50 ms and ask again, up to ten times. A game that
// never runs out runs the code it ran before.
//
// What it does not do: with a page file of a fixed size, or none, that is full, nothing comes back
// and the game still closes, half a second later. It also covers only these two functions, not what
// the graphics driver or a plugin allocates for itself.
//
// An earlier version put the blocks in temporary files instead. In the game (Dec 27, a memory limit
// on the whole process) the graphics driver then ran out next, and the game hung for two minutes
// where it used to close at once. That is why it only waits now.
//
// No Win32 here: tests/memwait_test.cpp runs it on a fake.
#pragma once
#include <atomic>
#include <cstdint>

namespace memwait {

constexpr uint32_t kMallocFn = 0x15AE80, kReallocFn = 0x15AEA0;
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
constexpr int      kTries      = 10;
constexpr uint32_t kWaitMs     = 50;
constexpr uint32_t kWaitBudget = 5000;         // waited in vain this long: fail at once, as the game always did
constexpr uint64_t kRestMs     = 60000;        // and try waiting again after this

/// The game's malloc and realloc with a second chance. `Os` supplies:
///   void* Malloc(int), Realloc(void*, int)     the game's own
///   void Sleep(uint32_t ms); uint64_t Now()    milliseconds
template <class Os>
class Allocator {
public:
    explicit Allocator(Os& os) : os_(os) {}

    void* Malloc(int n) {
        void* p = os_.Malloc(n);
        return p || n <= 0 ? p : Again(n, [&] { return os_.Malloc(n); });
    }

    void* Realloc(void* old, int n) {
        void* p = os_.Realloc(old, n);
        // n 0 has freed `old`, a negative size is the game's mistake. Any other failure leaves `old` as it was.
        return p || n <= 0 ? p : Again(n, [&] { return os_.Realloc(old, n); });
    }

    // For the log, read from the frame tick.
    uint32_t Waited()   const { return waited_.load(std::memory_order_relaxed); }
    uint32_t Failed()   const { return failed_.load(std::memory_order_relaxed); }
    int      LastSize() const { return last_.load(std::memory_order_relaxed); }

private:
    template <class Ask>
    void* Again(int n, Ask ask) {
        last_.store(n, std::memory_order_relaxed);
        if (inVain_.load(std::memory_order_relaxed) >= kWaitBudget &&
            os_.Now() - gaveUp_.load(std::memory_order_relaxed) >= kRestMs)
            inVain_.store(0, std::memory_order_relaxed);
        for (int i = 0; i < kTries && inVain_.load(std::memory_order_relaxed) < kWaitBudget; ++i) {
            os_.Sleep(kWaitMs);
            if (void* p = ask()) {
                inVain_.store(0, std::memory_order_relaxed);
                waited_.fetch_add(1, std::memory_order_relaxed);
                return p;
            }
            if (inVain_.fetch_add(kWaitMs, std::memory_order_relaxed) + kWaitMs >= kWaitBudget)
                gaveUp_.store(os_.Now(), std::memory_order_relaxed);
        }
        failed_.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }

    Os& os_;
    std::atomic<uint32_t> waited_{0}, failed_{0}, inVain_{0};
    std::atomic<uint64_t> gaveUp_{0};
    std::atomic<int> last_{0};
};

}  // namespace memwait
