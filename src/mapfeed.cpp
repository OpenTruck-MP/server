// The public map (docs/04 "Public map"): tells opentruck.xyz every few seconds which players are on and where, for its /map
// page. On by default, --public-map off stops it, minimal sends the server and how many are on, but no players. Only players whose client said yes (MAP_SHARE) are named, the rest are
// a number. Never sent: players' addresses, keys, chat. The server's own address only with --map-address. The requests run on web.cpp's threads, the rest on the server thread.
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>

#include "server.h"
#include "web.h"
#include "admin/json.h"

static const char *const DEFAULT_URL = "https://opentruck.xyz/api/map";
static const char *const OWNER = " map";  // its place in web.cpp's queue; no plugin id has a space
constexpr uint64_t BUSY_MS = 5000, IDLE_MS = 30000, MAX_WAIT_MS = 300000;

static bool g_wanted = true, g_minimal = false, g_asked = false;  // asked: --public-map was given
static std::string g_url = DEFAULT_URL, g_token, g_site, g_address;
static bool g_own_site = false, g_running = false, g_failing = false, g_had_players = false;
static uint64_t g_next_ms = 0, g_wait_ms = 0;

bool mapfeed_set(const char *value) {
    g_asked = true;
    g_wanted = strcmp(value, "off") != 0;
    g_minimal = !strncmp(value, "minimal", 7) && (!value[7] || value[7] == ' ');  // "minimal <address>" for another site
    if (g_minimal) value += value[7] ? 8 : 7;
    if (!g_wanted || !strcmp(value, "on") || (g_minimal && !*value)) return true;
    web_url url;
    std::string err;
    if (!web_url_parse(value, &url, &err)) return false;
    g_url = value;
    g_own_site = true;
    return true;
}

// Only what the owner typed. We never guess it: it can be somebody's home address.
bool mapfeed_set_address(const std::string &value) {
    g_address.clear();
    if (value == "off") return true;
    size_t colon = value.find(':');
    std::string host = value.substr(0, colon);
    if (host.empty() || host.size() > 100 || !isalnum((unsigned char)host.front()) || !isalnum((unsigned char)host.back())) return false;
    for (char c : host)
        if ((unsigned char)c > 127 || (!isalnum((unsigned char)c) && c != '.' && c != '-')) return false;
    if (colon != std::string::npos) {
        std::string port = value.substr(colon + 1);
        if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos) return false;
        if (atoi(port.c_str()) < 1 || atoi(port.c_str()) > 65535) return false;
    }
    g_address = value;
    return true;
}

const std::string &mapfeed_address() { return g_address; }

// The site knows this server by a random token, so nobody else can send in its name. Kept, or every restart would be a new server.
static bool token_load_or_make() {
    std::string path = g_layout_dir + OT_SLASH "_map_token.txt";
    char text[80] = "";
    if (FILE *in = fopen(path.c_str(), "r")) {
        if (!fgets(text, sizeof text, in)) text[0] = 0;
        fclose(in);
        text[strcspn(text, "\r\n")] = 0;
    }
    if (strlen(text) == 32 && strspn(text, "0123456789abcdef") == 32) {
        g_token = text;
        return true;
    }
    snprintf(text, sizeof text, "%08x%08x%08x%08x", plat_random_u32(), plat_random_u32(), plat_random_u32(), plat_random_u32());
    g_token = text;
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    FILE *out = fopen(path.c_str(), "w");
    if (!out) return false;
    bool ok = fprintf(out, "%s\n", text) > 0;
    return fclose(out) == 0 && ok;
}

void mapfeed_start(const char *bind_ip) {
    if (!g_wanted) {
        log_line("public map: off");
        return;
    }
    if (!g_asked && !strncmp(bind_ip, "127.", 4)) return;  // only this PC can join: a test server
    if (!web_available()) {
        log_line("public map: off, this server was built without libcurl");
        return;
    }
    web_url url;
    std::string err;
    if (!web_url_parse(g_url, &url, &err)) return;
    g_site = url.host + ":" + std::to_string(url.port);
    if (!token_load_or_make()) log_line("public map: can't save _map_token.txt, the map will see a new server after a restart");
    g_running = true;
    if (!g_address.empty()) log_line("public map: everyone can see the address %s there", g_address.c_str());
    log_line("public map: %s shows this server and %s", g_own_site ? url.host.c_str() : "opentruck.xyz/map",
             g_minimal ? "how many players are on, but no names or positions" : "the players who didn't turn it off (--public-map minimal or off)");
    if (password_on() || g_allowlist_on)
        log_line("public map: this server has %s and is shown too", password_on() ? "a password" : "an allowlist");
}

