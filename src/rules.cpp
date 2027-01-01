// Rules: game settings the server decides for everyone (docs/04 "Rules"). Each one starts with its option (--fatigue off), `rule` in
// the console changes it until the next restart, and a plugin can set one on top (ot.rules), until it unloads. A rule nobody set
// is the player's own setting. RULES carries all that are set. Single thread.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "admin/json.h"
#include "server.h"

struct rule {
    otp::rule_id id;
    const char *name, *takes;
    int host = RULE_PLAYER;
    std::string plugin;  // "" = no plugin has set it
    int plugin_value = RULE_PLAYER;

    int value() const { return plugin.empty() ? host : plugin_value; }
};
static rule g_rules[] = {
    {otp::RULE_FATIGUE, "fatigue", "on|off|player"},
    {otp::RULE_FINES, "fines", "on|off|player"},
    {otp::RULE_FUEL, "fuel", "on|off|player"},
    {otp::RULE_SPEED_LIMIT, "speed-limit", "20..200 km/h, or like 65mph, off or player"},
    {otp::RULE_TRAFFIC_DENSITY, "traffic-density", "0..10 or player"},
    {otp::RULE_GAME_JOBS, "game-jobs", "on|off|player"},
};
static bool g_rules_ever;     // there was one at some point: keep sending RULES, also an empty list
static bool g_rules_changed;  // send it with the next tick, and once more with the one after
static bool g_rules_repeat;
static std::map<uint32_t, int> g_zone_limits;    // RULE_ZONE_LIMIT, by session nonce
static std::map<uint32_t, int> g_limit_repeats;  // these get it once more

static rule *find(const std::string &name) {
    for (auto &r : g_rules)
        if (name == r.name) return &r;
    return nullptr;
}
bool rule_value_ok(otp::rule_id id, int value) {
    if (value == RULE_PLAYER) return true;
    if (id == otp::RULE_SPEED_LIMIT) return value == 0 || (value >= 20 && value <= 200);
    return value >= 0 && value <= (id == otp::RULE_TRAFFIC_DENSITY ? 10 : 1);
}
static bool parse(const rule &r, const std::string &text, int *out) {
    if (text == "player") return *out = RULE_PLAYER, true;
    bool number_rule = r.id == otp::RULE_SPEED_LIMIT || r.id == otp::RULE_TRAFFIC_DENSITY;
    if (text == "off" && r.id != otp::RULE_TRAFFIC_DENSITY) return *out = 0, true;
    if (!number_rule) return *out = 1, text == "on";
    char *end = nullptr;
    double value = strtod(text.c_str(), &end);
    if (end == text.c_str() || !(value >= 0 && value <= 1000)) return false;
    while (*end == ' ') end++;
    if (*end) {
        if (r.id != otp::RULE_SPEED_LIMIT) return false;
        if (!strcmp(end, "mph")) value *= 1.609344;
        else if (strcmp(end, "km/h") && strcmp(end, "kmh")) return false;
    } else if (r.id == otp::RULE_TRAFFIC_DENSITY && value != floor(value)) return false;
    *out = (int)lround(value);
    return rule_value_ok(r.id, *out) && (*out || r.id == otp::RULE_TRAFFIC_DENSITY);  // no limiter is "off", not 0
}
bool speed_limit_parse(const std::string &text, int *kmh) {
    return text != "player" && parse({otp::RULE_SPEED_LIMIT}, text, kmh);
}
std::string speed_limit_text(int kmh) {
    char text[48];
    snprintf(text, sizeof text, "%d km/h (%.0f mph)", kmh, kmh / 1.609344);
    return text;
}
static std::string describe(const rule &r, int value) {
    if (value == RULE_PLAYER) return "player";
    if (r.id == otp::RULE_TRAFFIC_DENSITY) return std::to_string(value);
    if (!value) return "off";
    return r.id == otp::RULE_SPEED_LIMIT ? speed_limit_text(value) : "on";
}
static void changed(int before, const rule &r) {
    if (r.value() == before) return;
    g_rules_ever = g_rules_changed = true;
}

bool rule_option(const char *name, const std::string &text) {
    rule *r = find(name);
    int value;
    if (!r || !parse(*r, text, &value)) return false;
    r->host = value;
    g_rules_ever = g_rules_ever || value != RULE_PLAYER;
    return true;
}
const char *rule_takes(const char *name) { return find(name)->takes; }

