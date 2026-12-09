// The bar hold (src/barhold.h) as arithmetic on a bike's fields: where it is fully in, where it
// leaves the game alone, that it fades without a step, and that what it adds turns the game's
// torque into the hold's.

#include "../src/barhold.h"

#include <cmath>
#include <cstdio>
#include <vector>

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

using namespace barhold;

template <class T> static void Put(std::vector<uint8_t>& bike, size_t at, T v) { std::memcpy(bike.data() + at, &v, sizeof v); }

// A bike rolling upright with the bars 30 degrees off and falling further, stick centred, and
// the game asking for next to nothing: the state the bug sits in. The gains are close to
// the stock bike's on the bench (-228 and -11.4).
static std::vector<uint8_t> Drifting(float speed) {
    std::vector<uint8_t> bike(kSteerMode + 4);
    Put<float>(bike, kSpeed, speed);
    Put<double>(bike, kLock, 42);
    Put<float>(bike, kHoldP, -228);
    Put<float>(bike, kHoldD, -11.5f);
    Put<double>(bike, kBar, -30);
    Put<double>(bike, kBarRate, -20);
    Put<double>(bike, kDamping, 0.5);
    Put<double>(bike, kGameTorque, 0.3);
    Put<int>(bike, kFrontOnGround, 1);
    return bike;
}

int main() {
    {   // the fade
        CHECK(Weight(0) == 1 && Weight(2.5) == 1, "fully in up to 2.5 m/s");
        CHECK(Weight(3.5) == 0 && Weight(30) == 0, "fully out from 3.5 m/s");
        CHECK(std::fabs(Weight(kThreshold) - 0.5) < 1e-12, "half way at the threshold");
        double worst = 0;
        for (double v = 2.0; v < 4.0; v += 0.001) {
            CHECK(Weight(v + 0.001) <= Weight(v), "never rises with speed (at %.3f)", v);
            worst = std::max(worst, Weight(v) - Weight(v + 0.001));
        }
        CHECK(worst < 0.002, "1 mm/s of speed moves the weight by %.5f: no step anywhere", worst);
    }

    {   // what is added
        const std::vector<uint8_t> slow = Drifting(1.5f);
        const double hold = (-228.0 * -30.0 + -11.5 * -20.0) * kDegToRad + 0.5;
        CHECK(std::fabs(Correction(slow.data()) - (hold - 0.3)) < 1e-9,
              "below the fade the joint ends up with the hold's torque: added %.4f, want %.4f", Correction(slow.data()), hold - 0.3);

        std::vector<uint8_t> steered = slow;
        Put<double>(steered, kStick, 0.15);
        const double toStick = (-228.0 * (-30.0 - kStickGain * 0.15 * 42) + -11.5 * -20.0) * kDegToRad + 0.5;
        CHECK(std::fabs(Correction(steered.data()) - (toStick - 0.3)) < 1e-9, "the hold aims at kStickGain x stick x full lock");
        std::vector<uint8_t> hard = slow;
        Put<double>(hard, kStick, 1.0);
        Put<double>(hard, kBar, 20);
        const double toLock = (-228.0 * (20.0 - 42.0) + -11.5 * -20.0) * kDegToRad + 0.5;
        CHECK(std::fabs(Correction(hard.data()) - (toLock - 0.3)) < 1e-9, "but never past full lock");
        Put<int>(steered, kStickFlipped, 1);
        CHECK(Correction(steered.data()) < Correction(slow.data()), "and at the other side when the game flips the stick");

        std::vector<uint8_t> far = slow;
        Put<double>(far, kBar, -4000);
        CHECK(std::fabs(Correction(far.data()) - (kTorqueLimit - 0.3)) < 1e-9, "never more than the game's own torque limit");

        const std::vector<uint8_t> mid = Drifting(3.0f);
        CHECK(std::fabs(Correction(mid.data()) - 0.5 * (hold - 0.3)) < 1e-9, "half of it at the threshold");
    }

    {   // where the game is left alone
        CHECK(Correction(Drifting(3.5f).data()) == 0 && Correction(Drifting(12).data()) == 0, "nothing added from 3.5 m/s");
        CHECK(Correction(Drifting(0.9f).data()) == 0, "nothing under 1 m/s: the game's own hold runs there");
        std::vector<uint8_t> air = Drifting(1.5f);
        Put<int>(air, kFrontOnGround, 0);
        CHECK(Correction(air.data()) == 0, "nothing with the front wheel off the ground");
        std::vector<uint8_t> direct = Drifting(1.5f);
        Put<int>(direct, kSteerMode, kModeDirect);
        CHECK(Correction(direct.data()) == 0, "nothing in direct steering");
    }

    if (g_failures == 0) std::printf("barhold_test: all checks passed\n");
    else                 std::printf("barhold_test: %d FAILURE(S)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
