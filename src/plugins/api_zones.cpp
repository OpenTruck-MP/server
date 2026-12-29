// Zones for plugins (docs/18 "Zones"): ot.zones.create/update/remove/get/list/players, onZoneEnter and onZoneExit. A zone is a
// circle on the map (any height). It belongs to the plugin that made it: only that plugin gets its events, and it goes when the
// plugin unloads. Checked here from the STATEs players send, at the 10 Hz plugin tick. Players' games know nothing about them.
#include <math.h>
#include <string.h>
#include <iterator>

#include "plugin_host.h"

namespace plugin_host {
namespace {
constexpr size_t MAX_ZONES = 1000, MAX_ZONE_ID = 64;  // zones per plugin
constexpr double MAX_RADIUS = 100000;
constexpr double EXIT_MARGIN = 2;    // metres past the edge before someone is out, so parking on it doesn't flicker
constexpr double MAX_STEP = 150;     // a longer jump between two ticks is a teleport, not a drive through what lies between

struct visitor {
    uint16_t id;
    std::string name;
};
struct zone {
    uint32_t serial;  // another zone with the same id is another zone
    double x = 0, z = 0, r = 0;
    int data = LUA_REFNIL;
    std::map<uint32_t, visitor> inside;  // by session nonce
};
std::map<plugin *, std::map<std::string, zone>> g_zones;
uint32_t g_next_serial = 1;
struct spot {
    double x, z;
};
std::map<uint32_t, spot> g_last;  // where each player was at the last tick, by nonce

void only_fields(lua_State *L, int t, const char *what, std::initializer_list<const char *> known) {
    lua_pushnil(L);
    while (lua_next(L, t)) {
        const char *key = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : "?";
        bool ok = false;
        for (const char *name : known) ok = ok || !strcmp(key, name);
        if (!ok) luaL_error(L, "%s: unknown field '%s'", what, key);
        lua_pop(L, 1);
    }
}
double number_field(lua_State *L, int t, const char *field) {
    lua_getfield(L, t, field);
    if (lua_type(L, -1) != LUA_TNUMBER || !isfinite(lua_tonumber(L, -1))) luaL_error(L, "zones: circle.%s must be a number", field);
    double value = lua_tonumber(L, -1);
    lua_pop(L, 1);
    return value;
}
void read_shape(lua_State *L, int t, zone *out) {  // t.shape, which is there
    int top = lua_gettop(L);
    lua_getfield(L, t, "shape");
    if (!lua_istable(L, -1)) luaL_error(L, "zones: shape must be { circle = { x, z, r } }");
    only_fields(L, top + 1, "zones: shape", {"circle"});
    lua_getfield(L, top + 1, "circle");
    if (!lua_istable(L, -1)) luaL_error(L, "zones: shape needs circle = { x, z, r }");
    only_fields(L, top + 2, "zones: circle", {"x", "z", "r"});
    out->x = number_field(L, top + 2, "x");
    out->z = number_field(L, top + 2, "z");
    out->r = number_field(L, top + 2, "r");
    if (!(out->r > 0 && out->r <= MAX_RADIUS)) luaL_error(L, "zones: circle.r must be 0 < r <= %.0f metres", MAX_RADIUS);
    lua_settop(L, top);
}
zone *find_zone(lua_State *L, const char *id) {
    auto mine = g_zones.find(plugin_of(L));
    if (mine == g_zones.end()) return nullptr;
    auto it = mine->second.find(id);
    return it == mine->second.end() ? nullptr : &it->second;
}
void push_zone(lua_State *L, const std::string &id, const zone &z) {
    lua_createtable(L, 0, 3);
    lua_pushstring(L, id.c_str());
    lua_setfield(L, -2, "id");
    lua_createtable(L, 0, 1);
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, z.x);
    lua_setfield(L, -2, "x");
    lua_pushnumber(L, z.z);
    lua_setfield(L, -2, "z");
    lua_pushnumber(L, z.r);
    lua_setfield(L, -2, "r");
    lua_setfield(L, -2, "circle");
    lua_setfield(L, -2, "shape");
    lua_getref(L, z.data);
    lua_setfield(L, -2, "data");
}
int refuse(lua_State *L, const char *why) {
    lua_pushboolean(L, 0);
    lua_pushstring(L, why);
    return 2;
}

int l_create(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    only_fields(L, 1, "zones.create", {"id", "shape", "data"});
    lua_getfield(L, 1, "id");
    if (lua_type(L, -1) != LUA_TSTRING) luaL_error(L, "zones.create: id (a string) is required");
    std::string id = lua_tostring(L, -1);
    lua_pop(L, 1);
    if (id.empty() || id.size() > MAX_ZONE_ID) luaL_error(L, "zones.create: id must be 1 to %d characters", (int)MAX_ZONE_ID);
    zone made;
    read_shape(L, 1, &made);
    if (find_zone(L, id.c_str())) return refuse(L, "you already have a zone with this id");
    auto &mine = g_zones[plugin_of(L)];
    if (mine.size() >= MAX_ZONES) return refuse(L, "too many zones");
    lua_getfield(L, 1, "data");
    if (!lua_isnil(L, -1)) made.data = lua_ref(L, -1);
    made.serial = g_next_serial++;
    mine[id] = std::move(made);
    lua_pushboolean(L, 1);
    return 1;
}
int l_update(lua_State *L) {
    const char *id = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    only_fields(L, 2, "zones.update", {"shape", "data"});
    zone *z = find_zone(L, id);
    if (!z) return refuse(L, "no such zone of this plugin");
    lua_getfield(L, 2, "shape");
    if (!lua_isnil(L, -1)) read_shape(L, 2, z);
    lua_getfield(L, 2, "data");
    if (!lua_isnil(L, -1)) {
        lua_unref(L, z->data);
        z->data = lua_ref(L, -1);
    }
    lua_pushboolean(L, 1);
    return 1;
}
int l_remove(lua_State *L) {
    const char *id = luaL_checkstring(L, 1);
    zone *z = find_zone(L, id);
    if (z) {
        lua_unref(L, z->data);
        g_zones[plugin_of(L)].erase(id);
    }
    lua_pushboolean(L, z != nullptr);
    return 1;
}
int l_get(lua_State *L) {
    const char *id = luaL_checkstring(L, 1);
    if (zone *z = find_zone(L, id)) push_zone(L, id, *z);
    else lua_pushnil(L);
    return 1;
}
int l_list(lua_State *L) {
    lua_newtable(L);
    auto mine = g_zones.find(plugin_of(L));
    if (mine == g_zones.end()) return 1;
    int n = 0;
    for (auto &[id, z] : mine->second) {
        push_zone(L, id, z);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}
int l_players(lua_State *L) {
    zone *z = find_zone(L, luaL_checkstring(L, 1));
    lua_newtable(L);
    if (!z) return 1;
    int n = 0;
    for (auto &[nonce, who] : z->inside) {
        player_slot *slot = find_player(who.id);
        if (!slot || slot->nonce != nonce) continue;  // left since the last tick
        push_player(L, *slot);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}
const sub_fn ZONES[] = {
    {"create", l_create, "(zone: ZoneSpec) -> (boolean, string?)",
     "Makes a zone. onZoneEnter runs with the next server tick for players who are already in it. false and why if you "
     "have one with this id already, or 1000 zones. Zones aren't saved: make them again when your plugin loads."},
    {"update", l_update, "(id: string, changes: ZoneChanges) -> (boolean, string?)",
     "Moves or resizes one of your zones, or gives it other data: only the fields you give. Players it moves onto or away "
     "from get their enter or exit."},
    {"remove", l_remove, "(id: string) -> boolean",
     "Removes one of your zones, without an onZoneExit for the players in it. false if you have none with this id."},
    {"get", l_get, "(id: string) -> Zone?", "One of your zones, or nil."},
    {"list", l_list, "() -> { Zone }", "All your zones."},
    {"players", l_players, "(id: string) -> { Player }", "Who is in one of your zones, as of the last server tick."},
};

double path_distance(const spot &a, const spot &b, double x, double z) {  // from (x, z) to the line a player drove
    double ex = b.x - a.x, ez = b.z - a.z, len2 = ex * ex + ez * ez;
    double t = len2 > 0 ? ((x - a.x) * ex + (z - a.z) * ez) / len2 : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return hypot(x - (a.x + ex * t), z - (a.z + ez * t));
}
}  // namespace

void build_zones_api(lua_State *L, api_doc *doc) {
    add_table(L, doc, "zones", "Areas on the map that tell your plugin who drives in and out (docs/18 \"Zones\").", ZONES, std::size(ZONES));
}
void zones_api_types(api_doc *doc) {
    doc->types.push_back({"ZoneShape", "{ circle: { x: number, z: number, r: number } }",
                          "A circle around x/z with radius r (metres, up to 100000). It counts at any height."});
    doc->types.push_back({"ZoneSpec", "{ id: string, shape: ZoneShape, data: any? }",
                          "A zone to make: your own name for it (up to 64 characters), where it is, and anything you want back "
                          "in the events."});
    doc->types.push_back({"ZoneChanges", "{ shape: ZoneShape?, data: any? }", "ot.zones.update: the fields to change."});
    doc->types.push_back({"Zone", "{ id: string, shape: ZoneShape, data: any? }",
                          "One of your zones. data is the value you gave it, not a copy."});
}
void zones_release(plugin &p) { g_zones.erase(&p); }  // the data refs went with its VM

void zones_tick() {
    if (g_zones.empty()) {
        g_last.clear();
        return;
    }
    struct driver {
        uint32_t nonce;
        visitor who;
        spot now, before;
    };
    std::vector<driver> drivers;
    std::map<uint32_t, spot> last;
    for (auto &slot : g_players) {
        if (!slot.used || !slot.have_state) continue;
        spot now = {slot.pos[0], slot.pos[2]};
        auto it = g_last.find(slot.nonce);
        spot before = it != g_last.end() && hypot(now.x - it->second.x, now.z - it->second.z) <= MAX_STEP ? it->second : now;
        drivers.push_back({slot.nonce, {slot.id, slot.name}, now, before});
        last[slot.nonce] = now;
    }
    g_last.swap(last);

    struct zone_event {  // sent once every zone is up to date: handlers can change zones, or unload a plugin
        plugin *p;
        uint32_t generation;
        std::string id;
        uint32_t serial;
        event_id event;
        uint32_t nonce;
        visitor who;
    };
    std::vector<zone_event> events;
    for (auto &[p, zones] : g_zones)
        for (auto &[id, z] : zones) {
            auto add = [&, p = p, &id = id, serial = z.serial](event_id event, uint32_t nonce, const visitor &who) {
                events.push_back({p, p->generation, id, serial, event, nonce, who});
            };
            for (auto it = z.inside.begin(); it != z.inside.end();) {  // left the server
                if (g_last.count(it->first)) {
                    ++it;
                    continue;
                }
                add(EV_ZONE_EXIT, it->first, it->second);
                it = z.inside.erase(it);
            }
            for (auto &d : drivers) {
                double distance = hypot(d.now.x - z.x, d.now.z - z.z);
                if (z.inside.count(d.nonce)) {
                    if (distance <= z.r + EXIT_MARGIN) continue;
                    z.inside.erase(d.nonce);
                    add(EV_ZONE_EXIT, d.nonce, d.who);
                } else if (distance <= z.r) {
                    z.inside[d.nonce] = d.who;
                    add(EV_ZONE_ENTER, d.nonce, d.who);
                } else if (path_distance(d.before, d.now, z.x, z.z) <= z.r) {  // in and out again between two ticks
                    add(EV_ZONE_ENTER, d.nonce, d.who);
                    add(EV_ZONE_EXIT, d.nonce, d.who);
                }
            }
        }

    for (auto &e : events) {
        std::vector<int> handlers;
        for (plugin *p : plugins_loaded())
            if (p == e.p && p->generation == e.generation) handlers = p->handlers[e.event];
        for (int ref : handlers) {
            auto mine = g_zones.find(e.p);  // looked up for every call: the one before may have removed it
            if (mine == g_zones.end()) break;
            auto it = mine->second.find(e.id);
            if (it == mine->second.end() || it->second.serial != e.serial) break;
            plugins_call_ref(*e.p, ref,
                             [&](lua_State *T) {
                                 push_player(T, e.who.id, e.nonce, e.who.name);
                                 push_zone(T, e.id, it->second);
                                 return 2;
                             },
                             EVENTS[e.event].name);
        }
    }
}
}  // namespace plugin_host
