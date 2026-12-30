// Player keys and roles (docs/04 "Player keys and roles"): the auth challenge / proof, the role list
// (<layouts>\_roles.txt), ROLE messages to clients and the `role` admin commands. Single thread.
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <map>
#include <set>

#include "../server.h"
#include "hex.h"
#include "monocypher.h"
#include "json.h"

// ---- player keys and roles (docs/04 "Player keys and roles") ----
// After WELCOME the server sends AUTH_CHALLENGE (repeated until a proof arrives, players.cpp waiting_tick); the client
// answers AUTH_PROOF = its public key + an EdDSA signature over AUTH_DOMAIN || challenge. A valid proof sets player.key_id
// (16 hex digits of BLAKE2b(key)), checks key bans and looks up the role. Clients without a key only get in with
// --auth optional, as plain members.
// Roles live in <layouts>\_roles.txt (editable by hand while the server is down; the commands below save it):
//   role <name> <#rrggbb role colour> [<#rrggbb name colour>]
//   player <key_id> <role> [<#rrggbb name colour>|-] [note: last name seen]
//   allow <role|member> <permission>      what p:can(permission) says yes to; member = every player, jobs.* = all under jobs, * = all
// <layouts>\_roles_synced.txt has the same lines and is written by something else (tools/linux/roles_sync.sh). It is only read,
// again whenever it changes. _roles.txt wins where both have the same key or role name; permissions of both count.
// Admin commands (server_cmd.txt): roles | role define <name> <#rgb> [#name_rgb] | role delete <name>
//                                  | role set <player id|key_id> <role|none> [#name_rgb]
//                                  | role allow <role|member> <permission> | role disallow <role|member> <permission>
struct role_def {
    std::string name;
    uint32_t rgb, name_rgb;  // name_rgb NAME_RGB_DEFAULT = white
};
struct role_member {
    std::string role, note;
    uint32_t name_rgb;       // NAME_RGB_DEFAULT = the role's
};
static std::vector<role_def> g_roles;
static std::map<std::string, role_member> g_members;  // key_id ->
static std::vector<role_def> g_synced_roles;           // _roles_synced.txt
static std::map<std::string, role_member> g_synced_members;
using role_grants = std::map<std::string, std::set<std::string>>;  // lower-case role name (or "member") -> permissions
static role_grants g_grants, g_synced_grants;

