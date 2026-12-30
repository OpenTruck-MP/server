// Shared ban lists (docs/04 "Shared ban lists"): <layouts>\_shared_bans.txt names lists on the web that this server follows, and
// `banlist export` writes our own bans in the same format. A list has player keys only, "<key> [reason]" per line. Lists are read
// again every REFRESH_MS, and the last copy is kept in a file for when a site is down. Who has a role here, or is on an `ignore`
// line, isn't affected. Single thread, the requests go through web.h.
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <map>

#include "../server.h"
#include "../list_file.h"
#include "../web.h"

constexpr uint64_t REFRESH_MS = 30 * 60000, RETRY_MS = 5 * 60000;
constexpr size_t MAX_LISTS = 20, MAX_KEYS = 20000, MAX_REASON = 120;
constexpr const char *HEAD = "# Ban lists this server follows, one https:// address per line.\n# ignore <player key>   this player may play here anyway\n";

struct ban_list {
    std::map<std::string, std::string> keys;  // -> reason
    uint64_t next_ms = 0;
    bool asking = false, failed = false, had = false;  // had: there is a copy, new or from the last run
};
static list_file g_file{"_shared_bans.txt"};
static std::map<std::string, ban_list> g_lists;  // by address
static std::vector<std::string> g_ignored;
static bool g_save_copy;

