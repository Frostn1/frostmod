// animate.dlo - live screens on models (a watch, a dash) from the game's own telemetry, with
// no MXB App and no FrostMod. A creator picks the part in the game (Home > Make a screen), which
// writes animate.ini beside the model (docs/ANIMATE.md); the rider needs this plugin and that file.
//
// Hooks on glTexImage2D and glDeleteTextures keep a print of every texture the game uploads
// (animate_print.h). One that matches a screen of animate.ini, or is a frost_custom<n> template
// (laptimer.h), is a face: each frame, from the wglSwapBuffers hook, its screen is drawn into it.
// With FrostMod in the game too, a channel MXB App is drawing through FrostMod is left to it (two
// writers on one texture flicker); every other channel stays this plugin's.
#include <windows.h>
#include <GL/gl.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <wincodec.h>
#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <memory>
#include <mutex>
#include <map>
#include <share.h>
#include <string>
#include <unordered_map>
#include <vector>

#include "MinHook.h"
#include "displayfeed.h"
#include "animate.h"
#include "animate_lottie.h"
#include "animate_menu.h"
#include "animate_update.h"
#include "pluginsdk.h"
#include "selfupdate.h"

namespace {

using laptimer::Image;

std::string g_self;   // this plugin's file
std::string g_dir;    // the plugins folder, with a trailing backslash
std::string g_save;   // the game's save folder (mods\ is under it), trailing backslash
FILE*       g_log = nullptr;
std::mutex  g_logMu;  // the update thread logs too, and may still be at it when Shutdown closes the log

void Log(const char* fmt, ...) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[4096];
    const int n = sprintf_s(line, "[%02d:%02d:%02d] ", t.wHour, t.wMinute, t.wSecond);
    va_list a;
    va_start(a, fmt);
    _vsnprintf_s(line + n, sizeof(line) - n, _TRUNCATE, fmt, a);
    va_end(a);
    std::lock_guard<std::mutex> lk(g_logMu);
    if (!g_log) return;
    std::fputs(line, g_log);
    std::fputc('\n', g_log);
    std::fflush(g_log);
}

std::string ReadFile(const std::string& path) {
    std::string s;
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") || !f) return s;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
    std::fclose(f);
    return s;
}

// ---- what the game tells the plugin, under g_mu ----
std::mutex          g_mu;
laptimer::Laps      g_laps;
animate::Average g_avg;
animate::Values g_tele;           // rpm, gear, speed, redline, shift
animate::Config g_cfg;
std::string         g_bike;           // the bike's folder name, from EventInit
std::string         g_pbKey;         // track|bike, once EventInit has named them
LARGE_INTEGER       g_sampleAt = {};  // QPC of the last telemetry sample
std::atomic<bool>   g_running{false};
std::atomic<bool>   g_inEvent{false};    // between EventInit and EventDeinit
animate::Race       g_race;              // RaceSession / RaceClassification / RaceTrackPosition
animate::V3         g_mePos;             // our telemetry position, to find our own race number
float g_meYaw = animate::Race::kNoYaw;   // our heading from the telemetry, degrees from north
bool                g_mePosOk = false;
animate::WhoAmI     g_who;               // our race number: by our name in the entries, else a held position match

/// A screen on any texture, ready to draw, and the folder it came from.
struct Live {
    animate::Screen s;
    std::string ini, dir;          // its animate.ini, and the folder that is in
    std::vector<Image> frames;     // show = a picture
    std::vector<double> until;     // each frame's end in the loop, seconds
};
using Lives = std::shared_ptr<const std::vector<Live>>;
Lives g_live = std::make_shared<std::vector<Live>>();   // under g_mu
int   g_liveGen = 0;                                    // under g_mu: moves with every change of g_live

// The personal best per track and bike, animate_pb.ini beside the plugin: "track|bike=ms".
std::string PbPath() { return g_dir + "animate_pb.ini"; }
int PbRead(const std::string& key) {
    const std::string all = ReadFile(PbPath()), want = key + "=";
    for (size_t at = 0; at < all.size();) {
        size_t nl = all.find('\n', at);
        if (nl == std::string::npos) nl = all.size();
        if (all.compare(at, want.size(), want) == 0) return std::atoi(all.c_str() + at + want.size());
        at = nl + 1;
    }
    return 0;
}
void PbSave(const std::string& key, double s) {
    const std::string all = ReadFile(PbPath()), want = key + "=";
    std::string out;
    for (size_t at = 0; at < all.size();) {
        size_t nl = all.find('\n', at);
        if (nl == std::string::npos) nl = all.size();
        const std::string line = all.substr(at, nl - at);
        if (!line.empty() && line.compare(0, want.size(), want) != 0) out += line + "\n";
        at = nl + 1;
    }
    out += want + std::to_string(std::lround(s * 1000.0)) + "\n";
    FILE* f = nullptr;
    if (fopen_s(&f, PbPath().c_str(), "wb") || !f) return;
    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
    Log("new personal best %s on %s", animate::Tenths(s).c_str(), key.c_str());
}

