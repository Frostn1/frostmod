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
    // A position that is not a number is a fault whatever the entity list says, and is never kept.
    {
        Watch w;
        const Sample nanPits{0, {NAN, 0.0f, 0.0f}, Entities::None}, infIdle{1, {0.0f, INFINITY, 0.0f}, Entities::NoState};
        CHECK(w.Take(nanPits, 0) == "position is not finite", "NaN from the pits is a fault");
        CHECK(w.Take(infIdle, 1) == "position is not finite", "so is an infinity with no entity state");
        w.Take({2, {0, 0, 0}, Entities::State}, 2);
        CHECK(w.Take({3, {NAN, 0, 0}, Entities::State}, 3) == "position is not finite", "and on track");
        CHECK(!w.Take({4, {500, 0, 0}, Entities::State}, 4).empty(),
              "a position that is not a number does not move where the next step starts");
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
    // A sample not newer than the last kept moves nothing: a frozen clock is no way to ride.
    {
        Watch w;
        const float a[3] = {0, 0, 0}, far[3] = {500, 0, 0};
        w.Observe(1000, 0, a);
        CHECK(w.Observe(1000, 1, a).empty(), "a duplicate is clean");
        CHECK(!w.Observe(1000, 1, far).empty() && !w.Observe(990, 2, far).empty(), "an old tick somewhere else is a fault");
        CHECK(!w.Observe(1001, 3, far).empty(), "and the next newer sample is still measured from the last kept one");
    }
    // A clock see-sawing 27 ticks back and forth, 52 m further on each forward sample.
    {
        Watch w;
        const float start[3] = {0, 0, 0};
        w.Observe(5000, 0, start);
        int faults = 0;
        for (int i = 0; i < 200; ++i) {
            const float at[3] = {52.0f * ((i + 1) / 2), 0, 0};
            faults += !w.Observe(i % 2 ? 5000 : 5000 - 27, i + 1, at).empty();
        }
        CHECK(faults >= 100, "every jump behind a see-sawing clock is a fault");
    }
    // A sample overtaken in flight by a full second is not a restart: no fault, now or after.
    {
        Watch w;
        int faults = 0;
        for (int tick = 0; tick <= 100; ++tick) {
            const float at[3] = {0.6f * tick, 0, 0};
            faults += !w.Observe(tick, tick, at).empty();
        }
        const float late[3] = {0.6f * 67, 0, 0};
        faults += !w.Observe(67, 101, late).empty();
        for (int tick = 101; tick < 150; ++tick) {
            const float at[3] = {0.6f * tick, 0, 0};
            faults += !w.Observe(tick, tick + 1, at).empty();
        }
        CHECK(faults == 0, "a sample 33 ticks late faults nothing");
    }
    // A restarted clock (30 s behind) is one fault and no way to move.
    {
        Watch w;
        const float a[3] = {0, 0, 0}, far[3] = {500, 0, 0}, near[3] = {3, 0, 0}, on[3] = {3.6f, 0, 0};
        w.Observe(5000, 0, a);
        CHECK(w.Observe(10, 3, far).rfind("moved 500.00 m in 0.090 s", 0) == 0, "a teleport behind a clock restart");
        Watch honest;
        honest.Observe(5000, 0, a);
        CHECK(honest.Observe(10, 3, near) == "its clock restarted", "a restart is one fault");
        CHECK(honest.Observe(11, 4, on).empty(), "and riding goes on under the new clock");
    }
    // The pits start the next step from nothing only after three seconds there.
    {
        Watch w;
        int faults = 0;
        for (int i = 0; i < 100; ++i) {
            faults += !w.Take({2 * i, {500.0f * i, 0, 0}, Entities::State}, 2 * i).empty();
            w.Take({2 * i + 1, {0, 0, 0}, Entities::None}, 2 * i + 1);
        }
        CHECK(faults == 99, "one pits sample between two places is still a jump");
        Watch gone;
        gone.Take({0, {0, 0, 0}, Entities::State}, 0);
        for (int tick = 1; tick <= 1 + kPitsTicks; ++tick) gone.Take({tick, {0, 0, 0}, Entities::None}, tick);
        CHECK(gone.Take({200, {500, 0, 0}, Entities::State}, 200).empty(), "back from the pits is measured from nothing");
        CHECK(!gone.Take({201, {0, 0, 0}, Entities::State}, 201).empty(), "and the next one is checked again");
        Watch idle;
        idle.Take({0, {0, 0, 0}, Entities::State}, 0);
        for (int tick = 1; tick < 300; ++tick) idle.Take({tick, {0, 0, 0}, Entities::NoState}, tick);
        CHECK(!idle.Take({300, {0, 0, 3000}, Entities::State}, 300).empty(), "entities without state are not the pits");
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
