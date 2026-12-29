// AI traffic handover (docs/09 "Handover", docs/04 "Traffic"): under --traffic shared a car moves to the player next to it when
// its owner drives away, instead of popping when the owner's game despawns it. Once a second: a car of A goes to B when A is
// over 500 m from it, B within 300 m and at least 100 m closer than A, and both sent TC_HANDOVER. The server offers it to B
// (lock 10 s per car); B turns its drawn copy into one of its own AI cars on the same lane and answers done with its new id,
// which the server relays to the TC_SHARED clients (header.player = B): A destroys its copy, the others rename the car.
// Single thread.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "server.h"

bool g_traffic_handover = true;  // --handover on|off
constexpr double GIVE_AWAY = 500, TAKE_WITHIN = 300, CLOSER_BY = 100;  // metres on the ground (x/z)
constexpr uint64_t LOCK_MS = 10000, FRESH_MS = 2000, TICK_MS = 1000;
constexpr uint64_t SETTLE_MS = 2000;  // no offer for a car seen for less than this (the taker's pool car isn't up yet)
constexpr int OFFERS_PER_TICK = 8;

struct seen_car {             // a sender's car as of its last TRAFFIC_STATE
    double x = 0, z = 0;
    uint64_t at_ms = 0;
    uint64_t first_ms = 0;       // first TRAFFIC_STATE with it
    uint64_t lock_until_ms = 0;  // no new offer before this
    uint16_t offered_to = 0;     // the player of the open offer (0 = none)
};
static std::map<uint64_t, seen_car> g_seen;  // key: player << 32 | car
static uint64_t g_offers, g_done, g_refused;
static uint64_t car_key(uint16_t player, uint32_t car) { return (uint64_t)player << 32 | car; }

static bool can_hand_over(const player_slot &player) {
    return player.used && player.have_state && (player.traffic_caps & otp::TC_SHARED) && (player.traffic_caps & otp::TC_HANDOVER);
}

void traffic_handover_saw(uint16_t player, const uint8_t *body, int body_len) {
    otp::traffic_state_head head;
    if (!g_traffic_handover || body_len < (int)sizeof head) return;
    memcpy(&head, body, sizeof head);
    uint64_t now = now_ms();
    for (int i = 0; i < head.count && (int)(sizeof head + (i + 1) * sizeof(otp::traffic_car)) <= body_len; i++) {
        otp::traffic_car car;
        memcpy(&car, body + sizeof head + i * sizeof car, sizeof car);
        seen_car &seen = g_seen[car_key(player, car.car)];
        seen.x = car.pos[0] / 100.0;
        seen.z = car.pos[2] / 100.0;
        if (!seen.first_ms) seen.first_ms = now;
        seen.at_ms = now;
    }
}

void traffic_handover_forget(uint16_t player, const uint32_t *cars, int count, bool all) {
    if (all) {
        for (auto it = g_seen.begin(); it != g_seen.end();)
            if ((uint16_t)(it->first >> 32) == player) it = g_seen.erase(it);
            else ++it;
        return;
    }
    for (int i = 0; i < count; i++) g_seen.erase(car_key(player, cars[i]));
}

void traffic_handover_tick(bool shared) {
    static uint64_t next_ms;
    uint64_t now = now_ms();
    if (now < next_ms) return;
    next_ms = now + TICK_MS;
    if (!shared || !g_traffic_handover) {
        g_seen.clear();
        return;
    }
    int offers = 0;
    for (auto it = g_seen.begin(); it != g_seen.end();) {
        seen_car &seen = it->second;
        if (now - seen.at_ms > FRESH_MS && now >= seen.lock_until_ms) {  // the car went quiet: removed, or its owner left
            it = g_seen.erase(it);
            continue;
        }
        uint16_t from_id = (uint16_t)(it->first >> 32);
        uint32_t car = (uint32_t)it->first;
        ++it;
        if (offers >= OFFERS_PER_TICK || now - seen.at_ms > FRESH_MS || now < seen.lock_until_ms || now - seen.first_ms < SETTLE_MS)
            continue;
        player_slot *from = find_player(from_id);
        if (!from || !can_hand_over(*from)) continue;
        double from_dist = hypot(from->pos[0] - seen.x, from->pos[2] - seen.z);
        if (from_dist <= GIVE_AWAY) continue;
        player_slot *best = nullptr;
        double best_dist = TAKE_WITHIN;
        for (auto &other : g_players) {
            if (other.id == from_id || !can_hand_over(other)) continue;
            double dist = hypot(other.pos[0] - seen.x, other.pos[2] - seen.z);
            if (dist < best_dist && dist <= from_dist - CLOSER_BY) best = &other, best_dist = dist;
        }
        if (!best) continue;
        otp::traffic_handover_body offer = {otp::TH_OFFER, from_id, car, 0};
        send_msg(best->addr, otp::TRAFFIC_HANDOVER, 0, &offer, sizeof offer);
        seen.lock_until_ms = now + LOCK_MS;
        seen.offered_to = best->id;
        offers++;
        g_offers++;
        log_line("traffic handover: offering car %u of player %u (%.0f m away) to player %u (%.0f m)", car, from_id, from_dist, best->id,
                 best_dist);
    }
}

void on_traffic_handover(player_slot &sender, const uint8_t *body, int body_len) {
    otp::traffic_handover_body msg;
    if (body_len < (int)sizeof msg) return;
    memcpy(&msg, body, sizeof msg);
    auto it = g_seen.find(car_key(msg.from, msg.car));
    if (it == g_seen.end() || it->second.offered_to != sender.id || (msg.op != otp::TH_DONE && msg.op != otp::TH_REFUSED)) {
        if (g_verbose) log_line("player %u: traffic handover op %u for car %u of %u without an offer; ignored", sender.id, msg.op, msg.car, msg.from);
        return;
    }
    it->second.offered_to = 0;
    if (msg.op == otp::TH_REFUSED) {  // stays with its owner; the lock keeps it from being offered again at once
        g_refused++;
        log_line("traffic handover: player %u refused car %u of player %u", sender.id, msg.car, msg.from);
        return;
    }
    if (!msg.new_car) return;
    g_done++;
    g_seen.erase(it);
    g_traffic_creates.erase(car_key(msg.from, msg.car));  // the old owner's create; the new one arrives from the sender
    log_line("traffic handover: car %u of player %u is player %u's car %u now", msg.car, msg.from, sender.id, msg.new_car);
    for (auto &other : g_players)  // the old owner destroys its copy, the other receivers rename theirs
        if (other.used && other.id != sender.id && (other.traffic_caps & otp::TC_SHARED))
            send_msg(other.addr, otp::TRAFFIC_HANDOVER, sender.id, &msg, sizeof msg);
}

void traffic_handover_stats() {
    if (g_offers) log_line("traffic handover: %llu offered, %llu done, %llu refused; %zu cars watched", (unsigned long long)g_offers,
                           (unsigned long long)g_done, (unsigned long long)g_refused, g_seen.size());
}