bool IsDir(const std::string& path) {
    const DWORD a = GetFileAttributesA(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

/// The animate.ini beside a model: in its folder, or beside its .pkz under the same name.
struct Place { std::string dir, ini; };
Place PlaceOf(const std::string& kind, const std::string& model) {
    const std::string base = g_save + "mods\\" + kind + "\\" + model;
    return IsDir(base) ? Place{base + "\\", base + "\\animate.ini"} : Place{"", base + ".animate.ini"};
}
// The gear folders under mods\rider, and the profile section that names what the rider wears of each.
constexpr const char* kGear[][2] = {{"helmets", "helmet"}, {"boots", "boots"}, {"protections", "protection"}, {"riders", "rider"}};

bool DecodePng(const std::string& bytes, Image& out);
bool DecodePicture(const std::string& bytes, Live& l);
void WantNames(const std::string& bike);

bool FileTime(const std::string& path, FILETIME* t) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    return GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &a) && (*t = a.ftLastWriteTime, true);
}
/// Does this screen's picture still have to come from the model: a section written by hand, or a
/// model exported again since?
bool Unread(const Live& l) {
    if (l.s.texture.empty()) return false;
    if (!l.s.print.valid()) return true;
    FILETIME ini;
    WIN32_FIND_DATAA fd;
    HANDLE h = l.dir == g_dir || !FileTime(l.ini, &ini) ? INVALID_HANDLE_VALUE : FindFirstFileA((l.dir + "*.edf").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool newer = false;
    do newer |= CompareFileTime(&fd.ftLastWriteTime, &ini) > 0;
    while (FindNextFileA(h, &fd));
    FindClose(h);
    return newer;
}

// The screens: the animate.ini beside the bike, beside this plugin, and beside any gear. The
// frost_custom channels come from the first of the bike's and the plugin's, as they always have.
void LoadConfig(const std::string& bike) {
    std::vector<std::string> inis;
    if (!bike.empty()) inis.push_back(PlaceOf("bikes", bike).ini);
    inis.push_back(g_dir + "animate.ini");
    for (const auto& gear : kGear) {
        const std::string kind = g_save + "mods\\rider\\" + gear[0] + "\\";
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA((kind + "*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            const std::string name = fd.cFileName, tail = ".animate.ini";
            if (name[0] == '.') continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) inis.push_back(kind + name + "\\animate.ini");
            else if (name.size() > tail.size() && animate::Lower(name.substr(name.size() - tail.size())) == tail) inis.push_back(kind + name);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    animate::Config cfg;
    auto lives = std::make_shared<std::vector<Live>>();
    bool channels = false, any = false, read = false;
    for (size_t i = 0; i < inis.size(); ++i) {
        const std::string text = ReadFile(inis[i]);
        if (text.empty()) continue;
        any = true;
        std::string bad;
        animate::Config c = animate::Parse(text, &bad);
        Log("screens from %s", inis[i].c_str());
        if (!bad.empty()) Log("lines not understood (skipped):\n%s", bad.c_str());
        for (animate::Screen& s : c.screens) {
            Live l;
            l.s = std::move(s);
            l.ini = inis[i], l.dir = inis[i].substr(0, inis[i].find_last_of('\\') + 1);
            if (animate::IsPicture(l.s.show) && !DecodePicture(ReadFile(l.dir + l.s.show), l)) {
                Log("screen %s skipped: %s could not be read", l.s.name.c_str(), (l.dir + l.s.show).c_str());
                continue;
            }
            Log("screen %s: texture %s shows %s%s", l.s.name.c_str(), l.s.texture.empty() ? "-" : l.s.texture.c_str(), l.s.show.c_str(),
                l.s.print.valid() ? "" : ", its picture still to be read from the model");
            read |= Unread(l);
            lives->push_back(std::move(l));
        }
        const bool bikes = i == 0 || inis[i] == g_dir + "animate.ini";
        if (!bikes || channels) continue;
        c.screens.clear();
        cfg = c, channels = true;
    }
    if (!any) Log("no animate.ini beside the bike, its gear or the plugin");
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_cfg = cfg;
        g_live = lives, ++g_liveGen;
    }
    if (read) WantNames(bike);
}

// ---- animation packs: plugins\animate\packs\<folder>\pack.ini and its pngs ----
std::string PacksDir() { return g_dir + "animate\\packs\\"; }

bool DecodePng(const std::string& bytes, Image& out) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // already set up on this thread either way is fine
    IWICImagingFactory* f = nullptr;
    IWICStream* st = nullptr;
    IWICBitmapDecoder* d = nullptr;
    IWICBitmapFrameDecode* fr = nullptr;
    IWICFormatConverter* cv = nullptr;
    UINT W = 0, H = 0;
    bool ok = !bytes.empty() &&
              SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
              SUCCEEDED(f->CreateStream(&st)) &&
              SUCCEEDED(st->InitializeFromMemory((BYTE*)bytes.data(), DWORD(bytes.size()))) &&
              SUCCEEDED(f->CreateDecoderFromStream(st, nullptr, WICDecodeMetadataCacheOnDemand, &d)) &&
              SUCCEEDED(d->GetFrame(0, &fr)) && SUCCEEDED(f->CreateFormatConverter(&cv)) &&
              SUCCEEDED(cv->Initialize(fr, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
              SUCCEEDED(cv->GetSize(&W, &H)) && W > 0 && H > 0 && W <= 4096 && H <= 4096;
    if (ok) {
        out.init(int(W), int(H));
        ok = SUCCEEDED(cv->CopyPixels(nullptr, W * 4, UINT(out.px.size()), out.px.data()));
    }
    if (cv) cv->Release();
    if (fr) fr->Release();
    if (d) d->Release();
    if (st) st->Release();
    if (f) f->Release();
    return ok;
}

/// `im` inside 512 x 512, over black.
Image Shrunk(const Image& im) {
    Image flat, out;
    const double k = (std::min)(1.0, 512.0 / (std::max)(im.w, im.h));
    const int w = (std::max)(1, int(im.w * k)), h = (std::max)(1, int(im.h * k));
    flat.init(im.w, im.h);
    flat.fill(0, 0, im.w, im.h, laptimer::Rgba{0, 0, 0, 255});
    animate::Blit(flat, im, 0, 0, im.w, im.h, 0, 0, im.w, im.h);
    if (w == im.w && h == im.h) return flat;
    out.init(w, h);
    for (int y = 0; y < h; ++y)   // the mean of the pixels under each one
        for (int x = 0; x < w; ++x) {
            const int x0 = x * im.w / w, x1 = (std::max)(x0 + 1, (x + 1) * im.w / w), y0 = y * im.h / h, y1 = (std::max)(y0 + 1, (y + 1) * im.h / h);
            uint32_t sum[4] = {};
            for (int sy = y0; sy < y1; ++sy)
                for (int sx = x0; sx < x1; ++sx)
                    for (int c = 0; c < 4; ++c) sum[c] += flat.px[(size_t(sy) * im.w + sx) * 4 + c];
            for (int c = 0; c < 4; ++c) out.px[(size_t(y) * w + x) * 4 + c] = uint8_t(sum[c] / uint32_t((x1 - x0) * (y1 - y0)));
        }
    return out;
}

/// The frames of a creator's PNG or GIF, each GIF frame laid over the last as its file says.
bool DecodePicture(const std::string& bytes, Live& l) {
    l.frames.clear(), l.until.clear();
    if (bytes.compare(0, 4, "GIF8")) {
        Image im;
        if (!DecodePng(bytes, im)) return false;
        l.frames.push_back(Shrunk(im)), l.until.push_back(1);
        return true;
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* f = nullptr;
    IWICStream* st = nullptr;
    IWICBitmapDecoder* d = nullptr;
    IWICMetadataQueryReader* all = nullptr;
    auto num = [](IWICMetadataQueryReader* q, const wchar_t* name) {
        PROPVARIANT v;
        PropVariantInit(&v);
        int n = 0;
        if (q && SUCCEEDED(q->GetMetadataByName(name, &v))) n = v.vt == VT_UI1 ? v.bVal : v.vt == VT_UI2 ? v.uiVal : 0;
        PropVariantClear(&v);
        return n;
    };
    UINT count = 0;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) && SUCCEEDED(f->CreateStream(&st)) &&
        SUCCEEDED(st->InitializeFromMemory((BYTE*)bytes.data(), DWORD(bytes.size()))) &&
        SUCCEEDED(f->CreateDecoderFromStream(st, nullptr, WICDecodeMetadataCacheOnDemand, &d)) && SUCCEEDED(d->GetMetadataQueryReader(&all)))
        d->GetFrameCount(&count);
    const int W = num(all, L"/logscrdesc/Width"), H = num(all, L"/logscrdesc/Height");
    Image canvas, under;
    if (W > 0 && H > 0 && W <= 4096 && H <= 4096) canvas.init(W, H);
    double at = 0;
    for (UINT i = 0; canvas.w && i < (std::min)(count, 600u); ++i) {
        IWICBitmapFrameDecode* fr = nullptr;
        IWICMetadataQueryReader* q = nullptr;
        IWICFormatConverter* cv = nullptr;
        UINT w = 0, h = 0;
        Image cell;
        bool ok = SUCCEEDED(d->GetFrame(i, &fr)) && SUCCEEDED(f->CreateFormatConverter(&cv)) &&
                  SUCCEEDED(cv->Initialize(fr, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
                  SUCCEEDED(cv->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 4096 && h <= 4096;
        if (ok) {
            cell.init(int(w), int(h));
            ok = SUCCEEDED(cv->CopyPixels(nullptr, w * 4, UINT(cell.px.size()), cell.px.data()));
            fr->GetMetadataQueryReader(&q);
        }
        if (ok) {
            const int left = num(q, L"/imgdesc/Left"), top = num(q, L"/imgdesc/Top"), disposal = num(q, L"/grctlext/Disposal"), delay = num(q, L"/grctlext/Delay");
            if (disposal == 3) under = canvas;
            animate::Blit(canvas, cell, 0, 0, cell.w, cell.h, left, top, cell.w, cell.h);
            l.frames.push_back(Shrunk(canvas));
            l.until.push_back(at += delay < 2 ? 0.1 : delay / 100.0);   // as browsers play a GIF with no delay
            if (disposal == 2) canvas.fill(left, top, left + cell.w, top + cell.h, laptimer::Rgba{0, 0, 0, 0});   // cut at the canvas: a frame may lie outside it
            if (disposal == 3) canvas = under;
        }
        if (cv) cv->Release();
        if (q) q->Release();
        if (fr) fr->Release();
        if (!ok) break;
    }
    if (all) all->Release();
    if (d) d->Release();
    if (st) st->Release();
    if (f) f->Release();
    return !l.frames.empty();
}

int FrameAt(const Live& l, uint64_t now) {
    if (l.frames.size() < 2) return 0;
    const double t = std::fmod(now / 1000.0, l.until.back());
    return int(std::upper_bound(l.until.begin(), l.until.end() - 1, t) - l.until.begin());
}

// Every file's time under packs\, so an edited or added pack is picked up while the game runs.
uint64_t PacksStamp() {
    uint64_t sum = 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((PacksDir() + "*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        WIN32_FIND_DATAA f2;
        HANDLE h2 = FindFirstFileA((PacksDir() + fd.cFileName + "\\*").c_str(), &f2);
        if (h2 == INVALID_HANDLE_VALUE) continue;
        do sum = sum * 31 + f2.ftLastWriteTime.dwLowDateTime + f2.nFileSizeLow + 1;
        while (FindNextFileA(h2, &f2));
        FindClose(h2);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return sum;
}

using Packs = std::shared_ptr<const std::vector<animate::Pack>>;

// A pack that can't be read is skipped with its reason in the log; the rest load.
Packs ScanPacks() {
    auto all = std::make_shared<std::vector<animate::Pack>>();
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((PacksDir() + "*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return all;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        const std::string dir = PacksDir() + fd.cFileName + "\\", text = ReadFile(dir + "pack.ini");
        if (text.empty()) { Log("pack %s skipped: no pack.ini", fd.cFileName); continue; }
        std::string bad;
        animate::Pack p = animate::ParsePack(text, &bad);
        p.folder = fd.cFileName;
        if (p.name.empty()) p.name = p.folder;
        bool ok = bad.find("[pack] has no channel") == std::string::npos && bad.find("has no file") == std::string::npos;
        for (animate::Layer& l : p.layers) {
            if (!ok || l.file.empty()) continue;
            if (!DecodePng(ReadFile(dir + l.file), l.pic)) { bad += l.file + ": not a png that could be read\n"; ok = false; }
            else if (l.kind == animate::L_FRAMES && (l.pic.w < l.cols || l.pic.h < l.rows)) { bad += l.file + ": smaller than its cols x rows\n"; ok = false; }
        }
        if (!ok) { Log("pack %s skipped:\n%s", fd.cFileName, bad.c_str()); continue; }
        if (!bad.empty()) Log("pack %s: lines not understood (skipped):\n%s", fd.cFileName, bad.c_str());
        Log("pack %s: \"%s\" by %s, %zu layers", fd.cFileName, p.name.c_str(), p.author.empty() ? "-" : p.author.c_str(), p.layers.size());
        all->push_back(std::move(p));
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    std::sort(all->begin(), all->end(), [](const animate::Pack& a, const animate::Pack& b) { return a.folder < b.folder; });
    return all;
}

// The rider's pick per bike and screen, plugins\animate\choice.ini: "bike|6=folder" for a channel,
// "bike|my watch=folder" for a screen with a name; "" = the model's own from animate.ini.
std::string ChoicePath() { return g_dir + "animate\\choice.ini"; }
std::string ChoiceRead(const std::string& key) {
    const std::string all = ReadFile(ChoicePath()), want = key + "=";
    for (size_t at = 0; at < all.size();) {
        size_t nl = all.find('\n', at);
        if (nl == std::string::npos) nl = all.size();
        if (all.compare(at, want.size(), want) == 0) return animate::Trim(all.substr(at + want.size(), nl - at - want.size()));
        at = nl + 1;
    }
    return "";
}
void ChoiceSave(const std::string& key, const std::string& folder) {
    const std::string all = ReadFile(ChoicePath()), want = key + "=";
    std::string out;
    for (size_t at = 0; at < all.size();) {
        size_t nl = all.find('\n', at);
        if (nl == std::string::npos) nl = all.size();
        const std::string line = all.substr(at, nl - at);
        if (!line.empty() && line.compare(0, want.size(), want) != 0) out += line + "\n";
        at = nl + 1;
    }
    out += want + folder + "\n";
    CreateDirectoryA((g_dir + "animate").c_str(), nullptr);
    FILE* f = nullptr;
    if (fopen_s(&f, ChoicePath().c_str(), "wb") || !f) return;
    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
}

// ] next and [ previous, read from the game's own DirectInput keyboard reads (free in its default
// controls, and the same buttons the game integration uses for its screens). \ turns glow off and on.
// While the menu is open the game reads no keys and no mouse, as with the Spectra menu.
std::atomic<int> g_step{0};
std::atomic<bool> g_glowOff{false};
using DiGetState = HRESULT(STDMETHODCALLTYPE*)(IDirectInputDevice8A*, DWORD, LPVOID);
using DiGetData = HRESULT(STDMETHODCALLTYPE*)(IDirectInputDevice8A*, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
DiGetState g_oDiState[4] = {};
DiGetData g_oDiData[4] = {};
void* g_diStateAt[4] = {};
void* g_diDataAt[4] = {};
int g_diStates = 0, g_diDatas = 0;
std::mutex g_diMu;
std::vector<std::pair<IDirectInputDevice8A*, bool>> g_diKinds;   // keyboard or mouse, per device the game reads

bool KeyboardOrMouse(IDirectInputDevice8A* d) {
    {
        std::lock_guard<std::mutex> lk(g_diMu);
        for (const auto& k : g_diKinds)
            if (k.first == d) return k.second;
    }
    DIDEVCAPS caps{sizeof(caps)};
    const bool km = SUCCEEDED(d->GetCapabilities(&caps)) &&
        (GET_DIDEVICE_TYPE(caps.dwDevType) == DI8DEVTYPE_KEYBOARD || GET_DIDEVICE_TYPE(caps.dwDevType) == DI8DEVTYPE_MOUSE);
    std::lock_guard<std::mutex> lk(g_diMu);
    g_diKinds.emplace_back(d, km);
    return km;
}

HRESULT DiState(DiGetState orig, IDirectInputDevice8A* d, DWORD cb, LPVOID data) {
    const HRESULT hr = orig(d, cb, data);
    if (FAILED(hr) || !data) return hr;
    if (animate_menu::open) {
        if (KeyboardOrMouse(d)) std::memset(data, 0, cb);
        return hr;
    }
    if (cb == 256) {   // 256 bytes: a keyboard (joysticks and mice are other sizes)
        static bool nextDown = false, prevDown = false, glowDown = false;
        const bool n = ((const uint8_t*)data)[DIK_RBRACKET] & 0x80, p = ((const uint8_t*)data)[DIK_LBRACKET] & 0x80;
        const bool g = ((const uint8_t*)data)[DIK_BACKSLASH] & 0x80;
        if (n && !nextDown) ++g_step;
        if (p && !prevDown) --g_step;
        if (g && !glowDown) g_glowOff = !g_glowOff;
        nextDown = n, prevDown = p, glowDown = g;
    }
    return hr;
}

HRESULT DiData(DiGetData orig, IDirectInputDevice8A* d, DWORD cb, LPDIDEVICEOBJECTDATA data, LPDWORD n, DWORD flags) {
    const HRESULT hr = orig(d, cb, data, n, flags);
    if (SUCCEEDED(hr) && n && !(flags & DIGDD_PEEK) && animate_menu::open && KeyboardOrMouse(d)) *n = 0;
    return hr;
}

// One hook per distinct function: the A and W interfaces, keyboard and mouse, may or may not share them.
#define DI_HOOKS(N)                                                                                     \
    HRESULT STDMETHODCALLTYPE hkDiState##N(IDirectInputDevice8A* d, DWORD cb, LPVOID p) {                       \
        return DiState(g_oDiState[N], d, cb, p);                                                                \
    }                                                                                                           \
    HRESULT STDMETHODCALLTYPE hkDiData##N(IDirectInputDevice8A* d, DWORD cb, LPDIDEVICEOBJECTDATA p, LPDWORD n, \
                                          DWORD f) {                                                            \
        return DiData(g_oDiData[N], d, cb, p, n, f);                                                            \
    }
DI_HOOKS(0)
DI_HOOKS(1)
DI_HOOKS(2)
DI_HOOKS(3)
#undef DI_HOOKS

bool HookDi(void* fn, bool data) {
    void** at = data ? g_diDataAt : g_diStateAt;
    int& count = data ? g_diDatas : g_diStates;
    for (int i = 0; i < count; ++i)
        if (at[i] == fn) return true;
    if (count == 4) return false;
    static void* states[] = {(void*)&hkDiState0, (void*)&hkDiState1, (void*)&hkDiState2, (void*)&hkDiState3};
    static void* datas[] = {(void*)&hkDiData0, (void*)&hkDiData1, (void*)&hkDiData2, (void*)&hkDiData3};
    void** orig = data ? (void**)&g_oDiData[count] : (void**)&g_oDiState[count];
    if (MH_CreateHook(fn, data ? datas[count] : states[count], orig) != MH_OK) return false;
    at[count++] = fn;
    return true;
}

// GetDeviceState and GetDeviceData are shared by every device of a kind; devices of our own find them.
void HookKeys() {
    HMODULE dll = LoadLibraryA("dinput8.dll");
    using Create = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    auto create = dll ? (Create)GetProcAddress(dll, "DirectInput8Create") : nullptr;
    bool keys = false;
    for (int wide = 0; create && wide < 2; ++wide) {
        IUnknown* di = nullptr;
        if (FAILED(create(GetModuleHandleA(nullptr), DIRECTINPUT_VERSION, wide ? IID_IDirectInput8W : IID_IDirectInput8A, (void**)&di, nullptr)))
            continue;
        for (const GUID* guid : {&GUID_SysKeyboard, &GUID_SysMouse}) {
            IDirectInputDevice8A* dev = nullptr;
            if (FAILED(((IDirectInput8A*)di)->CreateDevice(*guid, &dev, nullptr))) continue;
            void** vt = *(void***)dev;
            const bool ok = HookDi(vt[9], false) && HookDi(vt[10], true);
            keys |= ok && guid == &GUID_SysKeyboard;
            dev->Release();
        }
        di->Release();
    }
    Log(keys ? "] and [ switch the screens' packs" : "keyboard not found: the packs can't be switched in game");
}

// The rider's number: race_number in the profile the game last opened (global.ini, lastprofile).
std::string IniValue(const std::string& text, const char* key) {
    const std::string want = std::string("\n") + key + "=";
    const size_t at = ("\n" + text).find(want);
    if (at == std::string::npos) return "";
    const size_t from = at + want.size() - 1, nl = text.find_first_of("\r\n", from);
    return text.substr(from, nl == std::string::npos ? std::string::npos : nl - from);
}
std::string ProfileIni() {
    return ReadFile(g_save + "profiles\\" + IniValue(ReadFile(g_save + "global.ini"), "lastprofile") + "\\profile.ini");
}
std::string RaceNumber() {
    const std::string n = IniValue(ProfileIni(), "race_number");
    Log("race number %s", n.empty() ? "not found" : n.c_str());
    return n;
}

// ---- animated paints: a .pnt whose tail carries Animate's frames (layout in tools\animpnt.py) ----
// The game reads only the paint's textures and shows the first frame as an ordinary paint.
struct PaintAnim {
    std::string file;
    std::vector<Image> frames;
    double fps = 12, phase = 0;
    int drive = 0;   // 0 time, 1 rpm, 2 speed: the faster, the faster it plays
    std::vector<GLuint> tex;   // the frames on the GPU, made at first sight of the paint
    lottie::PlayerPtr lottie{nullptr, nullptr};   // effect=lottie (MXBANIM2): frames[0] is the still
    const uint8_t* fresh = nullptr;   // this game frame's new Lottie frame, for every texture showing the paint
    double lottieDt = 0;              // game time since the Lottie last advanced
    uint64_t lottieAt = 0;            // next Lottie update due (ms): ~80 a second, as the frame paints
    int freshAt = 0, texAt = 0;       // Lottie frames taken / the one in tex[0]
};
std::vector<PaintAnim> g_paints;   // read at Startup; the render thread's after that

bool ReadPaintAnim(const std::string& path, PaintAnim& a) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") || !f) return false;
    char foot[12] = {};
    uint32_t len = 0;
    std::string t;
    if (!_fseeki64(f, -12, SEEK_END) && std::fread(foot, 1, 12, f) == 12 && (!std::memcmp(foot + 4, "MXBANIM1", 8) || !std::memcmp(foot + 4, "MXBANIM2", 8))) {
        std::memcpy(&len, foot, 4);
        if (len >= 16 && !_fseeki64(f, -int64_t(len), SEEK_END)) {
            t.resize(len);
            if (std::fread(&t[0], 1, len, f) != len) t.clear();
        }
    }
    std::fclose(f);
    if (t.empty()) return false;
    uint32_t n = 0;
    std::memcpy(&n, t.data(), 4);
    struct Blob { std::string name; uint32_t off = 0, len = 0; };
    std::vector<Blob> blobs;
    size_t at = 4;
    for (uint32_t i = 0; i < n; ++i) {
        uint16_t nl = 0;
        if (at + 2 > t.size()) return false;
        std::memcpy(&nl, &t[at], 2);
        if ((at += 2) + nl + 8 > t.size()) return false;
        Blob b;
        b.name = t.substr(at, nl);
        std::memcpy(&b.off, &t[at + nl], 4);
        std::memcpy(&b.len, &t[at + nl + 4], 4);
        at += nl + 8;
        blobs.push_back(b);
    }
    std::string lottieName, maskName, json;
    Image mask;
    for (const Blob& b : blobs) {
        if (at + size_t(b.off) + b.len > t.size() - 12) return false;
        const std::string data = t.substr(at + b.off, b.len);
        if (b.name == "paint.ini") {
            const std::string fps = IniValue(data, "fps"), drive = IniValue(data, "drive");
            if (!fps.empty()) a.fps = std::atof(fps.c_str());
            a.drive = drive == "rpm" ? 1 : drive == "speed" ? 2 : 0;
            if (IniValue(data, "effect") == "lottie") lottieName = IniValue(data, "lottie"), maskName = IniValue(data, "mask");
            continue;
        }
        if (!lottieName.empty() && b.name == lottieName) { json = data; continue; }
        if (!maskName.empty() && b.name == maskName) {
            if (!DecodePng(data, mask)) return false;
            continue;
        }
        Image im;
        if (!DecodePng(data, im) || (!a.frames.empty() && (im.w != a.frames[0].w || im.h != a.frames[0].h))) return false;
        a.frames.push_back(std::move(im));
    }
    if (!lottieName.empty()) {
        if (a.frames.empty() || mask.w != a.frames[0].w || mask.h != a.frames[0].h) return false;
        a.lottie = lottie::Make(json, a.frames[0].px.data(), mask.px.data(), mask.w, mask.h);
        return a.lottie != nullptr;
    }
    return !a.frames.empty() && a.fps > 0;
}

// Every bike's paints: the paint a rider picks can change without the plugin hearing of it.
void LoadPaints() {
    const std::string bikes = g_save + "mods\\bikes\\";
    WIN32_FIND_DATAA b, p;
    HANDLE hb = FindFirstFileA((bikes + "*").c_str(), &b);
    if (hb == INVALID_HANDLE_VALUE) return;
    do {
        if (!(b.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || b.cFileName[0] == '.') continue;
        const std::string dir = bikes + b.cFileName + "\\paints\\";
        HANDLE hp = FindFirstFileA((dir + "*.pnt").c_str(), &p);
        if (hp == INVALID_HANDLE_VALUE) continue;
        do {
            PaintAnim a;
            a.file = std::string(b.cFileName) + "\\" + p.cFileName;
            if (!ReadPaintAnim(dir + p.cFileName, a)) continue;
            if (a.lottie) Log("animated paint %s: Lottie %dx%d", a.file.c_str(), a.frames[0].w, a.frames[0].h);
            else Log("animated paint %s: %zu frames %dx%d, %g a second", a.file.c_str(), a.frames.size(), a.frames[0].w, a.frames[0].h, a.fps);
            g_paints.push_back(std::move(a));
        } while (FindNextFileA(hp, &p));
        FindClose(hp);
    } while (FindNextFileA(hb, &b));
    FindClose(hb);
}

// ---- the models' own texture names and pictures, read from their .edf off the game's threads ----
struct Found {
    std::string name;
    animate::Print print;
    Place at;
};
struct Names {
    std::string bike;
    bool bikeReadable = false;      // the bike is in a folder and its textures could be read
    std::vector<Found> all;
};
std::shared_ptr<const Names> g_names;   // under g_mu
std::string g_nameBike;                 // under g_mu: the bike to read
bool g_naming = false;                  // under g_mu: its thread is at work

// A hand-written section has only the texture's name; a re-exported model has a new picture under
// the old one. Either way the print goes into that animate.ini, so it works on every rider's PC.
void FillPrints(const Names& n) {
    std::vector<std::pair<std::string, animate::Screen>> save;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto lives = std::make_shared<std::vector<Live>>(*g_live);
        for (Live& l : *lives) {
            const Found* hit = nullptr;
            bool current = false;
            for (const Found& f : n.all) {
                if (l.s.texture.empty() || (f.at.ini != l.ini && l.ini != g_dir + "animate.ini") || animate::Lower(f.name) != animate::Lower(l.s.texture)) continue;
                if (!hit) hit = &f;
                current |= animate::Diff(f.print, l.s.print) <= animate::kSamePicture;
            }
            if (!hit || current) continue;
            l.s.print = hit->print, l.s.triangles = 0;
            save.emplace_back(l.ini, l.s);
        }
        if (save.empty()) return;
        g_live = lives, ++g_liveGen;
    }
    for (const auto& s : save) {
        const std::string ini = ReadFile(s.first), text = animate::NoBom(ini);
        if (text != ini) animate_update::Install(s.first, text);   // Windows wouldn't find the first section either
        WritePrivateProfileStringA(s.second.name.c_str(), "print", animate::PrintText(s.second.print).c_str(), s.first.c_str());
        Log("screen %s: the picture of %s is read from the model and kept in %s", s.second.name.c_str(), s.second.texture.c_str(), s.first.c_str());
    }
}

void ReadModel(const std::string& path, const Place& at, std::vector<Found>& all) {
    HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER size{};
    GetFileSizeEx(f, &size);
    HANDLE map = size.QuadPart > 144 ? CreateFileMappingA(f, nullptr, PAGE_READONLY, 0, 0, nullptr) : nullptr;
    if (const auto* b = map ? (const uint8_t*)MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0) : nullptr) {
        animate::EdfTextures(b, size_t(size.QuadPart), [&](const animate::Named& t) { all.push_back({t.name, t.print, at}); });
        UnmapViewOfFile(b);
    }
    if (map) CloseHandle(map);
    CloseHandle(f);
}

void ReadNames(const std::string& bike) {
    auto n = std::make_shared<Names>();
    n->bike = bike;
    const uint64_t from = GetTickCount64();
    std::vector<Place> places{PlaceOf("bikes", bike)};
    const std::string profile = ProfileIni();
    for (const auto& gear : kGear) {
        const size_t at = profile.find(std::string("[") + gear[1] + "]");
        const std::string worn = at == std::string::npos ? "" : IniValue(profile.substr(at, profile.find("\n[", at) - at), bike.c_str());
        if (!worn.empty()) places.push_back(PlaceOf(std::string("rider\\") + gear[0], worn));
    }
    for (const Place& p : places) {
        if (p.dir.empty()) continue;
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA((p.dir + "*.edf").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do ReadModel(p.dir + fd.cFileName, p, n->all);
        while (FindNextFileA(h, &fd));
        FindClose(h);
        if (&p == &places[0]) n->bikeReadable = !n->all.empty();
    }
    Log("%zu textures read from %s and the gear on it in %.1f s", n->all.size(), bike.c_str(), (GetTickCount64() - from) / 1000.0);
    FillPrints(*n);
    std::lock_guard<std::mutex> lk(g_mu);
    g_names = n;
}

DWORD WINAPI ReadNamesThread(LPVOID) {
    for (std::string done;;) {
        {
            std::lock_guard<std::mutex> lk(g_mu);
            if (g_nameBike == done) return g_naming = false, 0;
            done = g_nameBike;
        }
        ReadNames(done);
    }
}

/// Reads them on a thread of its own; g_names is the result.
void WantNames(const std::string& bike) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_nameBike = bike;
    if (g_naming || bike.empty()) return;
    HANDLE h = CreateThread(nullptr, 0, ReadNamesThread, nullptr, CREATE_SUSPENDED, nullptr);
    if (!h) return;
    g_naming = true;
    SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);
    ResumeThread(h);
    CloseHandle(h);
}

// ---- the faces: render thread only ----
constexpr int kDraft = 1000;   // Face::screen of the screen being made in the menu
struct Face {
    GLuint id = 0;
    int    w = 0, h = 0, levels = 1, channel = 0;
    int    screen = -1;           // an index into g_lives, or kDraft; -1: a frost_custom channel or a paint
    laptimer::Orient o = laptimer::TOP_FIRST;
    std::vector<uint8_t> shown;   // the canvas last uploaded, so an unchanged screen costs no upload
    uint64_t nextAt = 0;          // next update due (ms): screens 30 or 60 a second (animate::Due), paints ~80
    bool glow = false, glowSeen = false;
    int paint = -1, frame = -1;   // an animated paint: its g_paints index and the frame shown
    bool cpu = false;             // the GPU can't draw into it: whole frames are uploaded instead
    bool bulbs = false;           // preset = lights: small parts, haloed by shells round each bulb
    bool leader = false;          // preset = leader: lit on the race leader's bike only, switched per bike as it is drawn
    bool always = false;          // leader with `when = always`: lit on every bike
};
std::vector<Face> g_faces;

/// A leader light's unlit copy, per texture: bound instead of the texture for every bike that doesn't lead.
/// Kept apart from Face, which FindFaces rebuilds whenever the screens change.
struct Off { GLuint id = 0; std::vector<uint8_t> shown; };
std::unordered_map<GLuint, Off> g_offs;

/// Every texture the game has up, with the print of its rows as they came.
struct Tex {
    int w = 0, h = 0, levels = 1;
    animate::Print print;
    int channel = 0, paint = -1;                    // a frost_custom template or an animated paint
    laptimer::Orient o = laptimer::NOT_A_TIMER;     // and which way up
    std::vector<GLsizei> counts;                    // the index counts of the parts seen drawn with it
    uint64_t nearAt = 0;                            // when one was last drawn near the eye (ms)
    int named = -1;                                 // its place in the menu's g_menuNames->all, as of namesFor
    bool drawn = false;                             // Animate has drawn into it since the game filled it
    const Names* namesFor = nullptr;
};
std::unordered_map<GLuint, Tex> g_tex;
laptimer::Orient g_rows = laptimer::BOTTOM_FIRST;   // how the game uploads a model's pictures: from its .edf, bottom row first
Lives g_lives = std::make_shared<std::vector<Live>>();   // g_live as of g_livesGen
int g_livesGen = 0;
bool g_draftOn = false;
Live g_draft;

const Live& LiveOf(const Face& f) { return f.screen == kDraft ? g_draft : (*g_lives)[size_t(f.screen)]; }

/// Is this texture the screen's, and which way up?
laptimer::Orient IsScreen(const Tex& t, const animate::Screen& s, double* diff) {
    const double up = animate::Diff(s.print, t.print), down = animate::Diff(s.print, t.print, true);
    if ((*diff = (std::min)(up, down)) > animate::kSamePicture) return laptimer::NOT_A_TIMER;
    if (animate::Flat(s.print) && s.triangles && std::find(t.counts.begin(), t.counts.end(), s.triangles * 3) == t.counts.end())
        return laptimer::NOT_A_TIMER;
    return std::fabs(up - down) < 0.3 ? g_rows : up < down ? laptimer::TOP_FIRST : laptimer::BOTTOM_FIRST;
}

/// The face this texture is, if it is one: the screen being made, a screen of an animate.ini, a template, a paint.
bool FaceOf(GLuint id, const Tex& t, Face& f) {
    f = Face{};
    f.id = id, f.w = t.w, f.h = t.h, f.levels = t.levels, f.o = t.o;
    double best = 256, d = 0;
    if (g_draftOn)
        if (const auto o = IsScreen(t, g_draft.s, &d)) return f.o = o, f.screen = kDraft, true;
    for (size_t i = 0; i < g_lives->size(); ++i)
        if (const auto o = IsScreen(t, (*g_lives)[i].s, &d))
            if (d < best) best = d, f.o = o, f.screen = int(i);
    if (f.screen >= 0) return true;
    f.channel = t.channel, f.paint = t.paint;
    return f.channel || f.paint >= 0;
}

void FindFaces() {
    g_faces.clear();
    Face f;
    for (const auto& t : g_tex)
        if (FaceOf(t.first, t.second, f)) g_faces.push_back(f);
}

using TexImage2D_t = void(APIENTRY*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
using DeleteTex_t  = void(APIENTRY*)(GLsizei, const GLuint*);
using Swap_t       = BOOL(WINAPI*)(HDC);
TexImage2D_t g_oTexImage2D = nullptr;
DeleteTex_t  g_oDeleteTex = nullptr;
Swap_t       g_oSwap = nullptr;

/// A texture gone or refilled: its leader light's unlit copy goes with it.
void DropOff(GLuint id) {
    const auto o = g_offs.find(id);
    if (o == g_offs.end()) return;
    if (o->second.id) (g_oDeleteTex ? g_oDeleteTex : glDeleteTextures)(1, &o->second.id);
    g_offs.erase(o);
}
void DropFace(size_t i) {
    DropOff(g_faces[i].id);
    g_faces.erase(g_faces.begin() + ptrdiff_t(i));
}

void OnUpload(GLenum target, GLint level, GLsizei w, GLsizei h, GLenum format, GLenum type, const void* px) {
    if (target != GL_TEXTURE_2D) return;
    const bool candidate = level == 0 && px && type == GL_UNSIGNED_BYTE && w >= 8 && h >= 8;
    // The game re-specs a texture with no pixels every frame (mxbikes.exe+0x2316D2) and fills it with
    // glTexSubImage2D; under NVIDIA threaded optimization the glGetIntegerv below drains the driver queue.
    if (level == 0 && !px) return;
    GLint bound = 0;
    glGetIntegerv(0x8069 /*GL_TEXTURE_BINDING_2D*/, &bound);
    if (bound == 0) return;
    if (level > 0) {
        const auto t = g_tex.find((GLuint)bound);
        if (t != g_tex.end() && level + 1 > t->second.levels && level < 16) t->second.levels = level + 1;
        for (Face& f : g_faces)
            if (f.id == (GLuint)bound && level + 1 > f.levels && level < 16) f.levels = level + 1;
        return;
    }
    g_tex.erase((GLuint)bound);
    for (size_t i = 0; i < g_faces.size(); ++i)
        if (g_faces[i].id == (GLuint)bound) { DropFace(i); break; }   // refilled
    const int bpp = format == GL_RGBA || format == 0x80E1 /*BGRA*/ ? 4 : format == GL_RGB || format == 0x80E0 ? 3 : 0;
    if (!candidate || !bpp) return;
    GLint pbo = 0, rowLen = 0, align = 4, skipR = 0, skipP = 0;
    glGetIntegerv(0x88EF /*GL_PIXEL_UNPACK_BUFFER_BINDING*/, &pbo);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLen);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skipR);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skipP);
    if (pbo || skipR || skipP || align <= 0) return;
    size_t stride = size_t(rowLen > 0 ? rowLen : w) * bpp;
    stride = (stride + align - 1) / align * align;
    const bool bgr = format == 0x80E1 || format == 0x80E0;
    const GLuint id = (GLuint)bound;
    Tex t;
    t.w = w, t.h = h;
    t.print = animate::MakePrint((const uint8_t*)px, w, h, bpp, stride, bgr, false);
    if (w >= 64 && h >= 32) {
        laptimer::Kind kind = laptimer::K_LAP;
        int channel = 0;
        t.o = laptimer::Detect((const uint8_t*)px, w, h, bpp, stride, &kind, &channel);
        std::vector<const Image*> firsts;
        for (const PaintAnim& a : g_paints) firsts.push_back(&a.frames[0]);
        if (t.o != laptimer::NOT_A_TIMER && kind == laptimer::K_CUSTOM)
            t.channel = channel, g_rows = t.o, Log("texture %u (%dx%d) is a frost_custom%d screen", id, w, h, channel);
        else if ((t.o = animate::MatchPaint((const uint8_t*)px, w, h, bpp, stride, bgr, firsts, &t.paint)) != laptimer::NOT_A_TIMER)
            Log("texture %u (%dx%d) is the animated paint %s", id, w, h, g_paints[t.paint].file.c_str());
        else t.paint = -1;
    }
    const Tex& kept = g_tex[id] = std::move(t);
    Face f;
    if (!FaceOf(id, kept, f)) return;
    if (f.screen >= 0)
        Log("texture %u (%dx%d, %s row first) is the screen %s", id, w, h, f.o == laptimer::TOP_FIRST ? "top" : "bottom", LiveOf(f).s.name.c_str());
    g_faces.push_back(f);
}

void APIENTRY hkTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border,
                           GLenum format, GLenum type, const void* px) {
    OnUpload(target, level, w, h, format, type, px);
    g_oTexImage2D(target, level, ifmt, w, h, border, format, type, px);
}

void APIENTRY hkDeleteTex(GLsizei n, const GLuint* ids) {
    for (GLsizei i = 0; ids && i < n; ++i) {
        g_tex.erase(ids[i]);
        for (size_t k = 0; k < g_faces.size(); ++k)
            if (g_faces[k].id == ids[i]) { g_faces.erase(g_faces.begin() + k); break; }
        DropOff(ids[i]);
    }
    g_oDeleteTex(n, ids);
}

// `px`, the texture's own size and row order, into it, with every mip level the game made.
void Put(GLuint id, int w, int h, int levels, const std::vector<uint8_t>& px) {
    using GenMip_t = void(APIENTRY*)(GLenum);
    static GenMip_t genMip = [] {
        auto p = (GenMip_t)wglGetProcAddress("glGenerateMipmap");
        if (reinterpret_cast<uintptr_t>(p) <= 3) p = (GenMip_t)wglGetProcAddress("glGenerateMipmapEXT");
        return reinterpret_cast<uintptr_t>(p) <= 3 ? nullptr : p;
    }();
    static std::vector<uint8_t> a, b;
    glBindTexture(GL_TEXTURE_2D, id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    if (levels < 2) return;
    if (genMip) { genMip(GL_TEXTURE_2D); return; }
    a = px;
    for (int lvl = 1; lvl < levels; ++lvl) {
        int ow, oh;
        laptimer::Half(a, w, h, b, ow, oh);
        glTexSubImage2D(GL_TEXTURE_2D, lvl, 0, 0, ow, oh, GL_RGBA, GL_UNSIGNED_BYTE, b.data());
        a.swap(b), w = ow, h = oh;
    }
}

// The canvas stretched over the whole texture.
void Upload(const Face& f, const Image& canvas) {
    static Image im;
    laptimer::Scale(canvas.px.data(), canvas.w, canvas.h, im, f.w, f.h);
    laptimer::ToUpload(im.px, f.w, f.h, f.o);
    Put(f.id, f.w, f.h, f.levels, im.px);
    const auto t = g_tex.find(f.id);
    if (t != g_tex.end()) t->second.drawn = true;
}

/// What a texture holds now, rows as GL has them: its first mip level no bigger than `side`.
bool Pixels(GLuint id, int side, Image& im) {
    using BindBuffer_t = void(APIENTRY*)(GLenum, GLuint);
    static const auto bindBuffer = (BindBuffer_t)wglGetProcAddress("glBindBuffer");
    GLint was = 0, pbo = 0, w = 0, h = 0, level = 0;
    glGetIntegerv(0x8069 /*GL_TEXTURE_BINDING_2D*/, &was);
    glGetIntegerv(0x88ED /*GL_PIXEL_PACK_BUFFER_BINDING*/, &pbo);
    glBindTexture(GL_TEXTURE_2D, id);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
    while ((std::max)(w, h) > side) {
        GLint nw = 0, nh = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, level + 1, GL_TEXTURE_WIDTH, &nw);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, level + 1, GL_TEXTURE_HEIGHT, &nh);
        if (nw < 1 || nh < 1) break;
        ++level, w = nw, h = nh;
    }
    const bool ok = w > 0 && h > 0;
    if (ok) {
        im.init(w, h);
        glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
        if (pbo && bindBuffer) bindBuffer(0x88EB /*GL_PIXEL_PACK_BUFFER*/, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        for (GLenum p : {GLenum(GL_PACK_ROW_LENGTH), GLenum(GL_PACK_SKIP_ROWS), GLenum(GL_PACK_SKIP_PIXELS), GLenum(GL_PACK_SWAP_BYTES)}) glPixelStorei(p, 0);
        glGetTexImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, im.px.data());
        if (pbo && bindBuffer) bindBuffer(0x88EB, GLuint(pbo));
        glPopClientAttrib();
    }
    glBindTexture(GL_TEXTURE_2D, GLuint(was));
    return ok;
}

// The paint's frames i and i + 1 drawn into the face on the GPU, the second over the first by the
// fraction between them, then its mips made: smooth at any frame rate. The CPU path (Upload) cost
// ~10 ms a frame for a 1024 paint with mips (LtBlit in frostmod measured the same). False = the
// face can't be drawn into (a compressed format): the caller uploads whole frames instead.
static int g_paintUpdates = 0, g_paintGpuN = 0, g_screenUploads = 0;
static double g_paintMs = 0, g_paintGpuMs = 0;   // CPU time in Frame, GPU time from a timer query

bool Crossfade(const Face& f, PaintAnim& a, int i, double frac) {
    static struct {
        void(APIENTRY* genFb)(GLsizei, GLuint*);
        void(APIENTRY* bindFb)(GLenum, GLuint);
        void(APIENTRY* fbTex)(GLenum, GLenum, GLenum, GLuint, GLint);
        GLenum(APIENTRY* status)(GLenum);
        void(APIENTRY* genMip)(GLenum);
        void(APIENTRY* useProgram)(GLuint);
        void(APIENTRY* activeTexture)(GLenum);
        void(APIENTRY* bindSampler)(GLuint, GLuint);   // GL 3.3: may be missing
        void(APIENTRY* genQueries)(GLsizei, GLuint*);
        void(APIENTRY* beginQuery)(GLenum, GLuint);
        void(APIENTRY* endQuery)(GLenum);
        void(APIENTRY* queryiv)(GLuint, GLenum, GLint*);
        void(APIENTRY* query64)(GLuint, GLenum, unsigned long long*);
        GLuint fb, q;
        bool pending;
    } gl = [] {
        auto get = [](const char* n) { void* p = (void*)wglGetProcAddress(n); return reinterpret_cast<uintptr_t>(p) <= 3 ? nullptr : p; };
        decltype(gl) g{};
        g.genFb = (decltype(g.genFb))get("glGenFramebuffers");
        g.bindFb = (decltype(g.bindFb))get("glBindFramebuffer");
        g.fbTex = (decltype(g.fbTex))get("glFramebufferTexture2D");
        g.status = (decltype(g.status))get("glCheckFramebufferStatus");
        g.genMip = (decltype(g.genMip))get("glGenerateMipmap");
        g.useProgram = (decltype(g.useProgram))get("glUseProgram");
        g.activeTexture = (decltype(g.activeTexture))get("glActiveTexture");
        g.bindSampler = (decltype(g.bindSampler))get("glBindSampler");
        g.genQueries = (decltype(g.genQueries))get("glGenQueries");
        g.beginQuery = (decltype(g.beginQuery))get("glBeginQuery");
        g.endQuery = (decltype(g.endQuery))get("glEndQuery");
        g.queryiv = (decltype(g.queryiv))get("glGetQueryObjectiv");
        g.query64 = (decltype(g.query64))get("glGetQueryObjectui64v");
        if (g.genQueries && g.beginQuery && g.endQuery && g.queryiv && g.query64) g.genQueries(1, &g.q);
        if (g.genFb && g.bindFb && g.fbTex && g.status && g.genMip && g.useProgram && g.activeTexture) g.genFb(1, &g.fb);
        return g;
    }();
    if (!gl.fb) return false;
    if (gl.pending) {   // last update's GPU time, read only once ready: never a stall
        GLint ready = 0;
        gl.queryiv(gl.q, 0x8867 /*QUERY_RESULT_AVAILABLE*/, &ready);
        if (ready) {
            unsigned long long ns = 0;
            gl.query64(gl.q, 0x8866 /*QUERY_RESULT*/, &ns);
            g_paintGpuMs += ns / 1e6, ++g_paintGpuN, gl.pending = false;
        }
    }
    const int n = int(a.frames.size());
    if (a.tex.empty()) {
        a.tex.resize(n);
        glGenTextures(n, a.tex.data());
        for (int k = 0; k < n; ++k) {
            glBindTexture(GL_TEXTURE_2D, a.tex[k]);
            // the original: the hooked one would take frame 0 for the paint itself
            g_oTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, a.frames[k].w, a.frames[k].h, 0, GL_RGBA, GL_UNSIGNED_BYTE, a.frames[k].px.data());
            gl.genMip(GL_TEXTURE_2D);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F /*CLAMP_TO_EDGE*/);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
        }
    }
    GLint fbo[2] = {}, prog = 0, sampler = 0;
    glGetIntegerv(0x8CA6 /*DRAW_FRAMEBUFFER_BINDING*/, &fbo[0]);
    glGetIntegerv(0x8CAA /*READ_FRAMEBUFFER_BINDING*/, &fbo[1]);
    glGetIntegerv(0x8B8D /*CURRENT_PROGRAM*/, &prog);
    gl.bindFb(0x8D40 /*FRAMEBUFFER*/, gl.fb);
    gl.fbTex(0x8D40, 0x8CE0 /*COLOR_ATTACHMENT0*/, GL_TEXTURE_2D, f.id, 0);
    const bool ok = gl.status(0x8D40) == 0x8CD5 /*COMPLETE*/;
    if (ok) {
        glPushAttrib(GL_ENABLE_BIT | GL_VIEWPORT_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT | GL_POLYGON_BIT | GL_SCISSOR_BIT | GL_TRANSFORM_BIT);
        for (GLenum m : {GLenum(GL_PROJECTION), GLenum(GL_MODELVIEW), GLenum(GL_TEXTURE)}) glMatrixMode(m), glPushMatrix(), glLoadIdentity();
        gl.useProgram(0);
        for (GLenum u = 1; u < 4; ++u) gl.activeTexture(0x84C0 /*TEXTURE0*/ + u), glDisable(GL_TEXTURE_2D);
        gl.activeTexture(0x84C0);
        if (gl.bindSampler) glGetIntegerv(0x8919 /*SAMPLER_BINDING*/, &sampler), gl.bindSampler(0, 0);
        for (GLenum c : {GLenum(GL_DEPTH_TEST), GLenum(GL_CULL_FACE), GLenum(GL_BLEND), GLenum(GL_ALPHA_TEST), GLenum(GL_SCISSOR_TEST), GLenum(GL_STENCIL_TEST), GLenum(GL_LIGHTING), GLenum(GL_FOG), GLenum(0x8DB9) /*FRAMEBUFFER_SRGB*/})
            glDisable(c);
        glEnable(GL_TEXTURE_2D);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glViewport(0, 0, f.w, f.h);
        // texture row 0 is the image's top; the face's row 0 is the top too unless it is BOTTOM_FIRST
        const float s = f.o == laptimer::BOTTOM_FIRST ? -1.f : 1.f;
        auto quad = [&](GLuint t, float alpha) {
            glBindTexture(GL_TEXTURE_2D, t);
            glColor4f(1, 1, 1, alpha);
            glBegin(GL_QUADS);
            glTexCoord2f(0, 0), glVertex2f(-1, -s);
            glTexCoord2f(1, 0), glVertex2f(1, -s);
            glTexCoord2f(1, 1), glVertex2f(1, s);
            glTexCoord2f(0, 1), glVertex2f(-1, s);
            glEnd();
        };
        const bool timed = gl.q && !gl.pending;
        if (timed) gl.beginQuery(0x88BF /*TIME_ELAPSED*/, gl.q);
        quad(a.tex[i], 1);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        quad(a.tex[(i + 1) % n], float(frac));
        glBindTexture(GL_TEXTURE_2D, f.id);
        gl.genMip(GL_TEXTURE_2D);
        if (timed) gl.endQuery(0x88BF), gl.pending = true;
        if (gl.bindSampler) gl.bindSampler(0, sampler);
        for (GLenum m : {GLenum(GL_TEXTURE), GLenum(GL_MODELVIEW), GLenum(GL_PROJECTION)}) glMatrixMode(m), glPopMatrix();
        glPopAttrib();
        gl.useProgram(prog);
    }
    gl.bindFb(0x8CA9 /*DRAW_FRAMEBUFFER*/, fbo[0]);
    gl.bindFb(0x8CA8 /*READ_FRAMEBUFFER*/, fbo[1]);
    return ok;
}

