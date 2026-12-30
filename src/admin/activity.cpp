// What the admin page shows as history (docs/04 "Admin"): the newest log lines, chat lines and sessions (joins and leaves),
// kept in memory only, plus the server's packet counters. Single thread.
#include <string.h>
#include <time.h>
#include <deque>

#include "../server.h"
#include "json.h"

uint64_t g_net_out_packets, g_net_out_bytes, g_net_in_packets, g_net_in_bytes;

constexpr size_t LOG_KEEP = 1000, CHAT_KEEP = 300, SESSIONS_KEEP = 200;

struct log_entry {
    uint64_t seq;
    long long t;  // unix ms
    std::string text;
};
struct chat_entry {
    uint64_t seq;
    long long t;
    uint8_t kind;  // otp::chat_kind
    uint16_t from, to;
    std::string name, text;
};
struct session_entry {
    uint16_t id;
    std::string name, ip, key;
    long long joined, left;  // unix ms; left 0 = still on
    int reason = -1;         // otp::RM_* once left
};
static std::deque<log_entry> g_log;
static std::deque<chat_entry> g_chat_lines;
static std::deque<session_entry> g_sessions;
static uint64_t g_log_seq, g_chat_seq;
static uint32_t g_joins, g_peak;

static long long unix_ms() { return plat_unix_ms(); }

void activity_log(const char *line) {
    g_log.push_back({++g_log_seq, unix_ms(), line});
    if (g_log.size() > LOG_KEEP) g_log.pop_front();
}
void activity_chat(uint8_t kind, uint16_t from, uint16_t to, const std::string &name, const std::string &text) {
    g_chat_lines.push_back({++g_chat_seq, unix_ms(), kind, from, to, name, text});
    if (g_chat_lines.size() > CHAT_KEEP) g_chat_lines.pop_front();
}
void activity_join(const player_slot &player) {
    g_joins++;
    uint32_t online = 0;
    for (auto &other : g_players) online += other.used;
    if (online > g_peak) g_peak = online;
    g_sessions.push_back({player.id, player.name, ip_str(player.addr), player.key_id, unix_ms(), 0});
    if (g_sessions.size() > SESSIONS_KEEP) g_sessions.pop_front();
}
void activity_leave(const player_slot &player, uint8_t reason) {
    for (auto it = g_sessions.rbegin(); it != g_sessions.rend(); ++it)
        if (it->id == player.id && !it->left) {
            it->left = unix_ms();
            it->reason = reason;
            it->key = player.key_id;  // the key is proven after the join
            it->ip = ip_str(player.addr);
            return;
        }
}
std::vector<std::pair<long long, std::string>> activity_chat_lines(uint16_t from, const std::string &name, uint16_t reader, size_t count) {
    std::vector<std::pair<long long, std::string>> out;
    player_slot *slot = find_player(reader);
    uint16_t group = slot ? groups_id(*slot) : 0;
    for (auto it = g_chat_lines.rbegin(); it != g_chat_lines.rend() && out.size() < count; ++it)
        if (it->from == from && it->name == name && (it->kind == otp::CK_PLAYER || (it->kind == otp::CK_PRIVATE && it->to == reader) ||
                                                      (it->kind == CHAT_GROUP && group && it->to == group)))
            out.insert(out.begin(), {it->t, it->text});
    return out;
}
bool activity_find_left(const std::string &query, long long secs, uint16_t *id, std::string *name, std::string *who) {
    const session_entry *found = nullptr;
    bool exact = false, two = false;
    for (auto it = g_sessions.rbegin(); it != g_sessions.rend(); ++it) {
        if (!it->left || unix_ms() - it->left > secs * 1000 || _strnicmp(it->name.c_str(), query.c_str(), query.size())) continue;
        bool whole = it->name.size() == query.size();
        const std::string &is = it->key.empty() ? it->ip : it->key;
        if (found && exact == whole) two |= is != (found->key.empty() ? found->ip : found->key);
        else if (!found || whole) found = &*it, exact = whole, two = false;
    }
    if (!found || two) return false;
    *id = found->id, *name = found->name, *who = found->key.empty() ? found->ip : found->key;
    return true;
}
uint64_t activity_log_seq() { return g_log_seq; }
void activity_counts(uint32_t *joins, uint32_t *peak) {
    *joins = g_joins;
    *peak = g_peak;
}

std::string activity_log_json(uint64_t after) {
    std::string json = "[";
    for (auto &entry : g_log) {
        if (entry.seq <= after) continue;
        if (json.size() > 1) json += ",";
        json += "{\"seq\":" + json_int((long long)entry.seq) + ",\"t\":" + json_int(entry.t) + ",\"text\":" + json_str(entry.text) + "}";
    }
    return json + "]";
}
std::string activity_chat_json(uint64_t after) {
    std::string json = "[";
    for (auto &entry : g_chat_lines) {
        if (entry.seq <= after) continue;
        if (json.size() > 1) json += ",";
        json += "{\"seq\":" + json_int((long long)entry.seq) + ",\"t\":" + json_int(entry.t) + ",\"kind\":" + json_int(entry.kind) +
                ",\"from\":" + json_int(entry.from) + ",\"to\":" + json_int(entry.to) + ",\"name\":" + json_str(entry.name) +
                ",\"text\":" + json_str(entry.text) + "}";
    }
    return json + "]";
}
std::string activity_sessions_json() {  // newest first
    std::string json = "[";
    for (auto it = g_sessions.rbegin(); it != g_sessions.rend(); ++it) {
        if (json.size() > 1) json += ",";
        json += "{\"id\":" + json_int(it->id) + ",\"name\":" + json_str(it->name) + ",\"ip\":" + json_str(it->ip) +
                ",\"key\":" + json_str(it->key) + ",\"joined\":" + json_int(it->joined) + ",\"left\":" + json_int(it->left) +
                ",\"reason\":" + json_int(it->reason) + "}";
    }
    return json + "]";
}
