// animate_watch.cpp - the watch preset's face, drawn with ThorVG: the gear big, the speed and a
// segmented rev bar beside it, the running lap and its delta in a card under them. For a few seconds
// after each lap the face slides over to the laps page (best, last, average) and back.
// `shape = round` lays the same face out inside a circle (round watches): the revs run round the top.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <thread>

#include <thorvg.h>

#include "animate.h"
#include "watch_fonts.h"

namespace animate {
namespace {

constexpr Rgba kGrey{142, 142, 147, 255}, kUnlit{38, 38, 41, 255}, kAhead{48, 209, 88, 255}, kBehind{255, 69, 58, 255};
constexpr double kLapsFor = 6.0, kSlide = 0.35;   // seconds on the laps page after a lap, and the slide either way

void Init() {
    static const bool done = [] {
        // The Lottie paints share ThorVG: the same thread count, whichever starts it first.
        tvg::Initializer::init(std::max(1u, std::thread::hardware_concurrency() / 4));
        tvg::Text::load("manrope", reinterpret_cast<const char*>(kManrope), sizeof(kManrope), "ttf", false);
        tvg::Text::load("barlow", reinterpret_cast<const char*>(kBarlow), sizeof(kBarlow), "ttf", false);
        return true;
    }();
    (void)done;
}

/// Text anchored at (x, y): ax 0 left, 0.5 centre, 1 right; y is the middle of its ink. Shrunk to
/// `maxW`. Returns its width.
float Text(tvg::Scene* sc, const char* font, const std::string& s, float size, float x, float y, float ax, Rgba c,
           float maxW = 0) {
    auto* t = tvg::Text::gen();
    t->font(font);
    size *= 0.75f;   // ThorVG sizes text in points
    t->size(size);
    t->text(s.c_str());
    t->align(ax, 0);
    t->fill(c.r, c.g, c.b);
    float bx = 0, by = 0, bw = 0, bh = 0;
    t->bounds(&bx, &by, &bw, &bh);
    if (maxW > 0 && bw > maxW) {
        t->size(size * maxW / bw);
        t->bounds(&bx, &by, &bw, &bh);
    }
    t->translate(x, y - (by + bh / 2));
    sc->add(t);
    return bw;
}

tvg::Shape* Rect(float x, float y, float w, float h, float r, Rgba c) {
    auto* s = tvg::Shape::gen();
    s->appendRect(x, y, w, h, r, r);
    s->fill(c.r, c.g, c.b, c.a);
    return s;
}

double Ease(double x) {
    x = Clamp01(x);
    return x * x * (3 - 2 * x);
}

std::string Delta(double d) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%s%.2f", d < 0 ? "\xE2\x88\x92" : "+", std::fabs(d));   // U+2212, the real minus
    return buf;
}

/// Green ahead, red behind, through the text colour as it crosses zero.
Rgba DeltaColour(double d, Rgba text) { return Mix(text, d < 0 ? kAhead : kBehind, Clamp01(std::fabs(d) / 0.05)); }

/// The page lit by `p` (0 ride, 1 laps) in the two dots at the bottom.
void Dots(tvg::Scene* sc, float cx, float y, float k, double p, Rgba text) {
    for (int i = 0; i < 2; ++i) {
        auto* d = tvg::Shape::gen();
        d->appendCircle(cx + (i - 0.5f) * 9 * k, y, 2.5f * k, 2.5f * k);
        const Rgba c = Mix(Rgba{72, 72, 76, 255}, text, i ? p : 1 - p);
        d->fill(c.r, c.g, c.b);
        sc->add(d);
    }
}

int LitSegments(const Values& v, int n) {
    const double f = v.redline > 0 ? double(v.rpm) / v.redline : 0;
    return int(std::lround(Clamp01(f) * n));
}

void RidePage(tvg::Scene* sc, const Spec& s, const Values& v, float W, float H) {
    const float k = H / 256;
    const Rgba fillc = Mix(s.bg, s.text, 0.11);
    const bool hasDelta = !std::isnan(v.delta);
    if (!s.round) {
        Text(sc, "barlow", Gear(v.gear), 150 * k, 0.33f * W, 104 * k, 0.5f, s.text, 0.5f * W);
        Text(sc, "barlow", Speed(v, s.mph), 52 * k, W - 22 * k, 62 * k, 1, s.text, 0.42f * W);
        Text(sc, "manrope", s.mph ? "MPH" : "KM/H", 11 * k, W - 22 * k, 92 * k, 1, kGrey);
        const int n = 8, lit = LitSegments(v, n);
        for (int i = 0; i < n; ++i) {
            const float x = W - 22 * k - (n - i) * 9 * k + 3 * k;
            sc->add(Rect(x, 112 * k, 6 * k, 28 * k, 3 * k, i >= lit ? kUnlit : i >= n - 2 ? kBehind : s.accent2));
        }
        sc->add(Rect(14 * k, 172 * k, W - 28 * k, 56 * k, 18 * k, fillc));
        const float dw = hasDelta ? Text(sc, "manrope", Delta(v.delta), 17 * k, W - 28 * k, 200 * k, 1, DeltaColour(v.delta, s.text)) : 0;
        Text(sc, "manrope", Tenths(v.live), 30 * k, 28 * k, 200 * k, 0, s.text, W - 56 * k - dw - (dw > 0 ? 10 * k : 0));
        return;
    }
    // Round: the revs as segments round the top of the bezel, the rest inside the circle's chords.
    const float c = W / 2, r = W / 2 - 14 * k;
    const int n = 12, lit = LitSegments(v, n);
    for (int i = 0; i < n; ++i) {
        const float a = float((210 + (i + 0.5) * 120.0 / n) * 3.14159265358979 / 180);
        auto* seg = Rect(-6 * k, -3 * k, 12 * k, 6 * k, 3 * k, i >= lit ? kUnlit : i >= n - 3 ? kBehind : s.accent2);
        tvg::Matrix m{std::cos(a + 1.5707963f), -std::sin(a + 1.5707963f), c + r * std::cos(a),
                      std::sin(a + 1.5707963f), std::cos(a + 1.5707963f), c + r * std::sin(a), 0, 0, 1};
        seg->transform(m);
        sc->add(seg);
    }
    Text(sc, "barlow", Gear(v.gear), 112 * k, 0.37f * W, 0.44f * H, 0.5f, s.text, 0.34f * W);
    Text(sc, "barlow", Speed(v, s.mph), 46 * k, 0.72f * W, 0.42f * H, 0.5f, s.text, 0.3f * W);
    Text(sc, "manrope", s.mph ? "MPH" : "KM/H", 10 * k, 0.72f * W, 0.53f * H, 0.5f, kGrey);
    const float top = 0.635f * H, h = 0.165f * H;
    sc->add(Rect(0.15f * W, top, 0.7f * W, h, h / 2, fillc));
    const float dw = hasDelta ? Text(sc, "manrope", Delta(v.delta), 14 * k, 0.8f * W, top + h / 2, 1, DeltaColour(v.delta, s.text)) : 0;
    Text(sc, "manrope", Tenths(v.live), 25 * k, 0.2f * W, top + h / 2, 0, s.text, 0.6f * W - dw - (dw > 0 ? 8 * k : 0));
}

void LapsPage(tvg::Scene* sc, const Spec& s, const Values& v, float W, float H) {
    const float k = H / 256;
    const Rgba fillc = Mix(s.bg, s.text, 0.11);
    if (!s.round) {
        Text(sc, "manrope", "BEST", 12 * k, W / 2, 40 * k, 0.5f, kGrey);
        Text(sc, "barlow", Tenths(v.pb), 56 * k, W / 2, 80 * k, 0.5f, s.accent1, W - 40 * k);
        sc->add(Rect(14 * k, 120 * k, W - 28 * k, 108 * k, 18 * k, fillc));
        const char* tags[2] = {"LAST", "AVG"};
        const double vals[2] = {v.last, v.avg};
        for (int i = 0; i < 2; ++i) {
            const float y = (150 + i * 46) * k;
            Text(sc, "manrope", tags[i], 12 * k, 32 * k, y, 0, kGrey);
            Text(sc, "manrope", Tenths(vals[i]), 26 * k, W - 32 * k, y, 1, s.text, 0.6f * W);
        }
        return;
    }
    Text(sc, "manrope", "BEST", 11 * k, W / 2, 0.2f * H, 0.5f, kGrey);
    Text(sc, "barlow", Tenths(v.pb), 50 * k, W / 2, 0.33f * H, 0.5f, s.accent1, 0.6f * W);
    sc->add(Rect(0.13f * W, 0.47f * H, 0.74f * W, 0.33f * H, 24 * k, fillc));
    const char* tags[2] = {"LAST", "AVG"};
    const double vals[2] = {v.last, v.avg};
    for (int i = 0; i < 2; ++i) {
        const float y = (0.555f + i * 0.16f) * H;
        Text(sc, "manrope", tags[i], 11 * k, 0.2f * W, y, 0, kGrey);
        Text(sc, "manrope", Tenths(vals[i]), 22 * k, 0.8f * W, y, 1, s.text, 0.42f * W);
    }
}

}  // namespace

