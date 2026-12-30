// Player reports (docs/04 "Reports"): /report <player> <reason> in chat. Kept in <layouts>\_reports.txt with the newest chat
// lines of the reported player. Online players whose role may `server.reports` are told, and can use /reports. The console has
// reports / report, the admin page a list. Single thread.
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../server.h"
#include "json.h"

constexpr size_t REPORTS_KEEP = 300, REPORT_LINES = 10, OPEN_PER_PLAYER = 5, REPORTS_SHOW = 10;
constexpr long long REPORT_WAIT_SECS = 60, LEFT_SECS = 1800;  // a player who left can be reported for half an hour
static const char *const STAFF = "server.reports";

struct report {
    uint32_t id;
    long long when;
    std::string by, by_who, name, who;  // who: the key, or the IP of a player without one
    bool has_pos;
    double x, z;  // where the reported player was
    std::string reason;
    long long closed;  // 0 = open
    std::string closed_by, note;
    std::vector<std::pair<long long, std::string>> lines;  // their chat, oldest first: unix ms, text
};
static std::vector<report> g_reports;
static uint32_t g_next_id = 1;

static std::string key_or_ip(const player_slot &player) { return player.key_id.empty() ? ip_str(player.addr) : player.key_id; }
static std::string reports_path() { return g_layout_dir + OT_SLASH "_reports.txt"; }
static void reports_save() {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    std::string tmp = reports_path() + ".tmp";
    FILE *out = fopen(tmp.c_str(), "w");
    if (!out) {
        log_line("reports: cannot write %s", tmp.c_str());
        return;
    }
    fprintf(out, "# opentruck reports, tab-separated: report id unix_time by by_key name key x z reason closed_time closed_by note\n"
                 "# and under each one that player's chat: line unix_ms text\n");
    for (auto &r : g_reports) {
        fprintf(out, "report\t%u\t%lld\t%s\t%s\t%s\t%s\t", r.id, r.when, r.by.c_str(), r.by_who.c_str(), r.name.c_str(), r.who.c_str());
        if (r.has_pos) fprintf(out, "%.0f\t%.0f", r.x, r.z);
        else fprintf(out, "-\t-");
        fprintf(out, "\t%s\t%lld\t%s\t%s\n", r.reason.c_str(), r.closed, r.closed_by.c_str(), r.note.c_str());
        for (auto &line : r.lines) fprintf(out, "line\t%lld\t%s\n", line.first, line.second.c_str());
    }
    bool ok = !ferror(out);
    if (fclose(out)) ok = false;
    if (!ok || !MoveFileExA(tmp.c_str(), reports_path().c_str(), MOVEFILE_REPLACE_EXISTING)) {
        log_line("reports: cannot write %s", reports_path().c_str());
        DeleteFileA(tmp.c_str());
    }
}
static size_t open_count() {
    size_t count = 0;
    for (auto &r : g_reports) count += !r.closed;
    return count;
}
int reports_open() { return (int)open_count(); }
void reports_load() {
    FILE *in = fopen(reports_path().c_str(), "r");
    if (!in) return;
    char line[2048];
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\r\n")] = 0;
        std::vector<std::string> f;
        std::string text = line;
        for (size_t at = 0; at <= text.size();) {
            size_t end = std::min(text.find('\t', at), text.size());
            f.push_back(text.substr(at, end - at));
            at = end + 1;
        }
        if (f[0] == "report" && f.size() == 13) {
            report r = {(uint32_t)strtoul(f[1].c_str(), nullptr, 10), atoll(f[2].c_str()), f[3], f[4], f[5], f[6], f[7] != "-",
                        atof(f[7].c_str()), atof(f[8].c_str()), f[9], atoll(f[10].c_str()), f[11], f[12], {}};
            if (!r.id) continue;
            if (r.id >= g_next_id) g_next_id = r.id + 1;
            g_reports.push_back(r);
        } else if (f[0] == "line" && f.size() == 3 && !g_reports.empty()) {
            g_reports.back().lines.push_back({atoll(f[1].c_str()), f[2]});
        }
    }
    fclose(in);
    if (!g_reports.empty()) log_line("reports: %zu open, %zu in %s", open_count(), g_reports.size(), reports_path().c_str());
}