void on_map_share(player_slot &sender, const uint8_t *body, int body_len) { sender.on_map = body_len >= 1 && body[0] == 1; }

static bool shown(const player_slot &player) {
    bool hidden, has_color;
    uint32_t rgb;
    map_style_get(player.id, &hidden, &has_color, &rgb);  // a plugin that hides someone from the game's map means this one too
    return player.used && player.on_map && player.have_state && !hidden;
}
static std::string body_json() {
    int online = 0;
    std::string players;
    for (auto &player : g_players) {
        online += player.used;
        if (g_minimal || !shown(player)) continue;
        const float *q = player.q;  // forward = q applied to (0, 0, -1); north is -z
        double east = -2.0 * (q[1] * q[3] + q[0] * q[2]), north = 1 - 2.0 * (q[1] * q[1] + q[2] * q[2]);
        double heading = atan2(east, north) * 180 / 3.14159265358979;
        players += (players.empty() ? "" : ",") + std::string("{\"id\":") + json_int(player.id) + ",\"name\":" + json_str(player.name) +
                   ",\"x\":" + json_int(llround(player.pos[0])) + ",\"z\":" + json_int(llround(player.pos[2])) +
                   ",\"heading\":" + json_int(llround(heading < 0 ? heading + 360 : heading)) +
                   ",\"speed\":" + json_num(fabs(player.speed)) + ",\"trailer\":" + json_bool(player.trailer) + "}";
    }
    std::string zones;  // only the ones the host put on it
    if (!g_minimal)
        for (auto &z : host_zones())
            if (z.map)
                zones += (zones.empty() ? "" : ",") + std::string("{\"name\":") + json_str(z.name) + ",\"x\":" + json_int(llround(z.x)) + ",\"z\":" +
                         json_int(llround(z.z)) + ",\"r\":" + json_int(llround(z.r)) + ",\"ghost\":" + json_bool(z.ghost) +
                         (z.corners.empty() ? "" : ",\"corners\":" + zone_corners_json(z)) + "}";
    return "{\"name\":" + json_str(chat_clean(g_server_name)) + ",\"game\":" + json_str(games::get(g_game).key) +
           ",\"online\":" + json_int(online) + ",\"max\":" + json_int((long long)g_players.size()) +
           ",\"locked\":" + json_bool(password_on() || g_allowlist_on) + ",\"password\":" + json_bool(password_on()) + ",\"allowlist\":" + json_bool(g_allowlist_on) +
           ",\"mode\":" + json_str(info_mode()) + ",\"traffic\":" + json_bool(g_traffic_mode != otp::TM_OFF || per_player_traffic()) +
           ",\"plugins\":" + json_bool(client_plugins_on()) + (g_address.empty() ? "" : ",\"address\":" + json_str(g_address)) + ",\"players\":[" + players + "],\"zones\":[" + zones + "]}";
}
static void post(std::string body) {
    web_request request;
    request.owner = OWNER;
    request.method = "POST";
    request.url = g_url;
    request.body = std::move(body);
    request.headers = {{"Content-Type", "application/json"}, {"X-OT-Token", g_token}};
    (g_own_site ? request.own_sites : request.sites) = {g_site};
    web_start(std::move(request), [](const web_reply &reply) {
        bool ok = reply.err.empty() && reply.status >= 200 && reply.status < 300;
        if (ok) {
            if (g_failing) log_line("public map: works again");
            g_failing = false;
            g_wait_ms = 0;
            return;
        }
        if (!g_failing)
            log_line("public map: %s, trying again on its own", reply.err.empty() ? ("the site said " + std::to_string(reply.status)).c_str() : reply.err.c_str());
        g_failing = true;
        g_wait_ms = std::min(std::max(g_wait_ms * 2, IDLE_MS), MAX_WAIT_MS);
        g_next_ms = now_ms() + g_wait_ms;
    });
}
void mapfeed_tick() {
    if (!g_running) return;
    web_poll();
    uint64_t now = now_ms();
    bool any = std::any_of(g_players.begin(), g_players.end(), [](const player_slot &player) { return player.used; });
    if (any != g_had_players && !g_failing) g_next_ms = std::min(g_next_ms, now + 1000);  // the first one came or the last one left
    g_had_players = any;
    if (now < g_next_ms || web_waiting(OWNER)) return;
    g_next_ms = now + (any ? BUSY_MS : IDLE_MS);
    post(body_json());
}
void mapfeed_stop() {
    if (g_running && !g_failing) post("{\"stop\":true}");
    g_running = false;
}
