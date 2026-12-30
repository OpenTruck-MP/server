// Props for plugins (docs/18 "Props"): ot.props.spawn/update/remove/get/list over the native list in props.cpp. A plugin's
// props only change through it. Unsaved (default): gone when it unloads. save = true: in the autosave/layouts, kept across
// unloads and restarts (find them again with list(), owner = the plugin id). Attached ones go when that player leaves.
// Angles are degrees: heading about +Y (counter-clockwise seen from above; 0 = facing -Z, the game's forward), then pitch
// (nose up) and roll (right side down), as the client's `model` commands use them (docs/07).
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <iterator>

#include "plugin_host.h"

namespace plugin_host {
namespace {
constexpr double DEG = 3.14159265358979323846 / 180;
const char *const LIGHTS[] = {"default", "on", "off", "headlights", "notHeadlights", "beacons", "notBeacons"};  // otp::prop_light
const char *const PARTS[] = {"", "truck", "cabin", "trailer"};                                                   // otp::prop_part

void quat_mul(const double a[4], const double b[4], double out[4]) {
    double r[4] = {a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3], a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2],
                   a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1], a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0]};
    memcpy(out, r, sizeof r);
}
void angles_to_quat(double heading, double pitch, double roll, float q[4]) {
    double yaw_q[4] = {cos(heading * DEG / 2), 0, sin(heading * DEG / 2), 0};
    double pitch_q[4] = {cos(pitch * DEG / 2), sin(pitch * DEG / 2), 0, 0};
    double roll_q[4] = {cos(roll * DEG / 2), 0, 0, -sin(roll * DEG / 2)};  // about forward (-Z): right side down
    double out[4];
    quat_mul(yaw_q, pitch_q, out);
    quat_mul(out, roll_q, out);
    for (int i = 0; i < 4; i++) q[i] = (float)out[i];
}
double heading_of(const float q[4]) {  // the forward axis (-Z) rotated by q, flattened: atan2 like the client's heading_of
    double w = q[0], x = q[1], y = q[2], z = q[3];
    double fx = -(2 * (x * z + w * y)), fz = -(1 - 2 * (x * x + y * y));
    return atan2(-fx, -fz) / DEG;
}

