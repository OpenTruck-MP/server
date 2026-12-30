// Allowlist (--allowlist on, docs/04 "Allowlist"): only players whose key is in <layouts>\_allowlist.txt get in. Checked when
// the key is proven, so it needs --auth required. The file can be edited while the server runs. Single thread.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <map>

#include "../server.h"

bool g_allowlist_on = false;
static std::map<std::string, std::string> g_allowed;  // key id -> name, only there so the host knows who it is
static std::string g_file_text;                       // what g_allowed was read from

static std::string allowlist_path() { return g_layout_dir + OT_SLASH "_allowlist.txt"; }
static bool read_file(std::string *text) {
    FILE *in = fopen(allowlist_path().c_str(), "r");
    if (!in) return false;
    char part[4096];
    for (size_t n; text->size() < 1000000 && (n = fread(part, 1, sizeof part, in)) > 0;) text->append(part, n);
    fclose(in);
    return true;
}
// "<key id> [name]" per line, # = comment.
static std::map<std::string, std::string> parse(const std::string &text) {
    std::map<std::string, std::string> allowed;
    size_t at = text.compare(0, 3, "\xef\xbb\xbf") ? 0 : 3;  // Notepad's BOM
    for (int line_no = 1; at < text.size(); line_no++) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && isspace((unsigned char)line.back())) line.pop_back();
        size_t start = line.find_first_not_of(" \t");
        if (start == std::string::npos || line[start] == '#') continue;
        size_t key_end = line.find_first_of(" \t", start), name = line.find_first_not_of(" \t", key_end);
        std::string key = line.substr(start, key_end == std::string::npos ? key_end : key_end - start);
        for (auto &c : key) c = (char)tolower((unsigned char)c);
        if (key_id_ok(key)) allowed[key] = name == std::string::npos ? "" : line.substr(name);
        else log_line("allowlist: line %d ignored, it needs a key (16 hex digits)", line_no);
    }
    return allowed;
}
static void allowlist_save() {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    std::string tmp = allowlist_path() + ".tmp";
    FILE *out = fopen(tmp.c_str(), "w");
    if (!out) {
        log_line("allowlist: cannot write %s", tmp.c_str());
        return;
    }
    fprintf(out, "# opentruck allowlist: <player key> <name>, one per line (the server writes this file again on allow / disallow)\n");
    fprintf(out, "# this server is on opentruck.xyz/map too, --public-map off takes it down\n");
    for (auto &entry : g_allowed) fprintf(out, "%s %s\n", entry.first.c_str(), entry.second.c_str());
    bool ok = !ferror(out);
    fclose(out);
    if (!ok || !MoveFileExA(tmp.c_str(), allowlist_path().c_str(), MOVEFILE_REPLACE_EXISTING)) {
        log_line("allowlist: cannot write %s", allowlist_path().c_str());
        DeleteFileA(tmp.c_str());
    }
}

bool allowlist_ok(const std::string &key) { return !g_allowlist_on || g_allowed.count(key); }
std::string allowlist_refusal(const std::string &key) {
    return "this server is private. Ask the host to add your player key: " + key;
}
static void remove_others() {  // whoever is on but not on the list anymore
    for (auto &player : g_players)
        if (player.used && !allowlist_ok(player.key_id) && !allowlist_ok(player.login_key)) kick_player(player, otp::RM_KICKED, "you were taken off this server's allowlist");
}

void allowlist_load() {
    if (read_file(&g_file_text)) g_allowed = parse(g_file_text);
    if (g_allowlist_on || !g_allowed.empty())
        log_line("allowlist: %s, %zu players in %s", g_allowlist_on ? "on" : "off (--allowlist on)", g_allowed.size(), allowlist_path().c_str());
    if (g_allowlist_on && g_allowed.empty()) log_line("allowlist: it's empty, so nobody can join. Add players with: allow <key> [name]");
}
void allowlist_tick() {
    static uint64_t s_next_ms;
    static std::string s_pending;
    uint64_t now = now_ms();
    if (now < s_next_ms) return;
    s_next_ms = now + 2000;
    std::string text;
    if (!read_file(&text) || text == g_file_text) return;  // a deleted file changes nothing
    if (text != s_pending) {  // wait until it reads the same twice: an editor may be halfway through writing it
        s_pending = text;
        return;
    }
    g_file_text = text;
    std::map<std::string, std::string> allowed = parse(text);
    if (allowed == g_allowed) return;  // our own allowlist_save
    g_allowed = allowed;
    log_line("allowlist: the file changed, %zu players", g_allowed.size());
    remove_others();
}

// allow | allow <player id or key> [name] | disallow <player id or key>
bool allowlist_cmd(const char *line) {
    char verb[16] = {}, who[64] = {};
    int name_at = 0;
    int count = sscanf(line, "%15s %63s %n", verb, who, &name_at);
    bool add = !strcmp(verb, "allow");
    if (!add && strcmp(verb, "disallow")) return false;
    if (count < 2) {
        if (!add) log_line("cmd: usage: disallow <player id or key>");
        else {
            log_line("allowlist: %s, %zu players", g_allowlist_on ? "on" : "off (--allowlist on)", g_allowed.size());
            for (auto &entry : g_allowed) log_line("  %s %s", entry.first.c_str(), entry.second.c_str());
        }
        return true;
    }
    std::string key = who, name = name_at ? line + name_at : "";
    for (auto &c : key) c = (char)tolower((unsigned char)c);
    if (!key_id_ok(key)) {
        char *end = nullptr;
        unsigned long id = strtoul(who, &end, 10);
        player_slot *player = !*end && id && id <= 0xffff ? find_player((uint16_t)id) : nullptr;
        if (!player || player->key_id.empty()) {
            log_line("cmd: %s: no player with id or key '%s' (players lists them, a key is 16 hex digits)", verb, who);
            return true;
        }
        key = player->key_id;
        if (name.empty()) name = player->name;
    }
    if (add) {
        g_allowed[key] = name;
        mod_log("allow", name, key, "");
        log_line("allowlist: added %s %s%s", key.c_str(), name.c_str(), g_allowlist_on ? "" : " (the list is off, start with --allowlist on)");
    } else if (g_allowed.count(key)) {
        mod_log("disallow", g_allowed[key], key, "");
        g_allowed.erase(key);
        log_line("allowlist: removed %s", key.c_str());
    } else {
        log_line("cmd: %s isn't on the allowlist", key.c_str());
        return true;
    }
    allowlist_save();
    remove_others();
    return true;
}