void WatchFace(Image& im, const Spec& s, const Values& v) {
    Init();
    const int W = s.width(), H = s.height();
    im.init(W, H);
    // How far over to the laps page: there for kLapsFor seconds after a lap, sliding both ways.
    const double since = v.t - v.lapAt;
    const double p = since < 0 || since > kLapsFor + kSlide ? 0 : since < kLapsFor ? Ease(since / kSlide) : 1 - Ease((since - kLapsFor) / kSlide);

    std::unique_ptr<tvg::SwCanvas> canvas(tvg::SwCanvas::gen());
    canvas->target(reinterpret_cast<uint32_t*>(im.px.data()), W, W, H, tvg::ColorSpace::ABGR8888S);
    auto* root = tvg::Scene::gen();
    root->add(Rect(0, 0, float(W), float(H), 0, s.bg));
    auto* ride = tvg::Scene::gen();
    RidePage(ride, s, v, float(W), float(H));
    ride->translate(float(-p * W), 0);
    auto* laps = tvg::Scene::gen();
    LapsPage(laps, s, v, float(W), float(H));
    laps->translate(float((1 - p) * W), 0);
    root->add(ride);
    root->add(laps);
    const float k = H / 256.0f;
    Dots(root, W / 2.0f, s.round ? 0.885f * H : 244 * k, k, p, s.text);
    canvas->add(root);
    canvas->draw(true);
    canvas->sync();
}

}  // namespace animate
