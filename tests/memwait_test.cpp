// memwait.h: the game's allocator when Windows has no memory left for a moment, on a fake heap.

#include "../src/memwait.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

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

using namespace memwait;

struct FakeOs {
    std::map<void*, size_t> heap;
    uint64_t now = 1000, fullUntil = 0;     // no memory before this moment
    int sleeps = 0, asked = 0, wrong = 0;

    void* Malloc(int n) {
        ++asked;
        if (n < 0 || now < fullUntil) return nullptr;
        void* p = std::malloc((size_t)n + 1);
        heap[p] = (size_t)n;
        return p;
    }
    void* Realloc(void* old, int n) {
        if (!old) return Malloc(n);
        if (!heap.count(old)) { ++wrong; return nullptr; }
        if (n == 0) { ++asked; Free(old); return nullptr; }
        void* p = Malloc(n);
        if (!p) return nullptr;
        std::memcpy(p, old, heap[old] < (size_t)n ? heap[old] : (size_t)n);
        Free(old);
        return p;
    }
    void Free(void* p) { if (!heap.erase(p)) { ++wrong; return; } std::free(p); }
    void Sleep(uint32_t ms) { ++sleeps; now += ms; }
    uint64_t Now() { return now; }
};

static void TestPlenty() {
    FakeOs os; Allocator<FakeOs> a(os);
    void* p = a.Realloc(a.Malloc(100), 200);
    CHECK(p && os.heap[p] == 200 && os.asked == 2, "one call each");
    CHECK(a.Malloc(-5) == nullptr && a.Realloc(p, -5) == nullptr && os.heap.count(p), "a negative size fails as before");
    CHECK(a.Realloc(p, 0) == nullptr && os.heap.empty() && os.wrong == 0, "realloc to 0 frees, once");
    void* z = a.Malloc(0);
    CHECK(z != nullptr, "malloc(0) is the game's own answer");
    os.Free(z);
    CHECK(os.sleeps == 0 && a.Waited() == 0 && a.Failed() == 0, "never waited");
}

static void TestComesBack() {
    FakeOs os; Allocator<FakeOs> a(os);
    os.fullUntil = os.now + 130;
    void* p = a.Malloc(64);
    CHECK(p && os.sleeps == 3 && a.Waited() == 1 && a.Failed() == 0 && a.LastSize() == 64, "after 150 ms (%d waits)", os.sleeps);
    std::memset(p, 7, 64);
    os.fullUntil = os.now + 470; os.sleeps = 0;
    void* q = a.Realloc(p, 5000);
    CHECK(q && os.sleeps == 10 && a.Waited() == 2 && a.LastSize() == 5000, "the tenth try counts (%d waits)", os.sleeps);
    for (int i = 0; i < 64; ++i) CHECK(((uint8_t*)q)[i] == 7, "byte %d kept", i);
    os.fullUntil = os.now + 40;
    void* r = a.Realloc(nullptr, 10);
    CHECK(r && a.Waited() == 3, "realloc of nothing waits too");
    os.Free(q); os.Free(r);
    CHECK(os.heap.empty() && os.wrong == 0, "nothing left over");
}

static void TestStaysAway() {
    FakeOs os; Allocator<FakeOs> a(os);
    void* p = a.Malloc(64);
    os.fullUntil = ~0ull;
    CHECK(a.Malloc(64) == nullptr && os.sleeps == kTries && a.Failed() == 1, "half a second, then the old answer");
    CHECK(a.Realloc(p, 128) == nullptr && os.heap.count(p) && os.heap[p] == 64, "a realloc that fails leaves the block alone");
    for (int i = 0; i < 1000; ++i) a.Malloc(64);
    CHECK(os.sleeps * kWaitMs == kWaitBudget && a.Failed() == 1002, "five seconds in all, then at once (%d waits)", os.sleeps);

    // The limit is lifted, and reached again a while later: it waits again.
    os.fullUntil = 0;
    void* q = a.Malloc(8);
    os.now += kRestMs; os.sleeps = 0; os.fullUntil = os.now + 60;
    void* r = a.Malloc(8);
    CHECK(q && r && os.sleeps == 2 && a.Waited() == 1, "waits again after a minute (%d waits)", os.sleeps);
    os.Free(p); os.Free(q); os.Free(r);
}

int main() {
    TestPlenty(); TestComesBack(); TestStaysAway();
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("memwait: all checks passed\n");
    return 0;
}