static std::string roles_path() { return g_layout_dir + OT_SLASH "_roles.txt"; }
static bool parse_rgb(const char *text, uint32_t *out) {
    if (!text || text[0] != '#' || strlen(text) != 7) return false;
    for (int i = 1; i < 7; i++)
        if (!isxdigit((unsigned char)text[i])) return false;
    *out = (uint32_t)strtoul(text + 1, nullptr, 16);
    return true;
}
static std::string rgb_str(uint32_t rgb) {
    char text[8];
    snprintf(text, sizeof text, "#%06x", rgb & 0xffffff);
    return text;
}
static bool role_name_ok(const std::string &name) {
    if (name.empty() || name.size() > (size_t)otp::MAX_ROLE || !_stricmp(name.c_str(), "none") ||
        !_stricmp(name.c_str(), "member"))
        return false;
    for (unsigned char c : name)
        if (!isalnum(c) && c != '_' && c != '-') return false;
    return true;
}
static std::string lower(std::string text) {
    for (auto &c : text) c = (char)tolower((unsigned char)c);
    return text;
}
bool permission_ok(const std::string &permission) {  // a.b.c in lower case
    if (permission.empty() || permission.size() > 48 || permission.front() == '.' || permission.back() == '.' || permission.find("..") != std::string::npos) return false;
    for (unsigned char c : permission)
        if (!(c >= 'a' && c <= 'z') && !isdigit(c) && c != '_' && c != '-' && c != '.') return false;
    return true;
}
static bool grant_ok(const std::string &grant) {  // a permission, "*", or "jobs.*"
    return grant == "*" || permission_ok(grant.size() > 2 && !grant.compare(grant.size() - 2, 2, ".*") ? grant.substr(0, grant.size() - 2) : grant);
}
// The grant of this role that covers the permission, "" = none.
static std::string granted_by(const role_grants &grants, const std::string &role, const std::string &permission) {
    auto found = grants.find(lower(role));
    if (found == grants.end()) return "";
    for (auto &grant : found->second)
        if (grant == "*" || grant == permission || (grant.back() == '*' && !permission.compare(0, grant.size() - 1, grant, 0, grant.size() - 1))) return grant;
    return "";
}
static role_def *find_in(std::vector<role_def> &roles, const std::string &name) {
    for (auto &role : roles)
        if (!_stricmp(role.name.c_str(), name.c_str())) return &role;
    return nullptr;
}
static role_def *find_role(const std::string &name) { return find_in(g_roles, name); }  // ours, for the commands that change it
static const role_def *known_role(const std::string &name) {
    const role_def *role = find_role(name);
    return role ? role : find_in(g_synced_roles, name);
}
static const role_member *member_of(const player_slot &player) {
    if (player.key_id.empty() || device_holds_role(player)) return nullptr;
    auto member = g_members.find(player.key_id);
    if (member != g_members.end()) return &member->second;
    for (auto &key : {player.key_id, player.login_key}) {  // whoever writes that file may only know the new key after a recovery
        member = g_synced_members.find(key);
        if (member != g_synced_members.end()) return &member->second;
    }
    return nullptr;
}
static void roles_save() {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    std::string tmp = roles_path() + ".tmp";
    FILE *out = fopen(tmp.c_str(), "w");
    if (!out) {
        log_line("roles: cannot write %s", tmp.c_str());
        return;
    }
    fprintf(out, "# opentruck roles v1 (docs/04 \"Player keys and roles\")\n");
    fprintf(out, "# role <name> <#rrggbb role colour> [<#rrggbb name colour>]\n");
    fprintf(out, "# player <key_id> <role> [<#rrggbb name colour>|-] [note]\n");
    fprintf(out, "# allow <role|member> <permission>\n");
    for (auto &role : g_roles)
        fprintf(out, "role %s %s%s%s\n", role.name.c_str(), rgb_str(role.rgb).c_str(),
                role.name_rgb == otp::NAME_RGB_DEFAULT ? "" : " ",
                role.name_rgb == otp::NAME_RGB_DEFAULT ? "" : rgb_str(role.name_rgb).c_str());
    for (auto &member : g_members)
        fprintf(out, "player %s %s %s %s\n", member.first.c_str(), member.second.role.c_str(),
                member.second.name_rgb == otp::NAME_RGB_DEFAULT ? "-" : rgb_str(member.second.name_rgb).c_str(),
                member.second.note.c_str());
    for (auto &entry : g_grants)
        for (auto &grant : entry.second) fprintf(out, "allow %s %s\n", entry.first.c_str(), grant.c_str());
    bool ok = !ferror(out);
    fclose(out);
    if (!ok || !MoveFileExA(tmp.c_str(), roles_path().c_str(), MOVEFILE_REPLACE_EXISTING)) {
        log_line("roles: cannot write %s", roles_path().c_str());
        DeleteFileA(tmp.c_str());
    }
}
static void read_roles(FILE *in, std::vector<role_def> &roles, std::map<std::string, role_member> &members, role_grants &grants) {
    char line[512];
    int line_no = 0;
    while (fgets(line, sizeof line, in)) {
        line_no++;
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        char words[4][64] = {};
        int note_at = 0;
        int count = sscanf(line, "%63s %63s %63s %63s %n", words[0], words[1], words[2], words[3], &note_at);
        if (count >= 3 && !strcmp(words[0], "role")) {
            role_def role = {words[1], 0, otp::NAME_RGB_DEFAULT};
            if (!role_name_ok(role.name) || !parse_rgb(words[2], &role.rgb) ||
                (count >= 4 && !parse_rgb(words[3], &role.name_rgb))) {
                log_line("roles: line %d ignored (role <name> <#rrggbb> [#rrggbb])", line_no);
                continue;
            }
            if (role_def *existing = find_in(roles, role.name)) *existing = role;
            else roles.push_back(role);
        } else if (count >= 3 && !strcmp(words[0], "player")) {
            role_member member = {words[2], "", otp::NAME_RGB_DEFAULT};
            if (!key_id_ok(words[1]) || (count >= 4 && strcmp(words[3], "-") && !parse_rgb(words[3], &member.name_rgb))) {
                log_line("roles: line %d ignored (player <key_id> <role> [#rrggbb|-] [note])", line_no);
                continue;
            }
            if (count >= 4 && note_at) member.note = line + note_at;
            members[words[1]] = member;
        } else if (count == 3 && !strcmp(words[0], "allow")) {
            std::string role = lower(words[1]), grant = lower(words[2]);
            if ((role == "member" || role_name_ok(role)) && grant_ok(grant)) grants[role].insert(grant);
            else log_line("roles: line %d ignored (allow <role|member> <permission>)", line_no);
        } else {
            log_line("roles: line %d ignored", line_no);
        }
    }
}
void roles_load() {
    if (FILE *in = fopen(roles_path().c_str(), "r")) {
        read_roles(in, g_roles, g_members, g_grants);
        fclose(in);
        log_line("roles: %zu roles, %zu players from %s", g_roles.size(), g_members.size(), roles_path().c_str());
    }
    roles_tick();
}