double opt_number(lua_State *L, int table, const char *field, double fallback, bool *given = nullptr) {
    lua_getfield(L, table, field);
    double value = fallback;
    if (!lua_isnil(L, -1)) {
        if (!lua_isnumber(L, -1)) luaL_error(L, "props: %s must be a number", field);
        value = lua_tonumber(L, -1);
        if (given) *given = true;
    }
    lua_pop(L, 1);
    return value;
}
// Reads PropSpec / PropChanges fields from the table at `t` into spec (fields that are absent keep spec's values).
void read_fields(lua_State *L, int t, prop_spec *spec, bool create) {
    lua_getfield(L, t, "model");
    if (lua_isstring(L, -1)) spec->path = lua_tostring(L, -1);
    else if (create) luaL_error(L, "props.spawn: model (a game path like /model/...pmd) is required");
    lua_pop(L, 1);
    for (int i = 0; i < 3; i++) spec->pos[i] = opt_number(L, t, i == 0 ? "x" : i == 1 ? "y" : "z", spec->pos[i]);
    bool turned = false;
    double heading = opt_number(L, t, "heading", heading_of(spec->q), &turned);
    double pitch = opt_number(L, t, "pitch", 0, &turned), roll = opt_number(L, t, "roll", 0, &turned);
    if (turned || create) angles_to_quat(heading, pitch, roll, spec->q);
    for (auto token : {std::make_pair("look", &spec->look), std::make_pair("variant", &spec->variant)}) {
        lua_getfield(L, t, token.first);
        if (lua_isstring(L, -1)) {
            *token.second = otp::token(lua_tostring(L, -1));
            if (!*token.second) luaL_error(L, "props: %s must be a name (a-z 0-9 _, <= 12 chars)", token.first);
        }
        lua_pop(L, 1);
    }
    lua_getfield(L, t, "solid");
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TBOOLEAN);
        spec->solid = lua_toboolean(L, -1) != 0;
    }
    lua_pop(L, 1);
    lua_getfield(L, t, "light");
    if (lua_isstring(L, -1)) {
        const char *light = lua_tostring(L, -1);
        int found = -1;
        for (int i = 0; i < (int)std::size(LIGHTS); i++)
            if (!strcmp(light, LIGHTS[i])) found = i;
        if (found < 0) luaL_error(L, "props: unknown light '%s'", light);
        spec->light = (uint8_t)found;
    }
    lua_pop(L, 1);
    lua_getfield(L, t, "save");
    if (lua_isboolean(L, -1)) spec->save = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    if (create) {  // the layout is fixed once spawned
        lua_getfield(L, t, "layout");
        if (lua_isstring(L, -1)) {
            spec->layout = lua_tostring(L, -1);
            if (!spec->save) luaL_error(L, "props.spawn: layout needs save = true");
        }
        lua_pop(L, 1);
    }
    lua_getfield(L, t, "attach");
    if (lua_isboolean(L, -1) && !lua_toboolean(L, -1)) spec->attached = false;  // update{attach = false}: detach
    else if (lua_istable(L, -1)) {
        int a = lua_gettop(L);
        lua_getfield(L, a, "player");
        if (!lua_isnumber(L, -1) && !lua_isnil(L, -1)) lua_getfield(L, -1, "id");  // a Player
        if (!lua_isnumber(L, -1)) luaL_error(L, "props: attach.player must be a Player or an id");
        spec->attach.player = (uint16_t)lua_tointeger(L, -1);
        lua_settop(L, a);
        lua_getfield(L, a, "part");
        const char *part = lua_isstring(L, -1) ? lua_tostring(L, -1) : "truck";
        spec->attach.part = 0;
        for (int i = 1; i < (int)std::size(PARTS); i++)
            if (!strcmp(part, PARTS[i])) spec->attach.part = (uint8_t)i;
        if (!spec->attach.part) luaL_error(L, "props: attach.part must be truck, cabin or trailer");
        lua_pop(L, 1);
        // the part's frame: x right, y up, -z forward
        spec->attach.off[0] = (float)opt_number(L, a, "right", 0);
        spec->attach.off[1] = (float)opt_number(L, a, "up", 0);
        spec->attach.off[2] = (float)-opt_number(L, a, "ahead", 0);
        angles_to_quat(opt_number(L, a, "heading", 0), opt_number(L, a, "pitch", 0), opt_number(L, a, "roll", 0), spec->attach.q);
        spec->attached = true;
    } else if (!lua_isnil(L, -1)) luaL_error(L, "props: attach must be a table or false");
    lua_settop(L, t);
}