// ---- glow: a face with glow = on is drawn twice more after the game draws it ----
// The game's shaders light a part from the scene only (gl_FrontMaterial.emission is never read), so
// its own draw stays dark at night and in shade. Over it go the screen's own light, unlit and added,
// and a halo: the part again, shifted round itself by a few cm and read from its blurrier mips.
using DrawElements_t = void(APIENTRY*)(GLenum, GLsizei, GLenum, const void*);
using DrawRange_t    = void(APIENTRY*)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void*);
DrawElements_t g_oDrawElements = nullptr;
DrawRange_t    g_oDrawRange = nullptr;
using DrawRangeBV_t = void(APIENTRY*)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void*, GLint);
DrawRangeBV_t  g_oDrawRangeBV = nullptr;

struct GlowGl {
    GLuint prog = 0;
    GLint halo = -1, gain = -1, lod = -1, shell = -1, tint = -1, soft = -1;
    void(APIENTRY* use)(GLuint) = nullptr;
    void(APIENTRY* activeTexture)(GLenum) = nullptr;
    void(APIENTRY* uniform1f)(GLint, GLfloat) = nullptr;
    void(APIENTRY* uniform3f)(GLint, GLfloat, GLfloat, GLfloat) = nullptr;
} g_glow;

bool GlowInit() {
    auto get = [](const char* n) { void* p = (void*)wglGetProcAddress(n); return reinterpret_cast<uintptr_t>(p) <= 3 ? nullptr : p; };
    using CreateShader_t = GLuint(APIENTRY*)(GLenum);
    using ShaderSource_t = void(APIENTRY*)(GLuint, GLsizei, const char* const*, const GLint*);
    using Uint_t         = void(APIENTRY*)(GLuint);
    using Attach_t       = void(APIENTRY*)(GLuint, GLuint);
    using GetProgramiv_t = void(APIENTRY*)(GLuint, GLenum, GLint*);
    using Uniform_t      = GLint(APIENTRY*)(GLuint, const char*);
    auto createShader = (CreateShader_t)get("glCreateShader");
    auto source = (ShaderSource_t)get("glShaderSource");
    auto compile = (Uint_t)get("glCompileShader");
    auto createProgram = (GLuint(APIENTRY*)())get("glCreateProgram");
    auto attach = (Attach_t)get("glAttachShader");
    auto link = (Uint_t)get("glLinkProgram");
    auto programiv = (GetProgramiv_t)get("glGetProgramiv");
    auto uniform = (Uniform_t)get("glGetUniformLocation");
    g_glow.use = (Uint_t)get("glUseProgram");
    g_glow.activeTexture = (void(APIENTRY*)(GLenum))get("glActiveTexture");
    g_glow.uniform1f = (void(APIENTRY*)(GLint, GLfloat))get("glUniform1f");
    g_glow.uniform3f = (void(APIENTRY*)(GLint, GLfloat, GLfloat, GLfloat))get("glUniform3f");
    if (!createShader || !source || !compile || !createProgram || !attach || !link || !programiv || !uniform ||
        !g_glow.use || !g_glow.activeTexture || !g_glow.uniform1f || !g_glow.uniform3f)
        return false;
    // halo = (direction, radius in m). The shifted copies keep the part's own depth, so whatever is in front of it covers them.
    // shell (m) instead swells the part along its normals and pulls it towards the eye by twice that,
    // so a bulb's light spills over the plastic it lies on; rim (to the power soft) fades the shell out at its edges.
    const char* vs =
        "uniform vec3 halo;\n"
        "uniform float shell;\n"
        "varying vec3 normal, view;\n"
        "void main() {\n"
        "    vec4 eye = gl_ModelViewMatrix * gl_Vertex;\n"
        "    vec3 n = normalize(gl_NormalMatrix * gl_Normal);\n"
        "    eye.xyz += n * shell - normalize(eye.xyz) * shell * 2.0;\n"
        "    gl_Position = shell > 0.0 ? gl_ProjectionMatrix * eye : ftransform();\n"
        "    gl_Position.xy += halo.xy * halo.z * vec2(gl_ProjectionMatrix[0][0], gl_ProjectionMatrix[1][1]);\n"
        "    normal = n, view = eye.xyz;\n"
        "    gl_TexCoord[0] = gl_MultiTexCoord0;\n"
        "}\n";
    // squared and times the saturation: the dark background and grey or white paint stay unlit,
    // only the coloured light glows
    const char* fs =
        "uniform sampler2D tex;\n"
        "uniform float gain, lod, tint, shell, soft;\n"
        "varying vec3 normal, view;\n"
        "void main() {\n"
        "    if (tint > 0.0) { gl_FragColor = vec4(0.13, 0.78, 1.0, tint); return; }\n"
        "    vec3 c = texture2D(tex, gl_TexCoord[0].st, lod).rgb;\n"
        "    float rim = shell > 0.0 ? pow(abs(dot(normalize(normal), normalize(view))), soft) : 1.0;\n"
        "    float s = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));\n"
        "    gl_FragColor = vec4(c * c * s * gain * rim, 1.0);\n"
        "}\n";
    const GLuint v = createShader(0x8B31 /*GL_VERTEX_SHADER*/), f = createShader(0x8B30 /*GL_FRAGMENT_SHADER*/);
    source(v, 1, &vs, nullptr), compile(v);
    source(f, 1, &fs, nullptr), compile(f);
    const GLuint prog = createProgram();
    attach(prog, v), attach(prog, f), link(prog);
    GLint ok = 0;
    programiv(prog, 0x8B82 /*GL_LINK_STATUS*/, &ok);
    if (!ok) return false;
    g_glow.halo = uniform(prog, "halo"), g_glow.gain = uniform(prog, "gain"), g_glow.lod = uniform(prog, "lod");
    g_glow.shell = uniform(prog, "shell"), g_glow.tint = uniform(prog, "tint"), g_glow.soft = uniform(prog, "soft");
    g_glow.prog = prog;
    return true;
}

