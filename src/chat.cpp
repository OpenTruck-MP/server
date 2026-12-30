// Text chat (docs/04 "Chat"): CHAT_SEND from players, CHAT_MSG to them, the built-in /commands, mutes and the console's
// `say`. Every player line goes through chat_from_player, which is where plugins hook in (plugins_chat, plugins_command), and
// then the host's word list (chat_filter.cpp).
// Single thread.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <map>

#include "server.h"

// Spam limit: a bucket of RATE_BURST lines, refilled one per RATE_REFILL_MS. The same text again within REPEAT_MS is dropped.
constexpr int RATE_BURST = 5;
constexpr uint64_t RATE_REFILL_MS = 1500, REPEAT_MS = 3000;
constexpr int DEFAULT_MUTE_MIN = 10;

struct chat_state {
    uint32_t last_cid = 0;  // newest CHAT_SEND taken (older or equal = a resend: ack again, don't post)
    double tokens = RATE_BURST;
    uint64_t refill_ms = 0;
    std::string last_text;
    uint64_t last_text_ms = 0;
    uint64_t warned_ms = 0;
};
static std::map<uint16_t, chat_state> g_chat;  // player id ->

struct mute_entry {
    std::string key, ip, name;  // key set: matches the key only; else the IP
    long long until;            // unix time, 0 = until unmute
};
static std::vector<mute_entry> g_mutes;  // kept in <layouts>\_mutes.txt

struct chat_copy {  // CHAT_MSG second copy (UDP): sent on the next tick
    sockaddr_in to;
    uint16_t about;
    std::vector<uint8_t> body;
};
static std::vector<chat_copy> g_copies;
static uint32_t g_next_mid = 1;

// ---- text ----
// Valid UTF-8 only, no control characters (C0, DEL, C1), no bidi overrides/isolates or other invisible formatting that
// could spoof a line; tabs become spaces; trimmed; at most MAX_CHAT bytes (cut at a character boundary).
std::string chat_clean(const std::string &in) {
    std::string out;
    size_t i = 0, n = in.size();
    while (i < n) {
        uint8_t c = (uint8_t)in[i];
        uint32_t cp;
        int len;
        if (c < 0x80) cp = c, len = 1;
        else if ((c & 0xe0) == 0xc0) cp = c & 0x1f, len = 2;
        else if ((c & 0xf0) == 0xe0) cp = c & 0x0f, len = 3;
        else if ((c & 0xf8) == 0xf0) cp = c & 0x07, len = 4;
        else { i++; continue; }
        if (i + len > n) break;
        bool ok = true;
        for (int k = 1; k < len; k++) {
            uint8_t cc = (uint8_t)in[i + k];
            if ((cc & 0xc0) != 0x80) { ok = false; break; }
            cp = cp << 6 | (cc & 0x3f);
        }
        if (!ok) { i++; continue; }
        static const uint32_t min_for_len[5] = {0, 0, 0x80, 0x800, 0x10000};
        if (cp < min_for_len[len] || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) { i += len; continue; }  // overlong/surrogate
        bool tab = cp == '\t';
        bool drop = !tab && cp < 0x20 || cp == 0x7f || (cp >= 0x80 && cp <= 0x9f) || (cp >= 0x200b && cp <= 0x200c) ||
                    (cp >= 0x200e && cp <= 0x200f) || (cp >= 0x202a && cp <= 0x202e) || (cp >= 0x2060 && cp <= 0x206f) ||
                    cp == 0xfeff || (cp >= 0xfff9 && cp <= 0xfffb);
        if (!drop) {
            if (out.size() + len > (size_t)otp::MAX_CHAT) break;
            if (tab) out += ' ';
            else out.append(in, i, len);
        }
        i += len;
    }
    size_t a = out.find_first_not_of(' '), b = out.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : out.substr(a, b - a + 1);
}

