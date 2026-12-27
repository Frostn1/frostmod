// spillmem.h: the game's allocator when Windows has no memory left, on a fake heap and fake files.

#include "../src/spillmem.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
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

using namespace spillmem;

struct FakeOs {
    std::map<void*, size_t> heap;
    std::map<int, void*> files;
    bool full = false, disk = true;
    int fullFor = -1;            // memory comes back after this many more tries
    int sleeps = 0, maps = 0, wrongFrees = 0, locked = 0;
    bool NoMemory() { if (full && fullFor >= 0 && fullFor-- == 0) full = false; return full; }
    void* Malloc(int n) {
        if (n < 0 || NoMemory()) return nullptr;
        void* p = std::malloc((size_t)n + 1);
        heap[p] = (size_t)n;
        return p;
    }
    void* Realloc(void* old, int n) {
        if (!old) return Malloc(n);
        if (!heap.count(old)) { ++wrongFrees; return nullptr; }
        if (n == 0) { Free(old); return nullptr; }
        void* p = Malloc(n);
        if (!p) return nullptr;
        std::memcpy(p, old, heap[old] < (size_t)n ? heap[old] : (size_t)n);
        Free(old);
        return p;
    }
    void Free(void* p) {
        if (!p) return;
        if (!heap.erase(p)) { ++wrongFrees; return; }
        std::free(p);
    }
    size_t Size(void* p) { return heap.count(p) ? heap[p] : 0; }
    void* Map(size_t n, int slot) {
        if (!disk) return nullptr;
        CHECK(!files.count(slot), "slot %d taken twice", slot);
        ++maps;
        return files[slot] = std::malloc(n);
    }
    void Unmap(void* p, int slot) {
        CHECK(files.count(slot) && files[slot] == p, "slot %d let go of its own file", slot);
        std::free(p);
        files.erase(slot);
    }
    void Lock() { CHECK(locked++ == 0, "not taken twice"); }
    void Unlock() { --locked; }
    void Sleep(uint32_t) { ++sleeps; }
};

static void Fill(void* p, int n, uint8_t v) { std::memset(p, v, (size_t)n); }
static bool Is(const void* p, int n, uint8_t v) {
    for (int i = 0; i < n; ++i) if (((const uint8_t*)p)[i] != v) return false;
    return true;
}

static void TestPlenty() {
    FakeOs os; Allocator<FakeOs> a(os);
    void* p = a.Malloc(100);
    p = a.Realloc(p, 200);
    CHECK(p && os.Size(p) == 200, "the game's own heap");
    a.Free(p); a.Free(nullptr);
    CHECK(a.Malloc(-5) == nullptr && os.sleeps == 0, "a negative size fails as before, at once");
    CHECK(os.maps == 0 && os.heap.empty() && os.wrongFrees == 0 && a.Spilled() == 0, "nothing of ours touched");
}

static void TestSpill() {
    FakeOs os; Allocator<FakeOs> a(os);
    void* before = a.Malloc(1000); Fill(before, 1000, 7);
    os.full = true;
    void* p = a.Malloc(5000); void* q = a.Malloc(1);
    CHECK(p && q && os.maps == 1 && a.Live() == 2 && a.Spilled() == 2 && a.Mapped() == kChunk, "both from one file");
    CHECK(((uintptr_t)p & 15) == 0 && ((uintptr_t)q & 15) == 0, "aligned as malloc's are");
    CHECK(a.SizeOf(p) == 5000 && a.SizeOf(q) == 1 && a.SizeOf(before) == 0, "sizes");
    Fill(p, 5000, 1); Fill(q, 1, 2);
    void* big = a.Malloc((int)kChunk + 5);
    CHECK(big && os.maps == 2, "a big one gets its own");
    void* r = a.Realloc(before, 3000);              // the heap's block moves over
    CHECK(r && Is(r, 1000, 7) && a.SizeOf(r) == 3000 && os.heap.empty(), "contents kept, the old block freed");
    CHECK(a.Realloc(r, 2000) == r, "smaller: stays");
    void* s = a.Realloc(p, 9000);
    CHECK(s != p && Is(s, 5000, 1) && Is(q, 1, 2), "grown in the file");
    os.full = false;                                // memory is back
    void* t = a.Realloc(s, 20000);
    CHECK(t && os.Size(t) == 20000 && Is(t, 5000, 1), "and back to the heap");
    a.Free(q); a.Free(r); a.Free(big);
    CHECK(a.Live() == 0 && os.files.empty() && a.Mapped() == 0, "every file is let go with its last block");
    CHECK(a.Realloc(t, 0) == nullptr && os.heap.empty(), "realloc to 0 frees");
    os.full = true;
    void* z = a.Malloc(10);
    CHECK(a.Realloc(z, 0) == nullptr && a.Live() == 0 && os.files.empty(), "ours too");
    CHECK(os.wrongFrees == 0 && os.sleeps == 0, "no block went to the wrong heap, no waiting");
}

