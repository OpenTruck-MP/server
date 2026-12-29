// Ghost policy (docs/18 "World", docs/05 "Ghosting"): by default every client ghosts paused players itself (`rvghost auto`).
// A plugin can take that over (ot.ghost.takeOver); then GHOST tells every client which players are ghosts. The client keeps
// a ghost until the footprints are clear either way. Single thread.
#include <stdio.h>
#include <algorithm>

#include "server.h"

std::string g_ghost_plugin;           // "" = clients decide (rvghost auto)
static std::vector<uint16_t> g_ghosts;  // player ids, while a plugin owns the policy
static bool g_ghost_ever;               // a plugin owned it at some point: keep sending GHOST (owned 0 after a release)

void send_ghost(const sockaddr_in &to) {
    uint8_t body[sizeof(otp::ghost_head) + 2 * otp::MAX_GHOSTS];
    otp::ghost_head head = {(uint8_t)!g_ghost_plugin.empty(), (uint8_t)std::min<size_t>(g_ghosts.size(), otp::MAX_GHOSTS)};
    memcpy(body, &head, sizeof head);
    memcpy(body + sizeof head, g_ghosts.data(), 2 * (size_t)head.count);
    send_msg(to, otp::GHOST, 0, body, (int)(sizeof head + 2 * head.count));
}
void send_ghost_maybe(const sockaddr_in &to) {  // on join and every 5 s; never before a plugin took the policy
    if (g_ghost_ever) send_ghost(to);
}
static void broadcast_ghost() {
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
bool ghost_get(uint16_t id) { return std::find(g_ghosts.begin(), g_ghosts.end(), id) != g_ghosts.end(); }
bool ghost_set(const player_slot &player, bool ghost, const char *why) {
    if (g_ghost_plugin.empty()) return false;
    if (ghost_get(player.id) == ghost) return true;
    if (ghost) {
        if (g_ghosts.size() >= otp::MAX_GHOSTS) return false;
        g_ghosts.push_back(player.id);
    } else g_ghosts.erase(std::find(g_ghosts.begin(), g_ghosts.end(), player.id));
    log_line("ghost: player %u '%s' %s (%s)", player.id, player.name.c_str(), ghost ? "is a ghost" : "is solid", why);
    broadcast_ghost();
    return true;
}
void ghost_player_left(const player_slot &player) {  // ids are reused: a newcomer must not inherit the ghost
    auto it = std::find(g_ghosts.begin(), g_ghosts.end(), player.id);
    if (it == g_ghosts.end()) return;
    g_ghosts.erase(it);
    broadcast_ghost();
}