// spawn{ground = true}: a raycast at x/z, then y = the hit (+ `up`). The prop shows at the given y until the answer comes.
void put_on_ground(uint32_t id, const std::string &plugin, double up) {
    prop_spec spec;
    std::string owner, err;
    uint16_t placed_by;
    if (!prop_get(id, &spec, &owner, &placed_by)) return;
    bool asked = raycast_request(spec.pos[0], spec.pos[2], NAN, 0, [id, plugin, up](const ray_result &result) {
        prop_spec now;
        std::string owner, err;
        uint16_t placed_by;
        if (!result.ok || !result.hit || !prop_get(id, &now, &owner, &placed_by) || owner != plugin || now.attached) {
            if (!result.ok || !result.hit) log_line("[%s] prop %u: no ground found (%s)", plugin.c_str(), id, result.ok ? "miss" : result.err.c_str());
            return;
        }
        now.pos[1] = result.y + up;
        prop_update(id, now, plugin, &err);
    }, &err) != 0;
    if (!asked) log_line("[%s] prop %u: not put on the ground: %s", plugin.c_str(), id, err.c_str());
}
int l_spawn(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    prop_spec spec;
    read_fields(L, 1, &spec, true);
    lua_getfield(L, 1, "ground");
    bool ground = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    double up = spec.pos[1];
    if (ground && !spec.attached) {  // until the ray answers: the nearest player's height, a better guess than y = up
        double best = 1000;
        for (auto &player : g_players)
            if (player.used && player.have_state && hypot(player.pos[0] - spec.pos[0], player.pos[2] - spec.pos[2]) < best) {
                best = hypot(player.pos[0] - spec.pos[0], player.pos[2] - spec.pos[2]);
                spec.pos[1] = player.pos[1] + up;
            }
    }
    std::string err;
    uint32_t id = prop_spawn(spec, plugin_of(L)->id, &err);
    if (!id) {
        lua_pushnil(L);
        lua_pushstring(L, err.c_str());
        return 2;
    }
    if (ground && !spec.attached) put_on_ground(id, plugin_of(L)->id, up);
    lua_pushinteger(L, id);
    return 1;
}
int l_update(lua_State *L) {
    uint32_t id = (uint32_t)luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    prop_spec spec;
    std::string owner, err;
    uint16_t player;
    if (!prop_get(id, &spec, &owner, &player) || owner != plugin_of(L)->id) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "no such prop of this plugin");
        return 2;
    }
    read_fields(L, 2, &spec, false);
    bool ok = prop_update(id, spec, owner, &err);
    lua_pushboolean(L, ok);
    if (ok) return 1;
    lua_pushstring(L, err.c_str());
    return 2;
}
int l_remove(lua_State *L) {
    lua_pushboolean(L, prop_remove_by((uint32_t)luaL_checkinteger(L, 1), plugin_of(L)->id));
    return 1;
}
void push_common(lua_State *L, uint32_t id, const prop_spec &spec) {  // what Prop and PropRequest share
    lua_createtable(L, 0, 12);
    if (id) {
        lua_pushinteger(L, id);
        lua_setfield(L, -2, "id");
    }
    lua_pushstring(L, spec.path.c_str());
    lua_setfield(L, -2, "model");
    for (int i = 0; i < 3; i++) {
        lua_pushnumber(L, spec.pos[i]);
        lua_setfield(L, -2, i == 0 ? "x" : i == 1 ? "y" : "z");
    }
    lua_pushnumber(L, heading_of(spec.q));
    lua_setfield(L, -2, "heading");
    lua_pushstring(L, LIGHTS[spec.light < std::size(LIGHTS) ? spec.light : 0]);
    lua_setfield(L, -2, "light");
    lua_pushboolean(L, spec.solid);
    lua_setfield(L, -2, "solid");
    if (spec.attached) {
        lua_pushinteger(L, spec.attach.player);
        lua_setfield(L, -2, "attachedTo");
        lua_pushstring(L, PARTS[spec.attach.part < std::size(PARTS) ? spec.attach.part : 0]);
        lua_setfield(L, -2, "part");
    }
}
void push_prop(lua_State *L, uint32_t id, const prop_spec &spec, const std::string &owner, uint16_t player) {
    push_common(L, id, spec);
    lua_pushstring(L, owner.c_str());
    lua_setfield(L, -2, "owner");
    lua_pushinteger(L, player);
    lua_setfield(L, -2, "placedBy");
    lua_pushboolean(L, spec.save);
    lua_setfield(L, -2, "saved");
    if (!spec.layout.empty()) {
        lua_pushstring(L, spec.layout.c_str());
        lua_setfield(L, -2, "layout");
    }
}
int l_get(lua_State *L) {
    prop_spec spec;
    std::string owner;
    uint16_t player;
    uint32_t id = (uint32_t)luaL_checkinteger(L, 1);
    if (prop_get(id, &spec, &owner, &player)) push_prop(L, id, spec, owner, player);
    else lua_pushnil(L);
    return 1;
}
int l_list(lua_State *L) {
    lua_newtable(L);
    int n = 0;
    for (uint32_t id : prop_ids()) {
        prop_spec spec;
        std::string owner;
        uint16_t player;
        if (!prop_get(id, &spec, &owner, &player)) continue;
        push_prop(L, id, spec, owner, player);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}
int l_load_layout(lua_State *L) {
    std::string err;
    int count = props_layout_load(luaL_checkstring(L, 1), plugin_of(L)->id, &err);
    if (count < 0) {
        lua_pushnil(L);
        lua_pushstring(L, err.c_str());
        return 2;
    }
    lua_pushinteger(L, count);
    return 1;
}
int l_unload_layout(lua_State *L) {
    lua_pushinteger(L, props_layout_unload(luaL_checkstring(L, 1), plugin_of(L)->id));
    return 1;
}
int l_allowed(lua_State *L) {
    lua_pushboolean(L, prop_model_ok(luaL_checkstring(L, 1)));
    return 1;
}
const sub_fn PROPS[] = {
    {"spawn", l_spawn, "(prop: PropSpec) -> (number?, string?)",
     "Places a model for everyone. Returns its id, or nil and why. Players can't move or delete your props. Without "
     "save = true they go when your plugin unloads; saved ones stay, are in the autosave and layouts, and come back after a "
     "restart (find them with list(): owner = your plugin id). An attached prop goes when that player leaves."},
    {"update", l_update, "(id: number, changes: PropChanges) -> (boolean, string?)",
     "Changes one of your props: only the fields you give. attach = {...} attaches it, attach = false puts it back in the "
     "world at x/y/z. Sent to players with the next server tick (10 Hz), so moving it every tick is fine."},
    {"remove", l_remove, "(id: number) -> boolean", "Removes one of your props. false if it isn't yours or is gone."},
    {"get", l_get, "(id: number) -> Prop?", "Any prop on the server (players' too), or nil."},
    {"list", l_list, "() -> { Prop }", "Every prop on the server (players' and plugins')."},
    {"allowed", l_allowed, "(model: string) -> boolean",
     "Whether players may place this model: false when the host has a list (_prop_models.txt) and it isn't on it. Your own "
     "props aren't checked, so ask this before placing what a player picked."},
    {"loadLayout", l_load_layout, "(name: string) -> (number?, string?)",
     "Puts <layouts>/<name>.props in the world as your props and keeps that file in step: spawn{save = true, layout = name} "
     "adds to it, update/remove change it (written 2 s after a change). A layout that doesn't exist yet starts empty. "
     "Returns how many props it had. Names are shared with players' layouts (`model layout ...`)."},
    {"unloadLayout", l_unload_layout, "(name: string) -> number",
     "Takes a loaded layout's props out of the world (the file stays). Returns how many went."},
};
}  // namespace

