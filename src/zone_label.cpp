// Tells each player the label of the zone they're in, the host's or a plugin's (ZONE_LABEL, docs/04 "Host zones"): on a change twice
// in a row, then every 5 s in case one got lost. Nothing for who was never in a zone with a label. Single thread.
#include <string.h>

#include "server.h"

constexpr uint64_t REPEAT_MS = 5000;

struct label_receiver {
    std::string body;
    sockaddr_in addr = {};
    bool again = false;
    uint64_t next_ms = 0;
};
static std::map<uint32_t, label_receiver> g_receivers;  // by session nonce

void zone_label_offer(zone_labels *labels, uint32_t nonce, const zone_label &label) {
    auto [it, added] = labels->try_emplace(nonce, label);
    if (!added && label.r < it->second.r) it->second = label;
}

void zone_label_tick() {
    zone_labels labels;
    host_zone_labels(&labels);
    plugins_zone_labels(&labels);
    if (labels.empty() && g_receivers.empty()) return;
    uint64_t now = now_ms();
    std::map<uint32_t, label_receiver> receivers;  // built again, so who left drops out
    for (auto &player : g_players) {
        if (!player.used) continue;
        auto in = labels.find(player.nonce);
        auto was = g_receivers.find(player.nonce);
        if (in == labels.end() && was == g_receivers.end()) continue;
        zone_label label = in == labels.end() ? zone_label() : in->second;
        otp::zone_label_head head = {label.flags, label.limit_kmh, (uint8_t)label.text.size()};
        std::string body((const char *)&head, sizeof head);
        body += label.text;
        label_receiver &to = receivers[player.nonce];
        if (was != g_receivers.end()) to = was->second;
        bool changed = to.body != body || to.addr.sin_port != player.addr.sin_port || to.addr.sin_addr.s_addr != player.addr.sin_addr.s_addr;
        if (changed || to.again || now >= to.next_ms) {
            send_msg(player.addr, otp::ZONE_LABEL, 0, body.data(), (int)body.size());
            to.next_ms = now + REPEAT_MS;
            to.again = changed;
        }
        to.body = body;
        to.addr = player.addr;
    }
    g_receivers.swap(receivers);
}
