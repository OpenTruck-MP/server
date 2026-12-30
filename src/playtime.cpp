// Playtime (docs/04 "Playtime"): how long each player key was on this server and how much of that it drove. With --guest-hours, who
// hasn't driven that long yet is a guest: a ghost for everyone (ghost.cpp) and no props, unless they have a role or `trust` let them
// skip it. Driving only counts while the truck moves, so waiting in a parking lot doesn't. SQLite file <layouts>\_playtime.sqlite,
// written every minute and at the end. Single thread.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "server.h"
#include "sqlite3.h"

constexpr float DRIVING = 2;              // m/s
constexpr uint64_t SAVE_MS = 60000;
constexpr uint64_t OLD_STATE_MS = 2000;   // no position for this long: it doesn't count as driving

struct record {
    double online = 0, driven = 0;  // seconds
    bool trusted = false;
    std::string name;
    bool dirty = false;
};
struct visitor {
    bool guest = false, told = false;
};
double g_guest_hours = 0;  // --guest-hours, 0 = nobody is a guest
static sqlite3 *g_db;
static bool g_broken;
static std::map<std::string, record> g_records;  // by key: who is on, and who was a moment ago
static std::map<uint32_t, visitor> g_visitors;   // by session nonce
static uint64_t g_last_ms, g_save_ms;

