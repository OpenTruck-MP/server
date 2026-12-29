// Storage for plugins (docs/18 "Storage"): ot.store.get/set/keys and ot.store.player(p). Values are kept as JSON in one SQLite
// file per plugin, <layouts>\plugin_data\<id>.sqlite, table kv(scope, key, value); scope = a player key id, or '' for the plugin's
// own values. The file is made with the first set. Writes of one server tick are one transaction, committed at the next.
#include <string.h>
#include <iterator>

#include "lua_json.h"
#include "store_db.h"

namespace plugin_host {
namespace {
constexpr int PAGE_SIZE = 4096, MAX_PAGES = (64 << 20) / PAGE_SIZE;  // 64 MB per plugin
std::map<plugin *, store_db> g_stores;

std::string utf8_path(const std::string &path) {  // SQLite wants UTF-8, our Windows paths are in the ANSI code page
#ifdef _WIN32
    wchar_t wide[1024];
    char out[3072];
    if (MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, wide, 1024) && WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, sizeof out, NULL, NULL))
        return out;
#endif
    return path;
}
}  // namespace

std::string store_path(const std::string &id, const char *extension) { return g_layout_dir + OT_SLASH "plugin_data" OT_SLASH + id + extension; }
void store_close_file(store_db &store) {
    for (sqlite3_stmt *stmt : {store.get, store.set, store.remove, store.keys}) sqlite3_finalize(stmt);
    sqlite3_close(store.db);
    store.db = nullptr;
    store.get = store.set = store.remove = store.keys = nullptr;
    store.writing = false;
}
bool store_open_file(store_db &store, const std::string &path, std::string *err) {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    CreateDirectoryA((g_layout_dir + OT_SLASH "plugin_data").c_str(), NULL);
    std::string setup = "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL; PRAGMA trusted_schema = OFF; PRAGMA temp_store = MEMORY; "
                        "PRAGMA max_page_count = " + std::to_string(MAX_PAGES) + "; CREATE TABLE IF NOT EXISTS kv(scope TEXT NOT NULL, "
                        "key TEXT NOT NULL, value TEXT NOT NULL, PRIMARY KEY(scope, key)) WITHOUT ROWID;";
    auto prepare = [&](const char *sql, sqlite3_stmt **stmt) { return sqlite3_prepare_v3(store.db, sql, -1, SQLITE_PREPARE_PERSISTENT, stmt, nullptr) == SQLITE_OK; };
    if (sqlite3_open_v2(utf8_path(path).c_str(), &store.db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK) {
        sqlite3_busy_timeout(store.db, 20);  // someone has it open in a database browser
        if (sqlite3_exec(store.db, setup.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK &&
            prepare("SELECT value FROM kv WHERE scope = ?1 AND key = ?2", &store.get) &&
            prepare("INSERT INTO kv(scope, key, value) VALUES(?1, ?2, ?3) ON CONFLICT(scope, key) DO UPDATE SET value = ?3", &store.set) &&
            prepare("DELETE FROM kv WHERE scope = ?1 AND key = ?2", &store.remove) &&
            prepare("SELECT key FROM kv WHERE scope = ?1 AND substr(key, 1, length(?2)) = ?2 ORDER BY key", &store.keys))
            return true;
    }
    *err = std::string("can't use the plugin's storage: ") + (store.db ? sqlite3_errmsg(store.db) : "out of memory");
    store_close_file(store);
    return false;
}
store_db *store_open(plugin &p, bool make, std::string *err) {
    store_db &store = g_stores[&p];
    if (store.db) return &store;
    std::string path = store_path(p.id, ".sqlite");
    if (store.broken.empty()) {
        if (!make && GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) return nullptr;
        if (store_open_file(store, path, &store.broken)) {
            db_guard(p, store);
            return &store;
        }
        log_line("[%s] %s (%s). `plugin reload %s` tries again", p.id.c_str(), store.broken.c_str(), path.c_str(), p.id.c_str());
    }
    *err = store.broken;
    return nullptr;
}
bool store_begin(store_db &store, std::string *err) {
    if (store.writing) return true;
    if (store.in_transaction) return *err = "this transaction was already undone by an error", false;
    if (sqlite3_exec(store.db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) return *err = sqlite3_errmsg(store.db), false;
    return store.writing = true;
}
void store_commit(plugin &p, store_db &store) {
    if (!store.writing) return;
    if (sqlite3_exec(store.db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK) store.writing = false;
    else if (sqlite3_get_autocommit(store.db)) {
        log_line("[%s] storage: the last changes are lost: %s", p.id.c_str(), sqlite3_errmsg(store.db));
        store.writing = false;
    }  // else (busy): still open, the next tick tries again
}
void store_flush(const std::string &id) {
    for (auto &[p, store] : g_stores)
        if (p->id == id) store_commit(*p, store);
}
void bind_text(sqlite3_stmt *stmt, int at, const std::string &text) { sqlite3_bind_text(stmt, at, text.data(), (int)text.size(), SQLITE_TRANSIENT); }
const char *store_put(store_db &store, const std::string &scope, const std::string &key, const std::string &value) {
    bind_text(store.set, 1, scope);
    bind_text(store.set, 2, key);
    bind_text(store.set, 3, value);
    int code = sqlite3_step(store.set);
    const char *why = code == SQLITE_DONE ? nullptr : code == SQLITE_FULL ? "the plugin's storage is full" : sqlite3_errmsg(store.db);
    static std::string kept;  // errmsg changes with the reset
    if (why) kept = why, why = kept.c_str();
    sqlite3_reset(store.set);
    return why;
}

namespace {
// Whose values: the closure's upvalue. "" = the plugin's own, a key id, false = a player without a key (nothing is kept).
bool scope_of(lua_State *L, std::string *scope) {
    int at = lua_upvalueindex(1);
    if (lua_type(L, at) == LUA_TBOOLEAN) return false;
    *scope = lua_type(L, at) == LUA_TSTRING ? lua_tostring(L, at) : "";
    return true;
}
std::string key_arg(lua_State *L, int idx) {
    size_t len;
    const char *key = luaL_checklstring(L, idx, &len);
    if (len == 0 || len > MAX_STORE_KEY || strlen(key) != len) luaL_error(L, "store: a key is 1 to %d bytes", (int)MAX_STORE_KEY);
    if (!utf8_ok(key, len)) luaL_error(L, "store: a key must be UTF-8");
    return std::string(key, len);
}
int refuse(lua_State *L, const std::string &why) {
    lua_pushboolean(L, 0);
    lua_pushstring(L, why.c_str());
    return 2;
}

int l_get(lua_State *L) {
    std::string key = key_arg(L, 1), scope, err, value;
    plugin &p = *plugin_of(L);
    store_db *store = scope_of(L, &scope) ? store_open(p, false, &err) : nullptr;
    bool found = false;
    if (store) {
        bind_text(store->get, 1, scope);
        bind_text(store->get, 2, key);
        found = sqlite3_step(store->get) == SQLITE_ROW;
        if (found && sqlite3_column_bytes(store->get, 0)) value.assign((const char *)sqlite3_column_text(store->get, 0), sqlite3_column_bytes(store->get, 0));
        sqlite3_reset(store->get);
    }
    if (!found) lua_pushnil(L);
    else if (!json_decode(L, value.data(), value.size())) {
        log_line("[%s] storage: '%s' isn't valid JSON, read as nil", p.id.c_str(), key.c_str());
        lua_pushnil(L);
    }
    return 1;
}
int l_set(lua_State *L) {
    std::string key = key_arg(L, 1), scope, err, value;
    luaL_checkany(L, 2);
    plugin &p = *plugin_of(L);
    bool remove = lua_isnil(L, 2);
    if (const char *why = json_encode(L, 2, MAX_STORE_VALUE, &value)) return refuse(L, why);
    if (!scope_of(L, &scope)) return refuse(L, "this player has no key");
    store_db *store = store_open(p, !remove, &err);
    if (!store) {
        if (!err.empty()) return refuse(L, err);
        lua_pushboolean(L, 1);  // nothing stored yet, so nothing to remove
        return 1;
    }
    if (!store_begin(*store, &err)) return refuse(L, err);
    if (!remove) {
        if (const char *why = store_put(*store, scope, key, value)) err = why;
    } else {
        bind_text(store->remove, 1, scope);
        bind_text(store->remove, 2, key);
        if (sqlite3_step(store->remove) != SQLITE_DONE) err = sqlite3_errmsg(store->db);
        sqlite3_reset(store->remove);
    }
    if (sqlite3_get_autocommit(store->db)) {  // the error undid the whole tick's changes, not only this one
        store->writing = false;
        log_line("[%s] storage: the changes of the last 0.1 s are lost: %s", p.id.c_str(), err.c_str());
    }
    if (!err.empty()) return refuse(L, err);
    lua_pushboolean(L, 1);
    return 1;
}
int l_keys(lua_State *L) {
    std::string prefix = luaL_optstring(L, 1, ""), scope, err;
    std::vector<std::string> keys;
    if (store_db *store = scope_of(L, &scope) ? store_open(*plugin_of(L), false, &err) : nullptr) {
        bind_text(store->keys, 1, scope);
        bind_text(store->keys, 2, prefix);
        while (sqlite3_step(store->keys) == SQLITE_ROW) keys.emplace_back((const char *)sqlite3_column_text(store->keys, 0));
        sqlite3_reset(store->keys);
    }
    lua_createtable(L, (int)keys.size(), 0);
    for (size_t i = 0; i < keys.size(); i++) {
        lua_pushstring(L, keys[i].c_str());
        lua_rawseti(L, -2, (int)i + 1);
    }
    return 1;
}
int l_player(lua_State *L) {
    std::string key;
    if (lua_type(L, 1) == LUA_TSTRING) {
        key = lua_tostring(L, 1);
        if (!key_id_ok(key)) luaL_error(L, "store.player: '%s' isn't a player key (16 hex digits)", key.c_str());
    } else {
        key = player_key_arg(L, 1);
    }
    lua_createtable(L, 0, 3);
    for (auto fn : {std::make_pair("get", l_get), std::make_pair("set", l_set), std::make_pair("keys", l_keys)}) {
        if (key.empty()) lua_pushboolean(L, 0);
        else lua_pushstring(L, key.c_str());
        lua_pushcclosure(L, fn.second, fn.first, 1);
        lua_setfield(L, -2, fn.first);
    }
    return 1;
}
const sub_fn STORE[] = {
    {"get", l_get, "(key: string) -> any", "The value saved under this key, or nil. Tables come back as a new copy each time."},
    {"set", l_set, "(key: string, value: any) -> (boolean, string?)",
     "Saves a value under a key (up to 128 bytes); nil removes it. Booleans, finite numbers, UTF-8 text and tables of "
     "those (a list, or string keys), up to 64 KB as JSON. false and why if it can't be saved. 64 MB per plugin."},
    {"keys", l_keys, "(prefix: string?) -> { string }", "The keys that have a value, sorted; with a prefix only those that start with it."},
    {"player", l_player, "(p: Player | string) -> Store",
     "The same three functions for one player's own values. They go with the player key, so they follow a new name, and work "
     "for players who are offline (give p.key as text) or just left. A player without a key (--auth optional) has nothing: "
     "get is nil and set is false."},
};
}  // namespace

void build_store_api(lua_State *L, api_doc *doc) {
    add_table(L, doc, "store", "Values that are still there after a restart, only for this plugin (docs/18 \"Storage\").", STORE, std::size(STORE));
}
void store_api_types(api_doc *doc) {
    doc->types.push_back({"Store",
                          "{ get: (key: string) -> any, set: (key: string, value: any) -> (boolean, string?), keys: (prefix: string?) -> { string } }",
                          "One player's saved values (ot.store.player). Call them with a dot: wallet.get(\"money\")."});
}
void store_release(plugin &p) {
    auto it = g_stores.find(&p);
    if (it == g_stores.end()) return;
    if (it->second.db) {
        store_commit(p, it->second);
        if (it->second.writing) log_line("[%s] storage: the last changes are lost, the file is in use", p.id.c_str());
        store_close_file(it->second);
    }
    g_stores.erase(it);
}
void store_tick() {
    for (auto &[p, store] : g_stores) store_commit(*p, store);
}
}  // namespace plugin_host
