// Sends the host's zones to the players, for the maps in their game (ZONES, docs/04 "Host zones"). The list is cut into pages once
// per change. Someone new, or everyone after a change, gets all of them, a few per tick. After that one page now and then repairs
// what got lost. Single thread.
#include <string.h>

#include "server.h"

constexpr size_t PAGES_PER_TICK = 4;
constexpr uint64_t REPEAT_MS = 5000, REPEAT_MANY_MS = 1000;  // many = more than one page

struct zone_receiver {
    uint32_t version = 0;
    sockaddr_in addr = {};
    size_t sent = 0;       // pages, goes on counting for the repeats
    uint64_t next_ms = 0;
};
static std::vector<std::string> g_pages;  // none = there never was a zone
static uint32_t g_version;
static std::map<uint32_t, zone_receiver> g_receivers;  // by session nonce

template <class T> static void put(std::string &out, const T &value) { out.append((const char *)&value, sizeof value); }

void zone_list_changed() {
    std::vector<host_zone_info> zones = host_zones();
    if (zones.empty() && g_pages.empty()) return;
    std::vector<std::string> pages(1);
    std::vector<uint8_t> counts(1);
    for (auto &z : zones) {
        std::string one;
        put(one, otp::zone_entry{(uint8_t)(z.ghost ? otp::ZF_GHOST : 0), (uint8_t)z.name.size(), (uint8_t)z.corners.size(), (uint8_t)z.limit_kmh, (float)z.x, (float)z.z, (float)z.r});
        one += z.name;
        for (const map_spot &c : z.corners) put(one, (float)c.x), put(one, (float)c.z);
        one.insert(one.begin(), (char)(uint8_t)one.size());
        if (sizeof(otp::zones_head) + pages.back().size() + one.size() > (size_t)otp::MAX_BODY) pages.emplace_back(), counts.push_back(0);
        pages.back() += one;
        counts.back()++;
    }
    uint32_t version = 2166136261u;  // FNV-1a, so the same list keeps its version after a restart
    for (auto &page : pages)
        for (char c : page) version = (version ^ (uint8_t)c) * 16777619u;
    if (!g_pages.empty() && version == g_version) return;
    g_version = version;
    g_pages.clear();
    for (size_t i = 0; i < pages.size(); i++) {
        std::string body;
        put(body, otp::zones_head{version, (uint8_t)i, (uint8_t)pages.size(), counts[i]});
        g_pages.push_back(body + pages[i]);
    }
}

void zone_list_tick() {
    if (g_pages.empty()) return;
    uint64_t now = now_ms();
    std::map<uint32_t, zone_receiver> receivers;  // built again, so who left drops out
    for (auto &player : g_players) {
        if (!player.used) continue;
        zone_receiver &to = receivers[player.nonce];
        auto was = g_receivers.find(player.nonce);
        if (was != g_receivers.end()) to = was->second;
        bool same = was != g_receivers.end() && to.version == g_version && to.addr.sin_port == player.addr.sin_port && to.addr.sin_addr.s_addr == player.addr.sin_addr.s_addr;
        if (!same) to = {g_version, player.addr};  // new, a changed list, or their mod started again
        for (size_t i = 0; i < PAGES_PER_TICK; i++) {
            if (to.sent >= g_pages.size() && now < to.next_ms) break;
            const std::string &page = g_pages[to.sent++ % g_pages.size()];
            send_msg(player.addr, otp::ZONES, 0, page.data(), (int)page.size());
            to.next_ms = now + (g_pages.size() > 1 ? REPEAT_MANY_MS : REPEAT_MS);
        }
    }
    g_receivers.swap(receivers);
}
