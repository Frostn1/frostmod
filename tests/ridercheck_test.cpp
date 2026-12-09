// ridercheck.h: the same cases as mxbserver's rider_check.rs test, the kick window, and the
// CLIENT_DATA bytes the check is read from.
#include "../src/ridercheck.h"

#include <cstdio>
#include <vector>

static int g_failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } } while (0)

using namespace ridercheck;

static std::vector<uint8_t> ClientData(int32_t type, int32_t tick, float x, float height, float z,
                                       std::initializer_list<int32_t> tail) {
    std::vector<uint8_t> b(36);
    const int32_t head[3] = {type, tick, 7};
    const float pos[3] = {x, height, z};
    memcpy(b.data(), head, 12);
    memcpy(b.data() + 12, pos, 12);
    for (int32_t v : tail) b.insert(b.end(), (const uint8_t*)&v, (const uint8_t*)&v + 4);
    return b;
}

int main() {
    // A rider at 20 m/s is clean through jitter (five samples landing on one server tick).
    {
        Watch w;
        bool clean = true;
        for (int tick = 0; tick < 100; ++tick) {
            const float at[3] = {0.6f * tick, 10.0f, 5.0f};
            clean = clean && w.Observe(tick, tick / 5 * 5, at).empty();
        }
        CHECK(clean, "riding at 20 m/s with bunched arrivals is clean");
        const float jump[3] = {100.0f, 10.0f, 5.0f}, on[3] = {100.6f, 10.0f, 5.0f};
        const std::string fault = w.Observe(100, 100, jump);
        CHECK(fault.rfind("moved 40.60 m in 0.030 s (at most 2.25)", 0) == 0, fault.c_str());
        CHECK(w.Observe(101, 101, on).empty(), "the sample after a teleport is measured from where it landed");
    }
    // 3.9 m a sample is 130 m/s; two sender ticks a sample makes it look like 65.
    {
        Watch w;
        int faults = 0;
        std::string first;
        for (int n = 0; n < 100; ++n) {
            const float at[3] = {3.9f * n, 10.0f, 5.0f};
            const std::string f = w.Observe(2 * n, n, at);
            if (!f.empty() && !faults++) first = f;
        }
        CHECK(faults > 60, "a doubled clock faults once its 26 ticks of slack are spent");
        CHECK(first.find("ticks ahead") != std::string::npos, first.c_str());
    }
    {
        Watch w;
        const float nan[3] = {NAN, 0.0f, 0.0f}, inf[3] = {0.0f, INFINITY, 0.0f};
        CHECK(w.Observe(0, 0, nan) == "position is not finite", "NaN is a fault on the first sample");
        CHECK(w.Observe(1, 1, inf) == "position is not finite", "so is an infinity");
        const float a[3] = {0, 0, 0}, far[3] = {500, 0, 0};
        w.Observe(2, 2, a);
        w.Observe(3, 3, nan);
        CHECK(!w.Observe(4, 4, far).empty(), "a position that is not a number does not move where the next step starts");
    }
    // A 6 m drop in one tick is under the 65 m/s step but not a fall.
    {
        const double from[3] = {0, 20, 0}, down[3] = {0, 18.9, 0}, ok[3] = {0, 19.0, 0};
        CHECK(StepFault(from, down, kTickS) == "moved -1.10 m up in 0.030 s (at most 1.05)", "vertical limit");
        CHECK(StepFault(from, ok, kTickS).empty(), "a 33 m/s fall with the slack is allowed");
    }
    // A 1.2 s stall: forty samples land on one server tick, then riding goes on.
    {
        Watch w;
        int faults = 0;
        for (int tick = 0; tick < 100; ++tick) {
            const float at[3] = {0.6f * tick, 10.0f, 5.0f};
            faults += !w.Observe(tick, tick >= 10 && tick < 50 ? 50 : tick, at).empty();
        }
        CHECK(faults == 0, "a burst of late samples is not a clock running ahead");
    }
    // A duplicate or late sample is not judged, and does not move where the next step starts.
    {
        Watch w;
        const float a[3] = {0, 0, 0}, far[3] = {500, 0, 0};
        w.Observe(1000, 0, a);
        CHECK(w.Observe(1000, 1, far).empty() && w.Observe(990, 2, far).empty(), "not newer: not judged");
        CHECK(!w.Observe(1001, 3, far).empty(), "the next newer sample is measured from the last judged one");
    }
    // A restarted clock (a tick far behind) is no way to move: the step is judged over server time.
    {
        Watch w;
        const float a[3] = {0, 0, 0}, far[3] = {500, 0, 0}, near[3] = {3, 0, 0};
        w.Observe(1000, 0, a);
        CHECK(w.Observe(10, 3, far).rfind("moved 500.00 m in 0.090 s", 0) == 0, "a teleport behind a clock restart");
        Watch honest;
        honest.Observe(1000, 0, a);
        CHECK(honest.Observe(10, 3, near).empty(), "a restart with the bike where three ticks put it is clean");
        const float on[3] = {3.6f, 0, 0};
        CHECK(honest.Observe(11, 4, on).empty(), "and riding goes on under the new clock");
    }
    // Only the pits start the next step from nothing.
    {
        Watch w;
        const float a[3] = {0, 0, 0}, far[3] = {500, 0, 0};
        w.Observe(11, 4, a);
        w.LeaveTrack();
        CHECK(w.Observe(12, 5, far).empty(), "the first sample back on track is measured from nothing");
        CHECK(!w.Observe(13, 6, a).empty(), "and the next one is checked again");
    }
    // Ten faults inside ten seconds; a slower trickle never gets there.
    {
        Watch w;
        bool early = false;
        for (int i = 0; i < 9; ++i) early = early || w.Fault(1000 + 100 * (uint64_t)i);
        CHECK(!early && w.Fault(2000), "the tenth fault inside the window removes the rider");
        Watch slow;
        bool any = false;
        for (int i = 0; i < 40; ++i) any = any || slow.Fault(2000 * (uint64_t)i);
        CHECK(!any, "one reset every two seconds is never ten in a window");
    }
    {
        Sample s{};
        auto riding = ClientData(0x28, 1234, 1.5f, 2.5f, -3.5f, {4, -2, 0x12345678, -1});
        CHECK(Parse(riding.data(), riding.size(), &s) && s.tick == 1234 && s.position[0] == 1.5f &&
              s.position[1] == 2.5f && s.position[2] == -3.5f && s.entities == Entities::State, "an on-track sample");
        auto pits = ClientData(0x28, 5, 0, 0, 0, {-1});
        CHECK(Parse(pits.data(), pits.size(), &s) && s.entities == Entities::None, "a rider in the pits names no entity");
        auto idle = ClientData(0x28, 5, 0, 0, 0, {4, 0, -1});
        CHECK(Parse(idle.data(), idle.size(), &s) && s.entities == Entities::NoState,
              "an entity with no state is not the pits: it must not start the next step from nothing");
        auto second = ClientData(0x28, 5, 0, 0, 0, {4, 0, 5, -3});
        CHECK(Parse(second.data(), second.size(), &s) && s.entities == Entities::State, "state on a later entity counts");
        auto chat = ClientData(0x1D, 5, 0, 0, 0, {-1});
        CHECK(!Parse(chat.data(), chat.size(), &s), "another message is not a sample");
        CHECK(!Parse(riding.data(), 35, &s), "a message cut before the entity list is not a sample");
    }
    {
        Mode m = Mode::LogOnly;
        CHECK(ParseMode("off", &m) && m == Mode::Off && ParseMode("kick", &m) && m == Mode::Kick &&
              ParseMode("log-only", &m) && m == Mode::LogOnly, "the three modes");
        CHECK(!ParseMode("ban", &m) && m == Mode::LogOnly, "anything else is refused and changes nothing");
    }
    // The bytes we check say what the detour relies on.
    CHECK(kCase[28] == 0x24 && kCase[29] == 0xa8 && kCase[30] == 0x0b, "the second read is the client id");
    CHECK(kReadI32[3] == kReaderPosAt && kReadI32[14] == kReaderLenAt, "reader position and length");
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("ridercheck: all checks passed\n");
    return 0;
}
