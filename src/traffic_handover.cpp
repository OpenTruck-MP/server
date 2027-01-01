// AI traffic handover (docs/09 "Handover", docs/04 "Traffic"): under --traffic shared a car moves to the player next to it when
// its owner drives away, instead of popping when the owner's game despawns it. Once a second: a car of A goes to B when A is
// over 500 m from it, B within 300 m and at least 100 m closer than A, and both sent TC_HANDOVER. The server offers it to B
// (lock 10 s per car); B turns its drawn copy into one of its own AI cars on the same lane and answers done with its new id,
// which the server relays to the TC_SHARED clients (header.player = B): A destroys its copy, the others rename the car.
// Packets get lost: an offer without an answer goes out again (who took the car already says done again), and an owner who still
// reports a car that went to somebody else hears about it again. Until then their car isn't offered or passed on as a new one.
// --handover-pause: a paused game's cars stand still, so they go at once to whoever is playing within 300 m, the nearest first,
// shared out between several. A paused player never gets one. A car that nobody can take is given up: its owner stops sending it.
// Single thread.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>

#include "server.h"

bool g_traffic_handover = true;  // --handover on|off
constexpr double GIVE_AWAY = 500, TAKE_WITHIN = 300, CLOSER_BY = 100;  // metres on the ground (x/z)
constexpr uint64_t LOCK_MS = 10000, FRESH_MS = 2000, TICK_MS = 1000;
constexpr uint64_t SETTLE_MS = 2000;  // no offer for a car seen for less than this (the taker's pool car isn't up yet)
constexpr int OFFERS_PER_TICK = 8;
constexpr uint64_t OFFER_AGAIN_MS = 2000, GIVEN_MS = 60000;
constexpr int OFFER_TRIES = 4;
bool g_traffic_handover_pause = false;  // --handover-pause on|off
constexpr uint64_t PAUSE_SETTLE_MS = 500, PAUSE_RETRY_MS = 300;  // like SETTLE_MS; after a refusal
constexpr int PAUSE_OFFERS = 8, PAUSE_REFUSALS = 10;  // per tick (10 a second); then it's given up
constexpr double CAR_COSTS = 5, REFUSED_COSTS = 1000;  // metres: each car a player already drives, and having refused this one

struct seen_car {             // a sender's car as of its last TRAFFIC_STATE
    double x = 0, z = 0;
    uint64_t at_ms = 0;
    uint64_t first_ms = 0;       // first TRAFFIC_STATE with it
    uint64_t lock_until_ms = 0;  // no new offer before this
    uint16_t offered_to = 0;     // the player of the open offer (0 = none)
    int tries = 0;
    int refusals = 0;            // while its owner is paused
    uint16_t refused_by = 0;     // the last one of those
};
struct given_car {
    otp::traffic_handover_body done;
    uint16_t to;
    uint64_t at_ms, told_ms;     // last sign of the old owner's one, last time we told them
    bool repeated = false;       // everyone else got it a second time
};
static std::map<uint64_t, given_car> g_given;  // the same key, the old owner's
static std::map<uint64_t, seen_car> g_seen;  // key: player << 32 | car
static uint64_t g_offers, g_done, g_refused;
static uint64_t car_key(uint16_t player, uint32_t car) { return (uint64_t)player << 32 | car; }

static bool can_hand_over(const player_slot &player) {
    return player.used && player.have_state && (player.traffic_caps & otp::TC_SHARED) && (player.traffic_caps & otp::TC_HANDOVER);
}

// True: that car belongs to somebody else now, and its old owner missed it.
bool traffic_handover_given(const player_slot &player, uint32_t car) {
    auto found = g_given.find(car_key(player.id, car));
    if (found == g_given.end()) return false;
    given_car &given = found->second;
    uint64_t now = now_ms();
    given.at_ms = now;
    if (now - given.told_ms >= TICK_MS) {
        given.told_ms = now;
        send_msg(player.addr, otp::TRAFFIC_HANDOVER, given.to, &given.done, sizeof given.done);
    }
    return true;
}