// ---- sending ----
static void send_line(const player_slot *to_one, uint16_t about, uint8_t kind, uint16_t to_id, const std::string &name,
                      const std::string &role, uint32_t role_rgb, uint32_t name_rgb, const std::string &text,
                      const std::vector<const player_slot *> *to_group = nullptr) {
    if (text.empty()) return;
    if (!to_group) {  // chat_to_group notes its own lines
        activity_chat(kind, about, to_one ? to_one->id : to_id, name, text);
        webapi_chat(kind, about, name, text);
    }
    otp::chat_msg_body head = {g_next_mid++, kind, to_id, role_rgb, name_rgb};
    head.name_len = (uint8_t)(name.size() < (size_t)otp::MAX_NAME ? name.size() : otp::MAX_NAME);
    head.role_len = (uint8_t)(role.size() < (size_t)otp::MAX_ROLE ? role.size() : otp::MAX_ROLE);
    head.text_len = (uint8_t)(text.size() < (size_t)otp::MAX_CHAT ? text.size() : otp::MAX_CHAT);
    std::vector<uint8_t> body(sizeof head + head.name_len + head.role_len + head.text_len);
    uint8_t *p = body.data();
    memcpy(p, &head, sizeof head), p += sizeof head;
    memcpy(p, name.data(), head.name_len), p += head.name_len;
    memcpy(p, role.data(), head.role_len), p += head.role_len;
    memcpy(p, text.data(), head.text_len);
    auto deliver = [&](const player_slot &player) {
        send_msg(player.addr, otp::CHAT_MSG, about, body.data(), (int)body.size());
        g_copies.push_back({player.addr, about, body});
    };
    if (to_one) deliver(*to_one);
    else if (to_group)
        for (auto *player : *to_group) deliver(*player);
    else
        for (auto &player : g_players)
            if (player.used) deliver(player);
}

void chat_system(const player_slot &to, const std::string &text) {
    send_line(&to, 0, otp::CK_SYSTEM, 0, "", "", 0xffffff, otp::NAME_RGB_DEFAULT, chat_clean(text));
}
void chat_server(const std::string &text) {
    std::string line = chat_clean(text);
    if (line.empty()) return;
    log_line("chat: [server] %s", line.c_str());
    send_line(nullptr, 0, otp::CK_SERVER, 0, "", "", 0xffffff, otp::NAME_RGB_DEFAULT, line);
}
static void send_from(const player_slot &sender, const player_slot *to_one, uint8_t kind, uint16_t to_id, const std::string &text) {
    std::string role;
    uint32_t role_rgb, name_rgb;
    role_info(sender, &role, &role_rgb, &name_rgb);
    send_line(to_one, sender.id, kind, to_id, sender.name, role, role_rgb, name_rgb, text);
}
// To the client it's a player's line with "group" where the role goes, so clients that don't know groups show it right.
void chat_to_group(const player_slot &sender, uint16_t group_id, const std::vector<const player_slot *> &members, const std::string &text) {
    std::string role;
    uint32_t role_rgb, name_rgb;
    role_info(sender, &role, &role_rgb, &name_rgb);
    log_line("chat: [%u] %s -> group %u: %s", sender.id, sender.name.c_str(), group_id, text.c_str());
    activity_chat(CHAT_GROUP, sender.id, group_id, sender.name, text);
    send_line(nullptr, sender.id, otp::CK_PLAYER, 0, sender.name, "group", 0x7bd88f, name_rgb, text, &members);
}

void chat_tick() {
    for (auto &copy : g_copies) send_msg(copy.to, otp::CHAT_MSG, copy.about, copy.body.data(), (int)copy.body.size());
    g_copies.clear();
}

