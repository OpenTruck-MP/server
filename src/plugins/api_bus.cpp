// ot.plugins (docs/18 "Plugins and each other"): plugins ask each other something (provide / call, an answer right away) or tell
// something (emit / on, delivered on the next tick). Every plugin has its own VM, so values are copied, never shared.
#include <iterator>

#include "plugin_host.h"

namespace plugin_host {
namespace {
constexpr size_t MAX_BYTES = 256 << 10, MAX_VALUES = 10000, MAX_EVENTS = 200, MAX_NAME = 64;
constexpr int MAX_DEPTH = 16;

struct value {
    enum { NIL, BOOL, NUMBER, STRING, TABLE, PLAYER } kind = NIL;
    double number = 0;  // also BOOL
    std::string text;   // also the player's name
    uint16_t player = 0;
    uint32_t nonce = 0;
    std::vector<value> items;  // TABLE: key, value, key, value, ...
};
using values = std::vector<value>;

struct reader {
    size_t bytes = 0, count = 0;
    // The value at idx (absolute). nullptr = ok, else why it can't go to another plugin.
    const char *read(lua_State *L, int idx, value *out, int depth = 0) {
        if (++count > MAX_VALUES) return "too many values (10000 at most)";
        switch (lua_type(L, idx)) {
        case LUA_TNIL: return nullptr;
        case LUA_TBOOLEAN: out->kind = value::BOOL, out->number = lua_toboolean(L, idx); return nullptr;
        case LUA_TNUMBER: out->kind = value::NUMBER, out->number = lua_tonumber(L, idx); return nullptr;
        case LUA_TSTRING: {
            size_t len;
            const char *text = lua_tolstring(L, idx, &len);
            if ((bytes += len) > MAX_BYTES) return "too big (256 KB at most)";
            out->kind = value::STRING;
            out->text.assign(text, len);
            return nullptr;
        }
        case LUA_TTABLE: {
            if (depth >= MAX_DEPTH) return "tables are nested too deep (16 at most)";
            if (!lua_checkstack(L, 4)) return "out of stack";
            out->kind = value::TABLE;
            lua_pushnil(L);
            while (lua_next(L, idx)) {
                int top = lua_gettop(L), key = lua_type(L, top - 1);
                const char *why = key == LUA_TSTRING || key == LUA_TNUMBER || key == LUA_TBOOLEAN ? nullptr : "a table key must be text, a number or a boolean";
                for (int at = top - 1; !why && at <= top; at++) {
                    value item;
                    why = read(L, at, &item, depth + 1);
                    out->items.push_back(std::move(item));
                }
                lua_pop(L, 1);
                if (why) {
                    lua_pop(L, 1);
                    return why;
                }
            }
            return nullptr;
        }
        case LUA_TUSERDATA:
            if (player_handle(L, idx, &out->player, &out->nonce, &out->text)) {
                out->kind = value::PLAYER;
                return nullptr;
            }
        }
        return "only nil, booleans, numbers, text, players and tables of those";
    }
    const char *read_from(lua_State *L, int first, values *out) {
        for (int i = first, top = lua_gettop(L); i <= top; i++) {
            out->emplace_back();
            if (const char *why = read(L, i, &out->back())) return why;
        }
        return nullptr;
    }
};
void push(lua_State *L, const value &v) {  // only inside a protected call: it may run out of the plugin's memory
    luaL_checkstack(L, 4, "values");
    switch (v.kind) {
    case value::NIL: lua_pushnil(L); return;
    case value::BOOL: lua_pushboolean(L, v.number != 0); return;
    case value::NUMBER: lua_pushnumber(L, v.number); return;
    case value::STRING: lua_pushlstring(L, v.text.data(), v.text.size()); return;
    case value::PLAYER: push_player(L, v.player, v.nonce, v.text); return;
    case value::TABLE:
        lua_newtable(L);
        for (size_t i = 0; i + 1 < v.items.size(); i += 2) {
            push(L, v.items[i]);
            push(L, v.items[i + 1]);
            lua_rawset(L, -3);
        }
    }
}

struct listener {
    std::string from, event;
    int ref;
};
struct bus {
    std::map<std::string, int> provided;  // name -> the function
    std::vector<listener> listeners;
    size_t events = 0;  // emitted since the last tick
    uint64_t error_logged_ms = 0;
};
std::map<const plugin *, bus> g_bus;
struct event {
    std::string from, name;
    values args;
};
std::vector<event> g_events;  // for the next tick

std::string name_arg(lua_State *L, int idx) {
    size_t len;
    const char *text = luaL_checklstring(L, idx, &len);
    if (!len || len > MAX_NAME) luaL_error(L, "plugins: a name is 1 to %d characters", (int)MAX_NAME);
    return std::string(text, len);
}
plugin *running(const std::string &id) {
    for (plugin *p : plugins_loaded())
        if (p->id == id && p->L && !p->unloading && !p->unload_pending) return p;
    return nullptr;
}
int refuse(lua_State *L, const std::string &why) {
    lua_pushboolean(L, 0);
    lua_pushlstring(L, why.data(), why.size());
    return 2;
}

int l_provide(lua_State *L) {
    std::string name = name_arg(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    auto &provided = g_bus[plugin_of(L)].provided;
    if (provided.count(name)) luaL_error(L, "plugins.provide: '%s' is there already", name.c_str());
    if (provided.size() >= 1000) luaL_error(L, "plugins.provide: too many functions");
    provided[name] = lua_ref(L, 2);
    return 0;
}
int l_call(lua_State *L) {
    std::string id = name_arg(L, 1), name = name_arg(L, 2), err;
    plugin &caller = *plugin_of(L);
    values args, results;
    if (const char *why = reader().read_from(L, 3, &args)) return refuse(L, why);
    plugin *target = running(id);
    if (!target) return refuse(L, "the plugin " + id + " isn't running");
    if (target->deadline) return refuse(L, target == &caller ? "that's this plugin" : id + " is in the middle of something that called this plugin");
    auto &provided = g_bus[target].provided;
    auto found = provided.find(name);
    if (found == provided.end()) return refuse(L, id + " has no '" + name + "'");
    bool ok = plugins_ask(*target, caller, [&, ref = found->second](lua_State *T) {
        lua_getref(T, ref);
        lua_pushlstring(T, caller.id.data(), caller.id.size());
        for (auto &arg : args) push(T, arg);
        int before = lua_gettop(T) - (int)args.size() - 2;
        lua_call(T, (int)args.size() + 1, LUA_MULTRET);
        if (const char *why = reader().read_from(T, before + 1, &results)) luaL_error(T, "can't return that: %s", why);
    }, &err);
    if (!ok) {
        bus &b = g_bus[target];
        if (!b.error_logged_ms || now_ms() - b.error_logged_ms >= 10000) {  // the caller may not look at it, but don't flood the log
            b.error_logged_ms = now_ms();
            log_line("[%s] error in '%s', called by %s: %s", id.c_str(), name.c_str(), caller.id.c_str(), err.c_str());
        }
        return refuse(L, err);
    }
    lua_pushboolean(L, 1);
    for (auto &result : results) push(L, result);
    return 1 + (int)results.size();
}
int l_on(lua_State *L) {
    std::string from = name_arg(L, 1), name = name_arg(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    auto &listeners = g_bus[plugin_of(L)].listeners;
    if (listeners.size() >= 1000) luaL_error(L, "plugins.on: too many handlers");
    listeners.push_back({from, name, lua_ref(L, 3)});
    return 0;
}
int l_emit(lua_State *L) {
    event e;
    plugin *p = plugin_of(L);
    e.from = p->id;
    e.name = name_arg(L, 1);
    if (const char *why = reader().read_from(L, 2, &e.args)) return refuse(L, why);
    if (g_bus[p].events >= MAX_EVENTS) return refuse(L, "too many events (200 per 0.1 s)");
    g_bus[p].events++;
    g_events.push_back(std::move(e));
    lua_pushboolean(L, 1);
    return 1;
}
int l_running(lua_State *L) {
    lua_pushboolean(L, running(name_arg(L, 1)) != nullptr);
    return 1;
}
const sub_fn PLUGINS[] = {
    {"provide", l_provide, "(name: string, fn: (from: string, ...any) -> ...any) -> ()",
     "Lets other plugins call fn with ot.plugins.call. `from` is the id of the plugin that calls. If fn errors, they get the error and it "
     "doesn't count against this plugin."},
    {"call", l_call, "(plugin: string, name: string, ...any) -> (boolean, ...any)",
     "Calls what another plugin provides, like pcall: true and what it returned, or false and why (it isn't running, has no such "
     "function, or had an error). Values are copied: nil, booleans, numbers, text, players and tables of those, up to 256 KB. Its time "
     "counts as yours. A plugin that is waiting for you can't be called back."},
    {"emit", l_emit, "(event: string, ...any) -> (boolean, string?)",
     "Tells every plugin that listens with ot.plugins.on, on the next tick. The same values as call. false and why if it can't be sent."},
    {"on", l_on, "(plugin: string, event: string, fn: (...any) -> ()) -> ()",
     "Runs fn when that plugin emits the event. It may be loaded later or reload, this goes on."},
    {"running", l_running, "(plugin: string) -> boolean", "Whether a plugin with this id is loaded and has a server part."},
};
}  // namespace

void build_bus_api(lua_State *L, api_doc *doc) {
    add_table(L, doc, "plugins", "Other plugins on this server, by their id.", PLUGINS, std::size(PLUGINS));
}
void bus_release(const plugin &p) { g_bus.erase(&p); }
void bus_tick() {
    std::vector<event> events;
    events.swap(g_events);  // what a handler emits waits for the next tick, so two plugins can't go round and round in this one
    for (auto &entry : g_bus) entry.second.events = 0;
    for (auto &e : events)
        for (plugin *p : plugins_loaded()) {
            auto found = g_bus.find(p);
            if (found == g_bus.end()) continue;
            std::vector<int> refs;
            for (auto &l : found->second.listeners)
                if (l.from == e.from && l.event == e.name) refs.push_back(l.ref);
            for (int ref : refs) {
                if (!p->L) break;
                plugins_run(*p, ("event " + e.from + "." + e.name).c_str(), [&](lua_State *T) {
                    lua_getref(T, ref);
                    for (auto &arg : e.args) push(T, arg);
                    lua_call(T, (int)e.args.size(), 0);
                });
            }
        }
}
}  // namespace plugin_host
