// Map dots (docs/18 "Map dots"): every client draws other players on the world map and the minimap, blue by default. A plugin
// can give a player another colour or hide them (p:setMapColor / p:setMapHidden); MAP_STYLE tells every client the players
// that aren't default. A style belongs to the plugin that set it last and goes when that plugin unloads. Single thread.
#include <stdio.h>
#include <algorithm>

#include "server.h"

struct map_style {
    uint16_t player;
    bool hidden, has_color;
    uint32_t rgb;           // 0xRRGGBB when has_color
    std::string plugin;     // who set it last
};
static std::vector<map_style> g_styles;  // only non-default players

static void send_styles(const sockaddr_in &to, uint8_t type, size_t first) {
    uint8_t body[1 + sizeof(otp::map_style_entry) * otp::SEND_MAP_STYLES];
    int count = (int)std::min<size_t>(g_styles.size() - first, otp::SEND_MAP_STYLES);
    body[0] = (uint8_t)count;
    for (int i = 0; i < count; i++) {
        const map_style &style = g_styles[first + i];
        otp::map_style_entry entry = {style.player,
                                      (uint8_t)((style.hidden ? otp::MS_HIDDEN : 0) | (style.has_color ? otp::MS_COLOR : 0)),
                                      {(uint8_t)(style.rgb >> 16), (uint8_t)(style.rgb >> 8), (uint8_t)style.rgb}};
        memcpy(body + 1 + i * sizeof entry, &entry, sizeof entry);
    }
    send_msg(to, type, 0, body, 1 + count * (int)sizeof(otp::map_style_entry));
}
void send_map_style(const sockaddr_in &to) {
    send_styles(to, otp::MAP_STYLE, 0);
    if (g_styles.size() >= (size_t)otp::SEND_MAP_STYLES) send_styles(to, otp::MAP_STYLE_MORE, otp::SEND_MAP_STYLES);
}
static bool g_ever;  // a style was set at some point: keep sending (an empty list clears the clients' copies)
void send_map_style_maybe(const sockaddr_in &to) {  // on join and every 5 s
    if (g_ever) send_map_style(to);
}
static bool g_changed;  // a plugin may colour everybody at once, that's one list and not one per player
static void broadcast() { g_ever = g_changed = true; }
void map_style_tick() {  // 100 ms
    if (!g_changed) return;
    g_changed = false;
    for (auto &player : g_players)
        if (player.used) send_map_style(player.addr);
}
static map_style *find(uint16_t id) {
    for (auto &style : g_styles)
        if (style.player == id) return &style;
    return nullptr;
}
static void drop_default(uint16_t id) {
    g_styles.erase(std::remove_if(g_styles.begin(), g_styles.end(),
                                  [id](const map_style &s) { return s.player == id && !s.hidden && !s.has_color; }),
                   g_styles.end());
}

bool map_style_get(uint16_t id, bool *hidden, bool *has_color, uint32_t *rgb) {
    const map_style *style = find(id);
    *hidden = style && style->hidden;
    *has_color = style && style->has_color;
    *rgb = style ? style->rgb : 0;
    return style != nullptr;
}

// has_color false = back to the default blue. False when the list is full.
static bool set(const player_slot &player, const std::string &plugin, const bool *hidden, const bool *has_color, uint32_t rgb) {
    map_style *style = find(player.id);
    if (!style) {
        if ((hidden && !*hidden) || (has_color && !*has_color)) return true;  // already default
        if (g_styles.size() >= 2 * (size_t)otp::SEND_MAP_STYLES) return false;
        g_styles.push_back({player.id, false, false, 0, plugin});
        style = &g_styles.back();
    }
    bool changed = false;
    if (hidden && style->hidden != *hidden) style->hidden = *hidden, changed = true;
    if (has_color && (style->has_color != *has_color || (*has_color && style->rgb != rgb))) {
        style->has_color = *has_color;
        style->rgb = *has_color ? rgb & 0xffffff : 0;
        changed = true;
    }
    style->plugin = plugin;
    if (!changed) return true;
    char colour[16] = "default colour";
    if (style->has_color) snprintf(colour, sizeof colour, "colour #%06x", style->rgb);
    log_line("map: player %u '%s' %s, %s (plugin %s)", player.id, player.name.c_str(), style->hidden ? "hidden" : "shown", colour,
             plugin.c_str());
    drop_default(player.id);
    broadcast();
    return true;
}
bool map_style_set_hidden(const player_slot &player, bool hidden, const std::string &plugin) {
    return set(player, plugin, &hidden, nullptr, 0);
}
bool map_style_set_color(const player_slot &player, bool has_color, uint32_t rgb, const std::string &plugin) {
    return set(player, plugin, nullptr, &has_color, rgb);
}

void map_style_release(const std::string &plugin) {  // plugin unloaded: its players go back to default
    size_t before = g_styles.size();
    g_styles.erase(std::remove_if(g_styles.begin(), g_styles.end(), [&](const map_style &s) { return s.plugin == plugin; }),
                   g_styles.end());
    if (g_styles.size() == before) return;
    log_line("map: plugin %s unloaded; %zu player(s) back to the default dot", plugin.c_str(), before - g_styles.size());
    broadcast();
}
void map_style_player_left(const player_slot &player) {  // ids are reused: a newcomer must not inherit the style
    size_t before = g_styles.size();
    g_styles.erase(std::remove_if(g_styles.begin(), g_styles.end(), [&](const map_style &s) { return s.player == player.id; }),
                   g_styles.end());
    if (g_styles.size() != before) broadcast();
}
