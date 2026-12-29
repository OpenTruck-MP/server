// See lua_json.h.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lua_json.h"

namespace plugin_host {
bool utf8_ok(const char *text, size_t len) {
    const uint8_t *p = (const uint8_t *)text, *end = p + len;
    while (p < end) {
        int more = *p < 0x80 ? 0 : (*p & 0xe0) == 0xc0 ? 1 : (*p & 0xf0) == 0xe0 ? 2 : (*p & 0xf8) == 0xf0 ? 3 : -1;
        if (more < 0 || end - p <= more) return false;
        uint32_t cp = more == 0 ? *p : *p & (0x3f >> more);
        for (int i = 1; i <= more; i++) {
            if ((p[i] & 0xc0) != 0x80) return false;
            cp = cp << 6 | (p[i] & 0x3f);
        }
        static const uint32_t LOWEST[] = {0, 0x80, 0x800, 0x10000};
        if (cp < LOWEST[more] || cp > 0x10ffff || (cp >= 0xd800 && cp < 0xe000)) return false;
        p += more + 1;
    }
    return true;
}
namespace {
const char *put_string(const char *text, size_t len, std::string &out) {
    if (!utf8_ok(text, len)) return "text must be UTF-8";
    out += '"';
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c == '"' || c == '\\') {
            out += '\\';
            out += (char)c;
        } else if (c < 0x20 || c == 0x7f) {
            char escape[8];
            snprintf(escape, sizeof escape, "\\u%04x", c);
            out += escape;
        } else {
            out += (char)c;
        }
    }
    out += '"';
    return nullptr;
}
const char *put(lua_State *L, int idx, size_t max_bytes, std::string &out, int depth) {
    if (out.size() > max_bytes) return "too big";
    switch (lua_type(L, idx)) {
    case LUA_TNIL: out += "null"; return nullptr;
    case LUA_TBOOLEAN: out += lua_toboolean(L, idx) ? "true" : "false"; return nullptr;
    case LUA_TNUMBER: {
        double value = lua_tonumber(L, idx);
        if (!isfinite(value)) return "numbers must be finite";
        char text[40];
        snprintf(text, sizeof text, "%.15g", value);  // the short form when it is exact
        if (strtod(text, nullptr) != value) snprintf(text, sizeof text, "%.17g", value);
        out += text;
        return nullptr;
    }
    case LUA_TSTRING: {
        size_t len;
        const char *text = lua_tolstring(L, idx, &len);
        if (len > max_bytes) return "too big";
        return put_string(text, len, out);
    }
    case LUA_TTABLE: break;
    default: return "only nil, booleans, numbers, strings and tables of those";
    }
    if (depth >= JSON_MAX_DEPTH) return "tables are nested too deep (16 at most)";
    if (!lua_checkstack(L, 4)) return "out of stack";
    int n = lua_objlen(L, idx), count = 0, strings = 0;
    lua_pushnil(L);
    while (lua_next(L, idx)) {
        lua_pop(L, 1);
        count++;
        strings += lua_type(L, -1) == LUA_TSTRING;
    }
    bool list = strings == 0 && count == n;  // n values and none with a string key; a gap or an odd key is caught below
    if (!list && strings != count) return "a table must be a list without gaps, or have only string keys";
    out += list ? '[' : '{';
    if (list) {
        for (int i = 1; i <= n; i++) {
            if (i > 1) out += ',';
            lua_rawgeti(L, idx, i);
            const char *err = lua_isnil(L, -1) ? "a table must be a list without gaps, or have only string keys"
                                               : put(L, lua_gettop(L), max_bytes, out, depth + 1);
            lua_pop(L, 1);
            if (err) return err;
        }
    } else {
        bool first = true;
        lua_pushnil(L);
        while (lua_next(L, idx)) {
            if (!first) out += ',';
            first = false;
            size_t len;
            const char *key = lua_tolstring(L, -2, &len);
            const char *err = len > max_bytes ? "too big" : put_string(key, len, out);
            out += ':';
            if (!err) err = put(L, lua_gettop(L), max_bytes, out, depth + 1);
            if (err) return err;  // json_encode resets the stack
            lua_pop(L, 1);
        }
    }
    out += list ? ']' : '}';
    return nullptr;
}