static void TestWait() {
    FakeOs os; Allocator<FakeOs> a(os);
    os.disk = false; os.full = true; os.fullFor = 3;
    void* p = a.Malloc(64);
    CHECK(p && os.sleeps == 3 && a.Waited() == 1 && a.Failed() == 0, "memory came back while it waited (%d)", os.sleeps);
    os.full = true; os.fullFor = -1; os.sleeps = 0;
    int nulls = 0;
    for (int i = 0; i < 100; ++i) nulls += a.Malloc(64) == nullptr;
    CHECK(nulls == 100 && os.sleeps * (int)kWaitMs == (int)kWaitBudget, "waits %d times in all, then gives up at once", os.sleeps);
    CHECK(a.Realloc(p, 128) == nullptr && os.Size(p) == 64, "a realloc that fails leaves the block alone");
    a.Free(p);
}

static void TestFiles() {
    FakeOs os; Allocator<FakeOs> a(os);
    os.full = true;
    std::vector<void*> v;
    for (int i = 0; i < 40; ++i) v.push_back(a.Malloc(10 << 20));   // six to a file
    CHECK(os.maps == 7 && a.Live() == 40, "%d files", os.maps);
    for (size_t i = 0; i < v.size(); ++i) for (size_t j = 0; j < i; ++j) {
        const intptr_t d = (uint8_t*)v[i] - (uint8_t*)v[j];
        CHECK(d >= (10 << 20) || -d >= (10 << 20), "no two blocks overlap");
    }
    for (void* p : v) a.Free(p);
    CHECK(os.files.empty(), "all gone");
    CHECK(DiskOk(kKeepFree + 10, 10) && !DiskOk(kKeepFree + 9, 10) && !DiskOk(5, 0) && !DiskOk(kKeepFree, ~0ull), "the drive keeps 2 GB");
}

/// Memory comes and goes under a long run of random calls: every block keeps its bytes.
static void TestMany() {
    FakeOs os; Allocator<FakeOs> a(os);
    std::mt19937 rng(1);
    struct B { void* p; int n; uint8_t v; };
    std::vector<B> live;
    for (int step = 0; step < 20000; ++step) {
        if (rng() % 50 == 0) os.full = !os.full;
        const int what = (int)(rng() % 3);
        if (what == 0 || live.empty()) {
            const int n = 1 + (int)(rng() % 3000);
            void* p = a.Malloc(n);
            CHECK(p, "found some");
            live.push_back({p, n, (uint8_t)step});
            Fill(p, n, (uint8_t)step);
        } else {
            const size_t i = rng() % live.size();
            B& b = live[i];
            if (!Is(b.p, b.n, b.v)) { CHECK(false, "step %d: a block changed", step); return; }
            if (what == 1) {
                const int n = 1 + (int)(rng() % 6000);
                b.p = a.Realloc(b.p, n);
                const int keep = n < b.n ? n : b.n;
                if (!b.p || !Is(b.p, keep, b.v)) { CHECK(false, "step %d: realloc lost bytes", step); return; }
                b.n = n; Fill(b.p, n, b.v);
            } else {
                a.Free(b.p);
                live[i] = live.back(); live.pop_back();
            }
        }
    }
    for (B& b : live) { CHECK(Is(b.p, b.n, b.v), "still whole"); a.Free(b.p); }
    CHECK(os.heap.empty() && os.files.empty() && os.wrongFrees == 0 && a.Live() == 0, "and nothing is left over");
}

int main() {
    TestPlenty(); TestSpill(); TestWait(); TestFiles(); TestMany();
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("spillmem: all checks passed\n");
    return 0;
}