static std::string one_line(const report &r) {
    return "#" + std::to_string(r.id) + " " + r.name + ": " + r.reason + " (from " + r.by + ", " + when_str(r.when) + ")";
}
static bool close_report(uint32_t id, const std::string &by, const std::string &note, std::string *err) {
    for (auto &r : g_reports) {
        if (r.id != id) continue;
        if (r.closed) {
            *err = "report #" + std::to_string(id) + " is closed already, by " + r.closed_by;
            return false;
        }
        r.closed = (long long)time(nullptr);
        r.closed_by = by;
        r.note = chat_clean(note);
        reports_save();
        log_line("report #%u about %s closed by %s%s%s", r.id, r.name.c_str(), by.c_str(), r.note.empty() ? "" : ": ", r.note.c_str());
        mod_log("report closed", r.name, r.who, "#" + std::to_string(r.id) + " " + r.reason + (r.note.empty() ? "" : ", note: " + r.note));
        for (auto &player : g_players)
            if (player.used && key_or_ip(player) == r.by_who) chat_system(player, "Your report about " + r.name + " was looked at.");
        return true;
    }
    *err = "no report #" + std::to_string(id);
    return false;
}

// /report <player> <reason>
void report_from_player(player_slot &sender, const std::string &args) {
    size_t space = args.find(' ');
    std::string query = args.substr(0, space), reason = space == std::string::npos ? "" : chat_clean(args.substr(space + 1));
    if (query.empty() || reason.empty()) {
        chat_system(sender, "Usage: /report <player name or id> <what they did>. The people who run this server read it.");
        return;
    }
    report r = {};
    uint16_t about = 0;
    if (player_slot *player = chat_find_player(query)) {
        if (player == &sender) {
            chat_system(sender, "You can't report yourself.");
            return;
        }
        about = player->id;
        r.name = player->name, r.who = key_or_ip(*player);
        r.has_pos = player->have_state, r.x = player->pos[0], r.z = player->pos[2];
    } else if (!activity_find_left(query, LEFT_SECS, &about, &r.name, &r.who)) {
        chat_system(sender, "No player '" + query + "' (or more than one matches). /list shows who is online, with ids.");
        return;
    }
    r.when = (long long)time(nullptr);
    r.by = sender.name, r.by_who = key_or_ip(sender), r.reason = reason;
    size_t mine = 0;
    for (auto &other : g_reports) {
        if (other.by_who != r.by_who) continue;
        if (!other.closed && other.who == r.who) {
            chat_system(sender, "You already reported " + other.name + ", nobody has looked at it yet.");
            return;
        }
        if (r.when - other.when < REPORT_WAIT_SECS && r.when >= other.when) {
            chat_system(sender, "You just sent a report. Wait a minute before the next one.");
            return;
        }
        mine += !other.closed;
    }
    if (mine >= OPEN_PER_PLAYER) {
        chat_system(sender, "You have " + std::to_string(mine) + " reports nobody has looked at yet, wait for those first.");
        return;
    }
    if (g_reports.size() >= REPORTS_KEEP) {  // the oldest closed one makes room
        size_t i = 0;
        while (i < g_reports.size() && !g_reports[i].closed) i++;
        if (i == g_reports.size()) {
            log_line("reports: full, %zu are open. Close some, players can't send more", g_reports.size());
            chat_system(sender, "This server can't take more reports right now.");
            return;
        }
        g_reports.erase(g_reports.begin() + i);
    }
    r.id = g_next_id++;
    r.lines = activity_chat_lines(about, r.name, sender.id, REPORT_LINES);
    g_reports.push_back(r);
    reports_save();
    log_line("report #%u: [%u] %s (%s) reports %s (%s): %s", r.id, sender.id, r.by.c_str(), r.by_who.c_str(), r.name.c_str(), r.who.c_str(), reason.c_str());
    chat_system(sender, "Your report about " + r.name + " was sent.");
    for (auto &player : g_players)
        if (player.used && player.id != sender.id && player_can(player, STAFF)) {
            chat_system(player, "Report #" + std::to_string(r.id) + ": " + r.by + " reports " + r.name + ": " + reason);
        }
}

