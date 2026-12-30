// Input validation for what the server relays into other players' games (docs/04 "Input validation", docs/06 section 6):
// ACCESSORIES parts and TRAFFIC_CREATE bodies are checked with the shared rules (shared/otvalid.h) before they are
// relayed or cached. A refused one is a strike; STRIKES_TO_KICK different bad sets kick the player. ACCESSORIES are rate
// limited per player and per IP (token buckets; over the limit = dropped quietly, no strike).
#include <math.h>
#include "server.h"
#include "otvalid.h"

constexpr int STRIKES_TO_KICK = 3;
// A client sends both sets every 5 s and again when they change. Usually that's 1..3 parts each, but the longest lists have 26 parts each,
// and clients from before 2026-12-29 send those all at once.
constexpr double PLAYER_BURST = 104, PLAYER_PER_S = 12;
constexpr double IP_BURST = 256, IP_PER_S = 32;  // every player behind one address together (a LAN party shares one)

struct bucket {
    double tokens = -1;  // -1 = new (starts full)
    uint64_t at_ms = 0;
};
static bool take(bucket &b, double burst, double per_s, uint64_t now) {
    if (b.tokens < 0) b.tokens = burst;
    b.tokens = fmin(burst, b.tokens + (now - b.at_ms) * per_s / 1000.0);
    b.at_ms = now;
    if (b.tokens < 1) return false;
    b.tokens -= 1;
    return true;
}
static std::map<uint16_t, bucket> g_player_buckets;  // by player id (reset when the id is reused: see validate_player_left)
static std::map<uint32_t, bucket> g_ip_buckets;      // by IPv4 address
static std::map<uint16_t, std::vector<uint32_t>> g_strikes;  // per player: keys of the bad sets seen (one strike per set)
static uint64_t g_rate_dropped, g_last_rate_log_ms;

// Every other message, per player and kind. Well above what the client sends; over it = dropped, no strike.
struct rate_limit {
    double burst, per_s;
};
enum rate_kind : uint8_t { RK_STATE, RK_TRAFFIC, RK_PROPS, RK_PLUGINS, RK_OTHER, RK_COUNT };
static const rate_limit RATE_LIMITS[RK_COUNT] = {
    {180, 90},   // STATE: --hz is 60 at most
    {600, 200},  // traffic: up to 128 cars in 10 Hz batches, creates again every 5 s
    {60, 20},    // props and layouts
    {300, 100},  // plugin bundles and messages, rays
    {60, 20},    // keepalive, chat (has its own limit too), key proofs, clock, caps
};
static std::map<uint32_t, bucket> g_kind_buckets;      // player id << 8 | rate_kind
static std::map<uint32_t, bucket> g_stranger_buckets;  // by IPv4 address
static uint64_t g_kind_dropped, g_last_kind_log_ms;
constexpr size_t MAX_STRANGERS = 4096;
constexpr double STRANGER_BURST = 40, STRANGER_PER_S = 10;

static rate_kind kind_of(uint8_t type) {
    switch (type) {
    case otp::STATE: return RK_STATE;
    case otp::TRAFFIC_CREATE:
    case otp::TRAFFIC_STATE:
    case otp::TRAFFIC_REMOVE:
    case otp::TRAFFIC_LANE:
    case otp::TRAFFIC_TRAILERS:
    case otp::TRAFFIC_HANDOVER: return RK_TRAFFIC;
    case otp::PROP_SET:
    case otp::PROP_REMOVE:
    case otp::PROP_LAYOUT: return RK_PROPS;
    case otp::PLUGIN_GET:
    case otp::PLUGIN_MSG:
    case otp::PLUGIN_ACK:
    case otp::RAYCAST_HIT:
    case otp::RAY_ASK: return RK_PLUGINS;
    default: return RK_OTHER;
    }
}
bool packet_allowed(const player_slot &sender, uint8_t type) {
    if (type == otp::ACCESSORIES) return true;  // on_accessories has its own
    rate_kind kind = kind_of(type);
    uint64_t now = now_ms();
    if (take(g_kind_buckets[(uint32_t)sender.id << 8 | kind], RATE_LIMITS[kind].burst, RATE_LIMITS[kind].per_s, now)) return true;
    g_kind_dropped++;
    if (now - g_last_kind_log_ms > 10000) {
        g_last_kind_log_ms = now;
        log_line("player %u '%s' (%s): message 0x%02x over the rate limit; dropping (%llu so far)", sender.id, sender.name.c_str(),
                 addr_str(sender.addr), type, (unsigned long long)g_kind_dropped);
    }
    return false;
}
bool stranger_allowed(const sockaddr_in &from) {
    uint64_t now = now_ms();
    if (g_stranger_buckets.size() >= MAX_STRANGERS)  // spoofed addresses: forget the ones that are full again
        for (auto it = g_stranger_buckets.begin(); it != g_stranger_buckets.end();)
            it = now - it->second.at_ms > STRANGER_BURST / STRANGER_PER_S * 1000 ? g_stranger_buckets.erase(it) : std::next(it);
    if (g_stranger_buckets.size() >= MAX_STRANGERS && !g_stranger_buckets.count(from.sin_addr.s_addr)) return false;
    return take(g_stranger_buckets[from.sin_addr.s_addr], STRANGER_BURST, STRANGER_PER_S, now);
}

