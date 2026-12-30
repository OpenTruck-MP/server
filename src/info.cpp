// INFO: what the server list shows before anyone joins (docs/04 "Server list"). Answered for everyone who asks, 10 a second per address.
#include <string.h>

#include <algorithm>
#include <map>

#include "server.h"

static std::string g_description;
static uint8_t g_mode = otp::SM_NONE;

static std::string fit(std::string text, size_t max) {  // whole UTF-8 characters
    if (text.size() <= max) return text;
    while (max && ((unsigned char)text[max] & 0xC0) == 0x80) max--;
    return text.substr(0, max);
}
bool info_set_description(const char *text) {
    std::string utf8 = plat_utf8_path(text);
    for (char c : utf8)
        if ((unsigned char)c < ' ' || c == 127) return false;
    if (utf8.size() > (size_t)otp::MAX_DESCRIPTION) return false;
    g_description = utf8;
    return true;
}
static const char *const MODES[] = {"none", "freeroam", "convoy", "company", "roleplay"};  // otp::server_mode
const char *info_mode() { return MODES[g_mode]; }
bool info_set_mode(const char *name) {
    for (uint8_t i = 0; i < 5; i++)
        if (!strcmp(name, MODES[i])) {
            g_mode = i;
            return true;
        }
    return false;
}
// Anybody can ask in somebody else's name, and the answer is bigger than a short request. So those get the description only now and then
// (a server list asks every few seconds), a request as big as our answer always gets it.
static bool may_be_long(const sockaddr_in &from, int request_len, size_t answer_len) {
    static std::map<uint32_t, std::pair<uint64_t, int>> s_short;  // address -> since, how many
    constexpr uint64_t PER_MS = 10000;
    constexpr int MAX_SHORT = 10;
    if ((size_t)request_len >= answer_len) return true;
    uint64_t now = now_ms();
    if (s_short.size() >= 4096)
        for (auto it = s_short.begin(); it != s_short.end();) it = now - it->second.first > PER_MS ? s_short.erase(it) : std::next(it);
    if (s_short.size() >= 4096 && !s_short.count(from.sin_addr.s_addr)) return false;
    auto &[since, count] = s_short[from.sin_addr.s_addr];
    if (now - since > PER_MS) since = now, count = 0;
    return ++count <= MAX_SHORT;
}
void on_info_req(const sockaddr_in &from, const uint8_t *body, int body_len) {
    if (body_len < (int)sizeof(otp::info_req_body)) return;
    otp::info_req_body request;
    memcpy(&request, body, sizeof request);
    int online = 0;
    for (auto &player : g_players) online += player.used;
    std::string name = fit(g_server_name, otp::MAX_SERVER_NAME);
    otp::info_body info = {request.token, otp::VERSION, (uint8_t)online, (uint8_t)g_players.size(), (uint8_t)name.size()};
    uint8_t flags = (uint8_t)((password_on() ? otp::IF_PASSWORD : 0) | (g_allowlist_on ? otp::IF_ALLOWLIST : 0) |
                              (g_traffic_mode != otp::TM_OFF || per_player_traffic() ? otp::IF_TRAFFIC : 0) | (client_plugins_on() ? otp::IF_PLUGINS : 0) |
                              (rule_get(otp::RULE_FATIGUE) > 0 ? otp::IF_FATIGUE : 0) | (rule_get(otp::RULE_FINES) > 0 ? otp::IF_FINES : 0) |
                              (rule_get(otp::RULE_FUEL) > 0 ? otp::IF_FUEL : 0) | (rule_get(otp::RULE_SPEED_LIMIT) > 0 ? otp::IF_SPEED_LIMIT : 0));
    std::string reply((const char *)&info, sizeof info);
    reply += name;
    const std::string &description = may_be_long(from, body_len, reply.size() + 8 + g_description.size()) ? g_description : std::string();
    for (uint8_t byte : {(uint8_t)g_game, flags, g_mode, (uint8_t)description.size()}) reply += (char)byte;
    reply += description;
    uint32_t more = (secure_on() ? otp::IM_SECURE : 0) | (g_secure_only ? otp::IM_SECURE_ONLY : 0);
    reply.append((const char *)&more, sizeof more);
    send_msg(from, otp::INFO, 0, reply.data(), (int)reply.size());
    if (g_verbose) log_line("info request from %s", addr_str(from));
}

// Pings (PING, PONG, PINGS): each client measures its own and tells us, we tell everyone.
void on_ping(player_slot &player, const uint8_t *body, int body_len) {
    otp::ping_body ping;
    if (body_len < (int)sizeof ping) return;
    memcpy(&ping, body, sizeof ping);
    player.sends_ping = true;
    player.ping = ping.ms;
    send_msg(player.addr, otp::PONG, player.id, &ping.time, sizeof ping.time);
}
void pings_tick() {
    static uint64_t s_next_ms;
    if (now_ms() < s_next_ms) return;
    s_next_ms = now_ms() + 2000;
    uint8_t body[1 + 255 * sizeof(otp::ping_entry)] = {};
    for (auto &player : g_players) {
        if (!player.used || player.ping == otp::NO_PING || body[0] == 255) continue;
        otp::ping_entry entry = {player.id, player.ping};
        memcpy(body + 1 + body[0]++ * sizeof entry, &entry, sizeof entry);
    }
    if (!body[0]) return;
    for (auto &player : g_players)
        if (player.used && player.sends_ping) send_msg(player.addr, otp::PINGS, 0, body, 1 + body[0] * (int)sizeof(otp::ping_entry));
}
