// `plugin export <id>` / `plugin import <id>` (docs/18 "Storage"): a plugin's ot.store values as a JSON file next to its database,
// {"plugin": {key: value}, "players": {player key: {key: value}}}. Tables made with ot.db are not in it.
#include <stdio.h>

#include "lua_json.h"
#include "store_db.h"

namespace plugin_host {
namespace {
struct scratch {  // a Lua state to read and write JSON with
    lua_State *L = luaL_newstate();
    ~scratch() { lua_close(L); }
};
std::string quote(lua_State *L, const std::string &text) {
    std::string out;
    lua_pushlstring(L, text.data(), text.size());
    const char *why = json_encode(L, lua_gettop(L), 1024, &out);
    lua_pop(L, 1);
    return why ? "" : out;
}
struct row {
    std::string scope, key, value;
};
bool write_json(const std::string &id, const std::string &to, int *count, std::string *err) {
    store_db store;
    if (!store_open_file(store, store_path(id, ".sqlite"), err)) return false;
    std::string tmp = to + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) {
        *err = "can't write " + tmp;
        store_close_file(store);
        return false;
    }
    scratch s;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(store.db, "SELECT scope, key, value FROM kv ORDER BY scope, key", -1, &stmt, nullptr);
    auto text = [&](int at) { return std::string((const char *)sqlite3_column_blob(stmt, at), sqlite3_column_bytes(stmt, at)); };
    std::string scope;
    bool first = true;
    int code;
    *count = 0;
    fputs("{\n\"plugin\": {", f);
    while ((code = sqlite3_step(stmt)) == SQLITE_ROW) {
        std::string next = sqlite3_column_bytes(stmt, 0) ? text(0) : "", key = quote(s.L, text(1)), value = text(2);
        if (key.empty() || !json_decode(s.L, value.data(), value.size())) {
            log_line("[%s] export: left out '%s', it isn't valid", id.c_str(), text(1).c_str());
            continue;
        }
        lua_settop(s.L, 0);
        if (next != scope) {
            fprintf(f, "%s\"%s\": {", scope.empty() ? "\n},\n\"players\": {\n" : "\n},\n", next.c_str());
            scope = next;
            first = true;
        }
        fprintf(f, "%s\n%s: ", first ? "" : ",", key.c_str());
        fwrite(value.data(), 1, value.size(), f);
        first = false;
        ++*count;
    }
    fputs(scope.empty() ? "\n},\n\"players\": {}\n}\n" : "\n}\n}\n}\n", f);
    sqlite3_finalize(stmt);
    if (code != SQLITE_DONE) *err = sqlite3_errmsg(store.db);
    store_close_file(store);
    bool ok = !ferror(f);
    ok = fclose(f) == 0 && ok;
    if (code == SQLITE_DONE && ok && MoveFileExA(tmp.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    if (code == SQLITE_DONE) *err = "can't write " + to;
    remove(tmp.c_str());
    return false;
}
// The table on top of the stack (one scope's values) -> rows. false + why.
bool take_values(lua_State *L, const std::string &scope, std::vector<row> *rows, std::string *err) {
    int table = lua_gettop(L);
    if (!lua_istable(L, table)) return *err = "\"plugin\" and every player must be { key: value }", false;
    lua_pushnil(L);
    while (lua_next(L, table)) {
        size_t len = 0;
        if (lua_type(L, -2) == LUA_TSTRING) lua_tolstring(L, -2, &len);
        if (!len || len > MAX_STORE_KEY) return *err = "a key must be 1 to 128 bytes of text", false;
        row r{scope, std::string(lua_tostring(L, -2), len), ""};
        if (const char *why = json_encode(L, lua_gettop(L), MAX_STORE_VALUE, &r.value)) return *err = "'" + r.key + "': " + why, false;
        rows->push_back(std::move(r));
        lua_pop(L, 1);
    }
    return true;
}
bool parse(const std::string &text, std::vector<row> *rows, std::string *err) {
    scratch s;
    size_t skip = text.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0;  // Notepad's BOM
    if (!json_decode(s.L, text.data() + skip, text.size() - skip, JSON_MAX_DEPTH + 3) || !lua_istable(s.L, 1)) return *err = "it isn't valid JSON", false;
    lua_getfield(s.L, 1, "plugin");
    lua_getfield(s.L, 1, "players");
    if (!lua_istable(s.L, 2) || !lua_istable(s.L, 3)) return *err = "it needs \"plugin\" and \"players\"", false;
    lua_pushnil(s.L);
    while (lua_next(s.L, 3)) {
        std::string key = lua_type(s.L, -2) == LUA_TSTRING ? lua_tostring(s.L, -2) : "";
        if (!key_id_ok(key)) return *err = "'" + key + "' isn't a player key (16 hex digits)", false;
        if (!take_values(s.L, key, rows, err)) return false;
        lua_pop(s.L, 1);
    }
    lua_settop(s.L, 2);
    return take_values(s.L, "", rows, err);
}
}  // namespace

void store_export(const std::string &id) {
    std::string err, to = store_path(id, ".json");
    int count = 0;
    if (GetFileAttributesA(store_path(id, ".sqlite").c_str()) == INVALID_FILE_ATTRIBUTES) {
        log_line("cmd: '%s' has nothing saved", id.c_str());
        return;
    }
    store_flush(id);
    if (write_json(id, to, &count, &err)) log_line("cmd: exported %d value(s) to %s", count, to.c_str());
    else log_line("cmd: export failed: %s", err.c_str());
}
void store_import(const std::string &id, const std::function<void()> &stop, const std::function<void()> &start) {
    std::string text, err, from = store_path(id, ".json"), before = store_path(id, ".before_import.json");
    std::vector<row> rows;
    if (!read_file(from, &text)) {
        log_line("cmd: no file %s", from.c_str());
        return;
    }
    if (!parse(text, &rows, &err)) {
        log_line("cmd: import failed, nothing changed: %s", err.c_str());
        return;
    }
    stop();  // its onUnload may still save something, and it must not go on with old values
    int count = 0;
    bool had = GetFileAttributesA(store_path(id, ".sqlite").c_str()) != INVALID_FILE_ATTRIBUTES;
    store_db store;
    bool ok = (!had || write_json(id, before, &count, &err)) && store_open_file(store, store_path(id, ".sqlite"), &err);
    if (ok) {
        ok = store_begin(store, &err);
        if (ok && sqlite3_exec(store.db, "DELETE FROM kv", nullptr, nullptr, nullptr) != SQLITE_OK) ok = false, err = sqlite3_errmsg(store.db);
        for (size_t i = 0; ok && i < rows.size(); i++)
            if (const char *why = store_put(store, rows[i].scope, rows[i].key, rows[i].value)) ok = false, err = why;
        if (ok && sqlite3_exec(store.db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) ok = false, err = sqlite3_errmsg(store.db);
        store_close_file(store);  // without a COMMIT the old values stay
    }
    if (ok) log_line("cmd: imported %zu value(s) from %s%s%s", rows.size(), from.c_str(), had ? ", the old ones are in " : "", had ? before.c_str() : "");
    else log_line("cmd: import failed, nothing changed: %s", err.c_str());
    start();
}
}  // namespace plugin_host
