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
// (case-insensitive) or the player key (docs/04 "Player keys and roles", checked when AUTH_PROOF arrives), can end after a
// while, and are kept in <layouts>\_bans.txt. A kicked client's JOINs are refused for KICK_REJOIN_MS.
constexpr long long IP_BAN_SECS = 7 * 86400;     // an IP ban without a duration: addresses get shared and reassigned
constexpr long long ID_BAN_IP_SECS = 86400;      // banning a player by id also blocks their IP this long
constexpr long long MAX_BAN_SECS = 3650 * 86400LL;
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
bool ban_duration(const std::string &text, long long *secs) {
    if (!_stricmp(text.c_str(), "perm") || !_stricmp(text.c_str(), "permanent")) {
        *secs = 0;
        return true;
    }
    size_t digits = 0;
    while (digits < text.size() && isdigit((unsigned char)text[digits])) digits++;
    if (!digits || digits > 6 || digits + 1 != text.size()) return false;
    char unit = (char)tolower((unsigned char)text[digits]);
    long long unit_secs = unit == 'm' ? 60 : unit == 'h' ? 3600 : unit == 'd' ? 86400 : unit == 'w' ? 7 * 86400 : 0;
    long long total = atoll(text.c_str()) * unit_secs;
    if (total <= 0 || total > MAX_BAN_SECS) return false;
    *secs = total;
    return true;
}
long long take_ban_duration(std::string *reason) {
    size_t end = reason->find(' ');
    long long secs = 0;
    if (!ban_duration(reason->substr(0, end), &secs)) return BAN_DEFAULT;
    size_t next = end == std::string::npos ? end : reason->find_first_not_of(' ', end);
    *reason = next == std::string::npos ? "" : reason->substr(next);
    return secs;
}
std::string ban_left(long long until) {
    if (!until) return "permanent";
    long long minutes = (until - (long long)time(nullptr) + 59) / 60;
    if (minutes < 1) minutes = 1;
    long long days = minutes / 1440, hours = minutes / 60 % 24;
    if (days) return std::to_string(days) + " d" + (hours ? " " + std::to_string(hours) + " h" : "");
    if (hours) return std::to_string(hours) + " h" + (minutes % 60 ? " " + std::to_string(minutes % 60) + " min" : "");
    return std::to_string(minutes) + " min";
}
std::string ban_text(const ban_entry &ban) {
    if (!ban.until) return ban.reason;
    std::string ends = "ends in " + ban_left(ban.until);
    if (ban.reason.empty()) return ends;
    ends = " (" + ends + ")";
    std::string reason = ban.reason;
    if (reason.size() + ends.size() > (size_t)otp::MAX_SERVER_TEXT) {
        size_t len = otp::MAX_SERVER_TEXT - ends.size();
        while (len && ((unsigned char)reason[len] & 0xc0) == 0x80) len--;
        reason.resize(len);
    }
    return reason + ends;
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
    fprintf(out, "# opentruck bans v1, tab-separated: id ip name unix_time reason key until ip_until who "
                 "('-' = no ip / no name / no key; until 0 = permanent, ip_until 0 = as long as the ban)\n");
    for (auto &ban : g_bans)
        fprintf(out, "%u\t%s\t%s\t%lld\t%s\t%s\t%lld\t%lld\t%s\n", ban.id, ban.ip.empty() ? "-" : ban.ip.c_str(),
                ban.name.empty() ? "-" : ban.name.c_str(), ban.when, ban.reason.c_str(), ban.key.empty() ? "-" : ban.key.c_str(),
                ban.until, ban.ip_until, ban.who.c_str());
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
        char *fields[9] = {};  // older files end at the reason or the key
        int count = 0;
        for (char *field = line; count < 9 && field;) {  // split on tabs
            fields[count++] = field;
            char *tab = count < 9 ? strchr(field, '\t') : nullptr;
            if (tab) *tab++ = 0;
            field = tab;
        }
        if (count < 4) continue;
        ban_entry ban = {(uint32_t)strtoul(fields[0], nullptr, 10),
                         strcmp(fields[1], "-") ? fields[1] : "",
                         strcmp(fields[2], "-") ? fields[2] : "",
                         count >= 5 ? fields[4] : "",
                         atoll(fields[3]),
                         count >= 6 && strcmp(fields[5], "-") ? fields[5] : "",
                         count >= 7 ? atoll(fields[6]) : 0,
                         count >= 8 ? atoll(fields[7]) : 0,
                         count >= 9 ? fields[8] : ""};
        if (!ban.id || (ban.ip.empty() && ban.name.empty() && ban.key.empty())) continue;
        g_bans.push_back(ban);
        if (ban.id >= g_next_ban_id) g_next_ban_id = ban.id + 1;
    }
    fclose(in);
    log_line("bans: %zu loaded from %s", g_bans.size(), bans_path().c_str());
}
const ban_entry *ban_match(const std::string &ip, const std::string &name, const std::string &key, const std::string &login_key) {
    long long now = (long long)time(nullptr);
    for (auto &ban : g_bans) {
        if (ban.until && now >= ban.until) continue;
        if ((!ban.ip.empty() && ban.ip == ip && (!ban.ip_until || now < ban.ip_until)) || (!ban.name.empty() && !_stricmp(ban.name.c_str(), name.c_str())) ||
            (!ban.key.empty() && (ban.key == key || ban.key == login_key)))
            return &ban;
    }
    const ban_entry *shared = shared_ban_match(key);
    return shared || login_key == key ? shared : shared_ban_match(login_key);
}
void bans_tick() {
    static long long s_checked;
    long long now = (long long)time(nullptr);
    if (now == s_checked) return;
    s_checked = now;
    bool changed = false;
    for (size_t i = g_bans.size(); i-- > 0;) {
        ban_entry &ban = g_bans[i];
        bool ip_over = !ban.ip.empty() && ban.ip_until && now >= ban.ip_until;
        if ((ban.until && now >= ban.until) || (ip_over && ban.name.empty() && ban.key.empty())) {
            log_line("ban #%u ended", ban.id);
            g_bans.erase(g_bans.begin() + i);
        } else if (ip_over) {
            log_line("ban #%u no longer blocks ip %s", ban.id, ban.ip.c_str());
            ban.ip.clear();
            ban.ip_until = 0;
        } else {
            continue;
        }
        changed = true;
    }
    if (changed) bans_save();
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
    std::string reason = clean_reason(reason_in);
    mod_log("kick", player->name, player->key_id.empty() ? ip_str(player->addr) : player->key_id, reason);
    kick_player(*player, otp::RM_KICKED, reason);
    return true;
}
// Ban a player by id (their key, and their IP for a day; without a key only the IP), or an IP, a name and/or a key directly.
// secs: how long, 0 = permanent, BAN_DEFAULT = permanent but 7 days for an IP. Online matches are removed at once.
const ban_entry *admin_ban(uint16_t id, std::string ip, std::string name, const std::string &reason_in, std::string *err,
                                  std::string key, long long secs) {
    std::string reason = clean_reason(reason_in), who;
    if (secs > MAX_BAN_SECS) secs = MAX_BAN_SECS;
    if (id) {
        player_slot *player = find_player(id);
        if (!player) {
            *err = "no player " + std::to_string(id);
            return nullptr;
        }
        ip = ip_str(player->addr);
        name.clear();
        who = player->name;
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
    long long now = (long long)time(nullptr);
    bool ip_only = name.empty() && key.empty();
    long long until = secs > 0 ? now + secs : secs == BAN_DEFAULT && ip_only ? now + IP_BAN_SECS : 0;
    long long ip_until = 0;
    if (!ip.empty() && !ip_only && (id || secs == BAN_DEFAULT)) {
        ip_until = now + (id ? ID_BAN_IP_SECS : IP_BAN_SECS);
        if (until && ip_until >= until) ip_until = 0;
    }
    g_bans.push_back({g_next_ban_id++, ip, name, reason, now, key, until, ip_until, who});
    bans_save();
    const ban_entry &ban = g_bans.back();
    std::string text = ban_text(ban);
    log_line("ban #%u: ip %s%s, name '%s', key %s, %s%s%s", ban.id, ip.empty() ? "-" : ip.c_str(),
             ip_until ? (" (" + ban_left(ip_until) + ")").c_str() : "", name.c_str(), key.empty() ? "-" : key.c_str(),
             ban_left(until).c_str(), reason.empty() ? "" : ", reason: ", reason.c_str());
    mod_log("ban", who.empty() ? name : who, key.empty() ? ip : key,
            "#" + std::to_string(ban.id) + ", " + (until ? "for " : "") + ban_left(until) + (reason.empty() ? "" : ", " + reason));
    for (auto &player : g_players)
        if (player.used && ((id ? player.id == id : !ip.empty() && ip_str(player.addr) == ip) ||
                            (!name.empty() && !_stricmp(name.c_str(), player.name.c_str())) ||
                            (!key.empty() && (player.key_id == key || player.login_key == key))))
            kick_player(player, otp::RM_BANNED, text);
    return &g_bans.back();
}
bool admin_unban(uint32_t id) {
    for (size_t i = 0; i < g_bans.size(); i++)
        if (g_bans[i].id == id) {
            log_line("ban #%u lifted (ip %s, name '%s', key %s)", id, g_bans[i].ip.empty() ? "-" : g_bans[i].ip.c_str(),
                     g_bans[i].name.c_str(), g_bans[i].key.empty() ? "-" : g_bans[i].key.c_str());
            mod_log("unban", g_bans[i].who.empty() ? g_bans[i].name : g_bans[i].who, g_bans[i].key.empty() ? g_bans[i].ip : g_bans[i].key,
                    "#" + std::to_string(id));
            std::string ip = g_bans[i].ip, name = g_bans[i].name, key = g_bans[i].key;
            g_bans.erase(g_bans.begin() + i);
            bans_save();
            for (size_t k = g_removed_sessions.size(); k-- > 0;)  // let them straight back in
                if (g_removed_sessions[k].kind == otp::RM_BANNED &&
                    ((!ip.empty() && ip_str(g_removed_sessions[k].addr) == ip) || !name.empty() ||
                     (!key.empty() && g_removed_sessions[k].key_id == key)))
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