// The glowing face on texture unit 0 (where the game binds a part's colour), if one is.
// A scene is ~2000 draws and asking GL for the bound texture costs on each. So one frame in 2 s
// asks on every draw and keeps the index counts the glowing parts drew with; the frames between
// ask only on draws of those counts. A bike that comes on track starts glowing within 2 s.
// The same survey notes which parts each texture is on, for the menu's picker and for flat textures.
std::vector<GLsizei> g_glowCounts;
bool g_glowSurvey = true;
bool g_partSurvey = false, g_newParts = false;
bool g_picking = false;     // the menu's picker is open: parts are noted four times a second
GLuint g_lit = 0;          // the texture the mouse is on in the menu's picker: its parts light up
bool g_overhaul = false;   // Graphics Overhaul's plugin is in the game
int g_halos = 0;           // parts given a halo this frame

void NotePart(GLuint tex, GLsizei count) {
    const auto t = g_tex.find(tex);
    if (t == g_tex.end()) return;
    float proj[16], mv[16];
    glGetFloatv(GL_PROJECTION_MATRIX, proj);
    if (proj[15] != 0) return;   // the HUD and the shadow maps: no perspective
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    const float reach = g_inEvent ? 3.0f : 8.0f;   // the menu's camera stands back from the bike
    if (mv[12] * mv[12] + mv[13] * mv[13] + mv[14] * mv[14] < reach * reach) t->second.nearAt = GetTickCount64();
    std::vector<GLsizei>& c = t->second.counts;
    if (c.size() < 64 && std::find(c.begin(), c.end(), count) == c.end()) c.push_back(count), g_newParts = true;
}

struct Bound { Face* glow = nullptr; Face* leader = nullptr; bool lit = false; };
Bound BoundNow(GLsizei count) {
    if (!g_glow.prog) return {};
    // only the index counts seen drawn with a hooked face since the last survey cost a glGet
    const bool known = g_glowSurvey || std::find(g_glowCounts.begin(), g_glowCounts.end(), count) != g_glowCounts.end();
    bool glows = false, leaders = false;
    if (known)
        for (const Face& f : g_faces) glows |= f.glow && !g_glowOff, leaders |= f.leader && !f.always;
    bool lit = false;
    if (g_lit) {
        const auto t = g_tex.find(g_lit);
        lit = t != g_tex.end() && std::find(t->second.counts.begin(), t->second.counts.end(), count) != t->second.counts.end();
    }
    if (!glows && !leaders && !lit && !g_partSurvey) return {};
    GLint unit = 0, tex = 0;
    glGetIntegerv(0x84E0 /*GL_ACTIVE_TEXTURE*/, &unit);
    if (unit != 0x84C0) g_glow.activeTexture(0x84C0 /*GL_TEXTURE0*/);
    glGetIntegerv(0x8069 /*GL_TEXTURE_BINDING_2D*/, &tex);
    if (unit != 0x84C0) g_glow.activeTexture(unit);
    if (g_partSurvey) NotePart(GLuint(tex), count);
    Bound b;
    b.lit = lit && GLuint(tex) == g_lit;
    for (Face& f : g_faces) {
        if (f.id != (GLuint)tex) continue;
        const bool glow = glows && f.glow, leader = leaders && f.leader && !f.always;
        if (!glow && !leader) continue;
        if (g_glowSurvey && std::find(g_glowCounts.begin(), g_glowCounts.end(), count) == g_glowCounts.end())
            g_glowCounts.push_back(count);
        if (glow) b.glow = &f;
        if (leader) b.leader = &f;
        break;
    }
    return b;
}

// The part the mouse is on in the menu, lit: a ring of light round it, then the part again as the
// game draws it, washed in the same cyan.
template <class Draw> void Light(Draw draw) {
    GLint prog = 0;
    glGetIntegerv(0x8B8D /*GL_CURRENT_PROGRAM*/, &prog);
    auto wash = [&](bool ring) {
        glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_LEQUAL);
        glDisable(GL_ALPHA_TEST);
        g_glow.use(g_glow.prog);
        g_glow.uniform1f(g_glow.shell, 0);
        g_glow.uniform3f(g_glow.halo, 0, 0, 0);
        g_glow.uniform1f(g_glow.tint, ring ? 0.1f : 0.42f);
        if (!ring) draw();
        for (int k = 0; ring && k < 24; ++k) {
            const float a = k * 0.785398f;
            g_glow.uniform3f(g_glow.halo, std::cos(a), std::sin(a), k < 8 ? 0.003f : k < 16 ? 0.006f : 0.010f);
            draw();
        }
        g_glow.uniform1f(g_glow.tint, 0);
        g_glow.use(GLuint(prog));
        glPopAttrib();
    };
    wash(true);
    draw();
    wash(false);
}

template <class Draw> void Glow(Face& f, Draw draw) {
    if (!f.glowSeen) {
        f.glowSeen = true;
        GLint prog = 0, fbo = 0;
        glGetIntegerv(0x8B8D /*GL_CURRENT_PROGRAM*/, &prog);
        glGetIntegerv(0x8CA6 /*GL_DRAW_FRAMEBUFFER_BINDING*/, &fbo);
        Log("%s glows: drawn by program %d into framebuffer %d", f.screen >= 0 ? LiveOf(f).s.name.c_str() : ("frost_custom" + std::to_string(f.channel)).c_str(), prog, fbo);
    }
    // The few states changed, put back by hand: glPushAttrib costs more than all of them.
    GLint prog = 0, src = 0, dst = 0, depthFunc = 0;
    GLboolean blend = 0, alphaTest = 0, depthMask = 0;
    float mv[16];
    glGetIntegerv(0x8B8D /*GL_CURRENT_PROGRAM*/, &prog);
    glGetIntegerv(GL_BLEND_SRC, &src);
    glGetIntegerv(GL_BLEND_DST, &dst);
    glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    glGetBooleanv(GL_BLEND, &blend);
    glGetBooleanv(GL_ALPHA_TEST, &alphaTest);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glDepthMask(GL_FALSE);
    glDepthFunc(GL_LEQUAL);
    glDisable(GL_ALPHA_TEST);
    g_glow.use(g_glow.prog);
    g_glow.uniform3f(g_glow.halo, 0, 0, 0);
    g_glow.uniform1f(g_glow.shell, 0);
    // Graphics Overhaul draws the scene into its own HDR target and blooms what is over 1.0 there:
    // with it, the part's light goes in strong enough to bloom and the halo is left to its bloom.
    g_glow.uniform1f(g_glow.gain, g_overhaul ? 3.5f : f.bulbs || f.leader ? 2.4f : 1.5f);   // a bulb burns bright at its core, its colour still showing
    g_glow.uniform1f(g_glow.lod, 0);
    draw();
    // A halo costs 16 draws: only parts within 8 m get one, and only the first 8 of a frame
    // (about two bikes), which keeps a full gate of glowing bikes under 0.5 ms
    // A leader light is there to be seen from the riders around: its glow reaches 30 m.
    const float reachHalo = f.leader ? 30.0f : 8.0f;
    const bool nearby = mv[12] * mv[12] + mv[13] * mv[13] + mv[14] * mv[14] < reachHalo * reachHalo && g_halos < 8;
    g_halos += nearby;
    // A bulb is ~2 cm across: shifted copies of it read as stamps, shells round it as a soft glow,
    // kept tight so the glass's shape and colour still show through.
    // Past 2.5 m the shells grow with distance, so from the chase cam a bulb still reads as a light.
    const float shell[] = {0.003f, 0.008f, 0.014f}, shellGain[] = {0.7f, 0.4f, 0.2f};
    const float away = (std::max)(1.0f, std::sqrt(mv[12] * mv[12] + mv[13] * mv[13] + mv[14] * mv[14]) / 2.5f);
    for (int r = 0; r < 3 && nearby && !g_overhaul && f.bulbs; ++r) {
        g_glow.uniform1f(g_glow.gain, shellGain[r]);
        g_glow.uniform1f(g_glow.shell, shell[r] * away);
        draw();
    }
    // A leader light glows in its own shape (animate::GlowOfLeader), from one even colour: no LED shows twice.
    const animate::LeaderGlow lead = animate::GlowOfLeader(std::sqrt(mv[12] * mv[12] + mv[13] * mv[13] + mv[14] * mv[14]));
    for (int r = 0; r < 4 && nearby && !g_overhaul && f.leader; ++r) {
        g_glow.uniform1f(g_glow.soft, 2.0f);
        g_glow.uniform1f(g_glow.lod, 5.0f);
        g_glow.uniform1f(g_glow.gain, lead.gain[r]);
        g_glow.uniform1f(g_glow.shell, lead.shell[r]);
        draw();
    }
    g_glow.uniform1f(g_glow.soft, 1.0f);
    g_glow.uniform1f(g_glow.lod, 0);
    g_glow.uniform1f(g_glow.shell, 0);
    // From blurred mips, so a shifted copy is a soft glow and not a second, ghosted picture
    const float radius[] = {0.01f, 0.03f}, gain[] = {0.6f, 0.45f};
    const bool picture = f.screen >= 0 && !LiveOf(f).frames.empty();   // a PNG or GIF: one bright shape on black would show as eight
    const float lod[] = {picture ? 4.0f : 2.0f, picture ? 6.0f : 4.0f};
    for (int r = 0; r < 2 && nearby && !g_overhaul && !f.bulbs && !f.leader; ++r) {
        g_glow.uniform1f(g_glow.gain, gain[r]);
        g_glow.uniform1f(g_glow.lod, lod[r]);
        for (int k = 0; k < 8; ++k) {
            const float a = k * 0.785398f + r * 0.392699f;
            g_glow.uniform3f(g_glow.halo, std::cos(a), std::sin(a), radius[r]);
            draw();
        }
    }
    g_glow.use(prog);
    if (!blend) glDisable(GL_BLEND);
    glBlendFunc(src, dst);
    glDepthMask(depthMask);
    glDepthFunc(depthFunc);
    if (alphaTest) glEnable(GL_ALPHA_TEST);
}

