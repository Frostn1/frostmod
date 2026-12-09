// ridercheck.h - FrostServer: is a rider's position sample one a bike could have ridden to?
//
// A rider's game sends its bike's world position in every CLIENT_DATA (0x28), and a stock
// dedicated server stores it unread. This is the check native mxbserver runs on the same
// sample (crates/mxbserver/src/rider_check.rs), with the same limits and the same wording, so
// both servers answer a sample the same way:
//   - a position that is not a number;
//   - a step longer than 65 m/s (the wire's top speed) allows, or rising or falling faster
//     than 25 m/s;
//   - a sender clock running ahead of the server's: a sample's lead (sender tick minus arrival
//     tick) may pass the rider's first one by 26 ticks of jitter and no more, so a sender
//     cannot buy distance with a fast clock. A late sample has a smaller lead, so a burst
//     held up by a stall or a Wi-Fi batch is not a fault.
// Departures from rider_check.rs as it stands in mxbserver #495, from review:
//   - the lead rule above replaces a credit that was cut to 26 ticks after every sample (a
//     1.2 s stall then faulted every rider);
//   - the next step starts from somewhere new only after 3 s of pits samples (an empty entity
//     list), not after one, and not after a sample naming an entity without state;
//   - a sample not newer than the last kept is never kept and must sit where the bike was, so
//     a frozen or see-sawing clock moves nothing; a clock 30 s behind is a restart and a fault.
//
// WHAT IT DOES NOT COVER. The position checked is the one in the message's header. What other
// riders draw comes from the per-entity state blob after it, which is not decoded here, so
// `kick` is not full protection against a teleporting bike.
// A reset to the track or a grid placement is one fault. `rider_check: kick` removes a rider
// only after 10 faults inside 10 s, which a moved or sped-up bike reaches in a third of a
// second. There is no track-bounds check, here or in mxbserver.
//
// WHERE (beta21g). The server's in-session dispatcher is `int hub(client*, reader*)` at
// 0x29F460; its case for type 0x28 is at 0x2A054D and reads tick, client id and six floats
// (position, heading) into client+0xBA8.. before the entity list. The detour reads the same
// bytes from the reader before the game does. The reader is {buf +0, length +0xC, position
// +0x10} (read_i32 at 0x2836F0). The kick is the game's own eject at 0x299170 with reason 4,
// the call an admin's kick makes (0x2A0989): EJECT to the rider, then the departure funnel.
//
// No Win32 here, so tests/ridercheck_test.cpp runs anywhere.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace ridercheck {

constexpr uintptr_t kRvaHub       = 0x29F460;   // int hub(client*, reader*)
constexpr uintptr_t kRvaCase      = 0x2A054D;   // the hub's case for CLIENT_DATA
constexpr uintptr_t kRvaCaseIndex = 0x2A0EE4;   // u8 per type from 8: which case
constexpr uintptr_t kRvaCaseTable = 0x2A0E88;   // image-relative i32 per case
constexpr uintptr_t kRvaReadI32   = 0x2836F0;   // int read_i32(reader*)
constexpr uintptr_t kRvaEject     = 0x299170;   // int eject(client id, reason, detail)
constexpr int32_t   kClientData   = 0x28;
constexpr int       kEjectKicked  = 4;
constexpr size_t    kReaderLenAt = 0xC, kReaderPosAt = 0x10;