void traffic_handover_saw(const player_slot &player, const uint8_t *body, int body_len) {
    otp::traffic_state_head head;
    if (!g_traffic_handover || body_len < (int)sizeof head) return;
    memcpy(&head, body, sizeof head);
    uint64_t now = now_ms();
    for (int i = 0; i < head.count && (int)(sizeof head + (i + 1) * sizeof(otp::traffic_car)) <= body_len; i++) {
        otp::traffic_car car;
        memcpy(&car, body + sizeof head + i * sizeof car, sizeof car);
        if (traffic_handover_given(player, car.car)) continue;
        seen_car &seen = g_seen[car_key(player.id, car.car)];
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
        for (auto it = g_given.begin(); it != g_given.end();)
            if ((uint16_t)(it->first >> 32) == player || it->second.to == player) it = g_given.erase(it);
            else ++it;
        return;
    }
    for (int i = 0; i < count; i++) g_seen.erase(car_key(player, cars[i]));
}

static bool is_paused(const player_slot &player) { return (player.state_flags & otp::SF_PAUSED) != 0; }
static bool gives_paused(const player_slot &player) {  // its cars are pause_tick's
    return g_traffic_handover_pause && is_paused(player) && (player.traffic_caps & otp::TC_HANDOVER_PAUSE);
}
static void offer_to(const player_slot &to, uint16_t from, uint32_t car, seen_car &seen, uint64_t now) {
    otp::traffic_handover_body offer = {otp::TH_OFFER, from, car, 0};
    send_msg(to.addr, otp::TRAFFIC_HANDOVER, 0, &offer, sizeof offer);
    seen.lock_until_ms = now + LOCK_MS;
    seen.offered_to = to.id;
    seen.tries = 1;
    g_offers++;
}
static void refused_paused(seen_car &seen, uint16_t by, uint64_t now) {
    seen.offered_to = 0;
    seen.refused_by = by;
    seen.lock_until_ms = now + PAUSE_RETRY_MS;
    if (++seen.refusals == PAUSE_REFUSALS) seen.lock_until_ms = now;
}
static void pause_tick(uint64_t now) {
    std::map<uint16_t, int> drives;  // cars per player, with the ones on offer to them
    for (auto &[key, seen] : g_seen) {
        if (now - seen.at_ms <= FRESH_MS) drives[(uint16_t)(key >> 32)]++;
        if (seen.offered_to) drives[seen.offered_to]++;
    }
    struct offer {
        double dist;
        player_slot *to;
        uint16_t from;
        uint32_t car;
        seen_car *seen;
    };
    std::vector<offer> offers;
    for (auto &[key, seen] : g_seen) {
        uint16_t from_id = (uint16_t)(key >> 32);
        uint32_t car = (uint32_t)key;
        player_slot *from = find_player(from_id);
        if (!from || !can_hand_over(*from)) continue;
        if (!gives_paused(*from)) {
            seen.refusals = 0;
            seen.refused_by = 0;
            continue;
        }
        if (now - seen.at_ms > FRESH_MS || now - seen.first_ms < PAUSE_SETTLE_MS) continue;
        if (seen.offered_to && !find_player(seen.offered_to)) seen.offered_to = 0, seen.lock_until_ms = now;  // left
        if (now < seen.lock_until_ms) continue;
        if (seen.offered_to) {  // never answered
            refused_paused(seen, seen.offered_to, now);
            continue;
        }
        if (seen.refusals >= PAUSE_REFUSALS) {  // (again while it still comes, in case this gets lost)
            if (seen.refusals++ == PAUSE_REFUSALS) log_line("traffic handover: nobody can take car %u of paused player %u; given up", car, from_id);
            otp::traffic_handover_body give_up = {otp::TH_REFUSED, from_id, car, 0};
            send_msg(from->addr, otp::TRAFFIC_HANDOVER, 0, &give_up, sizeof give_up);
            seen.lock_until_ms = now + TICK_MS;
            continue;
        }
        player_slot *best = nullptr;
        double best_cost = 1e18, best_dist = 0;
        for (auto &other : g_players) {
            if (other.id == from_id || !can_hand_over(other) || is_paused(other) || now - other.last_state_ms > FRESH_MS) continue;
            double dist = hypot(other.pos[0] - seen.x, other.pos[2] - seen.z);
            double cost = dist + CAR_COSTS * drives[other.id] + (other.id == seen.refused_by ? REFUSED_COSTS : 0);
            if (dist < TAKE_WITHIN && cost < best_cost) best = &other, best_cost = cost, best_dist = dist;
        }
        if (!best) continue;  // everyone else is away or paused too: it stays where it is
        drives[best->id]++;
        offers.push_back({best_dist, best, from_id, car, &seen});
    }
    std::sort(offers.begin(), offers.end(), [](const offer &a, const offer &b) { return a.dist < b.dist; });
    if (offers.size() > PAUSE_OFFERS) offers.resize(PAUSE_OFFERS);
    for (const offer &o : offers) {
        offer_to(*o.to, o.from, o.car, *o.seen, now);
        log_line("traffic handover: player %u is paused, offering car %u to player %u (%.0f m)", o.from, o.car, o.to->id, o.dist);
    }
}

