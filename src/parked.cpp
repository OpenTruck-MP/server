// Parked trucks (docs/04 "Parked trucks"): a truck that doesn't change is passed on every PARKED_MS instead of every time, the
// moment anything about it changes at the full rate again. Clients send as before, plugins and the admin page still get it all.
// Single thread.
#include <math.h>
#include <string.h>

#include "server.h"

bool g_slow_parked = true;
// More than 2 s on purpose: clients measure the time between a player's states to decide how far behind to show them, and
// leave gaps of 2 s and up out of it (net.cpp on_state). They drop a player after 15 s without a state.
constexpr uint32_t PARKED_MS = 2200;
// Full rate this long after the last change. When a parked truck drives off, the gap until then does count, so it's drawn
// 0.1 to 0.2 s further behind for a while (docs/04 has the numbers). Long enough that a red light doesn't do that.
constexpr uint64_t SETTLE_MS = 10000;
constexpr uint64_t NEWCOMER_MS = 5000;  // who just joined gets everything, or they'd wait to see parked trucks

static bool turned(const float *a, const float *b) {  // more than about 0.25 degrees
    return fabsf(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]) < 0.9999976f;
}
static bool moved(const double *a, const double *b) {  // more than 2 cm
    double x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + y * y + z * z > 0.02 * 0.02;
}
// Compared with the last one passed on, not the one before: slow creeping adds up and gets through. The engine turning a
// little faster or slower doesn't count, and nobody draws the pedals.
static bool changed(const passed_state &a, const passed_state &b) {
    const otp::state_body &s = b.state;
    if (fabsf(s.speed) > 0.1f || s.vel[0] * s.vel[0] + s.vel[1] * s.vel[1] + s.vel[2] * s.vel[2] > 0.1f * 0.1f) return true;
    if (a.state.flags != s.flags || a.state.acc_hash != s.acc_hash || moved(a.state.pos, s.pos) || turned(a.state.q, s.q)) return true;
    if (fabsf(a.state.steer - s.steer) > 0.02f || fabsf(a.state.rpm - s.rpm) > 100) return true;
    if (memcmp(&a.extras, &b.extras, sizeof a.extras)) return true;
    return (s.flags & otp::SF_TRAILER) && (moved(a.trailer.pos, b.trailer.pos) || turned(a.trailer.q, b.trailer.q));
}

// The caller checked the packet (state_finite, and that a flagged trailer pose fits).
void relay_state(player_slot &sender, uint8_t *packet, int len) {
    const uint8_t *body = packet + otp::HEADER_SIZE;
    int body_len = len - otp::HEADER_SIZE, at = sizeof(otp::state_body);
    passed_state now_is = {};
    memcpy(&now_is.state, body, sizeof now_is.state);
    if (now_is.state.flags & otp::SF_TRAILER) {
        memcpy(&now_is.trailer, body + at, sizeof now_is.trailer);
        at += sizeof now_is.trailer;
    }
    if ((now_is.state.flags & otp::SF_EXTRAS) && body_len >= at + (int)sizeof now_is.extras) memcpy(&now_is.extras, body + at, sizeof now_is.extras);

    uint64_t now = now_ms();
    if (!g_slow_parked || !sender.have_passed || changed(sender.passed, now_is)) sender.changed_ms = now;
    sender.parked = now - sender.changed_ms >= SETTLE_MS;
    if (!sender.parked || now_is.state.time_ms - sender.passed.state.time_ms >= PARKED_MS) {
        sender.passed = now_is;
        sender.have_passed = true;
        relay(sender, packet, len);
    } else {
        relay(sender, packet, len, now - NEWCOMER_MS);
    }
}