// ---- leader lights: one texture for every bike of the model, so each bike's light is switched as it
// is drawn. Each draw's place in the camera's space is kept; at the swap they are matched to the
// riders (animate::MatchLights), and the next frame's draws take the verdict of the light drawn
// nearest them. A light lit on no bike draws its unlit copy (g_offs) instead.
struct Sight { int ch; animate::V3 eye; bool lit; int num; int area; };   // area: the viewport's, to tell the main view from shadow maps   // area: the viewport's, to tell the main view from shadow maps
std::vector<Sight> g_sights, g_lastSights;   // this frame's leader lights as drawn; last frame's, judged
bool g_leaderGate = false;                    // the draws are hooked: lights are switched bike by bike
// The onboard camera seen from the camera itself (animate::Onboard): while asked for, each draw's modelview
// until one has its eye at our head. Asked for one frame in 8: a glGet per draw.
bool g_eyeWant = false, g_eyeOnBike = false;
animate::V3 g_eyeBike;
float g_eyeYaw = animate::Race::kNoYaw;
animate::View g_eyeView;   // the view's upright and the way we face in it, from the same matrix
void LookForEye() {
    float mv[16], pr[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    if (!animate::Onboard::EyeOnBike(mv, g_eyeBike)) return;
    glGetFloatv(GL_PROJECTION_MATRIX, pr);
    if (!dyncam::WorldProjection(pr, nullptr)) return;   // a shadow map or the sky cube
    g_eyeOnBike = true, g_eyeWant = false;
    g_eyeView = animate::ViewOf(mv, g_eyeBike, g_eyeYaw, pr[0] < 0, pr[11] > 0);   // flipped as in LeaderLit
}

bool LeaderLit(const Face& f) {
    float mv[16], pr[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    glGetFloatv(GL_PROJECTION_MATRIX, pr);
    // The matcher works in the usual GL eye space: x right, y up, looking down -z. This game's projection
    // carries a z flip (its eye space looks down +z, see dyncam's WorldProjection): taken raw, ahead read as
    // behind and every side swapped, so the middle of a gate row lit its other neighbour (run 1224-095703).
    const float sx = pr[0] < 0 ? -1.0f : 1.0f, sz = pr[11] > 0 ? -1.0f : 1.0f;
    for (int c = 0; c < 4; ++c) mv[c * 4] *= sx, mv[c * 4 + 2] *= sz;   // rows 0 and 2 of every column
    const animate::V3 e{mv[12], mv[13], mv[14]};
    bool lit = false;
    float best = 1e9f;
    const float tol = (std::max)(1.0f, 0.1f * animate::Dist(e, animate::V3{}));
    for (const Sight& s : g_lastSights) {
        const float d = animate::Dist(s.eye, e);
        if (s.ch == f.channel && d < tol && d < best) best = d, lit = s.lit;
    }
    GLint vp[4] = {};
    glGetIntegerv(GL_VIEWPORT, vp);
    if (g_sights.size() < 64) g_sights.push_back({f.channel, e, false, -1, vp[2] * vp[3]});
    return lit;
}

void BindUnit0(GLuint tex) {
    GLint unit = 0;
    glGetIntegerv(0x84E0 /*GL_ACTIVE_TEXTURE*/, &unit);
    if (unit != 0x84C0) g_glow.activeTexture(0x84C0);
    glBindTexture(GL_TEXTURE_2D, tex);
    if (unit != 0x84C0) g_glow.activeTexture(unit);
}

template <class Draw> void Drawn(GLsizei n, Draw draw) {
    if (g_eyeWant) LookForEye();
    const Bound b = BoundNow(n);
    GLuint off = 0;
    if (b.leader && !LeaderLit(*b.leader)) {
        const auto o = g_offs.find(b.leader->id);
        if (o != g_offs.end()) off = o->second.id;
    }
    if (off) BindUnit0(off);
    draw();
    if (b.glow && !off) Glow(*b.glow, draw);   // an unlit lens: no glow either
    if (b.lit) Light(draw);
    if (off) BindUnit0(b.leader->id);
}

void APIENTRY hkDrawElements(GLenum mode, GLsizei n, GLenum type, const void* idx) {
    Drawn(n, [&] { g_oDrawElements(mode, n, type, idx); });
}

void APIENTRY hkDrawRange(GLenum mode, GLuint lo, GLuint hi, GLsizei n, GLenum type, const void* idx) {
    Drawn(n, [&] { g_oDrawRange(mode, lo, hi, n, type, idx); });
}

void APIENTRY hkDrawRangeBV(GLenum mode, GLuint lo, GLuint hi, GLsizei n, GLenum type, const void* idx, GLint base) {
    Drawn(n, [&] { g_oDrawRangeBV(mode, lo, hi, n, type, idx, base); });
}

// The leader light's unlit copy, the face's size, with its mips.
GLuint MakeOff(Off& off, int w, int h, const void* px) {
    using GenMip_t = void(APIENTRY*)(GLenum);
    static GenMip_t genMip = [] {
        auto p = (GenMip_t)wglGetProcAddress("glGenerateMipmap");
        return reinterpret_cast<uintptr_t>(p) <= 3 ? nullptr : p;
    }();
    if (!off.id) {
        glGenTextures(1, &off.id);
        glBindTexture(GL_TEXTURE_2D, off.id);
        g_oTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);   // the original: no face of its own
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, genMip ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    } else {
        glBindTexture(GL_TEXTURE_2D, off.id);
        if (px) glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    }
    if (px && genMip) genMip(GL_TEXTURE_2D);
    return off.id;
}

// The leader light's unlit copy of a frost_custom template: the lens drawn dark, the face's size, with its mips.
void UploadOff(const Face& f, const Image& canvas) {
    static const bool mips = reinterpret_cast<uintptr_t>(wglGetProcAddress("glGenerateMipmap")) > 3;
    Off& off = g_offs[f.id];
    MakeOff(off, f.w, f.h, nullptr);
    Face o = f;
    o.id = off.id, o.levels = mips ? 2 : 1;   // Put makes the rest of the chain
    Upload(o, canvas);
}

// The three draw calls the game imports. The extensions only come from a live context: hooked at the
// first frame, with the glow shader.
void HookDraws() {
    if (!GlowInit()) { Log("glow off: no GLSL program"); return; }
    struct H { const char* n; void* t; void* d; void** o; };
    const H hs[] = {{"glDrawElements", (void*)GetProcAddress(GetModuleHandleA("opengl32.dll"), "glDrawElements"),
                     (void*)&hkDrawElements, (void**)&g_oDrawElements},
                    {"glDrawRangeElementsEXT", (void*)wglGetProcAddress("glDrawRangeElementsEXT"),
                     (void*)&hkDrawRange, (void**)&g_oDrawRange},
                    {"glDrawRangeElementsBaseVertex", (void*)wglGetProcAddress("glDrawRangeElementsBaseVertex"),
                     (void*)&hkDrawRangeBV, (void**)&g_oDrawRangeBV}};
    for (const H& h : hs)
        if (reinterpret_cast<uintptr_t>(h.t) <= 3 || MH_CreateHook(h.t, h.d, h.o) != MH_OK || MH_EnableHook(h.t) != MH_OK) {
            Log("glow off: %s could not be hooked", h.n);
            return;
        }
    g_leaderGate = true;
    Log("glow on: \\ turns it off and on");
}

// FrostMod takes this name in every game it runs in (src/frostmod.cpp, ClaimProcess).
bool FrostModHere() {
    char name[64];
    sprintf_s(name, "Local\\FrostModActive-%lu", GetCurrentProcessId());
    HANDLE h = OpenMutexA(SYNCHRONIZE, FALSE, name);
    if (h) CloseHandle(h);
    return h != nullptr;
}

// With FrostMod in the game, the channels MXB App is drawing right now: FrostMod shows those, so
// this plugin leaves them alone until the app stops. Without FrostMod nobody shows the app's
// frames, so every channel stays ours. The block is only read, never made or written.
animate::Writers g_writers;
const uint8_t* Block(uint64_t now) {
    static bool frostmod = false;
    static const uint8_t* view = nullptr;
    static uint64_t nextTry = 0;
    if (view || now < nextTry) return view;
    nextTry = now + 2000;
    if (!frostmod && !(frostmod = FrostModHere())) return nullptr;
    HANDLE map = OpenFileMappingA(FILE_MAP_READ, FALSE, displayfeed::kMappingName);
    if (!map) return nullptr;
    const auto* v = (const uint8_t*)MapViewOfFile(map, FILE_MAP_READ, 0, 0, displayfeed::kBytes);
    CloseHandle(map);   // the view keeps the block
    if (v && displayfeed::Valid(v, displayfeed::kBytes)) {
        Log("FrostMod and MXB App's screens are in this game: a channel the app draws is left to it");
        return view = v;
    }
    if (v) UnmapViewOfFile(v);
    return nullptr;
}

static double g_topKmh = 0;

// Render thread only: what Frame worked from this frame, which the menu shows and changes.
Packs g_packs = std::make_shared<std::vector<animate::Pack>>();
std::string g_pickBike;
std::map<std::string, std::string> g_pick;   // each screen's pick for g_pickBike, by KeyOf
animate::Values g_shown;                                     // this frame's values, for the menu's previews
animate::Config g_shownCfg;
std::atomic<bool> g_paintsOn{true};
bool g_updateOn = true;
bool g_locked = false;   // opened from animate.dlo.mxbsecure, a copy locked to this rider

/// What a face shows: a screen of an animate.ini, or a frost_custom channel.
struct Slot {
    const Live* l = nullptr;
    int ch = 0;
    bool operator==(const Slot& o) const { return l == o.l && ch == o.ch; }
};
Slot SlotOf(const Face& f) { return f.screen >= 0 ? Slot{&LiveOf(f), 0} : Slot{nullptr, f.channel}; }
std::string KeyOf(const Slot& s) { return s.l ? animate::Lower(s.l->s.name) : std::to_string(s.ch); }
std::string NameOf(const Slot& s) { return s.l ? s.l->s.name : "frost_custom" + std::to_string(s.ch); }

/// The rider's pick for it: a pack's folder, "" = the model's own.
const std::string& PickOf(const Slot& s) {
    const std::string key = KeyOf(s);
    const auto at = g_pick.find(key);
    return at != g_pick.end() ? at->second : g_pick[key] = ChoiceRead(g_pickBike + "|" + key);
}

const animate::Pack* PackIn(const std::string& folder) {
    for (const animate::Pack& p : *g_packs)
        if (animate::Lower(p.folder) == animate::Lower(folder)) return &p;
    return nullptr;
}
/// The pack a screen of an animate.ini shows by itself, if its `show` is one.
const animate::Pack* OwnPack(const Slot& s) { return s.l && s.l->frames.empty() ? PackIn(animate::FaceFolder(s.l->s.show)) : nullptr; }

/// The packs a screen on any texture can show. Bulbs need the template's own layout.
bool AnyPart(const animate::Pack& p, const std::string& bike) {
    return p.spec.preset != animate::P_LIGHTS && (p.bike == "*" || animate::Lower(p.bike) == animate::Lower(bike));
}

// The model's own screen first (nullptr) if its animate.ini names it, then the packs for it. A
// channel with neither is another model's (a helmet, gear): it is left alone. A creator's own
// picture has no other choice.
std::vector<const animate::Pack*> Choices(const Slot& s, const animate::Config& cfg, const std::string& bike) {
    std::vector<const animate::Pack*> c;
    if (s.l || cfg.on[s.ch]) c.push_back(nullptr);
    const animate::Pack* own = OwnPack(s);
    for (const animate::Pack& p : *g_packs)
        if (s.l ? s.l->frames.empty() && &p != own && AnyPart(p, bike) : p.fits(bike, s.ch)) c.push_back(&p);
    return c;
}

const animate::Spec& SpecOf(const Slot& s, const animate::Pack* p, const animate::Config& cfg) {
    if (!p) p = OwnPack(s);
    return p ? p->spec : s.l ? s.l->s.spec : cfg.spec[s.ch];
}

/// `p` on the slot's canvas, the model's own for nullptr, the right way up.
void Content(const Slot& s, const animate::Pack* p, const animate::Config& cfg, const animate::Values& v, uint64_t now, Image& im) {
    if (s.l && !p && !s.l->frames.empty()) { im = s.l->frames[size_t(FrameAt(*s.l, now))]; return; }
    const int units = s.l && s.l->s.units ? s.l->s.spec.mph : -1;
    if (!p) p = OwnPack(s);
    if (p) animate::DrawPack(im, *p, v, now / 1000.0, units);
    else animate::Draw(im, s.l ? s.l->s.spec : cfg.spec[s.ch], v);
}

void Pick(const Slot& s, const animate::Pack* p, int i, size_t n) {
    g_pick[KeyOf(s)] = p ? p->folder : "";
    ChoiceSave(g_pickBike + "|" + KeyOf(s), p ? p->folder : "");
    Log("%s: %s (%d of %zu)", NameOf(s).c_str(), p ? p->name.c_str() : "the model's own screen", i + 1, n);
}

// ---- a screen being made in the menu: live on the bike at once, gone again if it isn't saved ----
struct Original { GLuint id; int levels; Image im; };
std::vector<Original> g_originals;   // the game's own pixels of the textures the draft draws over
bool g_restore = false;              // the draft is gone: the next frame puts them back

/// The draft has changed, or is new: every face is found and drawn again.
void Redraft() {
    g_draftOn = true;
    FindFaces();
    for (const Face& f : g_faces) {
        bool kept = f.screen != kDraft;
        for (const Original& o : g_originals) kept |= o.id == f.id;
        Original o{f.id, f.levels, {}};
        if (!kept && Pixels(f.id, 1 << 20, o.im)) g_originals.push_back(std::move(o));
    }
}
void Undraft(bool restore) {
    if (!g_draftOn) return;
    g_draftOn = false, g_restore = restore;
    if (!restore) g_originals.clear();
    FindFaces();
}

void Frame() {
    g_halos = 0;
    static int frames = 0;
    static uint64_t rateFrom = GetTickCount64();
    ++frames;
    if (GetTickCount64() - rateFrom >= 10000) {
        const double s = (GetTickCount64() - rateFrom) / 1000.0;
        Log("game %.0f fps, animated paint %.0f updates a second, %.3f ms CPU + %.3f ms GPU each, screens %.0f uploads a second, top speed %.0f km/h", frames / s, g_paintUpdates / s,
            g_paintUpdates ? g_paintMs / g_paintUpdates : 0.0, g_paintGpuN ? g_paintGpuMs / g_paintGpuN : 0.0, g_screenUploads / s, g_topKmh);
        rateFrom = GetTickCount64(), frames = 0, g_paintUpdates = 0, g_paintMs = 0, g_paintGpuN = 0, g_paintGpuMs = 0, g_screenUploads = 0, g_topKmh = 0;
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);   // before the early return: the stock-paint run logs its speed too
        g_topKmh = (std::max)(g_topKmh, double(g_tele.speed) * 3.6);
    }
    const uint64_t now = GetTickCount64();
    static animate::Race race;   // kept: copying into it reuses its room, no allocation per frame
    bool onTrack, ownFilled = false;
    float teleYaw;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        race = g_race;
        onTrack = g_mePosOk;
        // our own rider left out of the game's position list (seen on mxbserver): we know where we are
        ownFilled = race.me >= 0 && !race.at(race.me) && g_mePosOk;
        if (ownFilled) race.where.push_back({race.me, g_mePos, -1, g_meYaw});
        teleYaw = g_meYaw;
        g_eyeBike = g_mePos, g_eyeYaw = g_meYaw;
    }
    bool leaders = false;
    for (const Face& f : g_faces) leaders |= f.leader;
    {   // the leader lights drawn this frame: whose bike each is on, and so whether the next frame lights it
        // only the draws into the main view (the largest viewport): a shadow map's matrices are not the camera's
        int area = 0;
        for (const Sight& s : g_sights) area = (std::max)(area, s.area);
        static std::vector<animate::V3> eye;   // kept: no allocation per frame
        static std::vector<size_t> at;
        static std::vector<int> who;
        eye.clear(), at.clear();
        for (size_t k = 0; k < g_sights.size(); ++k)
            if (g_sights[k].area == area) eye.push_back(g_sights[k].eye), at.push_back(k);
        static animate::Onboard onboard;   // our own band last seen under 1 m, or the camera at our head
        static uint64_t upAt = 0;
        if (g_eyeOnBike) onboard.seen(now), upAt = now;
        animate::View view;
        if (upAt && now - upAt < 1000) view.up = g_eyeView.up;        // the tilt hardly changes in between, head turned or not
        if (upAt && now - upAt < 150) view.ahead = g_eyeView.ahead;   // the head turns faster
        static unsigned eyeFrames = 0;
        g_eyeOnBike = false, g_eyeWant = onTrack && leaders && ++eyeFrames % 8 == 0;
        // off the track (the pits, spectating) none of the bikes drawn is ours, whatever our entry says
        const int me = race.me;
        if (!onTrack) race.me = -1;
        animate::MatchLights(eye, race, who, 7.0f, onboard.on(now), view);
        race.me = me;
        for (size_t j = 0; j < eye.size(); ++j)
            if (race.me >= 0 && who[j] == race.me && animate::Dist(eye[j], animate::V3{}) < 1.0f) onboard.seen(now);
        const int lead = race.leader();
        for (size_t j = 0; j < at.size(); ++j) g_sights[at[j]].num = who[j], g_sights[at[j]].lit = lead >= 0 && who[j] == lead;
        static uint64_t nextLog = 0;
        if (now >= nextLog && (!g_sights.empty() || (leaders && animate::IsRace(race.session)))) {
            nextLog = now + 2000;
            std::string seen;
            for (const Sight& s : g_sights) {
                if (s.area != area) continue;
                char b[200];
                sprintf_s(b, " %s%s(%.1f m)[%.2f %.2f %.2f]", s.num >= 0 ? ("#" + std::to_string(s.num)).c_str() : "?", s.lit ? " LIT" : " off",
                          animate::Dist(s.eye, animate::V3{}), s.eye.x, s.eye.y, s.eye.z);   // where on screen: x right, y up, -z ahead
                seen += b;
            }
            int how;
            {
                std::lock_guard<std::mutex> lk(g_mu);
                how = g_who.how;
            }
            const animate::Race::Pos* mine = race.pos(race.me);
            Log("leader: session %d, P1 #%d, me #%d (%s, heading %.0f from %s, telemetry %.0f) of %zu riders, camera %s, tilt %.0f, facing %.0f; lights drawn %zu:%s", race.session, lead, race.me,
                how == animate::WhoAmI::NAME ? "by name" : how == animate::WhoAmI::PLACE ? "by place" : "unsure",
                mine ? mine->yaw : -1000.0f, ownFilled ? "telemetry" : "positions", teleYaw, race.where.size(), onboard.on(now) ? "onboard" : "not onboard",
                std::atan2(std::hypot(view.up.x, view.up.z), view.up.y) * 57.29578f,   // of the view, and our bike in it: 0 ahead, 90 to the right
                view.ahead.x == 0 && view.ahead.z == 0 ? -1000.0f : std::atan2(view.ahead.x, -view.ahead.z) * 57.29578f, g_sights.size(), seen.c_str());
        }
        g_lastSights.swap(g_sights);
        g_sights.clear();
    }
    // Off an event (the menus, the bike preview) the game names no bike: the profile's bike stands in,
    // so its screens and glow play there too, on idle values. The stand shows the bike [bike] names for
    // the profile's class; bikeid can lag it (naming a 250 while the class's 450 stands there).
    static uint64_t nextBike = 0;
    if (!g_inEvent && now >= nextBike) {
        nextBike = now + 2000;
        const std::string profile = ProfileIni();
        const size_t at = profile.find("[bike]");
        std::string b = at == std::string::npos ? "" : IniValue(profile.substr(at, profile.find("\n[", at) - at), IniValue(profile, "class").c_str());
        if (b.empty()) b = IniValue(profile, "bikeid");
        bool other;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            other = !b.empty() && b != g_bike;
        }
        if (other) {
            LoadConfig(b);
            const std::string number = RaceNumber();
            std::lock_guard<std::mutex> lk(g_mu);
            g_bike = b, g_tele.number = number;
        }
    }
    bool moved = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_livesGen != g_liveGen) g_lives = g_live, g_livesGen = g_liveGen, moved = true;
    }
    bool flat = false;   // a screen on a plain colour is told apart by its part, which a survey has to see
    for (const Live& l : *g_lives) flat |= l.s.triangles && animate::Flat(l.s.print);
    if (moved || (flat && g_newParts)) FindFaces();
    g_newParts = false;
    if (g_faces.empty() && !flat && !g_restore && !animate_menu::open) { g_glowSurvey = g_partSurvey = false; return; }   // the menu shows the packs even on a bike with no screen
    static bool drawsHooked = false;
    if (!drawsHooked) drawsHooked = true, HookDraws();
    static uint64_t nextSurvey = 0, nextParts = 0;
    if ((g_glowSurvey = now >= nextSurvey)) {
        nextSurvey = now + 2000, g_glowCounts.clear();
        g_overhaul = GetModuleHandleA("overhaul64.dlo") != nullptr;
    }
    g_partSurvey = g_picking ? now >= nextParts : flat && g_glowSurvey;
    if (g_partSurvey) nextParts = now + 250;
    static bool glowOff = false;
    if (g_glowOff != glowOff) Log((glowOff = g_glowOff) ? "glow off" : "glow on");
    if (const uint8_t* block = Block(now))
        for (int ch = 1; ch <= displayfeed::kChannels; ++ch) g_writers.observe(ch, displayfeed::Seq(block, ch), now);
    animate::Config cfg;
    animate::Values v;
    std::string bike;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        double ahead = 0;   // the real time since the last sample: the lap runs smoothly between samples
        if (g_running.load() && g_sampleAt.QuadPart) {
            LARGE_INTEGER now, fq;
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&fq);
            ahead = double(now.QuadPart - g_sampleAt.QuadPart) / double(fq.QuadPart);
            if (ahead < 0 || ahead > 0.1) ahead = 0;
        }
        const laptimer::View lv = g_laps.view(ahead);
        v = g_tele;
        v.live = lv.live, v.last = lv.last, v.pb = lv.pb, v.avg = g_avg.value();
        cfg = g_cfg;
        bike = g_bike;
    }
    animate::Standing(race, v);
    {
        static bool wasLeader = false;
        if (v.leader != wasLeader) Log((wasLeader = v.leader) ? "leader: we lead (P1 of %d)" : "leader: we no longer lead (P%d of %d)", v.leader ? v.of : v.pos, v.of);
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    v.hour = t.wHour, v.minute = t.wMinute;
    v.t = double(now % 86400000ull) / 1000.0;
    static int lastGear = 0;
    static double shiftAt = -1e9;
    if (v.gear != lastGear) lastGear = v.gear, shiftAt = v.t;
    v.shiftAt = shiftAt;
    {   // the rpm lights' chase runs on at 3 to 30 bulbs a second with the revs
        static uint64_t last = now;
        static double chase = 0;
        const double f = v.redline > 0 ? std::fmin(std::fmax(double(v.rpm) / v.redline, 0), 1) : 0;
        chase += (now - last) / 1000.0 * (3 + 27 * f), last = now;
        v.chase = chase;
    }

    // The packs, read again whenever a file under packs\ changes; each screen's pick per bike.
    static uint64_t stamp = 1, nextScan = 0;
    if (now >= nextScan) {
        nextScan = now + 2000;
        const uint64_t s = PacksStamp();
        if (s != stamp) stamp = s, g_packs = ScanPacks();
    }
    if (bike != g_pickBike) g_pickBike = bike, g_pick.clear();
    g_shown = v, g_shownCfg = cfg;
    g_shown.lit = true;   // the menu previews show a leader light on
    if (const int step = g_step.exchange(0)) {
        std::vector<Slot> done;
        for (const Face& f : g_faces) {
            const Slot s = SlotOf(f);
            if (f.paint >= 0 || f.screen == kDraft || std::find(done.begin(), done.end(), s) != done.end()) continue;
            done.push_back(s);
            const auto c = Choices(s, cfg, bike);
            if (c.size() < 2) continue;
            int i = 0;
            for (size_t k = 0; k < c.size(); ++k)
                if (c[k] && c[k]->folder == PickOf(s)) i = int(k);
            i = ((i + step) % int(c.size()) + int(c.size())) % int(c.size());
            Pick(s, c[i], i, c.size());
        }
    }

    LARGE_INTEGER qpc, qfq;
    QueryPerformanceCounter(&qpc);
    QueryPerformanceFrequency(&qfq);
    static LONGLONG last = qpc.QuadPart;
    const double dt = double(qpc.QuadPart - last) / double(qfq.QuadPart);
    last = qpc.QuadPart;
    std::vector<bool> onBike(g_paints.size());
    for (const Face& f : g_faces)
        if (f.paint >= 0) onBike[f.paint] = true;
    const bool paintsOn = g_paintsOn;
    for (size_t i = 0; i < g_paints.size(); ++i) {
        PaintAnim& a = g_paints[i];
        a.fresh = nullptr;
        if (!paintsOn) continue;
        if (a.lottie) {
            if (!onBike[i]) continue;   // each renders on its own thread: a bike's dozen colourways would all run
            a.lottieDt += dt;
            const uint64_t ms = uint64_t(qpc.QuadPart * 1000 / qfq.QuadPart);
            if (ms < a.lottieAt) continue;
            a.lottieAt = ms + 12;
            lottie::Advance(*a.lottie, a.lottieDt, (std::max)(0.0, double(v.speed)) * 3.6, v.redline > 0 ? double(v.rpm) / v.redline : 0.0);
            a.lottieDt = 0;
            if ((a.fresh = lottie::Take(*a.lottie))) ++a.freshAt;
            continue;
        }
        const double k = a.drive == 1 ? 1 + 1.5 * v.rpm / (std::max)(1.0, double(v.redline)) : a.drive == 2 ? 1 + v.speed / 15.0 : 1.0;
        a.phase = std::fmod(a.phase + dt * a.fps * k, double(a.frames.size()));
    }

    static Image canvas;
    bool bound = false;
    auto begin = [&] {
        if (bound) return;
        using BindBuffer_t = void(APIENTRY*)(GLenum, GLuint);
        static const auto bindBuffer = (BindBuffer_t)wglGetProcAddress("glBindBuffer");
        bound = true;
        glPushAttrib(GL_TEXTURE_BIT);
        // The unpack buffer binding is pixel-store state (ARB_pixel_buffer_object), so the pop puts
        // the game's back: no glGet, which would drain NVIDIA's threaded queue every frame.
        glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
        if (bindBuffer) bindBuffer(0x88EC /*GL_PIXEL_UNPACK_BUFFER*/, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        glPixelStorei(GL_UNPACK_SWAP_BYTES, GL_FALSE);
        glPixelStorei(GL_UNPACK_LSB_FIRST, GL_FALSE);
    };
    if (g_restore) {
        begin();
        for (const Original& o : g_originals)
            if (g_tex.count(o.id)) Put(o.id, o.im.w, o.im.h, o.levels, o.im.px);
        g_originals.clear(), g_restore = false;
        for (Face& f : g_faces) f.shown.clear(), f.frame = -1;   // whatever was there before the draft goes over them again
    }
    for (Face& f : g_faces) {
        f.glow = false;
        if (f.paint >= 0) {
            PaintAnim& a = g_paints[f.paint];
            constexpr int kStill = -2;   // f.frame: animated paints are off and the first frame is in the texture
            if (!paintsOn) {
                if (f.frame == kStill) continue;
                begin();
                if (a.lottie && !a.tex.empty()) {   // the Lottie's last frame is in tex[0]: the still goes back in
                    glBindTexture(GL_TEXTURE_2D, a.tex[0]);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, a.frames[0].w, a.frames[0].h, GL_RGBA, GL_UNSIGNED_BYTE, a.frames[0].px.data());
                    a.texAt = -1;
                }
                if (!f.cpu && !Crossfade(f, a, 0, 0.0)) f.cpu = true;
                if (f.cpu) Upload(f, a.frames[0]);
                f.frame = kStill;
                continue;
            }
            if (f.frame == kStill) f.frame = -1;
            if (a.lottie) {
                const uint8_t* px = a.fresh;
                if (!px) continue;
                begin();
                LARGE_INTEGER t0, t1;
                QueryPerformanceCounter(&t0);
                // Into the paint's own texture once (same layout as the still), then drawn into each face
                // with its mips on the GPU; the CPU path re-orients and uploads 4 MB a face.
                if (!f.cpu && !a.tex.empty() && a.texAt != a.freshAt) {
                    glBindTexture(GL_TEXTURE_2D, a.tex[0]);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, a.frames[0].w, a.frames[0].h, GL_RGBA, GL_UNSIGNED_BYTE, px);
                    a.texAt = a.freshAt;
                }
                if (!f.cpu && !Crossfade(f, a, 0, 0.0)) f.cpu = true, Log("texture %u: no GPU draw into it, whole frames uploaded", f.id);
                if (f.cpu) {
                    static Image frame;
                    frame.w = a.frames[0].w, frame.h = a.frames[0].h;
                    frame.px.assign(px, px + size_t(frame.w) * frame.h * 4);
                    Upload(f, frame);
                }
                QueryPerformanceCounter(&t1);
                g_paintMs += double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(qfq.QuadPart);
                ++g_paintUpdates;
                continue;
            }
            const int n = int(a.frames.size()), i = int(a.phase) % n;
            if (f.cpu && i == f.frame) continue;
            // every frame up to ~80 fps, every 2nd or 3rd above: smooth, and a 180 fps game doesn't pay three times
            const uint64_t ms = uint64_t(qpc.QuadPart * 1000 / qfq.QuadPart);
            if (!f.cpu && ms < f.nextAt) continue;
            f.nextAt = ms + 12;
            begin();
            LARGE_INTEGER t0, t1;
            QueryPerformanceCounter(&t0);
            if (!f.cpu && !Crossfade(f, a, i, a.phase - std::floor(a.phase)))
                f.cpu = true, Log("texture %u: no GPU draw into it, whole frames uploaded", f.id);
            if (f.cpu) Upload(f, a.frames[i]), f.frame = i;
            QueryPerformanceCounter(&t1);
            g_paintMs += double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(qfq.QuadPart);
            ++g_paintUpdates;
            continue;
        }
        const Slot slot = SlotOf(f);
        if (!slot.l && g_writers.live(f.channel, now)) {
            if (!f.shown.empty()) Log("frost_custom%d: MXB App draws it now, Animate steps aside", f.channel);
            f.shown.clear();   // drawn again as soon as the app stops
            continue;
        }
        const auto c = Choices(slot, cfg, bike);
        if (c.empty()) continue;
        const animate::Pack* chosen = c[0];
        for (const animate::Pack* p : c)
            if (p && f.screen != kDraft && p->folder == PickOf(slot)) chosen = p;
        const animate::Spec& spec = SpecOf(slot, chosen, cfg);
        f.glow = slot.l && slot.l->s.glow >= 0 ? slot.l->s.glow > 0 : spec.glow, f.bulbs = spec.preset == animate::P_LIGHTS;
        f.leader = spec.preset == animate::P_LEADER, f.always = spec.always;
        // a leader light: on in the texture (each bike that doesn't lead is drawn with its unlit copy),
        // or, with the draws not hooked, on only while we lead
        v.lit = f.leader && (g_leaderGate || spec.always || v.leader);
        if (slot.l && !chosen && !slot.l->frames.empty()) {   // a picture: drawn when its next frame is due
            const int i = FrameAt(*slot.l, now);
            if (i == f.frame) continue;
            begin();
            animate::Turned(slot.l->frames[size_t(i)], slot.l->s.turn, slot.l->s.mirror, canvas);
            Upload(f, canvas);
            f.frame = i, ++g_screenUploads;
            continue;
        }
        if (!animate::Due(spec, now, &f.nextAt)) continue;
        auto make = [&](const animate::Values& at, Image& im) {
            Content(slot, chosen, cfg, at, now, im);
            if (slot.l && (slot.l->s.turn || slot.l->s.mirror)) {
                static Image turned;
                animate::Turned(im, slot.l->s.turn, slot.l->s.mirror, turned);
                std::swap(im, turned);
            }
        };
        if (f.leader && !f.always && g_leaderGate && slot.l) {
            // a screen on the model's own texture: unlit, the part looks as its maker painted it (the band
            // the fork's colour), so a bike that doesn't lead shows the texture the game loaded, untouched
            Off& o = g_offs[f.id];
            if (!o.id && o.shown.empty()) {
                Image orig;
                begin();
                o.shown.assign(1, 1);   // tried: once per texture upload
                const auto t = g_tex.find(f.id);
                bool got = false;
                for (const Original& g : g_originals)   // the menu kept the game's pixels before its draft drew over them
                    if (g.id == f.id) orig = g.im, got = true;
                if (!got && t != g_tex.end() && !t->second.drawn) got = Pixels(f.id, 1 << 20, orig);
                if (got && orig.w == f.w && orig.h == f.h) {
                    MakeOff(o, orig.w, orig.h, orig.px.data());
                    Log("%s is a leader light: lit on the race leader's bike only, its own texture on every other bike", NameOf(slot).c_str());
                } else Log("%s: its own texture could not be read, the leader light is lit on every bike", NameOf(slot).c_str());
            }
        } else if (f.leader && !f.always && g_leaderGate) {
            static Image dark;
            animate::Values unlit = v;
            unlit.lit = false;
            make(unlit, dark);
            Off& o = g_offs[f.id];
            if (dark.px != o.shown) {
                const bool first = o.shown.empty();
                begin();
                UploadOff(f, dark);
                o.shown = dark.px;
                if (first) Log("%s is a leader light: lit on the race leader's bike only", NameOf(slot).c_str());
            }
        }
        make(v, canvas);
        if (canvas.px == f.shown) continue;
        begin();
        Upload(f, canvas);
        ++g_screenUploads;
        f.shown = canvas.px;
    }
    if (bound) {
        glPopClientAttrib();
        glPopAttrib();
    }
}