// ---- mutes ----
static std::string mutes_path() { return g_layout_dir + OT_SLASH "_mutes.txt"; }
static void mutes_save() {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    std::string tmp = mutes_path() + ".tmp";
    FILE *out = fopen(tmp.c_str(), "w");
    if (!out) {
        log_line("mutes: cannot write %s", tmp.c_str());
        return;
    }
    fprintf(out, "# opentruck mutes, tab-separated: key ip until name ('-' = no key / no ip; until = unix time, 0 = until unmute)\n");
    for (auto &mute : g_mutes)
        fprintf(out, "%s\t%s\t%lld\t%s\n", mute.key.empty() ? "-" : mute.key.c_str(), mute.ip.empty() ? "-" : mute.ip.c_str(),
                mute.until, mute.name.c_str());
    bool ok = !ferror(out);
    fclose(out);
    if (!ok || !MoveFileExA(tmp.c_str(), mutes_path().c_str(), MOVEFILE_REPLACE_EXISTING)) {
        log_line("mutes: cannot write %s", mutes_path().c_str());
        DeleteFileA(tmp.c_str());
    }
}
static void prune_mutes() {
    long long now = (long long)time(nullptr);
    size_t before = g_mutes.size();
    for (size_t i = g_mutes.size(); i-- > 0;)
        if (g_mutes[i].until && now >= g_mutes[i].until) g_mutes.erase(g_mutes.begin() + i);
    if (g_mutes.size() != before) mutes_save();
}
void mutes_load() {
    FILE *in = fopen(mutes_path().c_str(), "r");
    if (!in) return;
    char line[256];
    while (fgets(line, sizeof line, in)) {
        if (line[0] == '#') continue;
        line[strcspn(line, "\r\n")] = 0;
        char key[17] = {}, ip[16] = {};
        long long until = 0;
        int name_at = 0;
        if (sscanf(line, "%16s %15s %lld%n", key, ip, &until, &name_at) < 3) continue;
        mute_entry mute = {strcmp(key, "-") ? key : "", strcmp(ip, "-") ? ip : "", line[name_at] == '\t' ? line + name_at + 1 : "", until};
        if (mute.key.empty() ? !mute.ip.empty() : key_id_ok(mute.key)) g_mutes.push_back(mute);
    }
    fclose(in);
    prune_mutes();
    if (!g_mutes.empty()) log_line("mutes: %zu loaded from %s", g_mutes.size(), mutes_path().c_str());
}
static mute_entry *find_mute(const player_slot &player) {
    prune_mutes();
    std::string ip = ip_str(player.addr);
    for (size_t i = 0; i < g_mutes.size(); i++) {
        if (g_mutes[i].key.empty() ? g_mutes[i].ip == ip : g_mutes[i].key == player.key_id) return &g_mutes[i];
    }
    return nullptr;
}
static std::string mute_left(const mute_entry &mute) {
    if (!mute.until) return "until an admin unmutes you";
    return "for " + std::to_string((mute.until - (long long)time(nullptr) + 59) / 60) + " more min";
}

std::vector<mute_info> chat_mutes() {
    prune_mutes();
    std::vector<mute_info> out;
    long long now = (long long)time(nullptr);
    for (auto &mute : g_mutes)
        out.push_back({mute.name, mute.key.empty() ? mute.ip : mute.key, mute.until ? (uint64_t)(mute.until - now) * 1000 : 0});
    return out;
}
bool chat_muted(const player_slot &player) { return find_mute(player) != nullptr; }
bool chat_refused(const player_slot &sender) {
    mute_entry *mute = find_mute(sender);
    if (mute) chat_system(sender, "You are muted " + mute_left(*mute) + ".");
    return mute != nullptr;
}

// ---- players by id or name ----
player_slot *chat_find_player(const std::string &query) {
    char *end = nullptr;
    unsigned long id = strtoul(query.c_str(), &end, 10);
    if (end && !*end && id && id <= 0xffff)
        if (player_slot *player = find_player((uint16_t)id)) return player;
    player_slot *prefix = nullptr;
    int prefix_count = 0;
    for (auto &player : g_players) {
        if (!player.used || player.name.size() < query.size()) continue;
        if (_stricmp(player.name.c_str(), query.c_str()) == 0) return &player;
        if (_strnicmp(player.name.c_str(), query.c_str(), query.size()) == 0) prefix = &player, prefix_count++;
    }
    return prefix_count == 1 ? prefix : nullptr;
}