void role_info(const player_slot &player, std::string *name, uint32_t *role_rgb, uint32_t *name_rgb) {
    name->clear();
    *role_rgb = 0xffffff;
    *name_rgb = otp::NAME_RGB_DEFAULT;
    if (const role_member *member = member_of(player))
        if (const role_def *role = known_role(member->role)) {
            *name = role->name;
            *role_rgb = role->rgb;
            *name_rgb = member->name_rgb != otp::NAME_RGB_DEFAULT ? member->name_rgb : role->name_rgb;
        }
}
static void send_role(const sockaddr_in &to, const player_slot &about) {
    otp::role_body role_msg = {0xffffff, otp::NAME_RGB_DEFAULT, 0};
    std::string name;
    role_info(about, &name, &role_msg.role_rgb, &role_msg.name_rgb);
    role_msg.role_len = (uint8_t)name.size();
    uint8_t body[sizeof role_msg + otp::MAX_ROLE];
    memcpy(body, &role_msg, sizeof role_msg);
    memcpy(body + sizeof role_msg, name.data(), name.size());
    send_msg(to, otp::PLAYER_ROLE, about.id, body, (int)(sizeof role_msg + name.size()));
}
void send_roles(const sockaddr_in &to) {
    for (auto &other : g_players)
        if (other.used) send_role(to, other);
}
static void broadcast_role(const player_slot &about) {
    for (auto &other : g_players)
        if (other.used) send_role(other.addr, about);
}
void role_changed(const player_slot &player) { broadcast_role(player); }
bool key_has_role(const std::string &key) {
    player_slot anyone = {};
    anyone.key_id = key;
    return *role_of(anyone) != 0;
}
const char *role_of(const player_slot &player) {
    const role_member *member = member_of(player);
    const role_def *role = member ? known_role(member->role) : nullptr;
    return role ? role->name.c_str() : "";
}
bool player_can(const player_slot &player, const std::string &permission) {
    for (const char *role : {"member", role_of(player)})
        for (auto *grants : {&g_grants, &g_synced_grants})
            if (*role && !granted_by(*grants, role, permission).empty()) return true;
    return false;
}
void roles_tick() {
    static uint64_t s_next_ms;
    static std::string s_text;
    uint64_t now = now_ms();
    if (now < s_next_ms) return;
    s_next_ms = now + 5000;
    std::string text, path = g_layout_dir + OT_SLASH "_roles_synced.txt";
    FILE *in = fopen(path.c_str(), "r");  // a missing file = nobody
    if (in) {
        char part[4096];
        for (size_t n; text.size() < 1000000 && (n = fread(part, 1, sizeof part, in)) > 0;) text.append(part, n);
        rewind(in);
    }
    if (text != s_text) {
        s_text = text;
        g_synced_roles.clear();
        g_synced_members.clear();
        g_synced_grants.clear();
        if (in) read_roles(in, g_synced_roles, g_synced_members, g_synced_grants);
        log_line("roles: %zu roles, %zu players synced", g_synced_roles.size(), g_synced_members.size());
        for (auto &player : g_players)
            if (player.used && !player.key_id.empty()) broadcast_role(player);
    }
    if (in) fclose(in);
}

