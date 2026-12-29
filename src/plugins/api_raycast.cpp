// ot.world.raycast for plugins (docs/18 "Raycast"): async, the answer comes from the game of the player nearest the spot
// (raycast.cpp). The callback is dropped if the plugin unloads or reloads meanwhile.
#include <math.h>
#include <iterator>

#include "plugin_host.h"

namespace plugin_host {
namespace {
void push_hit(lua_State *T, const ray_result &result) {
    lua_createtable(T, 0, 3);
    lua_pushnumber(T, result.y);
    lua_setfield(T, -2, "y");
    lua_createtable(T, 0, 3);
    for (int i = 0; i < 3; i++) {
        lua_pushnumber(T, result.normal[i]);
        lua_setfield(T, -2, i == 0 ? "x" : i == 1 ? "y" : "z");
    }
    lua_setfield(T, -2, "normal");
    lua_pushinteger(T, result.by);
    lua_setfield(T, -2, "by");
}
int l_raycast(lua_State *L) {  // raycast(x, z, fn, opts?) -> (boolean, string?)
    double x = luaL_checknumber(L, 1), z = luaL_checknumber(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    double top = NAN, len = 0;
    if (lua_istable(L, 4)) {
        lua_getfield(L, 4, "top");
        if (lua_isnumber(L, -1)) top = lua_tonumber(L, -1);
        lua_getfield(L, 4, "length");
        if (lua_isnumber(L, -1)) len = lua_tonumber(L, -1);
        lua_pop(L, 2);
    }
    plugin *p = plugin_of(L);
    lua_pushvalue(L, 3);
    int ref = lua_ref(L, -1);
    lua_pop(L, 1);
    std::string id = p->id, err;
    uint32_t generation = p->generation;
    uint32_t req = raycast_request(x, z, top, (float)len, [id, generation, ref](const ray_result &result) {
        for (plugin *live : plugins_loaded()) {
            if (live->id != id || live->generation != generation) continue;
            plugins_call_ref(*live, ref, [&](lua_State *T) {
                if (!result.ok) {
                    lua_pushnil(T);
                    lua_pushstring(T, result.err.c_str());
                    return 2;
                }
                if (result.hit) {
                    push_hit(T, result);
                    return 1;
                }
                lua_pushnil(T);
                lua_pushstring(T, "no ground there");
                return 2;
            }, "raycast");
            if (live->L) lua_unref(live->L, ref);
        }
    }, &err);
    if (!req) {
        lua_unref(L, ref);
        lua_pushboolean(L, 0);
        lua_pushstring(L, err.c_str());
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}
const sub_fn WORLD[] = {
    {"raycast", l_raycast,
     "(x: number, z: number, done: (hit: RayHit?, err: string?) -> (), options: { top: number?, length: number? }?) -> "
     "(boolean, string?)",
     "A ray straight down at x/z, cast by the game of the player nearest that spot (within 1000 m: only their game has "
     "the world loaded there). Async: done(hit) usually within a frame or two plus their ping, done(nil, why) on a miss "
     "or after 2 s without an answer. Starts at `top` (default: that player's height + 200 m), `length` metres "
     "(default 600). Returns false and why when nobody is near enough. Vehicles are not hit."},
};
}  // namespace

void raycast_api_types(api_doc *doc) {
    doc->types.push_back({"RayHit", "{ y: number, normal: { x: number, y: number, z: number }, by: number }",
                          "Where a ray hit: the height, the surface normal and the id of the player whose game cast it."});
}
void build_raycast_api(lua_State *L, api_doc *doc) {
    add_table(L, doc, "world", "The game world as the players' games see it (docs/18 \"Raycast\").", WORLD, std::size(WORLD));
}
}  // namespace plugin_host