// ---- built-in commands ----
static bool builtin_command(player_slot &sender, const std::string &cmd, const std::string &args) {
    if (cmd == "help" || cmd == "?") {
        chat_system(sender, "Commands: /msg <player> <text> (also /w, /pm), /report <player> <reason>, /list, /help");
        chat_system(sender, "Groups: /group invite <player>, /group join, /group leave, /g <text>");
        if (player_can(sender, "server.reports")) chat_system(sender, "For your role: /reports, /reports close <number> [note]");
        if (player_can(sender, "server.zones")) chat_system(sender, "For your role: /zones, /zone add <name> <radius>");
        std::string more = plugins_command_help();
        if (!more.empty()) chat_system(sender, "Server commands: " + more);
        return true;
    }
    if (cmd == "list" || cmd == "players") {
        std::string line;
        int count = 0;
        for (auto &player : g_players)
            if (player.used) {
                char item[64];
                snprintf(item, sizeof item, "%s%s (%u)", count ? ", " : "", player.name.c_str(), player.id);
                if (line.size() + strlen(item) > (size_t)otp::MAX_CHAT - 24) {
                    chat_system(sender, line);
                    line.clear();
                    snprintf(item, sizeof item, "%s (%u)", player.name.c_str(), player.id);
                }
                line += item;
                count++;
            }
        char head[32];
        snprintf(head, sizeof head, "%d online: ", count);
        chat_system(sender, head + line);
        return true;
    }
    if (cmd == "report") {
        report_from_player(sender, args);
        return true;
    }
    if (cmd == "reports") return reports_from_player(sender, args);
    if (cmd == "group" || cmd == "g") return groups_from_player(sender, cmd, args);
    if (cmd == "zone" || cmd == "zones") return zones_from_player(sender, cmd, args);
    if (cmd == "msg" || cmd == "w" || cmd == "pm" || cmd == "tell") {
        size_t space = args.find(' ');
        std::string who = args.substr(0, space), text = space == std::string::npos ? "" : chat_clean(args.substr(space + 1));
        if (who.empty() || text.empty()) {
            chat_system(sender, "Usage: /msg <player name or id> <text>");
            return true;
        }
        if (chat_refused(sender)) return true;
        player_slot *target = chat_find_player(who);
        if (!target) {
            chat_system(sender, "No player '" + who + "' (or more than one matches). /list shows who is online.");
            return true;
        }
        if (!chat_filter(sender, &text)) return true;
        log_line("chat: [%u] %s -> [%u] %s: %s", sender.id, sender.name.c_str(), target->id, target->name.c_str(), text.c_str());
        send_from(sender, target, otp::CK_PRIVATE, target->id, text);
        if (target != &sender) send_from(sender, &sender, otp::CK_PRIVATE, target->id, text);
        return true;
    }
    return false;
}

// ---- player lines ----
void chat_from_player(player_slot &sender, std::string text) {
    text = chat_clean(text);
    if (text.empty()) return;
    if (text[0] == '/') {
        size_t space = text.find(' ');
        std::string cmd = text.substr(1, space == std::string::npos ? std::string::npos : space - 1), args;
        if (space != std::string::npos) args = chat_clean(text.substr(space + 1));
        for (auto &c : cmd) c = (char)tolower((uint8_t)c);
        if (g_verbose) log_line("chat: [%u] %s command /%s %s", sender.id, sender.name.c_str(), cmd.c_str(), args.c_str());
        if (cmd.empty()) return;
        if (plugins_command(sender, cmd, args)) return;
        if (builtin_command(sender, cmd, args)) return;
        chat_system(sender, "Unknown command /" + cmd + ". /help lists the commands.");
        return;
    }
    if (chat_refused(sender)) return;
    if (!plugins_chat(sender, &text)) {
        if (g_verbose) log_line("chat: [%u] %s: (dropped by a plugin) %s", sender.id, sender.name.c_str(), text.c_str());
        return;
    }
    text = chat_clean(text);  // a plugin may have rewritten it
    if (text.empty() || !chat_filter(sender, &text)) return;
    log_line("chat: [%u] %s: %s", sender.id, sender.name.c_str(), text.c_str());
    send_from(sender, nullptr, otp::CK_PLAYER, 0, text);
}

void on_chat_send(player_slot &sender, const uint8_t *body, int body_len) {
    otp::chat_send_body head;
    if (body_len < (int)sizeof head) return;
    memcpy(&head, body, sizeof head);
    if (head.len == 0 || head.len > otp::MAX_CHAT || body_len < (int)sizeof head + head.len) return;
    send_msg(sender.addr, otp::CHAT_ACK, sender.id, &head.cid, 4);  // also for a repeat: the first ack may have been lost
    chat_state &state = g_chat[sender.id];
    if (state.last_cid && otp::seq_diff(head.cid, state.last_cid) <= 0) return;
    state.last_cid = head.cid;

    uint64_t now = now_ms();
    if (state.refill_ms) state.tokens += (double)(now - state.refill_ms) / RATE_REFILL_MS;
    if (state.tokens > RATE_BURST) state.tokens = RATE_BURST;
    state.refill_ms = now;
    std::string text((const char *)body + sizeof head, head.len);
    if (state.tokens < 1) {
        if (now - state.warned_ms >= 2000) chat_system(sender, "You are sending messages too fast.");
        state.warned_ms = now;
        log_line("chat: [%u] %s rate-limited", sender.id, sender.name.c_str());
        return;
    }
    state.tokens -= 1;
    if (text == state.last_text && now - state.last_text_ms < REPEAT_MS) {
        chat_system(sender, "You just sent that.");
        return;
    }
    state.last_text = text;
    state.last_text_ms = now;
    chat_from_player(sender, text);
}