static std::string copy_path() { return g_layout_dir + OT_SLASH "_shared_bans_copy.txt"; }
static bool write_file(const std::string &path, const std::string &text) {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    std::string tmp = path + ".tmp";
    FILE *out = fopen(tmp.c_str(), "wb");
    bool ok = out && fwrite(text.data(), 1, text.size(), out) == text.size();
    if (out) ok = !fclose(out) && ok;
    if (ok && MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    log_line("ban lists: cannot write %s", path.c_str());
    DeleteFileA(tmp.c_str());
    return false;
}
static std::string lower(std::string text) {
    for (auto &c : text) c = (char)tolower((unsigned char)c);
    return text;
}
static std::string word(std::string *rest) {  // takes the first word off
    size_t end = std::min(rest->find_first_of(" \t"), rest->size());
    std::string first = rest->substr(0, end);
    size_t next = rest->find_first_not_of(" \t", end);
    *rest = next == std::string::npos ? "" : rest->substr(next);
    return first;
}
static std::string short_reason(const std::string &in) {
    std::string out = chat_clean(in);
    if (out.size() <= MAX_REASON) return out;
    size_t len = MAX_REASON;
    while (len && ((unsigned char)out[len] & 0xc0) == 0x80) len--;
    return out.substr(0, len);
}
// false = not a ban list, like the page a site shows for a wrong address
static bool parse_list(const std::string &text, std::map<std::string, std::string> *keys) {
    list_file lines{""};
    lines.text = text;
    size_t bad = 0;
    for (auto &[line_no, line] : lines.lines()) {
        std::string rest = line, key = lower(word(&rest));
        if (!key_id_ok(key)) bad++;
        else if (keys->size() < MAX_KEYS) (*keys)[key] = short_reason(rest);
    }
    return !bad || keys->size() > bad;
}

static bool ignored(const std::string &key) { return std::find(g_ignored.begin(), g_ignored.end(), key) != g_ignored.end() || key_has_role(key); }
const ban_entry *shared_ban_match(const std::string &key) {
    static ban_entry s_ban;
    if (key.empty()) return nullptr;
    for (auto &[url, list] : g_lists) {
        auto found = list.keys.find(key);
        if (found == list.keys.end()) continue;
        if (ignored(key)) return nullptr;
        log_line("ban lists: key %s is on %s", key.c_str(), url.c_str());
        s_ban = ban_entry();
        s_ban.key = key;
        s_ban.reason = "you're on a ban list this server uses" + (found->second.empty() ? "" : ": " + found->second);
        return &s_ban;
    }
    return nullptr;
}
static void remove_listed() {
    for (auto &player : g_players)
        if (player.used)
            if (const ban_entry *ban = ban_match("", "", player.key_id, player.login_key)) {
                mod_log("ban list", player.name, player.key_id, ban->reason);
                kick_player(player, otp::RM_BANNED, ban->reason);
            }
}

static void use() {  // g_file.text -> g_lists, keeping what is known about the lists that stay
    std::map<std::string, ban_list> lists;
    g_ignored.clear();
    for (auto &[line_no, line] : g_file.lines()) {
        std::string rest = line, first = word(&rest), err;
        web_url url;
        if (lower(first) == "ignore") {
            std::string key = lower(word(&rest));
            if (key_id_ok(key)) g_ignored.push_back(key);
            else log_line("ban lists: line %d ignored, it needs a key (16 hex digits)", line_no);
        } else if (!rest.empty() || !web_url_parse(first, &url, &err)) {
            log_line("ban lists: line %d ignored, it needs an address or: ignore <key>", line_no);
        } else if (lists.size() >= MAX_LISTS) {
            log_line("ban lists: line %d ignored, %zu lists is the most", line_no, MAX_LISTS);
        } else {
            auto known = g_lists.find(first);
            lists[first] = known == g_lists.end() ? ban_list() : known->second;
        }
    }
    g_lists.swap(lists);
}
static void save_copies() {
    std::string text = "# The last copy of the ban lists in _shared_bans.txt, for when a site is down. The server writes this file\n";
    for (auto &[url, list] : g_lists) {
        if (!list.had) continue;
        text += "list " + url + "\n";
        for (auto &[key, reason] : list.keys) text += key + (reason.empty() ? "" : " " + reason) + "\n";
    }
    write_file(copy_path(), text);
}
static void load_copies() {
    list_file copy{"_shared_bans_copy.txt"};
    if (!copy.load()) return;
    ban_list *list = nullptr;
    for (auto &[line_no, line] : copy.lines()) {
        std::string rest = line, first = word(&rest);
        if (first == "list") {
            auto known = g_lists.find(rest);
            list = known == g_lists.end() ? nullptr : &known->second;
            if (list) list->had = true;
        } else if (list && key_id_ok(first)) {
            list->keys[first] = short_reason(rest);
        }
    }
}

static void answered(const std::string &address, const web_reply &reply) {
    auto at = g_lists.find(address);
    if (at == g_lists.end()) return;  // taken out meanwhile
    ban_list &list = at->second;
    list.asking = false;
    list.next_ms = now_ms() + REFRESH_MS;
    std::map<std::string, std::string> keys;
    std::string why = !reply.err.empty() ? reply.err : reply.status != 200 ? "the site answered " + std::to_string(reply.status) : "";
    if (why.empty() && !parse_list(reply.body, &keys)) why = "that isn't a ban list";
    if (!why.empty()) {
        list.next_ms = now_ms() + RETRY_MS;
        if (!list.failed) log_line("ban lists: %s: %s. %s", address.c_str(), why.c_str(), list.had ? "The last copy stays in use" : "It's tried again every 5 minutes");
        list.failed = true;
        return;
    }
    if (!list.had || list.failed || keys != list.keys) log_line("ban lists: %zu players on %s", keys.size(), address.c_str());
    bool changed = !list.had || keys != list.keys;
    list.failed = false;
    list.had = true;
    if (!changed) return;
    list.keys.swap(keys);
    g_save_copy = true;
    remove_listed();
}
static void ask(const std::string &address, ban_list *list) {
    web_url url;
    std::string err;
    if (!web_url_parse(address, &url, &err)) return;
    web_request request;
    request.owner = "ban lists";
    request.method = "GET";
    request.url = address;
    request.sites = {"*"};                                               // after a redirect: https and out on the internet
    request.own_sites = {url.host + ":" + std::to_string(url.port)};     // the host wrote this one down, so their own network is fine
    list->asking = true;
    web_start(request, [address](const web_reply &reply) { answered(address, reply); });
}

void shared_bans_load() {
    if (!g_file.load()) return;
    use();
    load_copies();
    size_t keys = 0;
    for (auto &entry : g_lists) keys += entry.second.keys.size();
    log_line("ban lists: %zu lists in %s, %zu players from the last time", g_lists.size(), g_file.path().c_str(), keys);
    if (!web_available()) log_line("ban lists: this server was built without web requests, so they can't be read");
}
void shared_bans_tick() {
    if (g_file.changed()) {
        use();
        log_line("ban lists: the file changed, %zu lists", g_lists.size());
        remove_listed();
    }
    if (g_lists.empty()) return;
    web_poll();
    uint64_t now = now_ms();
    for (auto &[address, list] : g_lists)
        if (!list.asking && now >= list.next_ms && web_available()) ask(address, &list);
    if (g_save_copy) save_copies();
    g_save_copy = false;
}

static bool edit_file(const std::string &text) {
    if (!write_file(g_file.path(), text)) return false;
    g_file.text = text;
    g_file.found = true;
    use();
    remove_listed();
    return true;
}
static void export_bans() {
    std::string text = "# opentruck ban list: <player key> <reason>\n";
    size_t count = 0;
    long long now = (long long)time(nullptr);
    for (auto &ban : g_bans) {
        if (ban.key.empty() || (ban.until && now >= ban.until)) continue;
        std::string reason = short_reason(ban.reason);
        for (auto &c : reason)
            if (c == '#') c = ' ';  // it would start a comment
        text += ban.key + (reason.empty() ? "" : " " + reason) + "\n";
        count++;
    }
    std::string path = g_layout_dir + OT_SLASH "ban_list.txt";
    if (write_file(path, text)) log_line("ban lists: %zu bans written to %s. It has keys and reasons, no names or addresses", count, path.c_str());
}
// banlist | banlist add|remove <address> | banlist ignore <key> | banlist update | banlist export
bool shared_bans_cmd(const char *line) {
    std::string rest = line;
    if (word(&rest) != "banlist") return false;
    std::string verb = word(&rest), what = word(&rest), err;
    web_url url;
    if (verb.empty()) {
        log_line("ban lists: %zu", g_lists.size());
        for (auto &[address, list] : g_lists)
            log_line("  %s: %s%s", address.c_str(), list.had ? (std::to_string(list.keys.size()) + " players").c_str() : "not read yet", list.failed ? ", the site doesn't answer right" : "");
        for (auto &key : g_ignored) log_line("  %s may play here anyway", key.c_str());
    } else if (verb == "add" && !what.empty() && rest.empty()) {
        if (!web_url_parse(what, &url, &err)) log_line("ban lists: %s", err.c_str());
        else if (g_lists.count(what)) log_line("ban lists: this server follows that one already");
        else if (g_lists.size() >= MAX_LISTS) log_line("ban lists: %zu is the most", MAX_LISTS);
        else {
            std::string text = g_file.text.empty() ? HEAD : g_file.text;
            if (text.back() != '\n') text += '\n';
            if (edit_file(text + what + "\n")) {
                mod_log("ban list add", "", "", what);
                log_line("ban lists: added %s", what.c_str());
            }
        }
    } else if (verb == "remove" && !what.empty() && rest.empty()) {
        if (!g_lists.count(what)) {
            log_line("ban lists: this server doesn't follow that one");
            return true;
        }
        std::string text;
        int line_no = 0;
        std::vector<int> drop;
        for (auto &[number, entry] : g_file.lines())
            if (entry == what) drop.push_back(number);
        for (size_t at = 0; at < g_file.text.size();) {
            size_t end = std::min(g_file.text.find('\n', at), g_file.text.size() - 1) + 1;
            if (std::find(drop.begin(), drop.end(), ++line_no) == drop.end()) text += g_file.text.substr(at, end - at);
            at = end;
        }
        if (edit_file(text)) {
            mod_log("ban list remove", "", "", what);
            log_line("ban lists: removed %s", what.c_str());
            g_save_copy = true;
            save_copies();
        }
    } else if (verb == "ignore" && key_id_ok(lower(what)) && rest.empty()) {
        std::string text = g_file.text.empty() ? HEAD : g_file.text, key = lower(what);
        if (text.back() != '\n') text += '\n';
        if (std::find(g_ignored.begin(), g_ignored.end(), key) != g_ignored.end()) log_line("ban lists: %s may play here already", key.c_str());
        else if (edit_file(text + "ignore " + key + "\n")) {
            mod_log("ban list ignore", "", key, "");
            log_line("ban lists: %s may play here now", key.c_str());
        }
    } else if (verb == "update" && what.empty()) {
        for (auto &entry : g_lists) entry.second.next_ms = 0, entry.second.failed = false;
        log_line("ban lists: reading %zu lists", g_lists.size());
    } else if (verb == "export" && what.empty()) {
        export_bans();
    } else {
        log_line("cmd: usage: banlist | banlist add|remove <address> | banlist ignore <player key> | banlist update | banlist export");
    }
    return true;
}
