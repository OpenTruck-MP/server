// The mod log (docs/04 "Admin"): who kicked, banned, muted or changed a role or the allowlist, and when. Added to the end of
// <layouts>\_modlog.txt, tab-separated: unix time, by, action, player, key or ip, details. The newest MODLOG_KEEP are also in
// memory, for the `modlog` command and the admin page. Single thread.
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <deque>

#include "../server.h"
#include "json.h"

constexpr size_t MODLOG_KEEP = 500, MODLOG_SHOW = 20;
constexpr long MODLOG_READ = 256 * 1024;  // how much of the file's end is read at the start

struct mod_entry {
    long long when;  // unix time
    std::string by, action, name, who, details;
};
static std::deque<mod_entry> g_entries;
static std::string g_actor = "server";

mod_actor::mod_actor(const std::string &who) : before(g_actor) { g_actor = who; }
mod_actor::~mod_actor() { g_actor = before; }

static std::string modlog_path() { return g_layout_dir + OT_SLASH "_modlog.txt"; }
static std::string field(const std::string &in) {
    std::string out;
    for (unsigned char c : in) out += c < 0x20 || c == 0x7f ? ' ' : (char)c;
    return out;
}
static void keep(const mod_entry &entry) {
    g_entries.push_back(entry);
    if (g_entries.size() > MODLOG_KEEP) g_entries.pop_front();
}
std::string when_str(long long when) {
    time_t at = (time_t)when;
    char text[32] = "?";
    if (tm *local = localtime(&at)) strftime(text, sizeof text, "%Y-%m-%d %H:%M", local);
    return text;
}

void mod_log(const char *action, const std::string &name, const std::string &who, const std::string &details) {
    mod_entry entry = {(long long)time(nullptr), field(g_actor), action, field(name), field(who), field(details)};
    keep(entry);
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    FILE *out = fopen(modlog_path().c_str(), "a");
    bool ok = out && fprintf(out, "%lld\t%s\t%s\t%s\t%s\t%s\n", entry.when, entry.by.c_str(), entry.action.c_str(), entry.name.c_str(),
                             entry.who.c_str(), entry.details.c_str()) > 0;
    if (out && fclose(out)) ok = false;
    if (!ok) log_line("mod log: cannot write %s", modlog_path().c_str());
}
void modlog_load() {
    FILE *in = fopen(modlog_path().c_str(), "rb");
    if (!in) return;
    fseek(in, 0, SEEK_END);
    long size = ftell(in);
    bool cut = size > MODLOG_READ;
    fseek(in, cut ? size - MODLOG_READ : 0, SEEK_SET);
    char line[2048];
    if (cut && !fgets(line, sizeof line, in)) line[0] = 0;  // the rest of a line
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\r\n")] = 0;
        std::string fields[6];
        size_t at = 0;
        std::string text = line;
        for (int i = 0; i < 6 && at <= text.size(); i++) {
            size_t end = i < 5 ? text.find('\t', at) : std::string::npos;
            fields[i] = text.substr(at, end == std::string::npos ? end : end - at);
            at = end == std::string::npos ? text.size() + 1 : end + 1;
        }
        long long when = atoll(fields[0].c_str());
        if (when > 0 && !fields[2].empty()) keep({when, fields[1], fields[2], fields[3], fields[4], fields[5]});
    }
    fclose(in);
}

static std::string lower(std::string text) {
    for (char &c : text) c = (char)tolower((unsigned char)c);
    return text;
}
// modlog [text]: the newest 20, or the newest 20 with this name, key, action or word in them
bool modlog_cmd(const char *line) {
    if (strncmp(line, "modlog", 6) || (line[6] && line[6] != ' ')) return false;
    std::string find = lower(line[6] ? line + 7 : "");
    std::vector<std::string> shown;
    for (auto it = g_entries.rbegin(); it != g_entries.rend() && shown.size() < MODLOG_SHOW; ++it) {
        std::string text = when_str(it->when) + " " + it->action + (it->name.empty() ? "" : " " + it->name) +
                           (it->who.empty() ? "" : " (" + it->who + ")") + (it->details.empty() ? "" : ": " + it->details) + ", by " + it->by;
        if (lower(text).find(find) != std::string::npos) shown.push_back(text);
    }
    if (shown.empty()) log_line("mod log: nothing%s", find.empty() ? " yet" : (" about '" + find + "'").c_str());
    else log_line("mod log: the newest %zu, older ones are in %s", shown.size(), modlog_path().c_str());
    for (size_t i = shown.size(); i-- > 0;) log_line("  %s", shown[i].c_str());
    return true;
}
std::string modlog_json() {  // newest first
    std::string json = "[";
    for (auto it = g_entries.rbegin(); it != g_entries.rend(); ++it)
        json += (json.size() > 1 ? "," : "") + std::string("{\"when\":") + json_int(it->when) + ",\"by\":" + json_str(it->by) +
                ",\"action\":" + json_str(it->action) + ",\"name\":" + json_str(it->name) + ",\"who\":" + json_str(it->who) +
                ",\"details\":" + json_str(it->details) + "}";
    return json + "]";
}