void chat_player_left(const player_slot &gone) { g_chat.erase(gone.id); }

// ---- console ----
bool chat_cmd(const char *line) {
    char verb[16] = {};
    int rest_at = 0;
    sscanf(line, "%15s %n", verb, &rest_at);
    const char *rest = rest_at ? line + rest_at : "";
    if (!strcmp(verb, "say")) {
        if (!*rest) log_line("cmd: usage: say <text>");
        else chat_server(rest);
        return true;
    }
    if (!strcmp(verb, "mute") || !strcmp(verb, "unmute")) {
        char who[64] = {};
        if (verb[0] == 'u' && sscanf(rest, "%63s", who) == 1 && (key_id_ok(who) || strchr(who, '.'))) {  // they may be offline
            for (size_t i = 0; i < g_mutes.size(); i++)
                if (who == (g_mutes[i].key.empty() ? g_mutes[i].ip : g_mutes[i].key)) {
                    log_line("chat: unmuted %s (%s)", g_mutes[i].name.c_str(), who);
                    mod_log("unmute", g_mutes[i].name, who, "");
                    g_mutes.erase(g_mutes.begin() + i);
                    mutes_save();
                    for (auto &player : g_players)
                        if (player.used && (player.key_id == who || ip_str(player.addr) == who)) chat_system(player, "You can chat again.");
                    return true;
                }
            log_line("cmd: %s isn't muted (mutes lists them)", who);
            return true;
        }
        unsigned id = 0;
        int minutes = DEFAULT_MUTE_MIN;
        int got = sscanf(rest, "%u %d", &id, &minutes);
        player_slot *player = got >= 1 && id && id <= 0xffff ? find_player((uint16_t)id) : nullptr;
        if (!player) {
            log_line("cmd: usage: mute <player id> [minutes, 0 = until unmute] | unmute <player id, key or ip>");
            return true;
        }
        if (verb[0] == 'u') {
            size_t before = g_mutes.size();
            while (mute_entry *mute = find_mute(*player)) g_mutes.erase(g_mutes.begin() + (mute - g_mutes.data()));
            log_line("chat: unmuted %s (%zu entries)", player->name.c_str(), before - g_mutes.size());
            if (before != g_mutes.size()) {
                mutes_save();
                mod_log("unmute", player->name, player->key_id.empty() ? ip_str(player->addr) : player->key_id, "");
                chat_system(*player, "You can chat again.");
            }
            return true;
        }
        if (minutes < 0) minutes = DEFAULT_MUTE_MIN;
        mute_entry mute = {player->key_id, player->key_id.empty() ? ip_str(player->addr) : "", player->name,
                           minutes ? (long long)time(nullptr) + minutes * 60LL : 0};
        if (mute_entry *old = find_mute(*player)) *old = mute;
        else g_mutes.push_back(mute);
        mutes_save();
        log_line("chat: muted %s (%s) %s", player->name.c_str(), mute.key.empty() ? mute.ip.c_str() : mute.key.c_str(),
                 minutes ? (std::to_string(minutes) + " min").c_str() : "until unmute");
        mod_log("mute", player->name, mute.key.empty() ? mute.ip : mute.key, minutes ? std::to_string(minutes) + " min" : "until unmute");
        chat_system(*player, "An admin muted you " + mute_left(mute) + ".");
        return true;
    }
    if (!strcmp(verb, "mutes")) {
        prune_mutes();
        log_line("chat: %zu mutes", g_mutes.size());
        for (auto &mute : g_mutes)
            log_line("  %s %s (%s)", mute.name.c_str(), mute.key.empty() ? mute.ip.c_str() : mute.key.c_str(),
                     mute_left(mute).c_str());
        return true;
    }
    return false;
}