int rule_get(otp::rule_id id) {
    for (auto &r : g_rules)
        if (r.id == id) return r.value();
    return RULE_PLAYER;
}
bool rule_plugin_set(const std::string &plugin, otp::rule_id id, int value) {
    for (auto &r : g_rules) {
        if (r.id != id) continue;
        if (!r.plugin.empty() && r.plugin != plugin) return false;
        int before = r.value();
        r.plugin = value == RULE_PLAYER ? "" : plugin;
        r.plugin_value = value;
        if (r.value() != before) log_line("rules: %s is %s now (plugin %s)", r.name, describe(r, r.value()).c_str(), plugin.c_str());
        changed(before, r);
        return true;
    }
    return false;
}
void rules_release(const std::string &plugin) {
    for (auto &r : g_rules)
        if (r.plugin == plugin) rule_plugin_set(plugin, r.id, RULE_PLAYER);
}

// rules | rule <name> <value>
bool rules_cmd(const char *line) {
    if (strncmp(line, "rule", 4)) return false;
    if (!strcmp(line, "rules") || !strcmp(line, "rule")) {
        for (auto &r : g_rules)
            log_line("rules: %s: %s%s", r.name, describe(r, r.value()).c_str(), r.plugin.empty() ? "" : (" (plugin " + r.plugin + ", without it " + describe(r, r.host) + ")").c_str());
        return true;
    }
    if (line[4] != ' ') return false;
    std::string args = line + 5;
    size_t space = args.find(' ');
    rule *r = find(args.substr(0, space));
    if (!r) {
        log_line("usage: rule fatigue|fines|fuel|game-jobs on|off|player, rule speed-limit <km/h>|off|player, rule traffic-density <0..10>|player");
        return true;
    }
    int value = RULE_PLAYER, before = r->value();
    if (space == std::string::npos || !parse(*r, args.substr(space + 1), &value)) {
        log_line("rules: %s takes %s", r->name, r->takes);
        return true;
    }
    r->host = value;
    log_line("rules: %s is %s until the server restarts%s", r->name, describe(*r, value).c_str(), r->plugin.empty() ? "" : (", but plugin " + r->plugin + " decides it now").c_str());
    changed(before, *r);
    return true;
}
std::string rules_json() {  // for the admin page: name -> what it is, as text
    std::string json = "{";
    for (auto &r : g_rules)
        json += (json.size() > 1 ? "," : "") + json_str(r.name) + ":{\"value\":" + json_str(describe(r, r.value())) + ",\"plugin\":" + json_str(r.plugin) + "}";
    return json + "}";
}

void send_rules_maybe(const sockaddr_in &to) {  // on join, on change and every 5 s, never before there was one
    if (!g_rules_ever) return;
    uint8_t body[1 + (sizeof g_rules / sizeof *g_rules + 1) * sizeof(otp::rule_entry)];
    uint8_t count = 0;
    auto add = [&](otp::rule_id id, int value) {
        otp::rule_entry entry = {(uint8_t)id, (uint16_t)value};
        memcpy(body + 1 + count++ * sizeof entry, &entry, sizeof entry);
    };
    for (auto &r : g_rules)
        if (r.value() != RULE_PLAYER) add(r.id, r.value());
    if (!g_zone_limits.empty())
        for (auto &player : g_players) {
            if (!player.used || player.addr.sin_port != to.sin_port || player.addr.sin_addr.s_addr != to.sin_addr.s_addr) continue;
            if (auto it = g_zone_limits.find(player.nonce); it != g_zone_limits.end()) add(otp::RULE_ZONE_LIMIT, it->second);
            break;
        }
    body[0] = count;
    send_msg(to, otp::RULES, 0, body, (int)(1 + count * sizeof(otp::rule_entry)));
}
void rules_zone_limits(std::map<uint32_t, int> limits) {
    if (limits == g_zone_limits) return;
    g_rules_ever = true;
    std::map<uint32_t, int> before;
    before.swap(g_zone_limits);
    g_zone_limits = std::move(limits);
    auto of = [](const std::map<uint32_t, int> &list, uint32_t nonce) {
        auto it = list.find(nonce);
        return it == list.end() ? 0 : it->second;
    };
    for (auto &player : g_players)
        if (player.used && of(before, player.nonce) != of(g_zone_limits, player.nonce)) g_limit_repeats[player.nonce] = 2;
}
void rules_tick() {
    for (auto &player : g_players) {
        if (!player.used) continue;
        auto again = g_limit_repeats.find(player.nonce);
        if (g_rules_changed || g_rules_repeat || again != g_limit_repeats.end()) send_rules_maybe(player.addr);
        if (again != g_limit_repeats.end() && !--again->second) g_limit_repeats.erase(again);
    }
    g_rules_repeat = g_rules_changed;
    g_rules_changed = false;
}
