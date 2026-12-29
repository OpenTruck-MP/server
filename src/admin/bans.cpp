// Kick / ban (docs/04 "Admin"): the ban list (<layouts>\_bans.txt), recently removed sessions, and the admin actions
// (kick, ban, unban, pushed update) used by server_cmd.txt and the admin HTTP API. Single thread.
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <time.h>

#include "../server.h"

// ---- kick / ban (docs/04 "Admin") ----
// A kicked or banned player gets PLAYER_REMOVE about their own id with reason RM_KICKED/RM_BANNED + the admin's text; the
// client closes its session and stays offline (driving on in single player). Bans match the IP address or the name
// (case-insensitive) or the player key (docs/04 "Player keys and roles", checked when AUTH_PROOF arrives) and are kept in
// <layouts>\_bans.txt. A kicked client's JOINs are refused for KICK_REJOIN_MS.
std::vector<ban_entry> g_bans;
static uint32_t g_next_ban_id = 1;
std::vector<removed_session> g_removed_sessions;

std::string ip_str(const sockaddr_in &addr) {
    char ip[INET_ADDRSTRLEN] = "?";
    inet_ntop(AF_INET, &addr.sin_addr, ip, sizeof ip);
    return ip;
}
// Admin text for the wire and the ban file: no control characters, <= MAX_SERVER_TEXT bytes, not cut inside a UTF-8 sequence.
static std::string clean_reason(const std::string &in) {
    std::string out;
    for (unsigned char c : in) out += c < 0x20 || c == 0x7f ? ' ' : (char)c;
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.size() > (size_t)otp::MAX_SERVER_TEXT) {
        size_t len = otp::MAX_SERVER_TEXT;
        while (len && ((unsigned char)out[len] & 0xc0) == 0x80) len--;
        out.resize(len);
    }
    return out;
}
// u8 code, u8 len, text: the REFUSE / PLAYER_REMOVE body with the admin's reason.
int reason_body(uint8_t *out, uint8_t code, const std::string &reason) {
    out[0] = code;
    out[1] = (uint8_t)reason.size();
    memcpy(out + 2, reason.data(), reason.size());
    return 2 + (int)reason.size();
}
static std::string bans_path() { return g_layout_dir + OT_SLASH "_bans.txt"; }
static void bans_save() {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    std::string tmp = bans_path() + ".tmp";
    FILE *out = fopen(tmp.c_str(), "w");
    if (!out) {
        log_line("bans: cannot write %s", tmp.c_str());
        return;
    }
    fprintf(out, "# opentruck bans v1, tab-separated: id ip name unix_time reason key ('-' = no ip / no name / no key)\n");
    for (auto &ban : g_bans)
        fprintf(out, "%u\t%s\t%s\t%lld\t%s\t%s\n", ban.id, ban.ip.empty() ? "-" : ban.ip.c_str(),
                ban.name.empty() ? "-" : ban.name.c_str(), ban.when, ban.reason.c_str(), ban.key.empty() ? "-" : ban.key.c_str());
    bool ok = !ferror(out);
    fclose(out);
    if (!ok || !MoveFileExA(tmp.c_str(), bans_path().c_str(), MOVEFILE_REPLACE_EXISTING)) {
        log_line("bans: cannot write %s", bans_path().c_str());
        DeleteFileA(tmp.c_str());
    }
}
void bans_load() {
    FILE *in = fopen(bans_path().c_str(), "r");
    if (!in) return;
    char line[512];
    while (fgets(line, sizeof line, in)) {
        if (line[0] == '#') continue;
        line[strcspn(line, "\r\n")] = 0;
        char *fields[6] = {};
        int count = 0;
        for (char *field = line; count < 6 && field;) {  // split on tabs
            fields[count++] = field;
            char *tab = count < 6 ? strchr(field, '\t') : nullptr;
            if (tab) *tab++ = 0;
            field = tab;
        }
        if (count < 4) continue;
        ban_entry ban = {(uint32_t)strtoul(fields[0], nullptr, 10),
                         strcmp(fields[1], "-") ? fields[1] : "",
                         strcmp(fields[2], "-") ? fields[2] : "",
                         count >= 5 ? fields[4] : "",
                         atoll(fields[3]),
                         count >= 6 && strcmp(fields[5], "-") ? fields[5] : ""};
        if (!ban.id || (ban.ip.empty() && ban.name.empty() && ban.key.empty())) continue;
        g_bans.push_back(ban);
        if (ban.id >= g_next_ban_id) g_next_ban_id = ban.id + 1;
    }
    fclose(in);
    log_line("bans: %zu loaded from %s", g_bans.size(), bans_path().c_str());
}
const ban_entry *ban_match(const std::string &ip, const std::string &name, const std::string &key) {
    for (auto &ban : g_bans)
        if ((!ban.ip.empty() && ban.ip == ip) || (!ban.name.empty() && !_stricmp(ban.name.c_str(), name.c_str())) ||
            (!ban.key.empty() && ban.key == key))
            return &ban;
    return nullptr;
}
bool key_id_ok(const std::string &key_id) {
    if (key_id.size() != 16) return false;
    for (char c : key_id)
        if (!isxdigit((unsigned char)c) || isupper((unsigned char)c)) return false;
    return true;
}
player_slot *find_player(uint16_t id) {
    for (auto &player : g_players)
        if (player.used && player.id == id) return &player;
    return nullptr;
}