static std::string path() { return g_layout_dir + OT_SLASH "_playtime.sqlite"; }
static bool fail(const char *what) {
    log_line("playtime: %s: %s (%s). Nothing is saved until the server is started again", what, g_db ? sqlite3_errmsg(g_db) : "out of memory", path().c_str());
    sqlite3_close(g_db);
    g_db = nullptr;
    g_broken = true;
    return false;
}
static bool open_db(bool make) {
    if (g_db) return true;
    if (g_broken || (!make && GetFileAttributesA(path().c_str()) == INVALID_FILE_ATTRIBUTES)) return false;
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    if (sqlite3_open_v2(plat_utf8_path(path()).c_str(), &g_db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) return fail("can't open the file");
    sqlite3_busy_timeout(g_db, 20);
    if (sqlite3_exec(g_db, "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL; CREATE TABLE IF NOT EXISTS playtime(key TEXT PRIMARY KEY, name TEXT NOT NULL, "
                           "online REAL NOT NULL, driven REAL NOT NULL, trusted INTEGER NOT NULL, last INTEGER NOT NULL) WITHOUT ROWID;", nullptr, nullptr, nullptr) != SQLITE_OK)
        return fail("can't use the file");
    return true;
}
static record &record_of(const std::string &key) {
    auto known = g_records.find(key);
    if (known != g_records.end()) return known->second;
    record &r = g_records[key];
    sqlite3_stmt *stmt = nullptr;
    if (open_db(false) && sqlite3_prepare_v2(g_db, "SELECT name, online, driven, trusted FROM playtime WHERE key = ?1", -1, &stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, key.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            r.name = (const char *)sqlite3_column_text(stmt, 0);
            r.online = sqlite3_column_double(stmt, 1);
            r.driven = sqlite3_column_double(stmt, 2);
            r.trusted = sqlite3_column_int(stmt, 3) != 0;
        }
    }
    sqlite3_finalize(stmt);
    return r;
}
static bool online(const std::string &key) {
    for (auto &player : g_players)
        if (player.used && player.key_id == key) return true;
    return false;
}
static void save() {
    bool any = false;
    for (auto &entry : g_records) any = any || entry.second.dirty;
    if (any && open_db(true)) {
        sqlite3_stmt *stmt = nullptr;
        bool ok = sqlite3_exec(g_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK;
        if (!ok) return;  // someone has the file open in a database browser: next time
        ok = sqlite3_prepare_v2(g_db, "INSERT OR REPLACE INTO playtime(key, name, online, driven, trusted, last) VALUES(?1, ?2, ?3, ?4, ?5, ?6)", -1, &stmt, nullptr) == SQLITE_OK;
        for (auto &[key, r] : g_records) {
            if (!ok || !r.dirty) continue;
            sqlite3_bind_text(stmt, 1, key.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, r.name.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_double(stmt, 3, r.online);
            sqlite3_bind_double(stmt, 4, r.driven);
            sqlite3_bind_int(stmt, 5, r.trusted);
            sqlite3_bind_int64(stmt, 6, (sqlite3_int64)time(nullptr));
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_reset(stmt);
        }
        sqlite3_finalize(stmt);
        if (!ok || sqlite3_exec(g_db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
            fail("can't save");
            return;
        }
        for (auto &entry : g_records) entry.second.dirty = false;
    }
    for (auto it = g_records.begin(); it != g_records.end();) it = (it->second.dirty && !g_broken) || online(it->first) ? std::next(it) : g_records.erase(it);
}

double playtime_driven(const std::string &key) { return key.empty() ? 0 : record_of(key).driven; }
double playtime_online(const std::string &key) { return key.empty() ? 0 : record_of(key).online; }
bool playtime_guest(const player_slot &player) {
    if (!(g_guest_hours > 0) || !std::string(role_of(player)).empty()) return false;
    if (player.key_id.empty()) return true;
    const record &r = record_of(player.key_id);
    return !r.trusted && r.driven < g_guest_hours * 3600;
}
void playtime_ghosts(std::vector<uint16_t> *ids) {
    if (!(g_guest_hours > 0)) return;
    for (auto &player : g_players)
        if (player.used && playtime_guest(player) && std::find(ids->begin(), ids->end(), player.id) == ids->end()) ids->push_back(player.id);
}
static std::string span(double seconds) {
    char text[48];
    int minutes = (int)ceil(seconds / 60);
    if (minutes < 60) snprintf(text, sizeof text, "%d min", minutes);
    else snprintf(text, sizeof text, minutes % 60 ? "%d h %d min" : "%d h", minutes / 60, minutes % 60);
    return text;
}

void playtime_tick() {
    uint64_t now = now_ms();
    double secs = g_last_ms ? (now - g_last_ms) / 1000.0 : 0;
    g_last_ms = now;
    std::map<uint32_t, visitor> visitors;
    for (auto &player : g_players) {
        if (!player.used) continue;
        if (!player.key_id.empty()) {
            record &r = record_of(player.key_id);
            r.online += secs;
            if (player.have_state && fabsf(player.speed) >= DRIVING && !(player.state_flags & otp::SF_PAUSED) && now - player.last_state_ms <= OLD_STATE_MS) r.driven += secs;
            r.name = player.name;
            r.dirty = true;
        }
        if (!(g_guest_hours > 0) || !player.have_state) continue;
        auto was = g_visitors.find(player.nonce);
        visitor v = was == g_visitors.end() ? visitor() : was->second;
        bool guest = playtime_guest(player);
        if (guest && !v.told)
            chat_system(player, player.key_id.empty() ? "You have no player key, so others drive through you here."
                                                      : "You're new here, so others drive through you. That ends once you have driven " + span(g_guest_hours * 3600 - record_of(player.key_id).driven) + " more.");
        if (!guest && v.guest) {
            chat_system(player, "You aren't new here any more. Others can bump into you now, so keep some distance.");
            log_line("playtime: player %u '%s' is no guest any more", player.id, player.name.c_str());
        }
        v.told = v.told || guest;
        v.guest = guest;
        visitors[player.nonce] = v;
    }
    g_visitors.swap(visitors);
    if (now - g_save_ms >= SAVE_MS) {
        if (g_save_ms) save();
        g_save_ms = now;
    }
}
void playtime_stop() {
    save();
    sqlite3_close(g_db);
    g_db = nullptr;
}

static void list() {
    save();  // the file has everyone then
    sqlite3_stmt *stmt = nullptr;
    int count = 0;
    if (open_db(false) && sqlite3_prepare_v2(g_db, "SELECT key, name, online, driven, trusted FROM playtime ORDER BY driven DESC, key LIMIT 20", -1, &stmt, nullptr) == SQLITE_OK)
        for (; sqlite3_step(stmt) == SQLITE_ROW; count++) {
            if (!count) log_line("playtime: the 20 who drove the most");
            log_line("  %s %s: drove %.1f h, was on for %.1f h%s", (const char *)sqlite3_column_text(stmt, 0), (const char *)sqlite3_column_text(stmt, 1),
                     sqlite3_column_double(stmt, 3) / 3600, sqlite3_column_double(stmt, 2) / 3600, sqlite3_column_int(stmt, 4) ? ", trusted" : "");
        }
    sqlite3_finalize(stmt);
    if (!count) log_line("playtime: nobody yet");
}
// playtime | playtime <id or key> | trust <id or key> | untrust <id or key>
bool playtime_cmd(const char *line) {
    char verb[16] = {}, who[64] = {}, extra[2] = {};
    int count = sscanf(line, "%15s %63s %1s", verb, who, extra);
    bool trust = !strcmp(verb, "trust"), untrust = !strcmp(verb, "untrust");
    if (!trust && !untrust && strcmp(verb, "playtime")) return false;
    if (count == 1 && !trust && !untrust) {
        list();
        return true;
    }
    if (count != 2) {
        log_line("cmd: usage: playtime | playtime <id or key> | trust <id or key> | untrust <id or key>");
        return true;
    }
    std::string key = who;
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
    }
    record &r = record_of(key);
    if ((trust || untrust) && r.trusted != trust) {
        r.trusted = trust;
        r.dirty = true;
        mod_log(verb, r.name, key, "");
    }
    log_line("playtime: %s %s drove %.1f h, was on for %.1f h%s", key.c_str(), r.name.c_str(), r.driven / 3600, r.online / 3600, r.trusted ? ", trusted" : "");
    if (trust || untrust) save();
    return true;
}
