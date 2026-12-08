// selfupdate::Swap (src/selfupdate.h): a new file takes the place of one this process runs from,
// and a swap that can't finish leaves the old file where it was.

#include "../src/selfupdate.h"

#include <cstdio>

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

static std::string Read(const std::string& path) {
    std::string s;
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") || !f) return s;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
    std::fclose(f);
    return s;
}

static void Write(const std::string& path, const std::string& text) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") || !f) return;
    std::fwrite(text.data(), 1, text.size(), f);
    std::fclose(f);
}

static bool Exists(const std::string& path) { return GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

int main() {
    char tmp[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    const std::string dir = std::string(tmp) + "selfupdate_test\\";
    CreateDirectoryA(dir.c_str(), nullptr);
    const std::string self = dir + "animate.dlo", fresh = self + ".new", old = self + ".old";
    auto clean = [&] { for (const std::string* p : {&self, &fresh, &old}) DeleteFileA(p->c_str()); };

    // A loaded image: overwriting it fails, so Swap renames it aside first.
    {
        clean();
        char exe[MAX_PATH];
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        CopyFileA(exe, self.c_str(), FALSE);
        const std::string before = Read(self);
        HMODULE m = LoadLibraryExA(self.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
        CHECK(m, "the copy loads as an image (error %lu)", GetLastError());
        CHECK(!CopyFileA(exe, self.c_str(), FALSE), "a loaded image can't be overwritten");
        Write(fresh, "new version");
        CHECK(selfupdate::Swap(self, fresh), "swap over the loaded image (error %lu)", GetLastError());
        CHECK(Read(self) == "new version", "the new file is in place");
        CHECK(Read(old) == before, "the running image is kept aside as .old");
        CHECK(!Exists(fresh), "nothing left at .new");
        if (m) FreeLibrary(m);
    }

    // The new file can't move in: the old one goes back.
    {
        clean();
        Write(self, "old version");
        CHECK(!selfupdate::Swap(self, fresh), "no new file: swap fails");
        CHECK(Read(self) == "old version", "the old file is back in place");
        CHECK(!Exists(old), "no .old left behind");
    }

    // The old file can't be renamed (open without share-delete): nothing moves.
    {
        clean();
        Write(self, "old version");
        Write(fresh, "new version");
        HANDLE h = CreateFileA(self.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(!selfupdate::Swap(self, fresh), "a locked file: swap fails");
        CloseHandle(h);
        CHECK(Read(self) == "old version", "the old file is untouched");
        CHECK(Read(fresh) == "new version", "the new file is still at .new");
    }

    clean();
    RemoveDirectoryA(dir.c_str());
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("selfupdate: all passed\n");
    return 0;
}