void send_challenge(player_slot &player) {
    if (!player.have_challenge) {
        for (int i = 0; i < otp::AUTH_CHALLENGE_SIZE; i += 4) {
            unsigned random = plat_random_u32();
            memcpy(player.challenge + i, &random, 4);
        }
        player.have_challenge = true;
    }
    player.challenges_sent++;
    player.last_challenge_ms = now_ms();
    uint8_t body[otp::AUTH_CHALLENGE_SIZE + otp::AUTH_SALT_SIZE];
    memcpy(body, player.challenge, otp::AUTH_CHALLENGE_SIZE);
    memcpy(body + otp::AUTH_CHALLENGE_SIZE, password_salt(), otp::AUTH_SALT_SIZE);
    send_msg(player.addr, otp::AUTH_CHALLENGE, player.id, body, password_on() ? (int)sizeof body : otp::AUTH_CHALLENGE_SIZE);
}
bool key_proven(player_slot &player, const uint8_t *body, int body_len) {
    int size = (int)sizeof(otp::auth_proof_body);
    if ((body_len != size && body_len != size + otp::AUTH_PASSWORD_SIZE) || !player.have_challenge) return false;
    otp::auth_proof_body proof;
    memcpy(&proof, body, sizeof proof);
    uint8_t signed_msg[otp::AUTH_MESSAGE_SIZE];
    otp::auth_message(player.challenge, signed_msg);
    if (crypto_eddsa_check(proof.sig, proof.key, signed_msg, sizeof signed_msg) != 0) {
        log_line("player %u '%s': bad key proof (ignored)", player.id, player.name.c_str());
        return false;
    }
    uint8_t key_hash[32];
    crypto_blake2b(key_hash, sizeof key_hash, proof.key, sizeof proof.key);
    char key_id[17];
    hex::encode(key_hash, 8, key_id);
    player.login_key = key_id;
    return true;
}
void on_auth_proof(player_slot &player, const uint8_t *body, int body_len) {
    std::string had = player.login_key, why;
    if (!key_proven(player, body, body_len)) return;
    if (player.login_key == had) {  // a repeated proof
        send_role(player.addr, player);
        return;
    }
    if (secure_used_by(player.login_key)) {
        log_line("player %u '%s' key %s uses the secure login here, this was the old one", player.id, player.name.c_str(), player.login_key.c_str());
        kick_player(player, otp::RM_KICKED, "This player key uses the new login here, the old one is closed for it. Update opentruck.");
        return;
    }
    if (!recovery_login(player, &why)) {
        kick_player(player, otp::RM_KICKED, why);
        return;
    }
    if (const ban_entry *ban = ban_match("", "", player.key_id, player.login_key)) {
        log_line("player %u '%s' key %s is banned (#%u)", player.id, player.name.c_str(), player.key_id.c_str(), ban->id);
        kick_player(player, otp::RM_BANNED, ban_text(*ban));
        return;
    }
    key_accepted(player);
}
void key_accepted(player_slot &player) {
    auto member = g_members.find(player.key_id);
    if (member != g_members.end() && member->second.note != player.name) {
        member->second.note = player.name;
        roles_save();
    }
    const char *role = role_of(player);
    log_line("player %u '%s' key %s%s%s%s", player.id, player.name.c_str(), player.key_id.c_str(),
             player.login_key == player.key_id ? "" : (" (now " + player.login_key + ")").c_str(), role[0] ? ", role " : "", role);
    broadcast_role(player);
}