static void tell_done(const given_car &given) {  // the old owner destroys its copy, the other receivers rename theirs
    for (auto &other : g_players)
        if (other.used && other.id != given.to && (other.traffic_caps & otp::TC_SHARED))
            send_msg(other.addr, otp::TRAFFIC_HANDOVER, given.to, &given.done, sizeof given.done);
}
void traffic_handover_tick(bool shared) {
    static uint64_t next_ms;
    uint64_t now = now_ms();
    if (shared && g_traffic_handover && g_traffic_handover_pause) pause_tick(now);
    if (now < next_ms) return;
    next_ms = now + TICK_MS;
    if (!shared || !g_traffic_handover) {
        g_seen.clear();
        g_given.clear();
        return;
    }
    for (auto it = g_given.begin(); it != g_given.end();) {
        given_car &given = it->second;
        if (!given.repeated) {
            given.repeated = true;
            tell_done(given);
        }
        it = now - given.at_ms > GIVEN_MS ? g_given.erase(it) : std::next(it);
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
        if (seen.offered_to && seen.tries < OFFER_TRIES && now + LOCK_MS - seen.lock_until_ms >= seen.tries * OFFER_AGAIN_MS) {
            if (player_slot *to = find_player(seen.offered_to)) {
                seen.tries++;
                otp::traffic_handover_body offer = {otp::TH_OFFER, from_id, car, 0};
                send_msg(to->addr, otp::TRAFFIC_HANDOVER, 0, &offer, sizeof offer);
            }
        }
        if (offers >= OFFERS_PER_TICK || now - seen.at_ms > FRESH_MS || now < seen.lock_until_ms || now - seen.first_ms < SETTLE_MS)
            continue;
        player_slot *from = find_player(from_id);
        if (!from || !can_hand_over(*from) || gives_paused(*from)) continue;
        double from_dist = hypot(from->pos[0] - seen.x, from->pos[2] - seen.z);
        if (from_dist <= GIVE_AWAY) continue;
        player_slot *best = nullptr;
        double best_dist = TAKE_WITHIN;
        for (auto &other : g_players) {
            if (other.id == from_id || !can_hand_over(other) || (g_traffic_handover_pause && is_paused(other))) continue;
            double dist = hypot(other.pos[0] - seen.x, other.pos[2] - seen.z);
            if (dist < best_dist && dist <= from_dist - CLOSER_BY) best = &other, best_dist = dist;
        }
        if (!best) continue;
        offer_to(*best, from_id, car, seen, now);
        offers++;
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
        if (player_slot *from = find_player(msg.from); from && gives_paused(*from)) refused_paused(it->second, sender.id, now_ms());
        log_line("traffic handover: player %u refused car %u of player %u", sender.id, msg.car, msg.from);
        return;
    }
    if (!msg.new_car) return;
    g_done++;
    g_seen.erase(it);
    g_traffic_creates.erase(car_key(msg.from, msg.car));  // the old owner's create; the new one arrives from the sender
    log_line("traffic handover: car %u of player %u is player %u's car %u now", msg.car, msg.from, sender.id, msg.new_car);
    given_car &given = g_given[car_key(msg.from, msg.car)];
    given = {msg, sender.id, now_ms(), now_ms()};
    tell_done(given);
}

void traffic_handover_stats() {
    if (g_offers) log_line("traffic handover: %llu offered, %llu done, %llu refused; %zu cars watched", (unsigned long long)g_offers,
                           (unsigned long long)g_done, (unsigned long long)g_refused, g_seen.size());
}
