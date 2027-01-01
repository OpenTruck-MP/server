// ot.rules (docs/18 "Rules"): a plugin sets a rule on top of what the host chose (rules.cpp), until it takes it back or unloads.
#include <math.h>
#include <string.h>
#include <iterator>

#include "plugin_host.h"

namespace plugin_host {
namespace {
struct rule_name {
    const char *name;
    otp::rule_id id;
};
const rule_name NAMES[] = {{"fatigue", otp::RULE_FATIGUE}, {"fines", otp::RULE_FINES}, {"fuel", otp::RULE_FUEL}, {"speedLimit", otp::RULE_SPEED_LIMIT}, {"trafficDensity", otp::RULE_TRAFFIC_DENSITY},
                           {"gameJobs", otp::RULE_GAME_JOBS}};

otp::rule_id rule_arg(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    for (auto &known : NAMES)
        if (!strcmp(name, known.name)) return known.id;
    luaL_error(L, "rules: no rule '%s', there is fatigue, fines, fuel, speedLimit, trafficDensity and gameJobs", name);
}
int l_get(lua_State *L) {
    otp::rule_id id = rule_arg(L);
    int value = rule_get(id);
    if (value == RULE_PLAYER) lua_pushnil(L);
    else if (id == otp::RULE_TRAFFIC_DENSITY || (id == otp::RULE_SPEED_LIMIT && value)) lua_pushinteger(L, value);
    else lua_pushboolean(L, value);
    return 1;
}
int l_set(lua_State *L) {
    otp::rule_id id = rule_arg(L);
    int value = RULE_PLAYER;
    if (lua_isboolean(L, 2) && id != otp::RULE_TRAFFIC_DENSITY && !(id == otp::RULE_SPEED_LIMIT && lua_toboolean(L, 2))) value = lua_toboolean(L, 2);
    else if (lua_type(L, 2) == LUA_TNUMBER && (id == otp::RULE_TRAFFIC_DENSITY || id == otp::RULE_SPEED_LIMIT)) {
        double number = lua_tonumber(L, 2);
        value = number >= 0 && number <= 1000 ? (int)lround(number) : -2;
        if (id == otp::RULE_SPEED_LIMIT && !value) value = -2;
    } else if (!lua_isnoneornil(L, 2)) value = -2;
    if (value != RULE_PLAYER && (value < 0 || !rule_value_ok(id, value)))
        luaL_error(L, "rules.set: %s", id == otp::RULE_SPEED_LIMIT ? "speedLimit takes 20 to 200 km/h, false or nil" : id == otp::RULE_TRAFFIC_DENSITY ? "trafficDensity takes 0 to 10 or nil" : "that rule takes true, false or nil");
    lua_pushboolean(L, rule_plugin_set(plugin_of(L)->id, id, value));
    return 1;
}
const sub_fn RULES[] = {
    {"get", l_get, "(rule: RuleName) -> (boolean | number)?", "What a rule is now, from you, another plugin or the host. nil = every player's own setting."},
    {"set", l_set, "(rule: RuleName, value: (boolean | number)?) -> boolean",
     "Sets a rule for everyone, over what the host chose. nil takes yours back, which also happens when your plugin unloads. "
     "false if another plugin has set that rule."},
};
}  // namespace

void build_rules_api(lua_State *L, api_doc *doc) {
    if (doc)
        doc->types.push_back({"RuleName", "\"fatigue\" | \"fines\" | \"fuel\" | \"speedLimit\" | \"trafficDensity\" | \"gameJobs\"",
                              "fatigue, fines and fuel are true or false. speedLimit is in km/h, false = no limiter. trafficDensity is 0 to 10. "
                              "gameJobs false = the game's job lists only have this server's jobs."});
    add_table(L, doc, "rules", "Game settings the server decides for everyone (docs/18 \"Rules\").", RULES, std::size(RULES));
}
}  // namespace plugin_host