void props_api_types(api_doc *doc) {
    std::string lights;
    for (const char *light : LIGHTS) lights += std::string(lights.empty() ? "" : " | ") + '"' + light + '"';
    doc->types.push_back({"PropLight", lights,
                          "The model's blinking flares (docs/07 \"Lights\"): on/off, or following the attached truck's "
                          "headlights / beacons."});
    doc->types.push_back({"PropAttach",
                          "{ player: Player | number, part: (\"truck\" | \"cabin\" | \"trailer\")?, right: number?, up: number?, "
                          "ahead: number?, heading: number?, pitch: number?, roll: number? }",
                          "Ride on a player's vehicle: offsets in metres in the part's frame (within 30 m), angles in degrees "
                          "relative to it. part defaults to truck."});
    doc->types.push_back({"PropSpec",
                          "{ model: string, x: number, y: number, z: number, heading: number?, pitch: number?, roll: number?, "
                          "look: string?, variant: string?, light: PropLight?, solid: boolean?, attach: PropAttach?, save: boolean?, layout: string?, "
                          "ground: boolean? }",
                          "A prop to spawn: a model path (/model/..., .pmd), world position in metres (y = height; it is not "
                          "put on the ground for you) and angles in degrees (heading counter-clockwise from above, 0 = "
                          "facing -z). ground = true puts it on the ground (y then = metres above it) with ot.world.raycast once "
                          "the nearest player's game answers. save = true keeps it (autosave, or your layout `layout`, see "
                          "loadLayout). solid = true: trucks collide with it (every game builds a static collider from the model's .pmc; "
                          "AI traffic ignores it; never on attached props)."});
    doc->types.push_back({"PropChanges",
                          "{ model: string?, x: number?, y: number?, z: number?, heading: number?, pitch: number?, "
                          "roll: number?, look: string?, variant: string?, light: PropLight?, solid: boolean?, attach: (PropAttach | false)?, "
                          "save: boolean? }",
                          "ot.props.update: the fields to change. onPropPlace can return it too (save does nothing there)."});
    doc->types.push_back({"PropRequest",
                          "{ id: number?, model: string, x: number, y: number, z: number, heading: number, light: PropLight, "
                          "solid: boolean, attachedTo: number?, part: string? }",
                          "What a player wants to place (onPropPlace). id is the prop they are changing, nil for a new one. "
                          "ot.props.get(id) still gives it as it was."});
    doc->types.push_back({"Prop",
                          "{ id: number, model: string, x: number, y: number, z: number, heading: number, light: PropLight, solid: boolean, "
                          "owner: string, placedBy: number, saved: boolean, layout: string?, attachedTo: number?, "
                          "part: string? }",
                          "A prop on the server. owner = the plugin that made it (\"\" = a player's; placedBy = their id, 0 "
                          "for a layout's). For an attached prop x/y/z is the pose it had when attached."});
}

