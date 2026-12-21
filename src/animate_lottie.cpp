#include "animate_lottie.h"

#include <thorvg.h>
#include <thorvg_lottie.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

namespace lottie {

namespace {
std::mutex g_initMx;
int g_players = 0;   // ThorVG's engine is process-wide: up while any player lives
}

struct Player {
    tvg::LottieAnimation* anim = nullptr;
    std::unique_ptr<tvg::SwCanvas> canvas;
    int w = 0, h = 0;
    bool hasSpeed = false, hasRpm = false;
    uint32_t slot = 0;
    double t = 0;
    std::vector<uint32_t> target;       // ThorVG draws here
    std::vector<uint8_t> rest;          // base * (1 - mask), RGB
    std::vector<uint16_t> k;            // mask * shade, 8.8 fixed point
    std::vector<uint8_t> back, done, shown;   // being composited / finished / handed to the render thread

    std::thread worker;
    std::mutex mx;
    std::condition_variable cv;
    bool quit = false, pending = false, fresh = false;
    double reqDt = 0, reqSpeed = 0, reqRpm = 0;

    void Render(double dt, double speed, double rpm) {
        char buf[160];
        int n = std::snprintf(buf, sizeof buf, "{");
        if (hasSpeed) n += std::snprintf(buf + n, sizeof buf - n, "\"@speed\":{\"p\":{\"a\":0,\"k\":%.4f}}", std::clamp(speed / 120.0, 0.0, 1.0));
        if (hasRpm) n += std::snprintf(buf + n, sizeof buf - n, "%s\"@rpm\":{\"p\":{\"a\":0,\"k\":%.4f}}", hasSpeed ? "," : "", std::clamp(rpm, 0.0, 1.0));
        std::snprintf(buf + n, sizeof buf - n, "}");
        if (hasSpeed || hasRpm) {
            if (slot) anim->del(slot);
            slot = anim->gen(buf);
            anim->apply(slot);
        }
        // MXBANIM v2 `drive=speed:0..120>1..4`
        t = std::fmod(t + dt * (1 + 3 * std::clamp(speed / 120.0, 0.0, 1.0)), double(anim->duration()));
        anim->frame(float(t / anim->duration() * anim->totalFrame()));
        canvas->update();
        canvas->draw(true);
        canvas->sync();
        std::vector<uint8_t>& out = back;
        for (size_t i = 0, n = size_t(w) * h; i < n; ++i) {
            const uint32_t c = target[i];   // ABGR8888S: red in the low byte
            const uint32_t kk = k[i];
            uint8_t* o = &out[i * 4];
            for (int ch = 0; ch < 3; ++ch) o[ch] = uint8_t((std::min)(255u, rest[i * 3 + ch] + ((((c >> (8 * ch)) & 255) * kk) >> 8)));
            o[3] = 255;
        }
        std::lock_guard<std::mutex> l(mx);
        done.swap(back);
        fresh = true;
    }

    void Loop() {
        for (;;) {
            double dt, speed, rpm;
            {
                std::unique_lock<std::mutex> l(mx);
                cv.wait(l, [this] { return quit || pending; });
                if (quit) return;
                dt = reqDt, speed = reqSpeed, rpm = reqRpm;
                reqDt = 0, pending = false;
            }
            Render(dt, speed, rpm);
        }
    }

    ~Player() {
        {
            std::lock_guard<std::mutex> l(mx);
            quit = true;
        }
        cv.notify_one();
        if (worker.joinable()) worker.join();
        if (canvas) canvas->remove();   // the picture belongs to the animation: off the canvas before it goes. None for a file that didn't load
        canvas.reset();
        delete anim;
        std::lock_guard<std::mutex> l(g_initMx);
        if (--g_players == 0) tvg::Initializer::term();
    }
};

PlayerPtr Make(const std::string& json, const uint8_t* base, const uint8_t* mask, int w, int h) {
    PlayerPtr none(nullptr, [](Player* p) { delete p; });
    {
        std::lock_guard<std::mutex> l(g_initMx);
        if (g_players++ == 0) tvg::Initializer::init(std::max(1u, std::thread::hardware_concurrency() / 4));
    }
    PlayerPtr p(new Player, [](Player* p) { delete p; });
    p->w = w, p->h = h;
    p->anim = tvg::LottieAnimation::gen();
    auto pic = p->anim->picture();
    if (pic->load(json.data(), uint32_t(json.size()), "lottie+json", nullptr, true) != tvg::Result::Success) return none;
    pic->size(float(w), float(h));
    p->hasSpeed = json.find("\"@speed\"") != std::string::npos;
    p->hasRpm = json.find("\"@rpm\"") != std::string::npos;
    p->target.resize(size_t(w) * h);
    p->canvas.reset(tvg::SwCanvas::gen());
    p->canvas->target(p->target.data(), w, w, h, tvg::ColorSpace::ABGR8888S);
    p->canvas->add(pic);
    p->back.resize(size_t(w) * h * 4);
    p->done = p->shown = p->back;
    p->rest.resize(size_t(w) * h * 3);
    p->k.resize(size_t(w) * h);
    for (size_t i = 0, n = size_t(w) * h; i < n; ++i) {
        const uint32_t m = mask[i * 4], shade = mask[i * 4 + 1];   // shade / 1.5 in 0..255
        for (int c = 0; c < 3; ++c) p->rest[i * 3 + c] = uint8_t(base[i * 4 + c] * (255 - m) / 255);
        p->k[i] = uint16_t(m * shade * 3 / 2 * 256 / (255 * 255));
    }
    p->worker = std::thread([raw = p.get()] { raw->Loop(); });
    return p;
}

void Advance(Player& p, double dt, double speedKmh, double rpm01) {
    {
        std::lock_guard<std::mutex> l(p.mx);
        p.reqDt += dt;   // a skipped frame's time isn't lost
        p.reqSpeed = speedKmh, p.reqRpm = rpm01, p.pending = true;
    }
    p.cv.notify_one();
}

const uint8_t* Take(Player& p) {
    std::lock_guard<std::mutex> l(p.mx);
    if (!p.fresh) return nullptr;
    p.fresh = false;
    p.shown.swap(p.done);
    return p.shown.data();
}

}  // namespace lottie