void role_cmd(const char *line) {
    char words[5][64] = {};
    int count = sscanf(line, "%63s %63s %63s %63s %63s", words[0], words[1], words[2], words[3], words[4]);
    if (count == 1 && !strcmp(words[0], "roles")) {
        log_line("roles: %zu", g_roles.size());
        for (auto &role : g_roles)
            log_line("  %s %s name %s", role.name.c_str(), rgb_str(role.rgb).c_str(),
                     role.name_rgb == otp::NAME_RGB_DEFAULT ? "default" : rgb_str(role.name_rgb).c_str());
        for (auto &member : g_members) {
            const player_slot *online = nullptr;
            for (auto &player : g_players)
                if (player.used && player.key_id == member.first) online = &player;
            log_line("  player %s %s '%s'%s", member.first.c_str(), member.second.role.c_str(), member.second.note.c_str(),
                     online ? (" (online as " + std::to_string(online->id) + ")").c_str() : "");
        }
        for (auto &role : g_synced_roles) log_line("  %s %s (synced)", role.name.c_str(), rgb_str(role.rgb).c_str());
        for (auto &member : g_synced_members)
            log_line("  player %s %s '%s' (synced%s)", member.first.c_str(), member.second.role.c_str(), member.second.note.c_str(),
                     g_members.count(member.first) ? ", but _roles.txt wins" : "");
        for (auto *grants : {&g_grants, &g_synced_grants})
            for (auto &entry : *grants) {
                std::string list;
                for (auto &grant : entry.second) list += " " + grant;
                log_line("  %s may:%s%s", entry.first == "member" ? "everyone" : entry.first.c_str(), list.c_str(), grants == &g_synced_grants ? " (synced)" : "");
            }
        return;
    }
    if (count >= 4 && !strcmp(words[1], "define")) {
        role_def role = {words[2], 0, otp::NAME_RGB_DEFAULT};
        if (!role_name_ok(role.name)) {
            log_line("cmd: role names: A-Z a-z 0-9 _ -, <= %d chars, not 'none'/'member'", otp::MAX_ROLE);
            return;
        }
        if (!parse_rgb(words[3], &role.rgb) || (count >= 5 && !parse_rgb(words[4], &role.name_rgb))) {
            log_line("cmd: colours are #rrggbb");
            return;
        }
        if (role_def *existing = find_role(role.name)) *existing = role;
        else g_roles.push_back(role);
        roles_save();
        log_line("role %s defined (%s)", role.name.c_str(), rgb_str(role.rgb).c_str());
        mod_log("role", "", "", "defined " + role.name + " " + rgb_str(role.rgb));
        for (auto &player : g_players)
            if (player.used && !_stricmp(role_of(player), role.name.c_str())) broadcast_role(player);
        return;
    }
    if (count >= 3 && !strcmp(words[1], "delete")) {
        for (size_t i = 0; i < g_roles.size(); i++)
            if (!_stricmp(g_roles[i].name.c_str(), words[2])) {
                g_roles.erase(g_roles.begin() + i);
                g_grants.erase(lower(words[2]));  // a new role with this name starts without any
                roles_save();
                mod_log("role", "", "", std::string("deleted ") + words[2]);
                log_line("role %s deleted (its players show as members until it is defined again)", words[2]);
                for (auto &player : g_players)
                    if (player.used) broadcast_role(player);
                return;
            }
        log_line("cmd: no role '%s'", words[2]);
        return;
    }
    bool allow = !strcmp(words[1], "allow");
    if (count == 4 && (allow || !strcmp(words[1], "disallow"))) {
        std::string role = lower(words[2]), grant = lower(words[3]);
        if (!grant_ok(grant)) {
            log_line("cmd: a permission is like jobs.post: a-z 0-9 _ - and dots, up to 48 characters. jobs.* and * work too");
            return;
        }
        if (allow && role != "member" && !known_role(role)) {
            log_line("cmd: no role '%s' (role define <name> <#rrggbb> first, or use member for everyone)", words[2]);
            return;
        }
        const char *who = role == "member" ? "everyone" : role.c_str();
        if (allow) g_grants[role].insert(grant);
        else {
            auto found = g_grants.find(role);
            if (found == g_grants.end() || !found->second.erase(grant)) {
                log_line("cmd: %s doesn't have '%s'%s, `roles` lists what they may do", who, grant.c_str(),
                         !granted_by(g_synced_grants, role, grant).empty() ? " here, but the synced list gives it" : "");
                return;
            }
            if (found->second.empty()) g_grants.erase(found);
        }
        roles_save();
        mod_log("role", "", "", std::string(who) + (allow ? " may " : " lost ") + grant);
        std::string still = allow ? "" : granted_by(g_grants, role, grant);
        if (!allow && still.empty()) still = granted_by(g_synced_grants, role, grant);
        log_line("role %s: %s %s%s", who, allow ? "may" : "lost", grant.c_str(), still.empty() ? "" : (", but still has it from " + still).c_str());
        return;
    }
    if (count >= 4 && !strcmp(words[1], "set")) {
        std::string key = words[2], note;
        if (!key_id_ok(key)) {
            unsigned id = (unsigned)strtoul(words[2], nullptr, 10);
            player_slot *player = id && id <= 0xffff ? find_player((uint16_t)id) : nullptr;
            if (!player) {
                log_line("cmd: no player %s (give a player id or a 16-digit key id)", words[2]);
                return;
            }
            if (player->key_id.empty()) {
                log_line("cmd: player %u '%s' has no player key (old client?)", player->id, player->name.c_str());
                return;
            }
            key = player->key_id;
            note = player->name;
        }
        if (!_stricmp(words[3], "none") || !_stricmp(words[3], "member")) {
            if (g_members.count(key)) mod_log("role", note.empty() ? g_members[key].note : note, key, "lost " + g_members[key].role);
            g_members.erase(key);
            log_line("player key %s: role removed%s", key.c_str(),
                     g_synced_members.count(key) ? " here, but the synced list still gives one" : "");
        } else {
            const role_def *role = known_role(words[3]);
            if (!role) {
                log_line("cmd: no role '%s' (role define <name> <#rrggbb> first)", words[3]);
                return;
            }
            role_member member = {role->name, note, otp::NAME_RGB_DEFAULT};
            if (count >= 5 && !parse_rgb(words[4], &member.name_rgb)) {
                log_line("cmd: colours are #rrggbb");
                return;
            }
            auto existing = g_members.find(key);
            if (member.note.empty() && existing != g_members.end()) member.note = existing->second.note;
            g_members[key] = member;
            mod_log("role", member.note, key, "is " + role->name);
            log_line("player key %s%s%s: role %s", key.c_str(), member.note.empty() ? "" : " ", member.note.c_str(),
                     role->name.c_str());
        }
        roles_save();
        for (auto &player : g_players)
            if (player.used && player.key_id == key) broadcast_role(player);
        return;
    }
    log_line("cmd: usage: roles | role define <name> <#rgb> [#name_rgb] | role delete <name> | role set <player id|key> "
             "<role|none> [#name_rgb] | role allow|disallow <role|member> <permission>");
}