void validate_player_left(uint16_t id) {
    for (int kind = 0; kind < RK_COUNT; kind++) g_kind_buckets.erase((uint32_t)id << 8 | kind);
    g_player_buckets.erase(id);
    g_strikes.erase(id);
}

static const char *kind_name(int kind) { return kind == 0 ? "truck" : kind == 1 ? "trailer" : kind == 2 ? "second trailer" : "third trailer"; }
// A refused packet: log it, count a strike once per `key` (a set's hash, a create's content), kick at STRIKES_TO_KICK.
// Returns true when the player was kicked (the slot is gone).
static bool strike(player_slot &player, uint32_t key, const char *what, const char *why) {
    auto &keys = g_strikes[player.id];
    bool fresh = true;
    for (uint32_t k : keys) fresh &= k != key;
    if (!fresh) return false;  // the same bad set again (it is resent every 5 s): refused, not counted twice
    keys.push_back(key);
    log_line("player %u '%s' (%s): %s refused (%s), strike %zu of %d", player.id, player.name.c_str(), addr_str(player.addr), what,
             why, keys.size(), STRIKES_TO_KICK);
    if ((int)keys.size() < STRIKES_TO_KICK) return false;
    mod_log("kick", player.name, player.key_id.empty() ? ip_str(player.addr) : player.key_id, "invalid vehicle data");
    kick_player(player, otp::RM_KICKED, "invalid vehicle data");
    return true;
}

void on_accessories(player_slot &sender, uint8_t *packet, int len) {
    const uint8_t *body = packet + otp::HEADER_SIZE;
    int body_len = len - otp::HEADER_SIZE;
    uint64_t now = now_ms();
    if (!take(g_player_buckets[sender.id], PLAYER_BURST, PLAYER_PER_S, now) ||
        !take(g_ip_buckets[sender.addr.sin_addr.s_addr], IP_BURST, IP_PER_S, now)) {
        g_rate_dropped++;
        if (now - g_last_rate_log_ms > 10000) {
            g_last_rate_log_ms = now;
            log_line("player %u '%s': ACCESSORIES over the rate limit; dropping (%llu so far)", sender.id, sender.name.c_str(),
                     (unsigned long long)g_rate_dropped);
        }
        return;
    }
    int bad_entry;
    const char *why = otv::acc_part(body, body_len, &bad_entry);
    otp::acc_head head = {};
    if (body_len >= (int)sizeof head) memcpy(&head, body, sizeof head);
    if (why) {
        char what[96];
        snprintf(what, sizeof what, "%s accessories %08x part %u/%u%s", kind_name(head.kind), head.hash, head.part,
                 head.parts, bad_entry >= 0 ? " entry" : "");
        if (bad_entry >= 0) snprintf(what + strlen(what), sizeof what - strlen(what), " %d", bad_entry);
        // a set that never completes shows the default truck everywhere; drop what we cached of it so joiners don't get half
        if (head.kind < otp::ACC_KINDS && sender.accessories[head.kind].hash == head.hash) sender.accessories[head.kind] = accessory_cache{};
        strike(sender, otp::fnv1a(&head.kind, 1, head.hash), what, why);
        return;
    }
    accessory_cache &cache = sender.accessories[head.kind];
    if (cache.hash != head.hash || cache.parts.size() != head.parts) {
        if (cache.hash != head.hash)
            log_line("player %u: %s accessories hash %08x (%u parts)", sender.id, kind_name(head.kind), head.hash,
                     head.parts);
        cache.hash = head.hash;
        cache.parts.assign(head.parts, {});
    }
    relay(sender, packet, len);  // rewrites header.player, so the cached copy is ready to replay
    cache.parts[head.part].assign(packet, packet + len);
    if (head.kind <= 1) vehicle_info_update(sender, head.kind);
}

bool traffic_create_ok(player_slot &sender, const uint8_t *body, int body_len) {
    const char *why = otv::traffic_create(body, body_len);
    if (!why) return true;
    strike(sender, otp::fnv1a(body, body_len), "TRAFFIC_CREATE", why);
    return false;
}