// /reports | /reports close <number> [note], for roles that may server.reports. false = they may not
bool reports_from_player(player_slot &sender, const std::string &args) {
    if (!player_can(sender, STAFF)) return false;
    unsigned id = 0;
    int note_at = 0;
    if (sscanf(args.c_str(), "close %u %n", &id, &note_at) >= 1) {
        std::string by = sender.name + " (" + key_or_ip(sender) + ")", err;
        mod_actor acting(by);
        bool ok = close_report(id, by, note_at ? args.substr(note_at) : "", &err);
        chat_system(sender, ok ? "Report #" + std::to_string(id) + " closed." : "Can't: " + err + ".");
        return true;
    }
    if (!args.empty()) {
        chat_system(sender, "Usage: /reports or /reports close <number> [note]");
        return true;
    }
    size_t open = open_count(), shown = 0;
    chat_system(sender, open ? std::to_string(open) + " open. Close one with /reports close <number> [note]" : "No open reports.");
    for (size_t i = g_reports.size(); i-- > 0 && shown < REPORTS_SHOW;)
        if (!g_reports[i].closed) chat_system(sender, one_line(g_reports[i])), shown++;
    return true;
}

// reports [all] | report <number> | report close <number> [note]
bool reports_cmd(const char *line, const std::string &by) {
    char verb[16] = {}, arg[16] = {};
    unsigned id = 0;
    int note_at = 0;
    sscanf(line, "%15s %15s %u %n", verb, arg, &id, &note_at);
    if (!strcmp(verb, "reports")) {
        bool all = !strcmp(arg, "all");
        log_line("reports: %zu open%s", open_count(), all ? "" : ", `reports all` has the closed ones too");
        for (auto &r : g_reports)
            if (all || !r.closed) log_line("  %s%s", one_line(r).c_str(), r.closed ? (", closed by " + r.closed_by).c_str() : "");
        return true;
    }
    if (strcmp(verb, "report")) return false;
    std::string err;
    if (!strcmp(arg, "close") && id) {
        if (!close_report(id, by, note_at ? line + note_at : "", &err)) log_line("cmd: %s", err.c_str());
        return true;
    }
    id = (unsigned)strtoul(arg, nullptr, 10);
    if (!id) {
        log_line("cmd: usage: reports [all] | report <number> | report close <number> [note]");
        return true;
    }
    for (auto &r : g_reports)
        if (r.id == id) {
            log_line("report %s", one_line(r).c_str());
            log_line("  about %s, from %s", r.who.c_str(), r.by_who.c_str());
            if (r.has_pos) log_line("  they were at (%.0f, %.0f)", r.x, r.z);
            for (auto &said : r.lines) log_line("  %s %s: %s", when_str(said.first / 1000).c_str(), r.name.c_str(), said.second.c_str());
            if (r.lines.empty()) log_line("  they didn't write anything in chat");
            if (r.closed) log_line("  closed %s by %s%s%s", when_str(r.closed).c_str(), r.closed_by.c_str(), r.note.empty() ? "" : ": ", r.note.c_str());
            return true;
        }
    log_line("cmd: no report #%u", id);
    return true;
}
std::string reports_json() {  // newest first
    std::string json = "[";
    for (auto it = g_reports.rbegin(); it != g_reports.rend(); ++it) {
        json += (json.size() > 1 ? "," : "") + std::string("{\"id\":") + json_int(it->id) + ",\"when\":" + json_int(it->when) + ",\"by\":" + json_str(it->by) +
                ",\"by_who\":" + json_str(it->by_who) + ",\"name\":" + json_str(it->name) + ",\"who\":" + json_str(it->who) + ",\"reason\":" + json_str(it->reason);
        if (it->has_pos) json += ",\"x\":" + json_num(it->x) + ",\"z\":" + json_num(it->z);
        json += ",\"closed\":" + json_int(it->closed) + ",\"closed_by\":" + json_str(it->closed_by) + ",\"note\":" + json_str(it->note) + ",\"lines\":[";
        for (size_t i = 0; i < it->lines.size(); i++)
            json += (i ? "," : "") + std::string("{\"t\":") + json_int(it->lines[i].first) + ",\"text\":" + json_str(it->lines[i].second) + "}";
        json += "]}";
    }
    return json + "]";
}
