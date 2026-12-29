// A plugin's SQLite file, shared by ot.store (api_store.cpp), ot.db (api_db.cpp) and `plugin export/import` (store_files.cpp).
#pragma once
#include <string>

#include "plugin_host.h"
#include "sqlite3.h"

namespace plugin_host {
constexpr size_t MAX_STORE_KEY = 128, MAX_STORE_VALUE = 64 << 10;

struct store_db {
    sqlite3 *db = nullptr;
    sqlite3_stmt *get = nullptr, *set = nullptr, *remove = nullptr, *keys = nullptr;
    bool writing = false;         // inside a transaction
    bool in_transaction = false;  // that transaction is an ot.db.transaction
    bool user_sql = false;        // the plugin's own SQL is being prepared or run: api_db.cpp's rules apply
    std::string broken;           // why it can't be used, until the plugin is loaded again
};
std::string store_path(const std::string &id, const char *extension);  // <layouts>\plugin_data\<id><extension>
bool store_open_file(store_db &store, const std::string &path, std::string *err);  // makes the file and the kv table when missing
void store_close_file(store_db &store);
// The plugin's open database, or null: it has none yet (make = false) or it is broken (*err says why).
store_db *store_open(plugin &p, bool make, std::string *err);
bool store_begin(store_db &store, std::string *err);  // opens the tick's transaction unless one is open
void store_commit(plugin &p, store_db &store);
void store_flush(const std::string &id);  // commits what a loaded plugin has waiting
const char *store_put(store_db &store, const std::string &scope, const std::string &key, const std::string &value);  // null = ok
void bind_text(sqlite3_stmt *stmt, int at, const std::string &text);
void db_guard(plugin &p, store_db &store);  // api_db.cpp: limits what ot.db's SQL can do
}  // namespace plugin_host