// Tell `player` they are out (sent 3x: UDP), remember the session, then drop them like any other leave.
void kick_player(player_slot &player, uint8_t kind, const std::string &reason) {
    uint8_t body[2 + otp::MAX_SERVER_TEXT];
    int body_len = reason_body(body, kind, reason);
    for (int i = 0; i < 3; i++) send_msg(player.addr, otp::PLAYER_REMOVE, player.id, body, body_len);
    uint64_t now = now_ms();
    g_removed_sessions.push_back({player.id, player.nonce, player.addr, kind, reason, now + otp::KICK_REJOIN_MS, now, player.key_id});
    log_line("%s player %u '%s' (%s)%s%s", kind == otp::RM_BANNED ? "banned" : "kicked", player.id, player.name.c_str(),
             addr_str(player.addr), reason.empty() ? "" : ": ", reason.c_str());
    remove_player(player, kind);
}
bool admin_kick(uint16_t id, const std::string &reason_in, std::string *err) {
    player_slot *player = find_player(id);
    if (!player) {
        *err = "no player " + std::to_string(id);
        return false;
    }
    kick_player(*player, otp::RM_KICKED, clean_reason(reason_in));
    return true;
}
// Ban a player by id (their IP, name and key), or an IP, a name and/or a key directly. Online matches are removed at once.
const ban_entry *admin_ban(uint16_t id, std::string ip, std::string name, const std::string &reason_in, std::string *err,
                                  std::string key) {
    std::string reason = clean_reason(reason_in);
    if (id) {
        player_slot *player = find_player(id);
        if (!player) {
            *err = "no player " + std::to_string(id);
            return nullptr;
        }
        ip = ip_str(player->addr);
        name = player->name;
        key = player->key_id;
    } else {
        if (!key.empty() && !key_id_ok(key)) {
            *err = "bad key '" + key + "' (16 lowercase hex digits)";
            return nullptr;
        }
        in_addr parsed;
        if (!ip.empty() && inet_pton(AF_INET, ip.c_str(), &parsed) != 1) {
            *err = "bad IPv4 address '" + ip + "'";
            return nullptr;
        }
        if (name.size() > (size_t)otp::MAX_NAME) {
            *err = "name longer than 32 bytes";
            return nullptr;
        }
        for (unsigned char c : name)
            if (c < 0x20 || c == 0x7f) {
                *err = "bad name";
                return nullptr;
            }
        if (ip.empty() && name.empty() && key.empty()) {
            *err = "need a player id, an ip, a name or a key";
            return nullptr;
        }
    }
    g_bans.push_back({g_next_ban_id++, ip, name, reason, (long long)time(nullptr), key});
    bans_save();
    const ban_entry &ban = g_bans.back();
    log_line("ban #%u: ip %s, name '%s', key %s%s%s", ban.id, ip.empty() ? "-" : ip.c_str(), name.c_str(),
             key.empty() ? "-" : key.c_str(), reason.empty() ? "" : ", reason: ", reason.c_str());
    for (auto &player : g_players)
        if (player.used && ((!ip.empty() && ip_str(player.addr) == ip) ||
                            (!name.empty() && !_stricmp(name.c_str(), player.name.c_str())) ||
                            (!key.empty() && player.key_id == key)))
            kick_player(player, otp::RM_BANNED, reason);
    return &g_bans.back();
}
bool admin_unban(uint32_t id) {
    for (size_t i = 0; i < g_bans.size(); i++)
        if (g_bans[i].id == id) {
            log_line("ban #%u lifted (ip %s, name '%s')", id, g_bans[i].ip.empty() ? "-" : g_bans[i].ip.c_str(),
                     g_bans[i].name.c_str());
            std::string ip = g_bans[i].ip, name = g_bans[i].name;
            g_bans.erase(g_bans.begin() + i);
            bans_save();
            for (size_t k = g_removed_sessions.size(); k-- > 0;)  // let them straight back in
                if (g_removed_sessions[k].kind == otp::RM_BANNED &&
                    ((!ip.empty() && ip_str(g_removed_sessions[k].addr) == ip) || !name.empty()))
                    g_removed_sessions.erase(g_removed_sessions.begin() + k);
            return true;
        }
    return false;
}
// Ask clients to update now (CLIENT_UPDATE, docs/04 "Client update"): target "" / "all" = everyone, else a player id or a name
// (every player with that name, case-insensitive). build: optional build id passed along (informational; the client installs
// what its update site publishes). Sent 3x (UDP); the client handles one per 15 s. Old clients ignore the message.
int admin_update(const std::string &target, const std::string &build, std::string *err) {
    if (build.size() > (size_t)otp::MAX_BUILD_ID) {
        *err = "build id longer than 95 bytes";
        return -1;
    }
    for (unsigned char c : build)
        if (c <= 0x20 || c == 0x7f) {
            *err = "bad build id";
            return -1;
        }
    bool everyone = target.empty() || target == "all";
    char *end = nullptr;
    unsigned long id = everyone ? 0 : strtoul(target.c_str(), &end, 10);
    bool by_id = !everyone && end && !*end && id > 0;
    std::string asked;
    int count = 0;
    for (auto &player : g_players) {
        if (!player.used || !(everyone || (by_id ? player.id == id : !_stricmp(player.name.c_str(), target.c_str())))) continue;
        for (int i = 0; i < 3; i++) send_msg(player.addr, otp::CLIENT_UPDATE, player.id, build.data(), (int)build.size());
        asked += (count++ ? ", " : "") + std::to_string(player.id) + " '" + player.name + "'";
    }
    if (!count) {
        *err = everyone ? "no players online" : "no player '" + target + "' (players lists them)";
        return 0;
    }
    log_line("update: asked %d player(s) to update%s%s: %s", count, build.empty() ? "" : " to ", build.c_str(), asked.c_str());
    return count;
}
