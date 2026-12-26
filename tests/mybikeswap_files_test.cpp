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

// A wav header with no samples: tag 1 is plain PCM, 3 float, 0xFFFE WAVE_FORMAT_EXTENSIBLE.
// junk: the size of a JUNK chunk before fmt, as some editors write (bext and LIST do the same).
static std::string Wav(int tag, int bits, unsigned junk = 0) {
    const auto u16 = [](int v) { return std::string{(char)(v & 255), (char)(v >> 8 & 255)}; };
    const auto u32 = [&](unsigned v) { return u16(v & 0xFFFF) + u16(v >> 16); };
    return "RIFF" + u32(36 + junk + 8) + "WAVE" + "LIST" + u32(4) + "INFO" + "JUNK" + u32(junk) + std::string(junk, '\0') +
           "fmt " + u32(16) + u16(tag) + u16(1) + u32(44100) + u32(44100 * bits / 8) + u16(bits / 8) + u16(bits) + "data" + u32(0);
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
    const auto sfx = [](const char* tag) {
        return std::string("; ") + tag + "\r\nengine\r\n{\r\n\tscl = engine.scl\r\n\tmax_rpm = 13600 ; 14000\r\n\tlimiter\r\n\t{\r\n"
               "\t\twav = lim.wav\r\n\t}\r\n}\r\nstarter\r\n{\r\n\twav = elemotor_cranking_1.wav\r\n}\r\ntyres = tyres.cfg\r\n";
    };
    const std::string scl = "MaxValue = 13600\r\nLayer0\r\n{\r\n\tNumSamples = 1\r\n\tSample0\r\n\t{\r\n\t\tWav = a.wav\r\n\t}\r\n}\r\n";
    const auto names = mybikeswap::SfxFiles(sfx("x"));
    CHECK(names.size() == 2 && names[0] == "engine.scl" && names[1] == "lim.wav", "the engine's files, not the starter's or tyres'");
    CHECK(mybikeswap::SclFiles(scl).size() == 1 && mybikeswap::SclFiles(scl)[0] == "a.wav", "the .scl's wavs");
    const char* const kSound[] = {"sfx.cfg", "engine.scl", "a.wav", "lim.wav"};
    const char* const kLook[] = {"model.edf", "gfx.cfg", "chassis.hrc", "paint.tga"};
    const auto set = [&](const std::string& dir, const char* tag) {
        WriteText(dir + "\\sfx.cfg", sfx(tag)), WriteText(dir + "\\engine.scl", scl);
        WriteText(dir + "\\a.wav", Wav(1, 16)), WriteText(dir + "\\lim.wav", Wav(1, 8));
    };
    CHECK(!mybikeswap::WavProblem(Wav(1, 16)) && !mybikeswap::WavProblem(Wav(1, 8)), "the game plays 8 and 16-bit PCM");
    CHECK(mybikeswap::WavProblem(Wav(1, 24)) && mybikeswap::WavProblem(Wav(3, 32)) && mybikeswap::WavProblem(Wav(0xFFFE, 16)) &&
              mybikeswap::WavProblem("RIFF....WAVE"), "and plays 24-bit, float and WAVE_FORMAT_EXTENSIBLE silent");
    CreateDirectoryA(folder.c_str(), nullptr);
    WriteText(folder + ".pkz", "the stock bike");
    set(folder, "mod");
    for (const char* f : kLook) WriteText(folder + "\\" + f, f);
    CHECK(Start() && g_swaps[0].hide, "a swap in mods\\bikes hides that folder's look");
    g_fopen = [](const char* p, const char* m) -> void* { FILE* f = nullptr; return fopen_s(&f, p, m) ? nullptr : f; };
    for (const char* f : kSound) {
        void* h = HkFopen((folder + "\\" + f).c_str(), "rb");
        CHECK(h, "%s of a sound mod beside the swap opens", f);
        if (h) fclose((FILE*)h);
    }
    for (const char* f : kLook) CHECK(!HkFopen((folder + "\\" + f).c_str(), "rb"), "%s stays the .pkz's", f);

    // The own swapped bike's sound plays as the game would read it: the swap's own, else the sound mod, else stock.
    // The bike's .pkz holds the stock set: what a set lacks counts when the game finds it there.
    g_inPkz = [](const std::string& path) {
        for (const char* f : {"sfx.cfg", "engine.scl", "stock.wav", "stocklim.wav"})
            if (EndsWith(path, (std::string("\\") + kBike + "\\" + f).c_str())) return true;
        return false;
    };
    static std::string opened;
    g_open = [](int* out, const char* path) -> int {   // the game's open: the loose file (through HkFopen), else the .pkz's
        opened = path;
        void* f = HkFopen(path, "rb");
        *out = f ? 1 : 2;
        if (f) fclose((FILE*)f);
        return 0;
    };
    const auto sound = [&](const char* rel) {   // where the own bike's sound file comes from: "loose" or "pkz", and which path
        int out = 0;
        HkOpen(&out, (Entry() + "\\" + rel).c_str());
        return std::string(out == 1 ? "loose " : "pkz ") + opened;
    };
    CHECK(Start() && g_swaps[0].sound == kBikeSound, "the swap ships no sound: the sound mod");
    CHECK(sound("sfx.cfg") == "loose " + folder + "\\sfx.cfg" && sound("a.wav") == "loose " + folder + "\\a.wav", "read from the bike's folder");
    WriteText(folder + "\\a.wav", Wav(1, 24));
    CHECK(Start() && g_swaps[0].sound == kStockSound, "the sound mod has a 24-bit wav: stock, not silence");
    WriteText(folder + "\\a.wav", Wav(0xFFFE, 16));
    CHECK(Start() && g_swaps[0].sound == kStockSound, "or a WAVE_FORMAT_EXTENSIBLE one: stock");
    WriteText(folder + "\\a.wav", Wav(1, 16, 20000));
    CHECK(!mybikeswap::WavProblem(Wav(1, 16, 20000)), "a big chunk before fmt: still a wav the game plays");
    CHECK(Start() && g_swaps[0].sound == kBikeSound, "and the sound mod with it plays");
    DeleteFileA((folder + "\\a.wav").c_str());
    CHECK(Start() && g_swaps[0].sound == kStockSound, "the sound mod names a wav that is nowhere: stock, not silence");
    CHECK(sound("sfx.cfg") == "pkz " + folder + "\\sfx.cfg" && sound("lim.wav") == "pkz " + folder + "\\lim.wav", "all of it the .pkz's");

    // A sound mod that ships only some files and leans on the .pkz for the rest plays as without the plugin.
    WriteText(folder + "\\a.wav", Wav(1, 16));
    WriteText(folder + "\\sfx.cfg", sfx("mod"));
    { std::string t = Read(folder + "\\sfx.cfg"); t.replace(t.find("lim.wav"), 7, "stocklim.wav"); WriteText(folder + "\\sfx.cfg", t); }
    DeleteFileA((folder + "\\lim.wav").c_str());
    CHECK(Start() && g_swaps[0].sound == kBikeSound, "its limiter is the .pkz's: still the sound mod");
    CHECK(sound("stocklim.wav") == "pkz " + folder + "\\stocklim.wav" && sound("a.wav") == "loose " + folder + "\\a.wav", "the .pkz's limiter, the mod's wav");
    DeleteFileA((folder + "\\sfx.cfg").c_str());
    DeleteFileA((folder + "\\engine.scl").c_str());
    DeleteFileA((folder + "\\a.wav").c_str());
    WriteText(folder + "\\stock.wav", Wav(1, 16));
    CHECK(Start() && g_swaps[0].sound == kBikeSound, "no sfx.cfg, a loose wav over the .pkz's: the sound mod");
    CHECK(sound("sfx.cfg") == "pkz " + folder + "\\sfx.cfg" && sound("stock.wav") == "loose " + folder + "\\stock.wav", "the .pkz's sfx.cfg, the loose wav");
    WriteText(folder + "\\stock.wav", Wav(1, 24));
    CHECK(Start() && g_swaps[0].sound == kStockSound, "no sfx.cfg and that loose wav 24-bit: stock");
    WriteText(folder + "\\engine.scl", scl);
    WriteText(folder + "\\stock.wav", Wav(1, 16));
    CHECK(Start() && g_swaps[0].sound == kStockSound, "no sfx.cfg, a loose .scl naming a wav that is nowhere: stock");
    DeleteFileA((folder + "\\stock.wav").c_str());

    // The swap's own sound, with the bike's folder and the .pkz for what it lacks.
    set(swap, "own");
    set(folder, "mod");
    CHECK(Start() && g_swaps[0].sound == kOwnSound, "the swap ships its own whole sound: that one");
    CHECK(sound("sfx.cfg") == "loose " + Entry() + "\\sfx.cfg" && sound("engine.scl") == "loose " + Entry() + "\\engine.scl", "read through its entry");
    DeleteFileA((swap + "\\lim.wav").c_str());
    CHECK(Start() && g_swaps[0].sound == kOwnSound, "the swap's own sound lacks a wav the bike's folder has: still the swap's own");
    CHECK(sound("lim.wav") == "loose " + folder + "\\lim.wav", "that wav from the bike's folder, as 1.0.6 read it");
    DeleteFileA((folder + "\\lim.wav").c_str());
    CHECK(Start() && g_swaps[0].sound == kStockSound, "a wav that is nowhere, in the swap's sound and the mod's: stock");
    set(folder, "mod");
    WriteText(swap + "\\lim.wav", Wav(1, 24));
    CHECK(Start() && g_swaps[0].sound == kBikeSound, "one 24-bit wav in the swap's own sound: the sound mod");
    for (const char* f : kSound) DeleteFileA((swap + "\\" + f).c_str());
    for (const char* f : kSound) DeleteFileA((folder + "\\" + f).c_str());
    DeleteFileA((folder + "\\stock.wav").c_str());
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
