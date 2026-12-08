// watch_faces - developer-only: the watch preset's face as PNGs, from the same code the plugin runs.
//   watch_faces <out dir>
// Writes <watch>_<page>.png at the canvas size for the Ultra (210 x 256) and a round watch
// (256 x 256), and <watch>_texture.png: the ride page stretched over the 256 x 256 frost_custom
// texture, as the game shows it on a model whose screen UVs cover the whole texture.
#include <windows.h>
#include <wincodec.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "../src/animate.h"

using namespace animate;

static bool WritePng(const std::wstring& path, const Image& im) {
    IWICImagingFactory* f = nullptr;
    IWICStream* st = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
              SUCCEEDED(f->CreateStream(&st)) && SUCCEEDED(st->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) &&
              SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(im.w, im.h));
    std::vector<BYTE> bgra(im.px);   // WIC's PNG encoder takes BGRA
    for (size_t i = 0; i < bgra.size(); i += 4) std::swap(bgra[i], bgra[i + 2]);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    ok = ok && SUCCEEDED(fr->SetPixelFormat(&fmt)) && fmt == GUID_WICPixelFormat32bppBGRA &&
         SUCCEEDED(fr->WritePixels(im.h, im.w * 4, UINT(bgra.size()), bgra.data())) &&
         SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
    if (fr) fr->Release();
    if (enc) enc->Release();
    if (st) st->Release();
    if (f) f->Release();
    return ok;
}

/// The face stretched to w x h, nearest texel, as the plugin stretches it over the texture.
static Image Stretch(const Image& im, int w, int h) {
    Image out;
    out.init(w, h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            std::memcpy(&out.px[(size_t(y) * w + x) * 4], &im.px[(size_t(y * im.h / h) * im.w + x * im.w / w) * 4], 4);
    return out;
}

int main(int argc, char** argv) {
    if (argc != 2) return std::fprintf(stderr, "usage: watch_faces <out dir>\n"), 2;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const std::string dir = argv[1];
    Values v;   // a lap in progress at Hawkstone-like pace
    v.live = 68.4, v.pb = 67.9, v.last = 69.2, v.avg = 69.6, v.gear = 3, v.speed = 16.1f, v.rpm = 8700, v.redline = 14000, v.t = 100;
    struct Watch { const char* name; Spec s; } watches[2];
    watches[0].name = "ultra", watches[0].s.cw = 210, watches[0].s.ch = 256;
    watches[1].name = "round", watches[1].s.round = true;
    for (Watch& w : watches) {
        struct Page { const char* name; double delta, lapAt; int gear, rpm; } pages[] = {
            {"ride_ahead", -0.42, -1e9, 3, 8700}, {"ride_behind", 0.31, -1e9, 2, 12600}, {"laps", -0.42, 97, 3, 8700}};
        for (const Page& p : pages) {
            v.delta = p.delta, v.lapAt = p.lapAt, v.gear = p.gear, v.rpm = p.rpm;
            Image im;
            Draw(im, w.s, v);
            const std::string base = dir + "\\" + w.name + "_" + p.name;
            bool ok = WritePng(std::wstring(base.begin(), base.end()) + L".png", im);
            if (p.name == std::string("ride_ahead")) {
                const std::string tex = dir + "\\" + w.name + "_texture.png";
                ok = ok && WritePng(std::wstring(tex.begin(), tex.end()), Stretch(im, 256, 256));
            }
            if (!ok) return std::fprintf(stderr, "could not write %s\n", base.c_str()), 1;
        }
    }
    std::puts("ok");
    return 0;
}
