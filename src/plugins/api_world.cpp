// World policy API for plugins (docs/18 "World"): ot.jobs, ot.weather, ot.traffic, ot.ghost, and the events that feed them
// (onWeatherRoll here; onPositions/onPause/onResume fire from plugins.cpp). The mechanisms stay native (jobs.cpp,
// weather.cpp, traffic.cpp); without a plugin the server behaves as before.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <iterator>

#include "plugin_host.h"

namespace plugin_host {
// t.<name> = { fns } on the table at the top of the stack, and its type (one field per function, with docs) for the typings.
void add_table(lua_State *L, api_doc *doc, const char *name, const char *text, const sub_fn *fns, size_t count) {
    lua_createtable(L, 0, (int)count);
    std::string type = "{\n";
    for (size_t i = 0; i < count; i++) {
        lua_pushcfunction(L, fns[i].fn, fns[i].name);
        lua_setfield(L, -2, fns[i].name);
        type += std::string("        --- ") + fns[i].doc + "\n        " + fns[i].name + ": " + fns[i].type + ",\n";
    }
    lua_setfield(L, -2, name);
    if (doc) doc->module.push_back({name, type + "    }", text});
}
namespace {

// ---- ot.jobs ----
uint64_t token_field(lua_State *L, int spec, const char *what, const char *field) {
    lua_getfield(L, spec, field);
    const char *text = lua_tostring(L, -1);
    uint64_t token = text ? otp::token(text) : 0;
    lua_pop(L, 1);
    if (!token) luaL_error(L, "%s: %s must be a name (a-z 0-9 _, <= 12 chars)", what, field);
    return token;
}
int post(lua_State *L, int spec, const char *what, const player_slot *only) {
    luaL_checktype(L, spec, LUA_TTABLE);
    auto name = [&](const char *field) { return token_field(L, spec, what, field); };
    otp::job_body job = {0, name("srcCompany"), name("srcCity"), name("dstCompany"), name("dstCity"), name("cargo"), 72, 2};
    lua_getfield(L, spec, "hours");
    if (!lua_isnil(L, -1)) job.hours = (uint16_t)std::min(std::max(luaL_checknumber(L, -1), 0.0), 65535.0);
    lua_getfield(L, spec, "urgency");
    if (!lua_isnil(L, -1)) job.urgency = (uint8_t)std::min(std::max(luaL_checknumber(L, -1), 0.0), 255.0);
    lua_getfield(L, spec, "pay");
    double pay = lua_isnil(L, -1) ? 0 : luaL_checknumber(L, -1);
    if (!(pay >= 0 && pay <= 10000000) || pay != (uint32_t)pay) luaL_error(L, "%s: pay is a whole number from 0 to 10000000", what);
    lua_pop(L, 3);
    std::string err;
    uint32_t id = job_post(job, plugin_of(L)->id, &err, only, (uint32_t)pay);
    if (!id) {
        lua_pushnil(L);
        lua_pushstring(L, err.c_str());
        return 2;
    }
    lua_pushinteger(L, id);
    return 1;
}
int l_jobs_post(lua_State *L) { return post(L, 1, "jobs.post", nullptr); }  // post(spec) -> (id?, err?)
int l_jobs_remove(lua_State *L) {
    lua_Integer id = luaL_checkinteger(L, 1);
    lua_pushboolean(L, id > 0 && job_remove((uint32_t)id) > 0);
    return 1;
}
int l_jobs_list(lua_State *L) {
    lua_createtable(L, (int)g_jobs.size(), 0);
    int n = 0;
    for (auto &job : g_jobs) {
        lua_createtable(L, 0, 9);
        char name[13];
        lua_pushinteger(L, job.id);
        lua_setfield(L, -2, "id");
        for (auto field : {std::make_pair("srcCompany", job.src_company), std::make_pair("srcCity", job.src_city),
                           std::make_pair("dstCompany", job.dst_company), std::make_pair("dstCity", job.dst_city),
                           std::make_pair("cargo", job.cargo)}) {
            lua_pushstring(L, otp::token_str(field.second, name));
            lua_setfield(L, -2, field.first);
        }
        lua_pushinteger(L, job.hours);
        lua_setfield(L, -2, "hours");
        lua_pushinteger(L, job.urgency);
        lua_setfield(L, -2, "urgency");
        lua_pushnumber(L, job_pay(job.id));
        lua_setfield(L, -2, "pay");
        lua_pushstring(L, job_owner(job.id).c_str());
        lua_setfield(L, -2, "owner");
        if (const player_slot *only = job_only_for(job.id)) {
            push_player(L, *only);
            lua_setfield(L, -2, "onlyFor");
        }
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}
// Job points (company table, docs/11 "Company table")
void push_point(lua_State *L, const company_point &point, double distance) {
    lua_createtable(L, 0, 9);
    for (auto field : {std::make_pair("company", &point.company), std::make_pair("city", &point.city),
                       std::make_pair("cityName", &point.city_name), std::make_pair("dlc", &point.dlc)}) {
        lua_pushstring(L, field.second->c_str());
        lua_setfield(L, -2, field.first);
    }
    for (auto field : {std::make_pair("x", point.x), std::make_pair("y", point.y), std::make_pair("z", point.z)}) {
        lua_pushnumber(L, field.second);
        lua_setfield(L, -2, field.first);
    }
    if (distance >= 0) {
        lua_pushnumber(L, distance);
        lua_setfield(L, -2, "distance");
    }
}
int l_jobs_companies(lua_State *L) {  // companies(baseOnly?) -> { JobPoint }
    bool base_only = lua_toboolean(L, 1);
    lua_createtable(L, (int)g_company_points.size(), 0);
    int n = 0;
    for (auto &point : g_company_points) {
        if (base_only && !point.dlc.empty()) continue;
        push_point(L, point, -1);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}
int l_jobs_nearest(lua_State *L) {  // nearest(x, z, count?, baseOnly?) -> { JobPoint }
    double x = luaL_checknumber(L, 1), z = luaL_checknumber(L, 2);
    lua_Integer count = luaL_optinteger(L, 3, 5);
    if (count < 1 || count > 10000) luaL_error(L, "jobs.nearest: count must be 1..10000");
    auto found = companies_nearest(x, z, (size_t)count, lua_toboolean(L, 4));
    lua_createtable(L, (int)found.size(), 0);
    int n = 0;
    for (auto &[distance, point] : found) {
        push_point(L, *point, distance);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}
void push_strings(lua_State *L, const std::vector<std::string> &list) {
    lua_createtable(L, (int)list.size(), 0);
    for (size_t i = 0; i < list.size(); i++) {
        lua_pushstring(L, list[i].c_str());
        lua_rawseti(L, -2, (int)i + 1);
    }
}
int l_jobs_cargo(lua_State *L) {  // cargo(company) -> { sends, accepts }
    auto it = g_company_cargo.find(luaL_checkstring(L, 1));
    static const company_cargo none;
    const company_cargo &cargo = it == g_company_cargo.end() ? none : it->second;
    lua_createtable(L, 0, 2);
    push_strings(L, cargo.sends);
    lua_setfield(L, -2, "sends");
    push_strings(L, cargo.accepts);
    lua_setfield(L, -2, "accepts");
    return 1;
}

const sub_fn JOBS[] = {
    {"post", l_jobs_post, "(job: JobSpec) -> (number?, string?)",
     "Posts a freight job to every player's market. Returns its id, or nil and why. Your plugin's jobs are not saved and "
     "go away when it unloads."},
    {"remove", l_jobs_remove, "(id: number) -> boolean", "Removes a job (any job, also an admin's). false if there is none."},
    {"list", l_jobs_list, "() -> { Job }", "Every job on the server, admin ones included (owner \"\")."},
    {"companies", l_jobs_companies, "(baseOnly: boolean?) -> { JobPoint }",
     "Every job point (a company in a city) in the server's company table (companies.txt). baseOnly: only those every "
     "player has (no paid map DLC). Empty when the server has no table."},
    {"nearest", l_jobs_nearest, "(x: number, z: number, count: number?, baseOnly: boolean?) -> { JobPoint }",
     "The `count` (default 5) job points nearest to world x/z (e.g. a player's p.x/p.z), closest first, with "
     "`distance` in game metres (straight line; road km is roughly metres x 0.024)."},
    {"cargo", l_jobs_cargo, "(company: string) -> CompanyCargo",
     "What a company (token, e.g. \"sf_port\") sends and accepts: base-game cargo tokens for JobSpec.cargo. A job "
     "needs a cargo the source sends and the target accepts."},
};

// ---- ot.weather ----
int l_weather_get(lua_State *L) {
    lua_createtable(L, 0, 2);
    lua_pushboolean(L, weather_rain());
    lua_setfield(L, -2, "rain");
    lua_pushnumber(L, weather_seconds_left());
    lua_setfield(L, -2, "secondsLeft");
    return 1;
}
int l_weather_set(lua_State *L) {
    luaL_checktype(L, 1, LUA_TBOOLEAN);
    double minutes = luaL_optnumber(L, 2, 0);
    if (!(minutes >= 0 && minutes <= 24 * 60)) luaL_error(L, "weather.set: minutes must be 0..1440");
    weather_set(lua_toboolean(L, 1), (float)minutes, ("plugin " + plugin_of(L)->id).c_str());
    return 0;
}
int l_time_get(lua_State *L) {
    double secs;
    float rate;
    if (!world_time_get(&secs, &rate)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, (int)(secs / 3600));
    lua_setfield(L, -2, "hour");
    lua_pushinteger(L, (int)(secs / 60) % 60);
    lua_setfield(L, -2, "minute");
    lua_pushnumber(L, secs);
    lua_setfield(L, -2, "seconds");
    lua_pushnumber(L, rate);
    lua_setfield(L, -2, "rate");
    return 1;
}
int l_time_set(lua_State *L) {
    double hour = luaL_checknumber(L, 1), minute = luaL_optnumber(L, 2, 0);
    if (!(hour >= 0 && hour < 24) || !(minute >= 0 && minute < 60) || !(hour * 3600 + minute * 60 < otp::DAY_SECS))
        luaL_error(L, "time.set: an hour from 0 to 23 and a minute from 0 to 59");
    world_time_set(hour * 3600 + minute * 60);
    return 0;
}
int l_time_rate(lua_State *L) {
    if (!world_time_set_rate(luaL_checknumber(L, 1))) luaL_error(L, "time.setRate: out of range, 20 is the game's own speed on open roads");
    return 0;
}
const sub_fn TIME[] = {
    {"get", l_time_get, "() -> GameTime?", "The time of day everyone has now. nil until somebody set it or the first player joined."},
    {"set", l_time_set, "(hour: number, minute: number?) -> ()", "Sets the time of day for everyone now, like the `time` command."},
    {"setRate", l_time_rate, "(rate: number) -> ()", "How many game seconds go by in a real one, for everyone, until the server restarts."},
};
const sub_fn WEATHER[] = {
    {"get", l_weather_get, "() -> Weather", "The weather everyone has now and the seconds until the next roll."},
    {"set", l_weather_set, "(rain: boolean, minutes: number?) -> ()",
     "Sets the weather for everyone now. It lasts `minutes` (default: the native random length), then the next roll."},
};

// ---- ot.traffic ----
int l_traffic_take_over(lua_State *L) {
    lua_pushboolean(L, traffic_claim(plugin_of(L)->id));
    return 1;
}
int l_traffic_release(lua_State *L) {
    traffic_release(plugin_of(L)->id);
    return 0;
}
int l_traffic_owner(lua_State *L) {
    lua_pushstring(L, g_traffic_plugin.c_str());
    return 1;
}
int l_traffic_native(lua_State *L) {
    lua_pushstring(L, g_traffic_auto ? "auto" : g_traffic_mode == otp::TM_LOCAL ? (g_traffic_shared ? "shared" : "local") : "off");
    return 1;
}
const sub_fn TRAFFIC[] = {
    {"takeOver", l_traffic_take_over, "() -> boolean",
     "Takes over who gets AI traffic: the native --traffic auto rule stops and every player stays at \"off\" until you "
     "p:setTraffic(\"local\"). false if another plugin has it. Released when your plugin unloads."},
    {"release", l_traffic_release, "() -> ()", "Gives the policy back to the server (--traffic)."},
    {"owner", l_traffic_owner, "() -> string", "The plugin id that has the policy, \"\" = the server's own (--traffic)."},
    {"native", l_traffic_native, "() -> \"off\" | \"local\" | \"auto\"", "The server's --traffic setting."},
};
// ---- ot.ghost ----
int l_ghost_take_over(lua_State *L) {
    lua_pushboolean(L, ghost_claim(plugin_of(L)->id));
    return 1;
}
int l_ghost_release(lua_State *L) {
    ghost_release(plugin_of(L)->id);
    return 0;
}
int l_ghost_owner(lua_State *L) {
    lua_pushstring(L, g_ghost_plugin.c_str());
    return 1;
}
const sub_fn GHOST[] = {
    {"takeOver", l_ghost_take_over, "() -> boolean",
     "Takes over who is a ghost: clients stop ghosting paused players on their own and follow p:setGhost. Nobody is a "
     "ghost until you say so. false if another plugin has it. Released when your plugin unloads."},
    {"release", l_ghost_release, "() -> ()", "Gives it back to the clients (they ghost paused players)."},
    {"owner", l_ghost_owner, "() -> string", "The plugin id that has the ghost policy, \"\" = the clients' own."},
};
}  // namespace

int job_offer(lua_State *L) {  // p:offerJob(spec) -> (id?, err?)
    player_slot *slot = player_arg(L, 1);
    if (slot) return post(L, 2, "offerJob", slot);
    lua_pushnil(L);
    lua_pushstring(L, "they are gone");
    return 2;
}

void world_api_types(api_doc *doc) {
    doc->types.push_back({"JobSpec",
                          "{ srcCompany: string, srcCity: string, dstCompany: string, dstCity: string, cargo: string, "
                          "hours: number?, urgency: number?, pay: number? }",
                          "A job to post: game token names (a-z 0-9 _, <= 12 chars) as in `job post`; hours default 72, "
                          "urgency 0..2 (default 2). pay = what the server adds to their balance (p.money) when they deliver it, once per player, "
                          "on top of what the game pays. Posting fails when the server's company table doesn't have the destination."});
    jobs_api_types(doc);
    doc->types.push_back({"Job",
                          "{ id: number, srcCompany: string, srcCity: string, dstCompany: string, dstCity: string, "
                          "cargo: string, hours: number, urgency: number, pay: number, owner: string, onlyFor: Player? }",
                          "A job on the server; owner = the plugin that posted it, \"\" = an admin (`job post`). onlyFor = the player "
                          "p:offerJob gave it to, nil = everyone."});
    doc->types.push_back({"JobPoint",
                          "{ company: string, city: string, cityName: string, x: number, y: number, z: number, "
                          "dlc: string, distance: number? }",
                          "A company in a city (ot.jobs.companies / nearest): tokens for JobSpec, world position (game "
                          "metres, y = height), the map DLC it needs (\"\" = base game, e.g. \"dlc_tx\"); distance only "
                          "from nearest."});
    doc->types.push_back({"CompanyCargo", "{ sends: { string }, accepts: { string } }", "ot.jobs.cargo(company)."});
    doc->types.push_back({"GameTime","{ hour: number, minute: number, seconds: number, rate: number }",
                          "ot.time.get(). seconds = since midnight, rate = game seconds per real second."});
    doc->types.push_back({"Weather","{ rain: boolean, secondsLeft: number }", "ot.weather.get()."});
    doc->types.push_back({"WeatherRoll", WEATHER_ROLL_TYPE, "A weather roll: rain or clear, for `minutes` (real time)."});
}

void build_world_api(lua_State *L, api_doc *doc) {
    add_table(L, doc, "jobs", "Server freight jobs (docs/11 \"Server jobs\").", JOBS, std::size(JOBS));
    add_table(L, doc, "time", "The time of day, the same for everyone (docs/08).", TIME, std::size(TIME));
    add_table(L, doc, "weather", "The shared weather (docs/08).", WEATHER, std::size(WEATHER));
    add_table(L, doc, "traffic", "Who gets AI traffic (docs/09, --traffic).", TRAFFIC, std::size(TRAFFIC));
    add_table(L, doc, "ghost",
              "Who is a ghost: others drive through them and they through others (docs/05 \"Ghosting\"). Each client "
              "keeps a ghost until the trucks are apart.",
              GHOST, std::size(GHOST));
}

void world_release(const plugin &p) {
    jobs_remove_owned(p.id);
    traffic_release(p.id);
    ghost_release(p.id);
    rules_release(p.id);
    map_style_release(p.id);
    props_remove_owned(p.id);
}
}  // namespace plugin_host

using namespace plugin_host;

// Read a WeatherRoll-ish result: nil (keep), a boolean or { rain, minutes? }.
static void apply_roll(lua_State *T, bool *rain, float *minutes) {
    bool was = *rain;
    double new_minutes = 0;
    if (lua_isboolean(T, -1)) *rain = lua_toboolean(T, -1);
    else if (lua_istable(T, -1)) {
        lua_getfield(T, -1, "rain");
        if (lua_isboolean(T, -1)) *rain = lua_toboolean(T, -1);
        lua_getfield(T, -2, "minutes");
        if (lua_isnumber(T, -1)) new_minutes = lua_tonumber(T, -1);
        lua_pop(T, 2);
    } else return;
    if (new_minutes > 0 && new_minutes <= 24 * 60) *minutes = (float)new_minutes;
    else if (*rain != was) *minutes = weather_native_minutes(*rain);
}
bool plugins_weather_roll(bool *rain, float *minutes) {
    bool start_rain = *rain;
    float start_minutes = *minutes;
    plugins_each_handler(EV_WEATHER_ROLL, [&](plugin &, lua_State *T) {
        lua_createtable(T, 0, 2);
        lua_pushboolean(T, *rain);
        lua_setfield(T, -2, "rain");
        lua_pushnumber(T, *minutes);
        lua_setfield(T, -2, "minutes");
        return 1;
    }, [&](plugin &, lua_State *T) {
        apply_roll(T, rain, minutes);
        return true;
    });
    return *rain != start_rain || *minutes != start_minutes;
}