// 0x29F460: prologue, cookie, r12 = client, rsi = reader.
constexpr size_t  kHubLen = 0x31;
constexpr uint8_t kHub[kHubLen] = {
    0x40, 0x56, 0x41, 0x54, 0xb8, 0x68, 0x16, 0x00, 0x00, 0xe8, 0x72, 0x04, 0x08, 0x00, 0x48, 0x2b,
    0xe0, 0x48, 0x8b, 0x05, 0x28, 0x34, 0x0f, 0x00, 0x48, 0x33, 0xc4, 0x48, 0x89, 0x84, 0x24, 0x30,
    0x16, 0x00, 0x00, 0x4c, 0x8b, 0xe1, 0x48, 0x89, 0x4c, 0x24, 0x60, 0x48, 0x8b, 0xca, 0x48, 0x8b,
    0xf2,
};
// 0x2A054D: read_i32 (tick, kept), read_i32 -> [client+0xBA8], then the first float.
constexpr size_t  kCaseLen = 0x26;
constexpr uint8_t kCase[kCaseLen] = {
    0x48, 0x8b, 0xce, 0xe8, 0x9b, 0x31, 0xfe, 0xff, 0x48, 0x8b, 0xce, 0x8b, 0xd8, 0x89, 0x44, 0x24,
    0x58, 0xe8, 0x8d, 0x31, 0xfe, 0xff, 0x48, 0x8b, 0xce, 0x41, 0x89, 0x84, 0x24, 0xa8, 0x0b, 0x00,
    0x00, 0xe8, 0xad, 0x31, 0xfe, 0xff,
};
// 0x2836F0: position from +0x10, length at +0xC, buffer at +0.
constexpr size_t  kReadI32Len = 0x27;
constexpr uint8_t kReadI32[kReadI32Len] = {
    0x48, 0x63, 0x41, 0x10, 0x48, 0x8b, 0xd1, 0x44, 0x8d, 0x40, 0x04, 0x44, 0x3b, 0x41, 0x0c, 0x7e,
    0x08, 0x44, 0x89, 0x41, 0x10, 0x83, 0xc8, 0xff, 0xc3, 0x48, 0x8b, 0xc8, 0x48, 0x8b, 0x02, 0x8b,
    0x04, 0x01, 0x44, 0x89, 0x42, 0x10, 0xc3,
};
// 0x299170: prologue, cookie, edi = reason, edx = id, esi = detail, the client lookup.
constexpr size_t  kEjectLen = 0x30;
constexpr uint8_t kEject[kEjectLen] = {
    0x48, 0x89, 0x74, 0x24, 0x20, 0x57, 0x48, 0x81, 0xec, 0xd0, 0x05, 0x00, 0x00, 0x48, 0x8b, 0x05,
    0x1c, 0x97, 0x0f, 0x00, 0x48, 0x33, 0xc4, 0x48, 0x89, 0x84, 0x24, 0xc0, 0x05, 0x00, 0x00, 0x8b,
    0xfa, 0x8b, 0xd1, 0x48, 0x8d, 0x4c, 0x24, 0x38, 0x41, 0x8b, 0xf0, 0xe8, 0x80, 0xf6, 0xff, 0xff,
};

// ---- the sample -------------------------------------------------------------------------

enum class Entities {
    None,      // the list is empty: a rider in the pits
    NoState,   // entities named, none with state
    State,     // on track
};

struct Sample {
    int32_t  tick;          // the sender's network tick, 30 ms each
    float    position[3];   // x, height, z in world metres
    Entities entities;
};

/// Read a CLIENT_DATA message: i32 type, tick, client id, f32 position[3], heading[3], then
/// (i32 entity id, i32 aux, and a state blob when aux != 0) until an id of -1. False for any
/// other message or one cut short before the entity list.
inline bool Parse(const uint8_t* p, size_t n, Sample* out) {
    constexpr size_t kEntitiesAt = 36;
    if (n < kEntitiesAt || memcmp(p, &kClientData, 4) != 0) return false;
    memcpy(&out->tick, p + 4, 4);
    memcpy(out->position, p + 12, 12);
    // A list cut short reads as ended, as the game's reader gives -1 past the end.
    out->entities = Entities::None;
    for (size_t at = kEntitiesAt; at + 8 <= n; at += 8) {
        int32_t id = 0, aux = 0;
        memcpy(&id, p + at, 4);
        memcpy(&aux, p + at + 4, 4);
        if (id == -1) break;
        out->entities = Entities::NoState;
        if (aux != 0) { out->entities = Entities::State; break; }
    }
    return true;
}

// ---- the rule (mxbserver rider_check.rs) -------------------------------------------------

constexpr double kMaxSpeed       = 65.0;   // m/s, the fastest the wire can describe
constexpr double kTeleportSlackM = 0.3;    // per step, for a landing's settle
constexpr double kMaxVerticalMps = 25.0;
constexpr double kTickS          = 0.030;
constexpr int32_t kClockSlackTicks = 26;   // 780 ms of jitter
constexpr int32_t kRestartTicks = 1000;    // 30 s behind: no packet is that late
constexpr int32_t kPitsTicks    = 100;     // 3 s in the pits before the track is left
constexpr uint32_t kKickFaults    = 10;
constexpr uint64_t kFaultWindowMs = 10000;

inline bool Finite(const float position[3]) {
    return std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]);
}

