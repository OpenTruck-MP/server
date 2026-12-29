// ot.db (docs/18 "Storage"): SQL on the plugin's own SQLite file, next to ot.store's kv table. Values only go in as ? parameters.
// The authorizer keeps a plugin inside its file: no ATTACH, PRAGMA, VACUUM, temp or virtual tables, no BEGIN/COMMIT of its own,
// and kv is read-only. A progress handler stops a statement that runs past the call's time budget.
#include <math.h>
#include <string.h>
#include <iterator>

#include "lua_json.h"
#include "store_db.h"

namespace plugin_host {
namespace {
constexpr int MAX_SQL = 64 << 10, MAX_CELL = 1 << 20;

bool is_kv(const char *name) { return name && !sqlite3_stricmp(name, "kv"); }
int authorize(void *arg, int action, const char *a, const char *b, const char *, const char *) {
    if (!((store_db *)arg)->user_sql) return SQLITE_OK;
    switch (action) {
    case SQLITE_SELECT: case SQLITE_READ: case SQLITE_FUNCTION: case SQLITE_RECURSIVE: case SQLITE_REINDEX: case SQLITE_ANALYZE:
    case SQLITE_CREATE_VIEW: case SQLITE_DROP_VIEW: return SQLITE_OK;
    case SQLITE_INSERT: case SQLITE_UPDATE: case SQLITE_DELETE: case SQLITE_CREATE_TABLE: case SQLITE_DROP_TABLE:
        return is_kv(a) ? SQLITE_DENY : SQLITE_OK;
    case SQLITE_CREATE_INDEX: case SQLITE_DROP_INDEX: case SQLITE_CREATE_TRIGGER: case SQLITE_DROP_TRIGGER: case SQLITE_ALTER_TABLE:
        return is_kv(b) ? SQLITE_DENY : SQLITE_OK;
    default: return SQLITE_DENY;
    }
}
struct guard_arg {
    plugin *p;
    store_db *store;
};
int progress(void *arg) {
    auto *guard = (guard_arg *)arg;
    return guard->store->user_sql && over_budget(*guard->p);
}

struct statement {  // closed however the call ends (Lua errors are C++ exceptions)
    store_db &store;
    sqlite3_stmt *stmt = nullptr;
    explicit statement(store_db &s) : store(s) { store.user_sql = true; }
    ~statement() {
        sqlite3_finalize(stmt);
        store.user_sql = false;
        if (sqlite3_get_autocommit(store.db)) store.writing = false;  // the error rolled everything back
    }
};
[[noreturn]] void fail(lua_State *L, plugin &p, store_db &store, int code) {
    if (code == SQLITE_INTERRUPT) luaL_error(L, "ot.db: cpu budget exceeded (%d ms)", p.budget_ms);
    if (code == SQLITE_FULL) luaL_error(L, "ot.db: the plugin's storage is full");
    luaL_error(L, "ot.db: %s", sqlite3_errmsg(store.db));
}
store_db &open(lua_State *L, plugin &p) {
    std::string err;
    store_db *store = store_open(p, true, &err);
    if (!store) luaL_error(L, "ot.db: %s", err.c_str());
    if (store->in_transaction && sqlite3_get_autocommit(store->db)) luaL_error(L, "ot.db: this transaction was already undone by an error");
    return *store;
}
void bind(lua_State *L, sqlite3_stmt *stmt, int at, int idx) {
    switch (lua_type(L, idx)) {
    case LUA_TNIL: sqlite3_bind_null(stmt, at); return;
    case LUA_TBOOLEAN: sqlite3_bind_int(stmt, at, lua_toboolean(L, idx)); return;
    case LUA_TNUMBER: {
        double value = lua_tonumber(L, idx);
        if (!isfinite(value)) luaL_error(L, "ot.db: value %d must be a finite number", at);
        if (value == floor(value) && fabs(value) <= 9007199254740992.0) sqlite3_bind_int64(stmt, at, (sqlite3_int64)value);
        else sqlite3_bind_double(stmt, at, value);
        return;
    }
    case LUA_TSTRING: {
        size_t len;
        const char *text = lua_tolstring(L, idx, &len);
        if (len > MAX_CELL || !utf8_ok(text, len)) luaL_error(L, "ot.db: value %d must be UTF-8 text up to 1 MB", at);
        sqlite3_bind_text(stmt, at, text, (int)len, SQLITE_TRANSIENT);
        return;
    }
    default: luaL_error(L, "ot.db: value %d can't be a %s", at, luaL_typename(L, idx));
    }
}
void push_column(lua_State *L, sqlite3_stmt *stmt, int column) {
    switch (sqlite3_column_type(stmt, column)) {
    case SQLITE_NULL: lua_pushnil(L); break;
    case SQLITE_INTEGER: lua_pushnumber(L, (double)sqlite3_column_int64(stmt, column)); break;
    case SQLITE_FLOAT: lua_pushnumber(L, sqlite3_column_double(stmt, column)); break;
    default: {
        const void *data = sqlite3_column_blob(stmt, column);
        lua_pushlstring(L, data ? (const char *)data : "", sqlite3_column_bytes(stmt, column));
    }
    }
}
// Runs the SQL at 1 with the values after it. rows: leaves a list of rows on the stack. Returns how many rows it changed.
int run(lua_State *L, bool rows) {
    size_t len;
    const char *sql = luaL_checklstring(L, 1, &len);
    plugin &p = *plugin_of(L);
    int values = lua_gettop(L) - 1;
    if (len > MAX_SQL || strlen(sql) != len) luaL_error(L, "ot.db: the SQL is too long or has a zero byte in it");
    store_db &store = open(L, p);
    statement s(store);
    const char *tail = sql;
    int code = sqlite3_prepare_v2(store.db, sql, (int)len + 1, &s.stmt, &tail);
    if (code != SQLITE_OK) fail(L, p, store, code);
    if (!s.stmt) luaL_error(L, "ot.db: there is no SQL in that text");
    for (; *tail; tail++)
        if (!strchr(" \t\r\n;", *tail)) luaL_error(L, "ot.db: one statement at a time");
    int wanted = sqlite3_bind_parameter_count(s.stmt);
    if (wanted != values) luaL_error(L, "ot.db: the SQL has %d parameters, got %d values", wanted, values);
    for (int i = 1; i <= values; i++) bind(L, s.stmt, i, i + 1);
    // An interrupted write undoes its whole transaction, so what ot.store has waiting is saved first and this one stands alone.
    if (!sqlite3_stmt_readonly(s.stmt) && !store.in_transaction) {
        store.user_sql = false;  // our own COMMIT, which the authorizer would refuse
        store_commit(p, store);
        store.user_sql = true;
    }
    sqlite3_int64 before = sqlite3_total_changes64(store.db);
    int columns = sqlite3_column_count(s.stmt), count = 0;
    if (rows) lua_newtable(L);
    while ((code = sqlite3_step(s.stmt)) == SQLITE_ROW) {
        if (!rows) continue;
        lua_createtable(L, 0, columns);
        for (int i = 0; i < columns; i++) {
            push_column(L, s.stmt, i);
            lua_setfield(L, -2, sqlite3_column_name(s.stmt, i));
        }
        lua_rawseti(L, -2, ++count);
    }
    if (code != SQLITE_DONE) fail(L, p, store, code);
    return sqlite3_total_changes64(store.db) == before ? 0 : sqlite3_changes(store.db);
}
int l_query(lua_State *L) {
    run(L, true);
    return 1;
}
int l_exec(lua_State *L) {
    lua_pushinteger(L, run(L, false));
    return 1;
}
int l_transaction(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_settop(L, 1);
    plugin &p = *plugin_of(L);
    store_db &store = open(L, p);
    if (store.in_transaction) luaL_error(L, "ot.db: already in a transaction");
    store_commit(p, store);
    std::string err;
    if (store.writing) luaL_error(L, "ot.db: the file is in use");
    if (!store_begin(store, &err)) luaL_error(L, "ot.db: %s", err.c_str());
    store.in_transaction = true;
    int status = lua_pcall(L, 0, LUA_MULTRET, 0);
    store.in_transaction = false;
    bool undone = sqlite3_get_autocommit(store.db) != 0;
    if (status == LUA_OK && !undone) {
        store_commit(p, store);
        if (!store.writing) return lua_gettop(L);
        err = "the file is in use";
    }
    if (!sqlite3_get_autocommit(store.db)) sqlite3_exec(store.db, "ROLLBACK", nullptr, nullptr, nullptr);
    store.writing = false;
    if (status != LUA_OK) lua_error(L);
    luaL_error(L, "ot.db: nothing was saved: %s", undone ? "an error in the transaction undid it" : err.c_str());
}
const sub_fn DB[] = {
    {"query", l_query, "(sql: string, ...any) -> { { [string]: any } }",
     "Runs one SQL statement and returns its rows, each a table by column name; NULL is a missing field. Put values in as ? and "
     "give them after the SQL, never paste them into the text. Errors when the SQL is wrong."},
    {"exec", l_exec, "(sql: string, ...any) -> number",
     "Runs one SQL statement, returns how many rows it changed. The same ? values as query. CREATE TABLE goes here too."},
    {"transaction", l_transaction, "(fn: () -> ...any) -> ...any",
     "Runs fn: all of its changes (ot.db and ot.store) are saved, or none if it errors. The error goes on to the caller. Returns "
     "what fn returned. Also a lot faster for many writes."},
};
}  // namespace

void db_guard(plugin &p, store_db &store) {
    static std::map<store_db *, guard_arg> args;  // std::map: the address stays
    guard_arg &arg = args[&store] = {&p, &store};
    sqlite3_db_config(store.db, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr);
    sqlite3_limit(store.db, SQLITE_LIMIT_LENGTH, MAX_CELL);
    sqlite3_limit(store.db, SQLITE_LIMIT_ATTACHED, 0);
    sqlite3_set_authorizer(store.db, authorize, &store);
    sqlite3_progress_handler(store.db, 1000, progress, &arg);
}
void build_db_api(lua_State *L, api_doc *doc) {
    add_table(L, doc, "db", "SQL on this plugin's own SQLite file, the one ot.store uses. For data that ot.store is too simple for.", DB, std::size(DB));
}
}  // namespace plugin_host
