#include <windows.h>

#include <cstdio>
#include <initializer_list>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    HMODULE m = LoadLibraryExA(argv[1], nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (!m) return std::fprintf(stderr, "LoadLibraryEx failed for %s: %lu\n", argv[1], GetLastError()), 3;
    const auto* base = (const BYTE*)m;
    const auto* nt = (const IMAGE_NT_HEADERS64*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
    for (int dir : {IMAGE_DIRECTORY_ENTRY_TLS, IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT})
        if (nt->OptionalHeader.DataDirectory[dir].VirtualAddress)
            return std::fprintf(stderr, "%s has data directory %d: it can't be locked to a rider\n", argv[1], dir), 4;
    return 0;
}