/// Why the move from `from` to `to` (x, height, z) in `seconds` is not riding; empty if it is.
inline std::string StepFault(const double from[3], const double to[3], double seconds) {
    const double dx = to[0] - from[0], rise = to[1] - from[1], dz = to[2] - from[2];
    const double step = std::sqrt(dx * dx + rise * rise + dz * dz);
    const double maxStep = kMaxSpeed * seconds + kTeleportSlackM;
    const double maxRise = kMaxVerticalMps * seconds + kTeleportSlackM;
    char why[96] = "";
    if (step > maxStep)
        snprintf(why, sizeof(why), "moved %.2f m in %.3f s (at most %.2f)", step, seconds, maxStep);
    else if (std::fabs(rise) > maxRise)
        snprintf(why, sizeof(why), "moved %+.2f m up in %.3f s (at most %.2f)", rise, seconds, maxRise);
    return why;
}

enum class Mode { Off, LogOnly, Kick };

inline bool ParseMode(const std::string& name, Mode* out) {
    if (name == "off") *out = Mode::Off;
    else if (name == "log-only") *out = Mode::LogOnly;
    else if (name == "kick") *out = Mode::Kick;
    else return false;
    return true;
}

inline const char* ModeName(Mode m) {
    return m == Mode::Off ? "off" : m == Mode::Kick ? "kick" : "log-only";
}

/// One rider's samples, checked each against the last one kept.
struct Watch {
    bool     seen = false;
    int32_t  lastSender = 0, lastArrival = 0;
    double   lastPosition[3] = {0, 0, 0};
    int32_t  lead = 0;     // sender tick minus arrival tick that the rider's clock is held to
    bool     inPits = false;
    int32_t  pitsSince = 0;   // arrival tick of the first pits sample of this stay
    uint32_t faults = 0;
    bool     windowOpen = false;
    uint64_t windowStartMs = 0;

    /// Check one sample; the fault, or empty.
    std::string Take(const Sample& s, int32_t arrivalTick) {
        if (!Finite(s.position)) return "position is not finite";
        if (s.entities == Entities::State) return Observe(s.tick, arrivalTick, s.position);
        if (s.entities == Entities::None && seen) {
            // One pits sample is not a way to move: the next step starts from nothing only
            // after the rider has stayed there.
            if (!inPits) {
                inPits = true;
                pitsSince = arrivalTick;
            } else if (Sub(arrivalTick, pitsSince) >= kPitsTicks) {
                seen = false;
            }
        }
        return "";
    }

    /// Check one on-track sample with a finite position.
    ///
    /// A sample not newer than the last kept (a duplicate, or overtaken in flight) is never
    /// kept, so it moves neither the rider nor its clock; its position must still be one the
    /// bike had that many ticks before. A tick `kRestartTicks` behind is a restarted clock:
    /// one fault, and the clock is held anew.
    std::string Observe(int32_t senderTick, int32_t arrivalTick, const float position[3]) {
        inPits = false;
        const double now[3] = {position[0], position[1], position[2]};
        const int32_t nowLead = Sub(senderTick, arrivalTick);
        if (!seen) {
            Keep(senderTick, arrivalTick, now);
            lead = nowLead;
            return "";
        }
        const int32_t advanced = Sub(senderTick, lastSender);
        const double from[3] = {lastPosition[0], lastPosition[1], lastPosition[2]};
        if (advanced <= 0 && advanced > -kRestartTicks) return StepFault(from, now, -advanced * kTickS);
        const int32_t arrived = Sub(arrivalTick, lastArrival);
        Keep(senderTick, arrivalTick, now);
        if (advanced < 0) {
            lead = nowLead;
            const std::string moved = StepFault(from, now, (arrived > 0 ? arrived : 0) * kTickS);
            return moved.empty() ? "its clock restarted" : moved;
        }
        const int32_t ahead = Sub(nowLead, lead) - kClockSlackTicks;
        if (ahead > 0) {
            lead += ahead;   // charged once
            char why[64];
            snprintf(why, sizeof(why), "its clock ran %d ticks ahead of the server's", ahead);
            return why;
        }
        return StepFault(from, now, advanced * kTickS);
    }

    /// Count one fault at `nowMs`; whether that makes enough of them to remove the rider.
    bool Fault(uint64_t nowMs) {
        if (!windowOpen || nowMs - windowStartMs > kFaultWindowMs) {
            windowOpen = true;
            windowStartMs = nowMs;
            faults = 0;
        }
        return ++faults >= kKickFaults;
    }

private:
    static int32_t Sub(int32_t a, int32_t b) { return (int32_t)((uint32_t)a - (uint32_t)b); }
    void Keep(int32_t senderTick, int32_t arrivalTick, const double position[3]) {
        seen = true;
        lastSender = senderTick;
        lastArrival = arrivalTick;
        memcpy(lastPosition, position, sizeof(lastPosition));
    }
};

}  // namespace ridercheck