// ---- the menu (Home) ----
constexpr const char* kDiscord = "https://discord.gg/nNdq2jfuBa";

/// Our own texture with `im` in it, for the menu's tiles.
GLuint MenuTexture(GLuint id, const Image& im, int wasW, int wasH) {
    if (!id) glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    if (im.w == wasW && im.h == wasH) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, im.w, im.h, GL_RGBA, GL_UNSIGNED_BYTE, im.px.data());
        return id;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F /*CLAMP_TO_EDGE*/);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
    // the original: the hooked one would weigh the preview up as a screen or a paint
    g_oTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, im.w, im.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, im.px.data());
    return id;
}

// A screen's choice drawn into its own texture for the menu, every 50 ms while it is open.
struct Preview { GLuint id = 0; int w = 0, h = 0; uint64_t at = 0; };
std::map<std::string, Preview> g_previews;
const Preview& PreviewOf(const std::string& key, const Slot& s, const animate::Pack* p) {
    Preview& t = g_previews[key];
    const uint64_t now = GetTickCount64();
    if (t.id && now - t.at < 50) return t;
    static Image canvas;
    Content(s, p, g_shownCfg, g_shown, now, canvas);
    t.id = MenuTexture(t.id, canvas, t.w, t.h);
    t.w = canvas.w, t.h = canvas.h, t.at = now;
    return t;
}

// [plugin] in the animate.ini beside this plugin; WritePrivateProfileString leaves every other section as it is.
void SavePlugin(const char* key, bool on) {
    WritePrivateProfileStringA("plugin", key, on ? "on" : "off", (g_dir + "animate.ini").c_str());
    Log("menu: %s = %s", key, on ? "on" : "off");
}

/// A texture the picker offers.
struct Part {
    std::string name;
    Place at;                 // the model it is in: where its animate.ini goes
    GLuint id = 0;
    laptimer::Orient o = laptimer::BOTTOM_FIRST;
    int order = 0;            // its place in the model's file; kUnnamed up for one whose name can't be read
};
constexpr int kUnnamed = 1 << 20;
std::vector<Part> g_parts;
std::map<GLuint, Preview> g_thumbs;
std::shared_ptr<const Names> g_menuNames;

enum Page { M_HOME, M_PICK, M_CHOOSE, M_SAVED, M_FAILED };
Page g_page = M_HOME;
Part g_part;                     // the one picked
std::string g_draftBike;
constexpr const char* kOwn = "\n";
std::string g_folder;            // the pack chosen, "" = lap, kOwn = the creator's picture
Live g_own;                      // the creator's picture, once there is one
std::string g_ownBytes, g_savedTo, g_savedShows;
bool g_notPicture = false;

std::mutex g_fileMu;             // the file dialog runs on a thread of its own
bool g_fileOpen = false, g_fileDone = false;
std::string g_fileName, g_fileBytes;

DWORD WINAPI AskFile(LPVOID) {
    static wchar_t path[2048];
    path[0] = 0;
    OPENFILENAMEW o{};
    o.lStructSize = sizeof(o);
    o.lpstrFilter = L"PNG or GIF\0*.png;*.gif\0";
    o.lpstrFile = path, o.nMaxFile = 2048;
    o.lpstrTitle = L"Choose a PNG or GIF";
    o.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_HIDEREADONLY;
    const bool ok = GetOpenFileNameW(&o) != 0;
    std::string bytes, name;
    FILE* f = nullptr;
    if (ok && !_wfopen_s(&f, path, L"rb") && f) {
        std::vector<char> buf(1 << 16);
        while (size_t n = std::fread(buf.data(), 1, buf.size(), f)) bytes.append(buf.data(), n);
        std::fclose(f);
        for (const wchar_t* c = path + o.nFileOffset; *c; ++c)   // a name any rider's PC can hold
            name += *c < 128 && (std::isalnum(int(*c)) || *c == '.' || *c == '-' || *c == '_') ? char(*c) : '_';
    }
    std::lock_guard<std::mutex> lk(g_fileMu);
    g_fileOpen = false, g_fileDone = ok, g_fileName = name, g_fileBytes = bytes;
    return 0;
}

/// Opens a link or a folder off the game's thread: the shell can take a while.
void OpenInWindows(const std::string& what) {
    HANDLE h = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        std::unique_ptr<std::string> s((std::string*)p);
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        ShellExecuteA(nullptr, "open", s->c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return 0;
    }, new std::string(what), 0, nullptr);
    if (h) CloseHandle(h);
}

