// Ghost policy (docs/18 "World", docs/05 "Ghosting"): by default every client ghosts paused players itself (`rvghost auto`).
// A plugin can take that over (ot.ghost.takeOver); then GHOST tells every client which players are ghosts. The client keeps
// a ghost until the footprints are clear either way. Who is in a ghost zone, the host's (host_zones.cpp) or a plugin's
// (plugins/api_zones.cpp), is a ghost on top of that. While someone is, and no plugin decides, the list has the paused players too, because clients stop ghosting them
// themselves as soon as they get a list. Single thread.
#include <stdio.h>
#include <algorithm>

#include "server.h"

std::string g_ghost_plugin;           // "" = clients decide (rvghost auto)
static std::vector<uint16_t> g_ghosts;  // player ids, while a plugin owns the policy
static std::vector<uint16_t> g_zone_ghosts;  // in a ghost zone now
static bool g_ghost_ever;               // there was a list at some point: keep sending GHOST (owned 0 once it's over)
struct ghost_list {
    bool owned = false;
    std::vector<uint16_t> ids;
    bool operator==(const ghost_list &other) const { return owned == other.owned && ids == other.ids; }
};
static ghost_list g_sent;  // the last one everyone got
static bool g_repeat;      // sent once more with the next tick, one can get lost

static ghost_list current() {
    ghost_list now;
    now.owned = !g_ghost_plugin.empty() || !g_zone_ghosts.empty();
    if (!now.owned) return now;
    for (auto &player : g_players)
        if (player.used && (ghost_get(player.id) || (g_ghost_plugin.empty() && (player.state_flags & otp::SF_PAUSED)))) now.ids.push_back(player.id);
    if (now.ids.size() > otp::MAX_GHOSTS) now.ids.resize(otp::MAX_GHOSTS);
    return now;
}

void send_ghost(const sockaddr_in &to) {
    uint8_t body[sizeof(otp::ghost_head) + 2 * otp::MAX_GHOSTS];
    ghost_list now = current();
    otp::ghost_head head = {(uint8_t)now.owned, (uint8_t)now.ids.size()};
    memcpy(body, &head, sizeof head);
    memcpy(body + sizeof head, now.ids.data(), 2 * (size_t)head.count);
    send_msg(to, otp::GHOST, 0, body, (int)(sizeof head + 2 * head.count));
}
void send_ghost_maybe(const sockaddr_in &to) {  // on join and every 5 s; never before there was a list
    if (g_ghost_ever) send_ghost(to);
}
static void broadcast_ghost() {
    g_sent = current();
    for (auto &player : g_players)
        if (player.used) send_ghost(player.addr);
}
bool ghost_claim(const std::string &plugin) {
    if (!g_ghost_plugin.empty()) return g_ghost_plugin == plugin;
    g_ghost_plugin = plugin;
    g_ghost_ever = true;
    g_ghosts.clear();
    log_line("ghost: policy taken over by plugin %s (clients stop ghosting paused players on their own)", plugin.c_str());
    broadcast_ghost();
    return true;
}
void ghost_release(const std::string &plugin) {
    if (plugin.empty() || g_ghost_plugin != plugin) return;
    g_ghost_plugin.clear();
    g_ghosts.clear();
    log_line("ghost: plugin %s released the policy; clients ghost paused players again", plugin.c_str());
    broadcast_ghost();
}
static bool has(const std::vector<uint16_t> &ids, uint16_t id) { return std::find(ids.begin(), ids.end(), id) != ids.end(); }
bool ghost_get(uint16_t id) { return has(g_ghosts, id) || has(g_zone_ghosts, id); }
void ghost_zones(const std::vector<uint16_t> &ids) {  // every tick: who is in a ghost zone, or a guest (playtime.cpp)
    for (auto &player : g_players)
        if (player.used && has(ids, player.id) != has(g_zone_ghosts, player.id))
            log_line("ghost: player %u '%s' is %s", player.id, player.name.c_str(), has(ids, player.id) ? "a ghost (ghost zone or guest)" : "out of the ghost zone or no guest any more");
    g_zone_ghosts = ids;
    if (!ids.empty()) g_ghost_ever = true;
    bool changed = !(current() == g_sent);
    if (changed || g_repeat) broadcast_ghost();
    g_repeat = changed;
}
bool ghost_set(const player_slot &player, bool ghost, const char *why) {
    if (g_ghost_plugin.empty()) return false;
    if (has(g_ghosts, player.id) == ghost) return true;
    if (ghost) {
        if (g_ghosts.size() >= otp::MAX_GHOSTS) return false;
        g_ghosts.push_back(player.id);
    } else g_ghosts.erase(std::find(g_ghosts.begin(), g_ghosts.end(), player.id));
    log_line("ghost: player %u '%s' %s (%s)", player.id, player.name.c_str(), ghost ? "is a ghost" : "is solid", why);
    broadcast_ghost();
    return true;
}
void ghost_player_left(const player_slot &player) {  // ids are reused: a newcomer must not inherit the ghost
    if (!ghost_get(player.id)) return;
    for (auto *ids : {&g_ghosts, &g_zone_ghosts}) ids->erase(std::remove(ids->begin(), ids->end(), player.id), ids->end());
    broadcast_ghost();
}