struct reader {
    const char *p, *end;
    void space() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    }
    bool take(char c) {
        space();
        if (p >= end || *p != c) return false;
        p++;
        return true;
    }
    bool word(const char *text) {
        size_t len = strlen(text);
        if ((size_t)(end - p) < len || memcmp(p, text, len)) return false;
        p += len;
        return true;
    }
    bool hex4(uint32_t *out) {
        if (end - p < 4) return false;
        *out = 0;
        for (int i = 0; i < 4; i++, p++) {
            int digit = *p >= '0' && *p <= '9' ? *p - '0' : *p >= 'a' && *p <= 'f' ? *p - 'a' + 10 : *p >= 'A' && *p <= 'F' ? *p - 'A' + 10 : -1;
            if (digit < 0) return false;
            *out = *out << 4 | (uint32_t)digit;
        }
        return true;
    }
    bool string(std::string *out) {
        if (!take('"')) return false;
        while (p < end && *p != '"') {
            if ((unsigned char)*p < 0x20) return false;
            if (*p != '\\') {
                *out += *p++;
                continue;
            }
            if (++p >= end) return false;
            char c = *p++;
            switch (c) {
            case '"': case '\\': case '/': *out += c; break;
            case 'b': *out += '\b'; break;
            case 'f': *out += '\f'; break;
            case 'n': *out += '\n'; break;
            case 'r': *out += '\r'; break;
            case 't': *out += '\t'; break;
            case 'u': {
                uint32_t cp, low;
                if (!hex4(&cp) || (cp >= 0xdc00 && cp < 0xe000)) return false;
                if (cp >= 0xd800 && cp < 0xdc00) {
                    if (!word("\\u") || !hex4(&low) || low < 0xdc00 || low >= 0xe000) return false;
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                }
                if (cp < 0x80) *out += (char)cp;
                else {
                    int more = cp < 0x800 ? 1 : cp < 0x10000 ? 2 : 3;
                    static const int LEAD[] = {0, 0xc0, 0xe0, 0xf0};
                    *out += (char)(LEAD[more] | cp >> (6 * more));
                    while (more--) *out += (char)(0x80 | (cp >> (6 * more) & 0x3f));
                }
                break;
            }
            default: return false;
            }
        }
        return p < end && *p++ == '"';
    }
};
bool get(lua_State *L, reader &r, int depth_left) {
    r.space();
    if (r.p >= r.end || !lua_checkstack(L, 4)) return false;
    char c = *r.p;
    if (c == 'n') return r.word("null") && (lua_pushnil(L), true);
    if (c == 't') return r.word("true") && (lua_pushboolean(L, 1), true);
    if (c == 'f') return r.word("false") && (lua_pushboolean(L, 0), true);
    if (c == '"') {
        std::string text;
        if (!r.string(&text)) return false;
        lua_pushlstring(L, text.data(), text.size());
        return true;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        std::string text;
        while (r.p < r.end && *r.p && strchr("+-.eE0123456789", *r.p)) text += *r.p++;
        char *stop;
        double value = strtod(text.c_str(), &stop);
        if (*stop || !isfinite(value)) return false;
        lua_pushnumber(L, value);
        return true;
    }
    if ((c != '[' && c != '{') || depth_left <= 0) return false;
    r.p++;
    char close = c == '[' ? ']' : '}';
    lua_newtable(L);
    if (r.take(close)) return true;
    for (int i = 1;; i++) {
        if (c == '{') {
            std::string key;
            r.space();
            if (!r.string(&key) || !r.take(':')) return false;
            lua_pushlstring(L, key.data(), key.size());
        }
        if (!get(L, r, depth_left - 1)) return false;
        if (c == '{') lua_rawset(L, -3);
        else lua_rawseti(L, -2, i);
        if (r.take(close)) return true;
        if (!r.take(',')) return false;
    }
}
}  // namespace

const char *json_encode(lua_State *L, int idx, size_t max_bytes, std::string *out) {
    out->clear();
    int top = lua_gettop(L);
    const char *err = put(L, idx, max_bytes, *out, 0);
    lua_settop(L, top);
    if (!err && out->size() > max_bytes) err = "too big";
    return err;
}
bool json_decode(lua_State *L, const char *text, size_t len, int max_depth) {
    int top = lua_gettop(L);
    reader r{text, text + len};
    if (get(L, r, max_depth)) {
        r.space();
        if (r.p == r.end) return true;
    }
    lua_settop(L, top);
    return false;
}
}  // namespace plugin_host
