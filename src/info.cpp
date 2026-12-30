// INFO: what the server list shows before anyone joins (docs/04 "Server list"). Answered for everyone who asks, 10 a second per address.
#include <string.h>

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
    for (uint8_t byte : {(uint8_t)g_game, flags, g_mode, (uint8_t)g_description.size()}) reply += (char)byte;
    reply += g_description;
    send_msg(from, otp::INFO, 0, reply.data(), (int)reply.size());
    if (g_verbose) log_line("info request from %s", addr_str(from));
}