/// The bike's textures that are in the game now: those named in its model or its gear's, or, for a
/// model whose file can't be read (.pkz), whatever is drawn close by.
void FindParts() {
    static uint64_t next = 0;
    const uint64_t now = GetTickCount64();
    if (now < next) return;
    next = now + 250;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_menuNames = g_names && g_names->bike == g_pickBike ? g_names : nullptr;
    }
    if (!g_menuNames) return;
    const std::vector<Found>& all = g_menuNames->all;
    std::vector<Part> parts;
    for (auto& e : g_tex) {
        Tex& t = e.second;
        if (t.w < 16 || t.h < 16) continue;
        if (t.namesFor != g_menuNames.get()) {
            t.namesFor = g_menuNames.get(), t.named = -1;
            double best = 256;
            for (size_t i = 0; i < all.size(); ++i) {
                const double d = (std::min)(animate::Diff(all[i].print, t.print), animate::Diff(all[i].print, t.print, true));
                if (d <= animate::kSamePicture && d < best) best = d, t.named = int(i);
            }
        }
        Part p;
        p.id = e.first;
        if (t.named >= 0) {
            const Found& f = all[size_t(t.named)];
            const double up = animate::Diff(f.print, t.print), down = animate::Diff(f.print, t.print, true);
            p.name = f.name, p.at = f.at, p.order = t.named;
            p.o = std::fabs(up - down) < 0.3 ? g_rows : up < down ? laptimer::TOP_FIRST : laptimer::BOTTOM_FIRST;
        } else {
            if (g_menuNames->bikeReadable || now - t.nearAt > 3000) continue;
            p.at = PlaceOf("bikes", g_pickBike), p.order = kUnnamed + int(p.id);
            p.o = g_rows;
        }
        Part* same = nullptr;
        for (Part& q : parts)
            if (q.order == p.order) same = &q;
        if (!same) parts.push_back(p);
        else if (g_tex[same->id].nearAt < t.nearAt) *same = p;
    }
    std::sort(parts.begin(), parts.end(), [](const Part& a, const Part& b) { return a.order < b.order; });
    int n = 0;
    for (Part& p : parts)
        if (p.order >= kUnnamed) p.name = "Texture " + std::to_string(++n);
    g_parts = std::move(parts);
}

const Preview& Thumb(const Part& p) {
    static uint64_t at = 0;
    Preview& t = g_thumbs[p.id];
    if (t.at || at == GetTickCount64()) return t;   // a few a frame at most
    at = t.at = GetTickCount64();
    Image im;
    if (!Pixels(p.id, 128, im)) return t;
    laptimer::ToUpload(im.px, im.w, im.h, p.o);   // its own inverse
    for (size_t i = 3; i < im.px.size(); i += 4) im.px[i] = 255;
    t.id = MenuTexture(t.id, im, t.w, t.h);
    t.w = im.w, t.h = im.h;
    return t;
}

/// What `show` is in words, as in "my_watch shows the rev counter."
std::string Words(const std::string& show) {
    if (show == "lap") return "your lap times";
    if (show == "tach") return "the rev counter";
    if (show == "gear") return "the gear";
    if (show == "speed") return "the speed";
    if (show == "leader") return "the leader light";
    const animate::Pack* p = PackIn(show);
    return p ? p->name : show;
}

/// The draft shows what is chosen on the page.
void Choose(const std::string& folder) {
    g_folder = folder;
    g_draft.frames.clear(), g_draft.until.clear();
    if (folder == kOwn) g_draft.s.show = g_own.s.show, g_draft.frames = g_own.frames, g_draft.until = g_own.until;
    else g_draft.s.show = folder.empty() ? "lap" : animate::ShowWord(folder), animate::Builtin(g_draft.s.show, g_draft.s.spec);
    Redraft();
}

void StartDraft(const Part& p) {
    const auto t = g_tex.find(p.id);
    if (t == g_tex.end()) return;
    g_part = p, g_draftBike = g_pickBike, g_notPicture = false;
    g_own = Live{}, g_ownBytes.clear();
    g_draft = Live{};
    animate::Print print = t->second.print;   // the picture's top first
    if (p.o == laptimer::BOTTOM_FIRST)
        for (int y = 0; y < animate::Print::kGrid; ++y)
            std::memcpy(print.c + y * 24, t->second.print.c + (animate::Print::kGrid - 1 - y) * 24, 24);
    const bool named = p.order < kUnnamed;
    animate::Screen& s = g_draft.s;
    s.glow = 1;
    for (const Live& l : *g_lives) {   // it is a screen already: that section is the one to change
        if (l.ini != p.at.ini || (std::min)(animate::Diff(l.s.print, print), animate::Diff(l.s.print, print, true)) > animate::kSamePicture) continue;
        g_draft = l;
        if (!l.frames.empty()) g_own = l;
        if (s.glow < 0) s.glow = s.spec.glow;
        break;
    }
    g_draft.ini = p.at.ini, g_draft.dir = p.at.ini.substr(0, p.at.ini.find_last_of('\\') + 1);
    if (g_draft.frames.empty() && animate::IsPicture(s.show)) s.show = "lap";
    if (named) s.texture = p.name;
    s.print = print;
    s.triangles = animate::Flat(print) && !t->second.counts.empty() ? t->second.counts[0] / 3 : 0;
    if (s.name.empty()) {
        const std::string base = named ? p.name : "screen", low = animate::Lower(base);
        int n = 0;
        s.name = low == "plugin" || std::sscanf(low.c_str(), "channel%d", &n) == 1 ? "my " + base : base;
        for (n = 2; !named; ++n) {   // the first free one
            bool used = false;
            for (const Live& l : *g_lives) used |= l.ini == g_draft.ini && animate::Lower(l.s.name) == s.name;
            if (!used) break;
            s.name = base + " " + std::to_string(n);
        }
    }
    g_page = M_CHOOSE;
    const animate::Pack* shows = PackIn(animate::FaceFolder(s.show));
    Choose(!g_own.frames.empty() ? kOwn : shows ? shows->folder : "");
}

void SaveDraft() {
    animate::Screen s = g_draft.s;
    bool ok = true;
    if (g_folder == kOwn && !g_ownBytes.empty()) {   // beside the ini, over nobody else's file
        const std::string stem = s.show.substr(0, s.show.size() - 4), end = s.show.substr(s.show.size() - 4);
        for (int n = 2; GetFileAttributesA((g_draft.dir + s.show).c_str()) != INVALID_FILE_ATTRIBUTES && ReadFile(g_draft.dir + s.show) != g_ownBytes; ++n)
            s.show = stem + "-" + std::to_string(n) + end;
        ok = animate_update::Install(g_draft.dir + s.show, g_ownBytes);
    }
    ok = ok && animate_update::Install(g_draft.ini, animate::WithScreen(ReadFile(g_draft.ini), s));
    g_savedTo = g_draft.ini, g_savedShows = s.name + " shows " + Words(s.show) + ".";
    if (!ok) {
        Log("menu: could not write %s (error %lu)", g_draft.ini.c_str(), GetLastError());
        g_page = M_FAILED;
        return;
    }
    Log("menu: %s shows %s, saved in %s", s.name.c_str(), s.show.c_str(), g_draft.ini.c_str());
    const Slot slot{&g_draft, 0};
    if (!PickOf(slot).empty()) Pick(slot, nullptr, 0, 1);   // what was just saved shows, not an earlier pick
    Undraft(false);
    LoadConfig(g_draftBike);
    g_page = M_SAVED;
}

void OpenPicker() {
    g_page = M_PICK;
    for (auto& t : g_thumbs) t.second.at = 0;
    WantNames(g_pickBike);
}

/// The menu shut, or another bike: nothing unsaved stays on the bike.
void LeavePages() {
    Undraft(true);
    g_page = M_HOME, g_picking = false, g_lit = 0;
}

std::string Shown(const std::string& path) {   // mods\..., as the creator knows it
    return path.compare(0, g_save.size(), g_save) == 0 ? path.substr(g_save.size()) : path;
}

void Panel(int, int height, float scale) {
    using namespace animate_menu;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float panelW = 440 * scale, pad = 5 * scale, rounding = 12 * scale;
    if (g_page != M_HOME && g_page != M_PICK && g_draftBike != g_pickBike) LeavePages();
    g_lit = 0, g_picking = g_page == M_PICK;
    // left, middle: Spectra's panel is on the right and the game's and FrostMod's lines are top left
    ImGui::SetNextWindowPos(ImVec2(20 * scale, height * 0.5f), 0, ImVec2(0, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(panelW, 0), ImVec2(panelW, height - 40 * scale));
    ImGui::Begin("Animate##animate_menu", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize);
    Glass();
    auto head = [&](const char* text, const char* right) {
        ImGui::PushFont(title);
        ImGui::TextUnformatted(text);
        ImGui::PopFont();
        if (!right) return;
        const ImVec2 at = ImGui::GetItemRectMin(), size = ImGui::GetItemRectSize();
        ImGui::SetCursorScreenPos(ImVec2(at.x + ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(right).x,
                                         at.y + (size.y - ImGui::GetTextLineHeight()) * 0.5f));
        ImGui::TextDisabled("%s", right);
    };
    auto group = [&](const char* text) {
        ImGui::Dummy(ImVec2(0, 6 * scale));
        ImGui::PushFont(heading);
        ImGui::TextDisabled("%s", text);
        ImGui::PopFont();
    };
    auto note = [&](const char* text) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", text);
        ImGui::PopTextWrapPos();
    };
    auto line = [&](const std::string& text) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
    };
    auto row = [&](const char* label, bool* v) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::GetFrameHeight());
        ImGui::PushID(label);
        const bool changed = Switch("##on", v);
        ImGui::PopID();
        return changed;
    };
    // buttons at the right end of a line, after its label if it has one; the one pressed, or -1
    auto buttons = [&](const char* label, std::initializer_list<const char*> names, int main = -1) {
        float w = -8 * scale;
        for (const char* n : names) w += ButtonWidth(n, scale) + 8 * scale;
        if (label) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SameLine(ImGui::GetContentRegionMax().x - w);
        } else {
            ImGui::Dummy(ImVec2(0, 0));
            ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x - w);
        }
        int pressed = -1, i = 0;
        for (const char* n : names) {
            if (i) ImGui::SameLine(0, 8 * scale);
            if (Button(n, i == main, scale)) pressed = i;
            ++i;
        }
        return pressed;
    };
    // the k-th tile of a set, four to a row
    const float tileW = (panelW - style.WindowPadding.x * 2 - style.ItemSpacing.x * 3) / 4, tall = tileW * 256 / 232;
    struct Box { ImVec2 a, b; bool hovered, clicked; };
    auto tile = [&](size_t k, bool chosen) {
        if (k % 4) ImGui::SameLine();
        ImGui::PushID(int(k));
        Box t{};
        t.clicked = ImGui::InvisibleButton("tile", ImVec2(tileW, tall));
        t.hovered = ImGui::IsItemHovered();
        t.a = ImGui::GetItemRectMin(), t.b = ImGui::GetItemRectMax();
        ImGui::PopID();
        if (chosen) LitRim(t.a, t.b, rounding);
        else ImGui::GetWindowDrawList()->AddRect(t.a, t.b, IM_COL32(255, 255, 255, t.hovered ? 70 : 22), rounding, 0, 1.0f);
        return t;
    };
    // a face at its own shape, centred in the tile
    auto face = [&](const Box& t, const Preview& p) {
        const float fit = (std::min)((t.b.x - t.a.x - pad * 2) / p.w, (t.b.y - t.a.y - pad * 2) / p.h);
        const ImVec2 mid((t.a.x + t.b.x) * 0.5f, (t.a.y + t.b.y) * 0.5f), half(p.w * fit * 0.5f, p.h * fit * 0.5f);
        ImGui::GetWindowDrawList()->AddImageRounded((ImTextureID)(intptr_t)p.id, ImVec2(mid.x - half.x, mid.y - half.y),
                                                    ImVec2(mid.x + half.x, mid.y + half.y), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, rounding - pad);
    };

    if (g_page == M_PICK) {
        head("Make a screen", nullptr);
        note("Point at a texture and its part lights up on the bike. Click the one you want.");
        FindParts();
        const float cellH = tileW + 23 * scale;
        Part picked;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, (std::max)(cellH, height - 240 * scale)));
        ImGui::BeginChild("parts", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY);
        for (size_t i = 0; i < g_parts.size(); ++i) {
            const Part& p = g_parts[i];
            if (i % 4) ImGui::SameLine();
            ImGui::PushID(int(p.id));
            const bool clicked = ImGui::InvisibleButton("part", ImVec2(tileW, cellH)), hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            const ImVec2 a = ImGui::GetItemRectMin(), b(a.x + tileW, a.y + tileW);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            if (hovered) LitRim(a, b, rounding), g_lit = p.id;
            else dl->AddRect(a, b, IM_COL32(255, 255, 255, 22), rounding, 0, 1.0f);
            const Preview& t = Thumb(p);
            if (t.id) {   // the picture's middle square
                const float cx = t.w > t.h ? 0.5f * t.h / t.w : 0.5f, cy = t.h > t.w ? 0.5f * t.w / t.h : 0.5f;
                dl->AddImageRounded((ImTextureID)(intptr_t)t.id, ImVec2(a.x + pad, a.y + pad), ImVec2(b.x - pad, b.y - pad),
                                    ImVec2(0.5f - cx, 0.5f - cy), ImVec2(0.5f + cx, 0.5f + cy), IM_COL32_WHITE, rounding - pad);
            }
            SmallName(p.name.c_str(), ImVec2(a.x, b.y + 3 * scale), tileW, hovered, scale);
            if (clicked) picked = p;
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        if (buttons(nullptr, {"Back"}) == 0) g_page = M_HOME;
        if (picked.id) StartDraft(picked);
    } else if (g_page == M_CHOOSE) {
        bool fresh = false;
        std::string bytes, name;
        {
            std::lock_guard<std::mutex> lk(g_fileMu);
            if (g_fileDone) fresh = true, g_fileDone = false, bytes.swap(g_fileBytes), name = g_fileName;
        }
        if (fresh) {
            Live own;
            own.s.show = name;
            g_notPicture = !animate::IsPicture(name) || !DecodePicture(bytes, own);
            if (!g_notPicture) g_own = std::move(own), g_ownBytes = std::move(bytes), Choose(kOwn);
        }
        head(g_draft.s.name.c_str(), nullptr);
        group("Shows");
        std::vector<std::string> folders{""};
        for (const animate::Pack& p : *g_packs)
            if (AnyPart(p, g_pickBike)) folders.push_back(p.folder);
        folders.push_back("leader");
        if (!g_own.frames.empty()) folders.push_back(kOwn);
        static const Live lap;
        static const Live lead = [] {
            Live l;
            l.s.show = "leader";
            animate::Builtin(l.s.show, l.s.spec);
            return l;
        }();
        for (size_t k = 0; k <= folders.size(); ++k) {
            const bool plus = k == folders.size();
            const Box t = tile(k, !plus && folders[k] == g_folder);
            if (!plus) {
                const bool own = folders[k] == kOwn;
                const bool leader = folders[k] == "leader";
                face(t, PreviewOf("show " + folders[k], Slot{own ? &g_own : leader ? &lead : &lap, 0},
                                  own || leader || folders[k].empty() ? nullptr : PackIn(folders[k])));
                if (t.clicked && folders[k] != g_folder) Choose(folders[k]);
                continue;
            }
            const ImVec2 c((t.a.x + t.b.x) * 0.5f, (t.a.y + t.b.y) * 0.5f);
            const float r = 7 * scale;
            const ImU32 col = t.hovered ? IM_COL32(240, 241, 247, 255) : IM_COL32(143, 148, 171, 255);
            ImGui::GetWindowDrawList()->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), col, 1.5f * scale);
            ImGui::GetWindowDrawList()->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), col, 1.5f * scale);
            std::lock_guard<std::mutex> lk(g_fileMu);
            if (!t.clicked || g_fileOpen) continue;
            g_notPicture = false;
            if (HANDLE h = CreateThread(nullptr, 0, AskFile, nullptr, 0, nullptr)) g_fileOpen = true, CloseHandle(h);
        }
        note(g_notPicture ? "That file can't be used. Pick a PNG or GIF." : "+ adds your own PNG or GIF.");
        const int b = buttons("Sideways or mirrored?", {"Turn", "Mirror"});
        if (b == 0) g_draft.s.turn = (g_draft.s.turn + 1) % 4, Redraft();
        if (b == 1) g_draft.s.mirror = !g_draft.s.mirror, Redraft();
        bool glow = g_draft.s.glow > 0;
        if (row("Glow at night", &glow)) g_draft.s.glow = glow;
        const int end = buttons(nullptr, {"Back", "Save"}, 1);
        if (end == 0) Undraft(true), OpenPicker();
        if (end == 1) SaveDraft();
    } else if (g_page == M_SAVED) {
        head("Saved", nullptr);
        line(g_savedShows);
        group("File");
        line(Shown(g_savedTo));
        note(g_savedTo.find("\\mods\\rider\\") != std::string::npos ? "Send it with your gear. Riders with Animate see your screen right away."
                                                                   : "Send it with your bike. Riders with Animate see your screen right away.");
        const int b = buttons(nullptr, {"Make another", "Open folder"}, 1);
        if (b == 0) OpenPicker();
        if (b == 1) OpenInWindows(g_savedTo.substr(0, g_savedTo.find_last_of('\\')));
    } else if (g_page == M_FAILED) {
        head("Not saved", nullptr);
        line("Animate couldn't write this file:");
        line(Shown(g_savedTo));
        note("Need help? discord.gg/nNdq2jfuBa");
        const int b = buttons(nullptr, {"Back", "Try again"}, 1);
        if (b == 0) g_page = M_CHOOSE;
        if (b == 1) SaveDraft();
    } else {
        head("Animate", ANIMATE_VERSION);
        std::vector<Slot> slots;   // the screens on this bike, or else the channels the installed faces are for
        for (const Face& f : g_faces)
            if (f.screen >= 0 && f.screen != kDraft && std::find(slots.begin(), slots.end(), SlotOf(f)) == slots.end()) slots.push_back(SlotOf(f));
        std::sort(slots.begin(), slots.end(), [](const Slot& a, const Slot& b) { return a.l < b.l; });
        const bool named = !slots.empty();
        for (int ch = 1; ch <= laptimer::kChannels; ++ch) {
            bool here = !named;
            for (const Face& f : g_faces) here |= f.channel == ch && f.screen < 0 && f.paint < 0;
            if (here && !Choices(Slot{nullptr, ch}, g_shownCfg, g_pickBike).empty()) slots.push_back(Slot{nullptr, ch});
        }
        if (slots.empty()) {
            group("Watch face");
            note("No watch faces installed. They go in plugins\\animate\\packs.");
        }
        for (size_t s = 0; s < slots.size(); ++s) {
            const Slot& slot = slots[s];
            group(slots.size() == 1 ? "Watch face" : slot.l ? slot.l->s.name.c_str() : ("Screen " + KeyOf(slot)).c_str());
            const auto c = Choices(slot, g_shownCfg, g_pickBike);
            int chosen = 0;
            for (size_t k = 0; k < c.size(); ++k)
                if (c[k] && c[k]->folder == PickOf(slot)) chosen = int(k);
            ImGui::PushID(int(s));
            for (size_t k = 0; k < c.size(); ++k) {
                const Box t = tile(k, int(k) == chosen);
                face(t, PreviewOf(KeyOf(slot) + "|" + (c[k] ? c[k]->folder : ""), slot, c[k]));
                if (t.hovered) ImGui::SetTooltip("%s", c[k] ? c[k]->name.c_str() : "The model's own screen");
                if (t.clicked && int(k) != chosen) Pick(slot, c[k], int(k), c.size());
            }
            ImGui::PopID();
        }
        group("Your own");
        if (buttons("Put a screen on any part", {"Make a screen"}) == 0) OpenPicker();
        group("Paints");
        bool paints = g_paintsOn, glow = !g_glowOff;
        if (row("Animated paints", &paints)) g_paintsOn = paints, SavePlugin("paints", paints);
        if (row("Screen glow", &glow)) g_glowOff = !glow;
        group("Updates");
        if (row("Update by itself", &g_updateOn)) SavePlugin("update", g_updateOn);
        group("Help");
        if (buttons("Something not working?", {"Ask on Discord"}) == 0) OpenInWindows(kDiscord);
    }
    ImGui::End();
}