void build_props_api(lua_State *L, api_doc *doc) {
    add_table(L, doc, "props", "World props, models placed for everyone (docs/07, docs/18 \"Props\").", PROPS, std::size(PROPS));
}
}  // namespace plugin_host

using namespace plugin_host;

bool plugins_prop_place(const player_slot &player, uint32_t id, prop_spec *spec, std::string *reason) {
    bool keep = true, answered = true;
    uint16_t player_id = player.id;  // a handler may kick them
    uint32_t nonce = player.nonce;
    std::string name = player.name;
    plugins_each_handler(
        EV_PROP_PLACE,
        [&](plugin &, lua_State *T) {
            keep &= answered;  // the handler before this one had an error
            answered = false;
            push_player(T, player_id, nonce, name);
            push_common(T, id, *spec);
            return 2;
        },
        [&](plugin &p, lua_State *T) {
            answered = true;
            bool refused = lua_isboolean(T, -1) && !lua_toboolean(T, -1);
            if (lua_type(T, -1) == LUA_TSTRING) {
                size_t len;
                const char *text = lua_tolstring(T, -1, &len);
                *reason = clean_text(text, len);
                refused = true;
            } else if (lua_istable(T, -1)) {
                prop_spec changed = *spec;
                int ref = lua_ref(T, -1);
                bool ok = plugins_run(p, "onPropPlace's result", [&](lua_State *L) {  // a protected call: reading it can run plugin code
                    lua_settop(L, 0);
                    lua_getref(L, ref);
                    lua_unref(L, ref);
                    read_fields(L, 1, &changed, false);
                    std::string err;
                    if (!prop_spec_ok(changed, &err)) luaL_error(L, "%s", err.c_str());
                });
                if (ok) {
                    changed.save = spec->save;
                    *spec = changed;
                } else {
                    refused = true;
                }
            }
            if (refused) log_line("[%s] refused a prop from %s: %s", p.id.c_str(), name.c_str(), spec->path.c_str());
            keep &= !refused;
            return keep;
        });
    return keep && answered;
}