static std::string grants_json(const std::string &role) {
    std::set<std::string> all;
    for (auto *grants : {&g_grants, &g_synced_grants})
        if (auto found = grants->find(lower(role)); found != grants->end()) all.insert(found->second.begin(), found->second.end());
    std::string json = "[";
    for (auto &grant : all) json += (json.size() > 1 ? "," : "") + json_str(grant);
    return json + "]";
}
std::string roles_json() {
    std::string json = "{\"roles\":[";
    bool first = true;
    auto add_role = [&](const role_def &role, bool synced) {
        json += std::string(first ? "" : ",") + "{\"name\":" + json_str(role.name) + ",\"rgb\":" + json_str(rgb_str(role.rgb)) +
                ",\"name_rgb\":" + json_str(role.name_rgb == otp::NAME_RGB_DEFAULT ? "" : rgb_str(role.name_rgb)) +
                ",\"may\":" + grants_json(role.name) + ",\"synced\":" + (synced ? "true" : "false") + "}";
        first = false;
    };
    for (auto &role : g_roles) add_role(role, false);
    for (auto &role : g_synced_roles)
        if (!find_role(role.name)) add_role(role, true);
    json += "],\"members\":[";
    first = true;
    auto add_member = [&](const std::pair<const std::string, role_member> &member, bool synced) {
        int online = 0;
        for (auto &player : g_players)
            if (player.used && player.key_id == member.first) online = player.id;
        json += std::string(first ? "" : ",") + "{\"key\":" + json_str(member.first) + ",\"role\":" + json_str(member.second.role) +
                ",\"note\":" + json_str(member.second.note) + ",\"online\":" + json_int(online) +
                ",\"synced\":" + (synced ? "true" : "false") + "}";
        first = false;
    };
    for (auto &member : g_members) add_member(member, false);
    for (auto &member : g_synced_members)
        if (!g_members.count(member.first)) add_member(member, true);
    return json + "],\"everyone_may\":" + grants_json("member") + "}";
}