// ---- updates: a notice on the main menu ----
std::string g_updatedTo;         // written before g_updated
std::atomic<int> g_updated{0};   // 1 a newer version is in place, 2 there is one and it could not be put there

void Notice(int width, int, float scale) {
    const bool ready = g_updated == 1;
    animate_menu::Card(width, scale, ready ? ("Animate " + g_updatedTo + " is ready").c_str() : "Animate couldn't update",
                       ready ? "Restart the game to use it." : "Download your copy again at\nmxbsecure.com/animate. Need help?\ndiscord.gg/nNdq2jfuBa", !ready);
}

BOOL WINAPI hkSwap(HDC dc) {
    Frame();
    if (!animate_menu::open && g_page != M_HOME) LeavePages();
    animate_menu::Frame(dc, Panel, g_updated && !g_inEvent ? Notice : nullptr);
    return g_oSwap(dc);
}

bool Hook() {
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    if (!gl) gl = LoadLibraryA("opengl32.dll");
    const MH_STATUS st = MH_Initialize();
    if (!gl || (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED)) return false;
    struct H { const char* n; void* d; void** o; };
    const H hs[] = {{"glTexImage2D", (void*)&hkTexImage2D, (void**)&g_oTexImage2D},
                    {"glDeleteTextures", (void*)&hkDeleteTex, (void**)&g_oDeleteTex},
                    {"wglSwapBuffers", (void*)&hkSwap, (void**)&g_oSwap}};
    for (const H& h : hs) {
        void* t = (void*)GetProcAddress(gl, h.n);
        if (!t || MH_CreateHook(t, h.d, h.o) != MH_OK) { Log("could not hook %s", h.n); return false; }
    }
    HookKeys();
    return MH_EnableHook(MH_ALL_HOOKS) == MH_OK;
}

// A copy locked to its rider: our server has the next version for this GUID, signed (animate_update.h).
DWORD WINAPI UpdateLocked(LPVOID) {
    const std::string path = g_self + ".mxbsecure", licence = animate_update::Licence(ReadFile(path)), guid = animate_update::SteamGuid();
    if (licence.empty() || guid.empty()) return Log("update: %s", guid.empty() ? "Steam is not signed in" : "this copy has no licence in it"), 0;
    std::string packet, version, why;
    const DWORD status = animate_update::Post("{\"version\":\"" ANIMATE_VERSION "\",\"guid\":\"" + guid + "\",\"licence\":\"" + animate_update::Base64(licence) + "\"}", &packet);
    if (status == 204) return Log("update: up to date"), 0;
    if (status != 200) return Log("update: none (%lu)", status), 0;
    const std::string file = animate_update::Open(packet, guid, licence, ANIMATE_VERSION, &version, &why);
    const bool ok = !file.empty() && animate_update::Install(path, file);
    if (ok) Log("update: %s is in place, it loads at the next game start", version.c_str());
    else if (file.empty()) Log("update: turned down, %s", why.c_str());
    else Log("update: could not write %s (error %lu)", path.c_str(), GetLastError());
    g_updatedTo = version, g_updated = ok ? 1 : 2;
    return 0;
}

// Riders have no MXB App to keep this file current, so it does it itself, off the game's threads: a
// newer release's animate.dlo, signed by Creste LLC, takes this file's place and loads at the next
// game start. Releases come from Frostn1/animate, tagged animate-vX.Y.Z: Animate's own version line,
// apart from FrostMod's. The asset name is fixed; the file it replaces is whatever the rider called this one.
DWORD WINAPI Update(LPVOID) {
    const std::string body = selfupdate::HttpsGet(selfupdate::kApiHost, L"/repos/Frostn1/animate/releases/latest");
    const std::string tag = selfupdate::JsonString(body, "tag_name");
    if (tag.empty()) return Log("update: no release info (offline?)"), 0;
    if (!animate::NewerRelease(tag, ANIMATE_VERSION)) return Log("update: up to date (latest release %s)", tag.c_str()), 0;
    const std::string url = selfupdate::FindAssetUrl(body, "animate.dlo");
    if (url.empty()) return Log("update: release %s has no animate.dlo", tag.c_str()), 0;
    const std::string fresh = g_self + ".new";
    Log("update: %s is out, downloading %s", tag.c_str(), url.c_str());
    if (!selfupdate::DownloadToFile(url, fresh)) return Log("update: download failed (only https from GitHub's release hosts is fetched)"), 0;
    wchar_t wfresh[MAX_PATH * 2] = {0};   // g_self is ANSI (GetModuleFileNameA)
    MultiByteToWideChar(CP_ACP, 0, fresh.c_str(), -1, wfresh, MAX_PATH * 2 - 1);
    if (!updatetrust::SignedBy(wfresh)) {
        DeleteFileA(fresh.c_str());
        return Log("update: the download is not signed by Creste LLC: deleted, nothing changed"), 0;
    }
    if (!selfupdate::Swap(g_self, fresh)) {
        const DWORD err = GetLastError();
        DeleteFileA(fresh.c_str());
        return Log("update: could not put it in place of %s (error %lu), nothing changed", g_self.c_str(), err), 0;
    }
    Log("update: %s installed, it loads at the next game start", tag.c_str());
    g_updatedTo = tag.substr(9), g_updated = 1;   // past "animate-v"
    return 0;
}

}  // namespace

extern "C" {

__declspec(dllexport) char* GetModID() { return (char*)GAME_MXB.plugin_id; }
__declspec(dllexport) int GetModDataVersion() { return GAME_MXB.plugin_data_version; }
__declspec(dllexport) int GetInterfaceVersion() { return kPluginInterfaceVersion; }

__declspec(dllexport) int Startup(char* savePath) {
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       (LPCSTR)&Startup, &self);   // pinned: the hooks point into this module
    char p[MAX_PATH] = {0};
    GetModuleFileNameA(self, p, MAX_PATH);
    g_self = g_dir = p;
    g_dir.resize(g_dir.find_last_of('\\') + 1);
    g_save = savePath ? savePath : "";
    if (!g_save.empty() && g_save.back() != '\\') g_save += '\\';
    g_log = _fsopen((g_dir + "animate.log").c_str(), "w", _SH_DENYWR);   // readable while the game runs
    // Held for the life of the game: FrostMod sees it and keeps its idle picture off our faces.
    char name[64];
    sprintf_s(name, "Local\\FrostModAnimate-%lu", GetCurrentProcessId());
    CreateMutexA(nullptr, FALSE, name);
    Log("animate v" ANIMATE_VERSION " (%s)", g_self.c_str());
    if (DeleteFileA((g_self + ".old").c_str())) Log("update: removed the previous version");
    const animate::Config plugin = animate::Parse(ReadFile(g_dir + "animate.ini"));
    g_updateOn = plugin.update, g_paintsOn = plugin.paints;
    g_locked = GetFileAttributesA(g_self.c_str()) == INVALID_FILE_ATTRIBUTES;
    if (!g_updateOn) Log("update: off ([plugin] update = off in animate.ini)");
    else if (HANDLE h = CreateThread(nullptr, 0, g_locked ? UpdateLocked : Update, nullptr, 0, nullptr)) CloseHandle(h);
    if (!g_paintsOn) Log("animated paints off ([plugin] paints = off in animate.ini): they show their first frame");
    LoadPaints();
    Log(Hook() ? "on: the screens in animate.ini and on frost_custom templates show live data; Home opens the menu"
               : "off: the GL hooks did not go in");
    return 1;   // telemetry at 50 Hz: the rpm moves smoothly
}

__declspec(dllexport) void Shutdown() {
    animate_menu::Shutdown();
    MH_DisableHook(MH_ALL_HOOKS);
    std::lock_guard<std::mutex> lk(g_logMu);
    if (g_log) std::fclose(g_log), g_log = nullptr;
}

__declspec(dllexport) void EventInit(void* data, int size) {
    if (!data || size < (int)sizeof(sdk_mxb::SPluginsBikeEvent_t)) return;
    const auto* e = (const sdk_mxb::SPluginsBikeEvent_t*)data;
    const std::string bike(e->m_szBikeID, strnlen(e->m_szBikeID, 100)), track(e->m_szTrackID, strnlen(e->m_szTrackID, 100));
    g_inEvent = true;
    LoadConfig(bike);
    const std::string number = RaceNumber();
    const int pb = PbRead(track + "|" + bike);
    std::lock_guard<std::mutex> lk(g_mu);
    g_laps.reset();
    g_avg.reset();
    g_pbKey = track + "|" + bike;
    g_bike = bike;
    g_laps.set_pb(pb > 0 ? pb / 1000.0 : -1);
    g_tele.redline = e->m_iLimiter > 0 ? e->m_iLimiter : e->m_iMaxRPM;
    g_tele.shift = e->m_iShiftRPM;
    g_tele.number = number;
    g_race = animate::Race{};
    g_mePosOk = false;
    const std::string rider(e->m_szRiderName, strnlen(e->m_szRiderName, 100));
    g_who.event(rider);
    g_race.me = g_who.me;
    Log("leader: our rider \"%s\": %s", rider.c_str(), g_who.how == animate::WhoAmI::NAME ? ("#" + std::to_string(g_who.me) + " by name").c_str() : "not in the entries yet");
}

__declspec(dllexport) void EventDeinit() {
    g_inEvent = false;
    std::lock_guard<std::mutex> lk(g_mu);
    g_race = animate::Race{};
}

// ---- the race, for the leader lights and the pos / gap widgets ----
__declspec(dllexport) void RaceEvent(void*, int) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_race = animate::Race{};
    g_who.clear();
}
__declspec(dllexport) void RaceDeinit() {
    std::lock_guard<std::mutex> lk(g_mu);
    g_race = animate::Race{};
    g_who.clear();
}
__declspec(dllexport) void RaceAddEntry(void* data, int size) {
    if (!data || size < (int)sizeof(sdk::RaceAddEntry)) return;
    sdk::RaceAddEntry e;
    std::memcpy(&e, data, sizeof(e));
    const std::string name(e.m_szName, strnlen(e.m_szName, 100));
    std::lock_guard<std::mutex> lk(g_mu);
    const int was = g_who.me;
    g_who.add(e.m_iRaceNum, name);
    g_race.me = g_who.me;
    Log("leader: entry #%d \"%s\"%s", e.m_iRaceNum, name.c_str(), g_who.me != was ? (", we are #" + std::to_string(g_who.me) + " by name").c_str() : "");
}
__declspec(dllexport) void RaceRemoveEntry(void* data, int size) {
    if (!data || size < 4) return;
    int num;
    std::memcpy(&num, data, sizeof(num));
    std::lock_guard<std::mutex> lk(g_mu);
    g_who.remove(num);
    g_race.me = g_who.me;
}
__declspec(dllexport) void RaceSession(void* data, int size) {
    if (!data || size < 8) return;
    int32_t s[2];
    std::memcpy(s, data, sizeof(s));
    std::lock_guard<std::mutex> lk(g_mu);
    if (s[0] != g_race.session) Log("race session %d%s", s[0], animate::IsRace(s[0]) ? " (a race: leader lights on the leader)" : "");
    if (s[0] != g_race.session) g_race.order.clear(), g_race.gapMs.clear(), g_race.gapLaps.clear();
    g_race.session = s[0], g_race.state = s[1];
}
__declspec(dllexport) void RaceSessionState(void* data, int size) {
    if (!data || size < 8) return;
    int32_t s[2];
    std::memcpy(s, data, sizeof(s));
    std::lock_guard<std::mutex> lk(g_mu);
    g_race.session = s[0], g_race.state = s[1];
}
__declspec(dllexport) void RaceClassification(void* data, int size, void* array, int elemSize) {
    using H = sdk_mxb::SPluginsRaceClassification_t;
    using E = sdk_mxb::SPluginsRaceClassificationEntry_t;
    if (!data || size < (int)sizeof(H) || !array || elemSize < (int)sizeof(E)) return;
    H h;
    std::memcpy(&h, data, sizeof(h));
    const int n = h.m_iNumEntries < 0 ? 0 : (std::min)(h.m_iNumEntries, 64);
    std::lock_guard<std::mutex> lk(g_mu);
    const int lead = g_race.leader();
    g_race.session = h.m_iSession, g_race.state = h.m_iSessionState;
    g_race.order.clear(), g_race.gapMs.clear(), g_race.gapLaps.clear();
    for (int i = 0; i < n; ++i) {
        E e;
        std::memcpy(&e, (const char*)array + size_t(i) * elemSize, sizeof(e));
        g_race.order.push_back(e.m_iRaceNum), g_race.gapMs.push_back(e.m_iGap), g_race.gapLaps.push_back(e.m_iGapLaps);
    }
    if (g_race.leader() != lead && g_race.leader() >= 0) Log("leader: #%d leads (session %d, %d riders)", g_race.leader(), h.m_iSession, n);
}
__declspec(dllexport) void RaceTrackPosition(int count, void* array, int elemSize) {
    if (!array || count <= 0 || count > 64 || elemSize < (int)sizeof(sdk::TrackPositionPrefix)) return;
    std::unique_lock<std::mutex> lk(g_mu, std::try_to_lock);   // the game's thread, many times a second: never waits
    if (!lk.owns_lock()) return;
    g_race.where.clear();
    for (int i = 0; i < count; ++i) {
        sdk::TrackPositionPrefix t;
        std::memcpy(&t, (const char*)array + size_t(i) * elemSize, sizeof(t));
        g_race.where.push_back({t.m_iRaceNum, animate::V3{t.m_fPosX, t.m_fPosY, t.m_fPosZ}, t.m_fTrackPos, t.m_fYaw});
    }
    if (g_mePosOk && g_who.sample(g_race.where, g_mePos)) {
        const animate::V3* at = g_race.at(g_who.me);
        Log("leader: we are #%d (held %.0f m within %.2f m of our position)", g_who.me, g_who.held, at ? animate::Dist(*at, g_mePos) : -1.0f);
    }
    g_race.me = g_who.me;
    // the yaw's sense, checked against the way we ride (degrees from north: facing +X is 90)
    static animate::V3 from;
    static uint64_t nextYaw = 0;
    if (const animate::Race::Pos* p = g_race.pos(g_race.me)) {
        const float dx = p->at.x - from.x, dz = p->at.z - from.z;
        if (dx * dx + dz * dz > 4.0f) {
            if (GetTickCount64() >= nextYaw && dx * dx + dz * dz < 400.0f)
                nextYaw = GetTickCount64() + 10000, Log("leader: our yaw %.0f (telemetry %.0f), riding towards %.0f", p->yaw, g_meYaw, std::atan2(dx, dz) * 57.29578f);
            from = p->at;
        }
    }
}

__declspec(dllexport) void RunInit(void*, int) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_laps.restart();   // on track again: no lap until the line; last, best and average stay
    g_sampleAt.QuadPart = 0;
}
__declspec(dllexport) void RunStart() { g_running.store(true); }
__declspec(dllexport) void RunStop() { g_running.store(false); }
__declspec(dllexport) void RunDeinit() {
    g_running.store(false);
    std::lock_guard<std::mutex> lk(g_mu);
    g_mePosOk = false;   // off the track: our last position is no bike's any more
}

__declspec(dllexport) void RunTelemetry(void* data, int size, float time, float pos) {
    if (!data || size < (int)sizeof(sdk::VehicleDataPrefix)) return;
    const auto* d = (const sdk::VehicleDataPrefix*)data;
    std::lock_guard<std::mutex> lk(g_mu);
    g_laps.on_sample(time, pos);
    QueryPerformanceCounter(&g_sampleAt);
    g_tele.rpm = d->m_iRPM, g_tele.gear = d->m_iGear, g_tele.speed = d->m_fSpeedometer;
    g_mePos = animate::V3{d->m_fPosX, d->m_fPosY, d->m_fPosZ}, g_mePosOk = true;
    if (size >= 96) {   // m_aafRot at 60: forward is its third column (measured for pip3d); yaw in degrees from north
        float rot[9];
        std::memcpy(rot, (const char*)data + 60, sizeof(rot));
        if (std::isfinite(rot[2]) && std::isfinite(rot[8]) && rot[2] * rot[2] + rot[8] * rot[8] > 0.01f) g_meYaw = std::atan2(rot[2], rot[8]) * 57.29578f;
    }
}

__declspec(dllexport) void RunLap(void* data, int size) {
    if (!data || size < 12) return;
    int32_t lap[3];   // SPluginsBikeLap_t: lap number, invalid, time ms
    std::memcpy(lap, data, sizeof(lap));
    std::string key;
    double pb = -1;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (lap[1] == 0 && lap[2] > 0) g_avg.add(lap[2] / 1000.0);
        Log("lap %s%s, average %s", animate::Tenths(lap[2] / 1000.0).c_str(), lap[1] ? " (invalid)" : "",
            animate::Tenths(g_avg.value()).c_str());
        if (!g_laps.on_lap(data, size)) return;
        key = g_pbKey, pb = g_laps.pb();
    }
    if (!key.empty()) PbSave(key, pb);
}

}  // extern "C"
