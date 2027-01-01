// AI traffic on the server (docs/09 phase 1, docs/04 "Traffic"): the traffic owner (one player sends the AI cars near
// the others), --traffic auto, and relaying TRAFFIC_* between players. Single thread.
#include <stdio.h>
#include <string.h>

#include "server.h"

// ---- AI traffic (docs/09 phase 1, docs/04 "Traffic") ----
// One owner (the lowest joined player id) simulates traffic; only its TRAFFIC_* messages are relayed. Creates are cached by
// (player, car) (packet as relayed) and replayed to late joiners; an owner change drops the cache and tells everyone.
// --traffic shared (docs/09 phase 3): every player sends its own cars. The owner's go to everyone as before; the others' only to
// clients that announced TC_SHARED (older clients keep one clock and would mix owners). A leaving player's cars are dropped.

uint16_t g_traffic_owner;
std::map<uint64_t, std::vector<uint8_t>> g_traffic_creates;
bool g_traffic_shared;
static uint64_t create_key(uint16_t player, uint32_t car) { return (uint64_t)player << 32 | car; }
static uint16_t key_player(uint64_t key) { return (uint16_t)(key >> 32); }
// Who gets traffic from `from`: everyone for the owner, TC_SHARED clients for anyone else (shared mode only)
static bool gets_traffic_of(const player_slot &to, uint16_t from) { return from == g_traffic_owner || to.traffic_shared; }
uint64_t g_traffic_states_relayed;
uint8_t g_traffic_mode = otp::TM_OFF;  // --traffic: off (alpha default: clients lock their game traffic at 0) | local
uint8_t g_remote_mode = otp::RMODE_RV; // --remote: rv (default) | clone | client (each player's config.ini decides)
uint16_t g_state_hz = otp::STATE_HZ;   // --hz / `hz <n>`: the STATE rate every client is asked to send at
// --traffic auto: each player gets local traffic while no other player is near, and off (held at 0) once one is. The owner
// relay stays off (g_traffic_mode is TM_OFF), so the traffic is never synced, only kept out of sight of other players.
bool g_traffic_auto;
// A plugin that took over the per-player traffic policy (ot.traffic.takeOver, docs/18): the native auto rule stops and
// each player's traffic_mode is whatever the plugin set (TM_OFF until it says otherwise). "" = native.
std::string g_traffic_plugin;
bool per_player_traffic() { return g_traffic_auto || !g_traffic_plugin.empty(); }
constexpr double TRAFFIC_NEAR = 1500, TRAFFIC_FAR = 2000;  // metres on the ground (x/z): off under NEAR, local again over FAR
void send_traffic_owner(const player_slot &player) {
    uint8_t body[7];
    memcpy(body, &g_traffic_owner, 2);
    body[2] = per_player_traffic() ? player.traffic_mode : g_traffic_mode;  // older clients read only the owner
    body[3] = g_remote_mode;                                          // and older ones than that stop at the traffic mode
    memcpy(body + 4, &g_state_hz, 2);                                 // (and before that, at the remote mode)
    body[6] = traffic_shared_on() ? otp::TF_SHARED : 0;
    if (body[6] && g_traffic_handover && g_traffic_handover_pause) body[6] |= otp::TF_HANDOVER_PAUSE;
    send_msg(player.addr, otp::TRAFFIC_OWNER, 0, body, sizeof body);
}
void send_traffic_roster(const player_slot &player) {
    send_traffic_owner(player);
    for (auto &create : g_traffic_creates)
        if (key_player(create.first) != player.id && gets_traffic_of(player, key_player(create.first)))
            send_raw(player.addr, create.second.data(), (int)create.second.size());
}
void on_traffic_caps(player_slot &sender, const uint8_t *body, int body_len) {
    uint8_t caps = body_len >= 1 ? body[0] : 0;
    if (caps == sender.traffic_caps) return;
    sender.traffic_caps = caps;
    sender.traffic_shared = (caps & otp::TC_SHARED) != 0;
    if (g_verbose) log_line("player %u: traffic caps %02x", sender.id, caps);
}
bool traffic_shared_on() { return g_traffic_shared && g_traffic_mode == otp::TM_LOCAL && !per_player_traffic(); }
void traffic_player_left(uint16_t id) {
    size_t dropped = 0;
    for (auto it = g_traffic_creates.begin(); it != g_traffic_creates.end();)
        if (key_player(it->first) == id) it = g_traffic_creates.erase(it), dropped++;
        else ++it;
    traffic_handover_forget(id, nullptr, 0, true);
    if (!dropped || id == g_traffic_owner) return;  // the owner: traffic_pick_owner tells everyone
    log_line("traffic: player %u left; %zu cached cars dropped", id, dropped);
    otp::traffic_remove_head remove_all = {otp::TR_ALL, 0};
    for (auto &player : g_players)
        if (player.used && player.id != id && gets_traffic_of(player, id))
            send_msg(player.addr, otp::TRAFFIC_REMOVE, id, &remove_all, sizeof remove_all);
}
void traffic_auto_tick() {
    if (!g_traffic_auto || !g_traffic_plugin.empty()) return;
    for (auto &player : g_players) {
        if (!player.used) continue;
        double nearest = INFINITY;  // the nearest other player with a position
        for (auto &other : g_players)
            if (other.used && other.id != player.id && other.have_state)
                nearest = fmin(nearest, hypot(other.pos[0] - player.pos[0], other.pos[2] - player.pos[2]));
        uint8_t want;
        if (!player.have_state) want = otp::TM_OFF;  // no position yet: can't tell who is near
        else if (player.traffic_mode == otp::TM_LOCAL) want = nearest < TRAFFIC_NEAR ? otp::TM_OFF : otp::TM_LOCAL;
        else want = nearest > TRAFFIC_FAR ? otp::TM_LOCAL : otp::TM_OFF;
        if (want == player.traffic_mode) continue;
        player.traffic_mode = want;
        if (isfinite(nearest))
            log_line("traffic auto: player %u '%s' -> %s (nearest player %.0f m)", player.id, player.name.c_str(),
                     want == otp::TM_LOCAL ? "local" : "off", nearest);
        else
            log_line("traffic auto: player %u '%s' -> %s (nobody else)", player.id, player.name.c_str(),
                     want == otp::TM_LOCAL ? "local" : "off");
        send_traffic_owner(player);
    }
}
bool traffic_claim(const std::string &plugin) {
    if (!g_traffic_plugin.empty()) return g_traffic_plugin == plugin;
    g_traffic_plugin = plugin;
    log_line("traffic: policy taken over by plugin %s (native %s rule paused)", plugin.c_str(), g_traffic_auto ? "auto" : "fixed");
    return true;
}
void traffic_release(const std::string &plugin) {
    if (g_traffic_plugin != plugin || plugin.empty()) return;
    g_traffic_plugin.clear();
    log_line("traffic: plugin %s released the policy; native %s again", plugin.c_str(), g_traffic_auto ? "auto" : "fixed mode");
    for (auto &player : g_players)
        if (player.used) send_traffic_owner(player);
}
bool traffic_set_player(player_slot &player, uint8_t mode, const char *why) {
    if (g_traffic_plugin.empty()) return false;
    if (player.traffic_mode != mode) {
        player.traffic_mode = mode;
        log_line("traffic: player %u '%s' -> %s (%s)", player.id, player.name.c_str(), mode == otp::TM_LOCAL ? "local" : "off", why);
        send_traffic_owner(player);
    }
    return true;
}
void traffic_pick_owner() {
    uint16_t owner = 0;
    for (auto &player : g_players)  // off: no owner, nothing is relayed
        if (g_traffic_mode != otp::TM_OFF && player.used && (!owner || player.id < owner)) owner = player.id;
    if (owner == g_traffic_owner) return;
    uint16_t old_owner = g_traffic_owner;
    g_traffic_owner = owner;
    size_t dropped = 0;  // shared: only the old owner's cars go (the others keep sending theirs)
    for (auto it = g_traffic_creates.begin(); it != g_traffic_creates.end();)
        if (!g_traffic_shared || key_player(it->first) == old_owner) it = g_traffic_creates.erase(it), dropped++;
        else ++it;
    log_line("traffic owner: %u (was %u); %zu cached cars dropped", owner, old_owner, dropped);
    otp::traffic_remove_head remove_all = {otp::TR_ALL, 0};
    for (auto &player : g_players) {
        if (!player.used) continue;
        if (old_owner && player.id != old_owner)
            send_msg(player.addr, otp::TRAFFIC_REMOVE, old_owner, &remove_all, sizeof remove_all);
        send_traffic_owner(player);
    }
}
void on_traffic(player_slot &sender, uint8_t type, uint8_t *packet, int len) {
    const uint8_t *body = packet + otp::HEADER_SIZE;
    int body_len = len - otp::HEADER_SIZE;
    bool shared = traffic_shared_on();
    if (sender.id != g_traffic_owner && !(shared && sender.id)) {
        if (g_verbose) log_line("player %u: traffic 0x%02x ignored (owner is %u)", sender.id, type, g_traffic_owner);
        return;
    }
    auto relay_traffic = [&]() {  // relay(), limited to the players who take this sender's traffic
        otp::header header;
        memcpy(&header, packet, sizeof header);
        header.player = sender.id;
        memcpy(packet, &header, sizeof header);
        for (auto &other : g_players)
            if (other.used && other.id != sender.id && gets_traffic_of(other, sender.id)) {
                send_raw(other.addr, packet, len);
                sender.packets_relayed++;
            }
    };
    if (type == otp::TRAFFIC_CREATE) {
        otp::traffic_create_body create;
        if (body_len < (int)sizeof create) return;
        memcpy(&create, body, sizeof create);
        if (!create.car || create.count > otp::MAX_TRAFFIC_PATHS) return;
        if (!traffic_create_ok(sender, body, body_len)) return;  // may have kicked `sender`
        if (shared && traffic_handover_given(sender, create.car)) return;
        relay_traffic();
        g_traffic_creates[create_key(sender.id, create.car)].assign(packet, packet + len);
    } else if (type == otp::TRAFFIC_STATE) {
        otp::traffic_state_head head;
        if (body_len < (int)sizeof head) return;
        memcpy(&head, body, sizeof head);
        if (head.count > otp::MAX_TRAFFIC_PER_PACKET || body_len < (int)(sizeof head + head.count * sizeof(otp::traffic_car)))
            return;
        g_traffic_states_relayed += head.count;
        if (shared) traffic_handover_saw(sender, body, body_len);
        relay_traffic();
    } else if (type == otp::TRAFFIC_REMOVE) {
        otp::traffic_remove_head head;
        if (body_len < (int)sizeof head) return;
        memcpy(&head, body, sizeof head);
        if (body_len < (int)(sizeof head + 4 * (size_t)head.count)) return;
        if (head.flags & otp::TR_ALL)
            for (auto it = g_traffic_creates.begin(); it != g_traffic_creates.end();)
                if (key_player(it->first) == sender.id) it = g_traffic_creates.erase(it);
                else ++it;
        if (head.flags & otp::TR_ALL) traffic_handover_forget(sender.id, nullptr, 0, true);
        for (int i = 0; i < head.count; i++) {
            uint32_t car;
            memcpy(&car, body + sizeof head + 4 * i, 4);
            g_traffic_creates.erase(create_key(sender.id, car));
            traffic_handover_forget(sender.id, &car, 1, false);
        }
        relay_traffic();
    } else if (type == otp::TRAFFIC_LANE || type == otp::TRAFFIC_TRAILERS) {  // only to clients that keep every owner's cars
        if (type == otp::TRAFFIC_LANE) {  // shared only (handover)
            otp::traffic_lane_head head;
            if (!shared || body_len < (int)sizeof head) return;
            memcpy(&head, body, sizeof head);
            if (head.count > otp::MAX_TRAFFIC_LANES || body_len < (int)(sizeof head + head.count * sizeof(otp::traffic_lane_car))) return;
        } else if (body_len < (int)sizeof(otp::traffic_trailers_head)) {
            return;  // receivers check the per-car entries
        }
        otp::header header;
        memcpy(&header, packet, sizeof header);
        header.player = sender.id;
        memcpy(packet, &header, sizeof header);
        for (auto &other : g_players)
            if (other.used && other.id != sender.id && other.traffic_shared) send_raw(other.addr, packet, len);
    }
}
