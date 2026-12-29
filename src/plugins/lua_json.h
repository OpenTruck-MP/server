// Luau values <-> JSON text, for what ot.store keeps. nil, booleans, finite numbers, UTF-8 strings, and tables that are either a
// list (1..n) or have string keys only.
#pragma once
#include <string>

#include "lua.h"

namespace plugin_host {
constexpr int JSON_MAX_DEPTH = 16;
// The value at idx -> JSON, up to max_bytes. nullptr = ok, else why not, as told to the plugin.
const char *json_encode(lua_State *L, int idx, size_t max_bytes, std::string *out);
// Pushes the value. false (nothing pushed) when the text isn't valid JSON.
bool json_decode(lua_State *L, const char *text, size_t len, int max_depth = JSON_MAX_DEPTH);
bool utf8_ok(const char *text, size_t len);
}  // namespace plugin_host
