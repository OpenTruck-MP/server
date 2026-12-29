// Money (docs/18 "Money"): one balance per player key, kept by this server and shared by all plugins. It has nothing to do with the
// money in anyone's save. SQLite file <layouts>\_money.sqlite, made with the first change; changes are committed every tick.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <cmath>

#include "server.h"
#include "sqlite3.h"

static sqlite3 *g_db;
static sqlite3_stmt *g_get, *g_set;
static bool g_writing;
static std::string g_broken;  // why it can't be used, until the server is started again

static std::string money_path() { return g_layout_dir + OT_SLASH "_money.sqlite"; }
static void close_db() {
    sqlite3_finalize(g_get);
    sqlite3_finalize(g_set);
    sqlite3_close(g_db);
    g_db = nullptr;
    g_get = g_set = nullptr;
    g_writing = false;
}
static bool open_db(bool make) {  // false: there is no file yet, or g_broken says why
    if (g_db) return true;
    if (!g_broken.empty() || (!make && GetFileAttributesA(money_path().c_str()) == INVALID_FILE_ATTRIBUTES)) return false;
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    auto prepare = [](const char *sql, sqlite3_stmt **stmt) { return sqlite3_prepare_v3(g_db, sql, -1, SQLITE_PREPARE_PERSISTENT, stmt, nullptr) == SQLITE_OK; };
    if (sqlite3_open_v2(plat_utf8_path(money_path()).c_str(), &g_db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK) {
        sqlite3_busy_timeout(g_db, 20);  // someone has it open in a database browser
        if (sqlite3_exec(g_db, "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL; CREATE TABLE IF NOT EXISTS money(key TEXT PRIMARY KEY, "
                               "name TEXT NOT NULL, balance INTEGER NOT NULL) WITHOUT ROWID;", nullptr, nullptr, nullptr) == SQLITE_OK &&
            prepare("SELECT balance FROM money WHERE key = ?1", &g_get) &&
            prepare("INSERT INTO money(key, name, balance) VALUES(?1, ?2, ?3) ON CONFLICT(key) DO UPDATE SET balance = ?3, "
                    "name = CASE ?2 WHEN '' THEN name ELSE ?2 END", &g_set))
            return true;
    }
    g_broken = std::string("can't use the money file: ") + (g_db ? sqlite3_errmsg(g_db) : "out of memory");
    close_db();
    log_line("money: %s (%s). Fix or move the file and restart the server", g_broken.c_str(), money_path().c_str());
    return false;
}

double money_get(const std::string &key) {
    if (key.empty() || !open_db(false)) return 0;
    sqlite3_bind_text(g_get, 1, key.c_str(), -1, SQLITE_TRANSIENT);
    double balance = sqlite3_step(g_get) == SQLITE_ROW ? (double)sqlite3_column_int64(g_get, 0) : 0;
    sqlite3_reset(g_get);
    return balance;
}
const char *money_set(const std::string &key, double balance, std::string name) {
    if (key.empty()) return "this player has no key";
    if (balance < 0) return "not enough money";
    if (balance > MONEY_MAX) return "too much money";
    if (!open_db(true)) return g_broken.c_str();
    static std::string why;
    if (!g_writing) {
        if (sqlite3_exec(g_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) return why = sqlite3_errmsg(g_db), why.c_str();
        g_writing = true;
    }
    for (auto &player : g_players)
        if (name.empty() && player.used && player.key_id == key) name = player.name;
    sqlite3_bind_text(g_set, 1, key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g_set, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(g_set, 3, (sqlite3_int64)balance);
    bool ok = sqlite3_step(g_set) == SQLITE_DONE;
    if (!ok) why = sqlite3_errmsg(g_db);
    sqlite3_reset(g_set);
    if (sqlite3_get_autocommit(g_db)) {  // the error undid the whole tick's changes
        g_writing = false;
        log_line("money: the changes of the last 0.1 s are lost: %s", why.c_str());
    }
    return ok ? nullptr : why.c_str();
}
void money_tick() {
    if (!g_writing) return;
    if (sqlite3_exec(g_db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK) g_writing = false;
    else if (sqlite3_get_autocommit(g_db)) {
        log_line("money: the last changes are lost: %s", sqlite3_errmsg(g_db));
        g_writing = false;
    }  // else (busy): still open, the next tick tries again
}
void money_stop() {
    money_tick();
    if (g_writing) log_line("money: the last changes are lost, the file is in use");
    close_db();
}

static void money_list() {
    sqlite3_stmt *stmt = nullptr;
    int count = 0;
    if (open_db(false) && sqlite3_prepare_v2(g_db, "SELECT key, name, balance FROM money ORDER BY balance DESC, key LIMIT 20", -1, &stmt, nullptr) == SQLITE_OK)
        for (; sqlite3_step(stmt) == SQLITE_ROW; count++) {
            if (!count) log_line("money: the 20 with the most");
            log_line("  %s %s: %lld", (const char *)sqlite3_column_text(stmt, 0), (const char *)sqlite3_column_text(stmt, 1), (long long)sqlite3_column_int64(stmt, 2));
        }
    sqlite3_finalize(stmt);
    if (!count) log_line("money: %s", g_broken.empty() ? "nobody has any yet" : g_broken.c_str());
}
// money | money <id or key> | money add|set <id or key> <amount>
bool money_cmd(const char *line) {
    char verb[16] = {}, a[32] = {}, b[32] = {}, c[32] = {}, extra[2] = {};
    int count = sscanf(line, "%15s %31s %31s %31s %1s", verb, a, b, c, extra);
    if (strcmp(verb, "money")) return false;
    if (count == 1) {
        money_list();
        return true;
    }
    bool add = !strcmp(a, "add"), set = !strcmp(a, "set");
    char *end = nullptr;
    double amount = strtod(c, &end);
    if ((add || set) ? count != 4 || *end || !money_amount_ok(amount) : count != 2) {
        log_line("cmd: usage: money | money <id or key> | money add <id or key> <amount> | money set <id or key> <amount> (whole numbers)");
        return true;
    }
    std::string who = add || set ? b : a, key = who;
    for (auto &ch : key) ch = (char)tolower((unsigned char)ch);
    if (!key_id_ok(key)) {
        unsigned long id = strtoul(who.c_str(), &end, 10);
        player_slot *player = !*end && id && id <= 0xffff ? find_player((uint16_t)id) : nullptr;
        if (!player || player->key_id.empty()) {
            log_line("cmd: money: no player with id or key '%s' (players lists them, a key is 16 hex digits)", who.c_str());
            return true;
        }
        key = player->key_id;
    }
    double before = money_get(key);
    const char *why = add || set ? money_set(key, add ? before + amount : amount) : nullptr;
    if (why) log_line("cmd: money: %s has %.0f, nothing changed: %s", key.c_str(), before, why);
    else log_line("money: %s has %.0f", key.c_str(), money_get(key));
    return true;
}
bool money_amount_ok(double amount) { return std::isfinite(amount) && amount == std::floor(amount) && std::fabs(amount) <= MONEY_MAX; }
