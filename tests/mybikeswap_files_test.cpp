// My Bike Swap's entries on disk (Prepare in src/mybikeswap.cpp): the whole plugin, on a stand-in for the game's
// memory and a mods folder of its own. A swap has to come back at every game start, whatever the last one left behind.
#include "../src/mybikeswap.cpp"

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

static std::string g_root;
static const char* const kBike = "MX1OEM_2023_KTM_450_SX-F";

static std::string Read(const std::string& path) {
    std::string s;
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") || !f) return "(none)";
    char b[256];
    for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) s.append(b, n);
    fclose(f);
    return s;
}

// The next game start: true when the KTM's swap is ready.
static bool Start() {
    g_swaps.clear();
    Prepare(g_root + "\\", g_root + "\\", g_root + "\\mybikeswap.ini");
    return g_swaps.size() == 1 && g_swaps[0].bike == kBike;
}

static std::string Entry() {
    for (const std::string& d : List(g_bikes, true)) if (!_strnicmp(d.c_str(), kPrefix, strlen(kPrefix))) return g_bikes + "\\" + d;
    return "";
}

int main() {
    char tmp[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    g_root = std::string(tmp) + "mybikeswap_files_test_" + std::to_string(GetCurrentProcessId());
    const std::string swap = g_root + "\\My Bike Swap\\" + kBike, paint = swap + "\\paints\\Factory.pnt";
    for (const std::string& d : {g_root, g_root + "\\mods", g_root + "\\mods\\bikes", g_root + "\\My Bike Swap", swap, swap + "\\paints"})
        CreateDirectoryA(d.c_str(), nullptr);
    WriteText(swap + "\\model.edf", "the swap");
    WriteText(paint, "a paint");

    mz_zip_archive z{};
    bool zip = mz_zip_writer_init_file(&z, (g_root + "\\bikes.pkz").c_str(), 0);
    for (const char* ext : {"ini", "cfg", "geom", "engn"})
        zip = zip && mz_zip_writer_add_mem(&z, (std::string(kBase) + "250xf." + ext).c_str(), "name = 250\r\ndefault = x\r\n", 25, 0);
    CHECK(zip && mz_zip_writer_finalize_archive(&z), "bikes.pkz made");
    mz_zip_writer_end(&z);

    // The game's bike list with one bike in it. RVA_RELOAD_MODS stays empty: mods is in the save folder.
    g_base = (uintptr_t)VirtualAlloc(nullptr, 0x1100000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    static char list[mxb::BIKE_STRIDE];
    strcpy_s(list + mxb::BIKE_FOLDER, 64, kBike);
    *(int*)(g_base + mxb::RVA_BIKE_COUNT) = 1;
    *(uintptr_t*)(g_base + mxb::RVA_BIKE_LIST) = (uintptr_t)list;

    CHECK(Start(), "the first start finds the swap");
    CHECK(Start(), "and so does the next");
    CHECK(Read(Entry() + "\\paints\\Factory.pnt") == "a paint", "its paint is in the entry");

    // A read-only paint, as some zips unpack them.
    SetFileAttributesA(paint.c_str(), FILE_ATTRIBUTE_READONLY);
    CHECK(Start(), "a start with a read-only paint");
    CHECK(Start(), "a read-only paint doesn't cost the swap at the next start");
    CHECK(Start(), "nor at any later one");
    CHECK(Read(paint) == "a paint", "the rider's own paint is untouched");

    // What 1.0.5 and older left of an entry with one: the paint still linked in, the marker gone.
    const std::string entry = Entry();
    Remove(entry);
    CreateDirectoryA(entry.c_str(), nullptr);
    CreateDirectoryA((entry + "\\paints").c_str(), nullptr);
    SetFileAttributesA(paint.c_str(), FILE_ATTRIBUTE_READONLY);
    CHECK(CreateHardLinkA((entry + "\\paints\\Factory.pnt").c_str(), paint.c_str(), nullptr), "linked");
    CHECK(Start(), "an entry an older version left stuck is taken back");
    CHECK(Read(paint) == "a paint", "the rider's own paint is still there");

    // The game closed while the entry was being made: some files, no marker yet.
    Remove(entry);
    CreateDirectoryA(entry.c_str(), nullptr);
    WriteText(entry + "\\250xf.geom", "half");
    CHECK(Start(), "an entry cut short is made again");

    // Somebody else's folder under that name is left alone.
    Remove(entry);
    CreateDirectoryA(entry.c_str(), nullptr);
    WriteText(entry + "\\model.edf", "not ours");
    CHECK(!Start(), "a folder with other files in it is not ours to fill");
    CHECK(Read(entry + "\\model.edf") == "not ours", "and keeps what it holds");

    DeleteFileA((entry + "\\model.edf").c_str());
    RemoveDirectoryA(entry.c_str());

    // A sound mod installed where sound mods go, mods\bikes\<bike>\, beside a swap there: the bike sounds as it does
    // without the plugin, for every rider on it. Only the look falls back to the .pkz.
    const std::string folder = g_root + "\\mods\\bikes\\" + kBike;
    const char* const kSound[] = {"sfx.cfg", "engine.scl", "fc250_onidle.wav"};
    const char* const kLook[] = {"model.edf", "gfx.cfg", "chassis.hrc", "paint.tga"};
    CreateDirectoryA(folder.c_str(), nullptr);
    WriteText(folder + ".pkz", "the stock bike");
    for (const char* f : kSound) WriteText(folder + "\\" + f, f);
    for (const char* f : kLook) WriteText(folder + "\\" + f, f);
    CHECK(Start() && g_swaps[0].hide, "a swap in mods\\bikes hides that folder's look");
    g_fopen = [](const char* p, const char* m) -> void* { FILE* f = nullptr; return fopen_s(&f, p, m) ? nullptr : f; };
    for (const char* f : kSound) {
        void* h = HkFopen((folder + "\\" + f).c_str(), "rb");
        CHECK(h, "%s of a sound mod beside the swap opens", f);
        if (h) fclose((FILE*)h);
    }
    for (const char* f : kLook) CHECK(!HkFopen((folder + "\\" + f).c_str(), "rb"), "%s stays the .pkz's", f);
    for (const char* f : kSound) DeleteFileA((folder + "\\" + f).c_str());
    for (const char* f : kLook) DeleteFileA((folder + "\\" + f).c_str());
    DeleteFileA((folder + ".pkz").c_str());
    RemoveDirectoryA(folder.c_str());
    Remove(Entry());
    SetFileAttributesA(paint.c_str(), FILE_ATTRIBUTE_NORMAL);
    Remove(swap);
    DeleteFileA((g_root + "\\bikes.pkz").c_str());
    for (const char* d : {"\\My Bike Swap", "\\mods\\bikes", "\\mods", ""}) RemoveDirectoryA((g_root + d).c_str());
    std::printf(g_failures ? "%d failure(s)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
