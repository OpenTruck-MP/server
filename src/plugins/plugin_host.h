// Shared by the plugin host files (plugins.cpp: loading, calls, events, commands; api.cpp: what a plugin sees).
#pragma once
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "lua.h"
#include "lualib.h"

#include "../server.h"
#include "toml.h"

namespace plugin_host {
constexpr int API_VERSION = 1;
constexpr size_t MEM_CAP = 64u << 20;                   // bytes per VM
constexpr int CALL_BUDGET_MS = 50, LOAD_BUDGET_MS = 1000;  // per event/timer call, and for the main chunk + onLoad
constexpr size_t MAX_FAULTS = 3;
constexpr uint64_t FAULT_WINDOW_MS = 60000;
constexpr size_t MAX_TIMERS = 1000;

// Events: the registration function (ot.<name>(handler)), the handler's Luau type and its doc, for the runtime and the
// generated typings (typings.cpp). Names are static: Luau keeps the debug-name pointer.
enum event_id {
    EV_LOAD, EV_UNLOAD, EV_TICK, EV_PLAYER_JOIN, EV_PLAYER_LEAVE, EV_JOIN_REQUEST, EV_WEATHER_ROLL, EV_POSITIONS, EV_PAUSE,
    EV_RESUME, EV_CHAT, EV_CLIENT_MESSAGE, EV_CONTACT, EV_ZONE_ENTER, EV_ZONE_EXIT, EV_SHUTDOWN, EV_PLUGIN_SHUTDOWN, EV_PROP_PLACE, EV_FINE,
    EV_JOB_START, EV_JOB_DELIVER, EV_JOB_CANCEL, EV_MENU,
    EV_COUNT
};
struct event_info {
    const char *name, *handler, *doc;
};
inline const event_info EVENTS[EV_COUNT] = {
    {"onLoad", "() -> ()", "After the main chunk ran (the main chunk and onLoad share a 1000 ms budget per call)."},
    {"onUnload", "() -> ()", "On `plugin unload` / `plugin reload` and at shutdown. Not run when the plugin is disabled for errors."},
    {"onTick", "(dt: number) -> ()", "Every server tick (10 Hz); dt = seconds since the last tick."},
    {"onPlayerJoin", "(p: Player) -> ()", "A new session joined (after WELCOME and the roster went out). p.key is set, unless the server runs with --auth optional."},
    {"onPlayerLeave", "(p: Player, why: LeaveReason) -> ()", "A player left or was removed; p.online is already false."},
    {"onJoinRequest", "(request: JoinRequest) -> string?",
     "A new session asks to join. Return a reason string to refuse it (shown to them); return nothing to allow. An "
     "error refuses too. The player key is not known yet. (`return false, reason` also refuses.)"},
    {"onWeatherRoll", "(roll: WeatherRoll) -> (boolean | WeatherRoll)?",
     "The server is about to roll the weather (when the last weather ran out). `roll` is the native result (--rain-chance, "
     "random length). Return nothing to keep it, a boolean (rain or not, native length) or a WeatherRoll. With several "
     "handlers, each sees the roll as the ones before left it."},
    {"onPositions", "(players: { Player }) -> ()",
     "Twice a second: everyone online with a position (p.x/p.z, p.speed). Use this instead of reading positions every tick."},
    {"onPause", "(p: Player) -> ()", "A player's game paused (from their STATE flags)."},
    {"onResume", "(p: Player) -> ()", "A player's game is running again after a pause."},
    {"onChat", "(p: Player, text: string) -> (string | boolean)?",
     "A player's chat line (not /commands; muted players never get here). Return nothing (or true) to let it through, "
     "false to drop it, or a string to send instead. Handlers chain: each sees the text as the previous one left it."},
    {"onClientMessage", "(p: Player, msg: any) -> ()",
     "This plugin's own client part (client/) sent ot.net.send(msg). Reliable and in order per player. Treat msg as "
     "hostile: check every field (types, ranges, the player's role) before acting on it. Only messages for this plugin "
     "arrive; a plugin without this handler gets none."},
    {"onContact", "(p: Player, other: Player, contact: Contact) -> ()",
     "Two players' trucks or trailers touched (their boxes met; checked 10 times a second from their positions, so a "
     "glancing hit between two updates can be missed). Once per touch: again only after they were 0.5 m apart. Sizes are "
     "estimates from the wheel positions (generic for clients older than 2026-10-17). Also fires for ghosts "
     "(contact.ghosted)."},
    {"onZoneEnter", "(p: Player, zone: Zone) -> ()",
     "A player's truck drove into one of your zones (ot.zones), or was in it when you made it. Checked 10 times a second from "
     "their positions; driving through a small zone between two checks counts, as an enter and an exit."},
    {"onZoneExit", "(p: Player, zone: Zone) -> ()",
     "A player's truck left one of your zones: 2 m past the edge, so parking on it doesn't repeat. Also when they leave the "
     "server (p.online is false then)."},
    {"onShutdown", "() -> ()",
     "The server is stopping. Everyone is still online, so p:send works. onUnload comes after it. Not when the server is killed or crashes."},
    {"onPluginShutdown", "(self: boolean, id: string) -> ()",
     "A plugin is about to unload or reload. self is true when it is this one (onUnload comes next), id is its plugin id. A plugin "
     "that is stopped for errors doesn't hear about itself."},
    {"onPropPlace", "(p: Player, prop: PropRequest) -> (boolean | string | PropChanges)?",
     "A player places a prop, or moves or changes one (prop.id is set then). Only for players --prop-roles allows, not for props "
     "that plugins or layouts place. Return nothing (or true) to allow it, false to refuse, a string to refuse and tell them "
     "why, or a table with the fields to change. An error refuses it. Handlers chain: each sees the prop as the ones before left it."},
    {"onFine", "(p: Player, fine: Fine) -> ()", "A player was fined, by this plugin or another one (p:fine). The money is already gone."},
    {"onJobStart", "(p: Player, job: PlayerJob) -> ()",
     "A player took a job, a server job or one of the game's own. Not for the one they were on when they joined, that's in p.job. "
     "The job events need a client that reports jobs (p.jobsKnown)."},
    {"onJobDeliver", "(p: Player, job: PlayerJob) -> ()",
     "A player delivered a job. Their client says so: look at job.checked before you give anything for it. The pay of a server job "
     "is already in their balance (job.paid)."},
    {"onJobCancel", "(p: Player, job: PlayerJob) -> ()",
     "A player gave up a job. If it was a server job, it's on offer to them again."},
    {"onMenu", "(p: Player, event: MenuEvent) -> ()",
     "A player pressed something on your page in their F2 menu (ot.menu), or changed a live field. Everything in it is checked against the "
     "page you showed them last."},
};
// remove_reason (otp.h) as plugins see it; LeaveReason in the typings.
inline const char *const LEAVE_REASONS[] = {"left", "timeout", "replaced", "shutdown", "kicked", "banned"};
// The table plugins_join_request (plugins.cpp) passes to onJoinRequest. Keep the two in step.
inline const char *const JOIN_REQUEST_TYPE = "{ name: string, ip: string, port: number }";
// The table onWeatherRoll gets (and may return), plugins_weather_roll in api_world.cpp.
inline const char *const WEATHER_ROLL_TYPE = "{ rain: boolean, minutes: number }";

// What build_api registered, for the typings. Methods keep params/result apart: the .luau stub writes
// `(self: Player, <params>) -> <result>`, the .d.luau definitions `function name(self, <params>): <result>`.
struct api_entry {
    std::string name, type, doc;
    std::string params, result;  // methods only
};
struct api_doc {
    std::vector<api_entry> types;   // export type <name> = <type>
    std::vector<api_entry> player;  // Player fields and methods
    std::vector<api_entry> module;  // the opentruck table
};

struct plugin_timer {
    uint32_t id;
    uint64_t due_ms, every_ms;  // every_ms 0 = once
    int ref;
};
struct plugin {
    std::string id, dir, name, version, author, main;
    std::string status = "not loaded", last_error;
    lua_State *L = nullptr, *T = nullptr;  // T: the sandboxed thread every chunk and handler runs on
    size_t mem_used = 0, mem_peak = 0;
    bool mem_limited = false;  // the cap applies once the libraries are set up
    int64_t deadline = 0;      // QueryPerformanceCounter ticks while a call runs, else 0
    int budget_ms = 0;
    bool unloading = false;    // in unload(): no events, and not a second time
    bool unload_pending = false;
    std::string unload_why;
    std::vector<int> handlers[EV_COUNT];
    struct command {
        int ref;
        std::string help;
    };
    std::map<std::string, command> commands;  // ot.onCommand: lower-case name without the slash
    std::vector<plugin_timer> timers;
    uint32_t next_timer = 1;
    int module_ref = LUA_NOREF;          // the opentruck table
    std::map<std::string, int> modules;  // require cache: file -> ref of its result
    std::vector<std::string> loading;    // require cycle check
    std::vector<uint64_t> fault_ms;
    double cpu_ms = 0;
    uint64_t calls = 0;
    uint32_t generation = 0;  // +1 per load: async callbacks (raycast) from an older load are dropped
    std::map<std::string, toml_value> settings;  // ot.settings
    bool http_asked = false, http_on = false;             // ot.http: plugin.toml asks, the host's settings file allows
    std::vector<std::string> http_sites, http_own_sites;  // allowed_hosts, and http_hosts from the host
    bool client_only = false; // no server entry, only client/ code (bundle.cpp offers it while this is set)
};

inline plugin *plugin_of(lua_State *L) { return (plugin *)lua_callbacks(L)->userdata; }

// ---- plugins.cpp ----
// Every handler of `event` in every plugin, in order: push() pushes the arguments (returns how many), result() reads the
// handler's one result (on the top of T) when the call succeeded. Not re-entrant (the caller is the server loop).
void plugins_each_handler(event_id event, const std::function<int(plugin &, lua_State *)> &push,
                          const std::function<bool(plugin &, lua_State *)> &result);  // false = stop the chain
// One handler (by registry ref) with push()'s arguments, no results. false when it errored or the plugin is gone.
bool plugins_call_ref(plugin &p, int ref, const std::function<int(lua_State *)> &push, const char *what);
std::vector<plugin *> plugins_loaded();
// Runs body on p's thread inside a protected call, with p's own budget and faults. body does its own lua_call.
bool plugins_run(plugin &p, const char *what, const std::function<void(lua_State *)> &body);
// The same for a call from another plugin that is running now: the caller's time, and an error goes to *err, not to p's faults.
bool plugins_ask(plugin &p, plugin &caller, const std::function<void(lua_State *)> &body, std::string *err);
bool over_budget(const plugin &p);  // the running call used up its time

// ---- api.cpp ----
void remember_key(uint16_t id, uint32_t nonce, const std::string &key);  // of a player who leaves, so p.key still works
void build_api(plugin &p, api_doc *doc = nullptr);  // the Player class, the opentruck module, require; before luaL_sandbox
std::string clean_text(const char *in, size_t len);  // for SERVER_TEXT and refusal reasons
void push_player(lua_State *L, const player_slot &slot);
void push_player(lua_State *L, uint16_t id, uint32_t nonce, const std::string &name);  // also for players who left
bool player_handle(lua_State *L, int idx, uint16_t *id, uint32_t *nonce, std::string *name);  // false = not a Player
player_slot *player_arg(lua_State *L, int idx);  // a Player argument (error if it isn't one); null when they are gone
std::string player_key_arg(lua_State *L, int idx);  // a Player argument's key, also when they just left; "" = none
bool read_file(const std::string &path, std::string *out);

// A table of functions in the opentruck module (ot.jobs, ot.props, ...), registered and documented together.
struct sub_fn {
    const char *name;
    lua_CFunction fn;
    const char *type, *doc;
};
void add_table(lua_State *L, api_doc *doc, const char *name, const char *text, const sub_fn *fns, size_t count);

// ---- api_bus.cpp: ot.plugins ----
void build_bus_api(lua_State *L, api_doc *doc);
void bus_release(const plugin &p);  // unloading: what it provides and listens to
void bus_tick();                    // delivers events

// ---- api_http.cpp: ot.http ----
bool http_setup(plugin &p, const std::map<std::string, toml_value> &toml, std::string *err);  // plugin.toml: http, allowed_hosts
bool http_sites_read(const toml_value &value, const char *what, std::vector<std::string> *out, std::string *err);
void http_log(plugin &p);  // loading: who may reach what
void http_tick();          // answers, and the reminder about plugins that may use any site
void build_http_api(lua_State *L, api_doc *doc);  // the opentruck table is on top of the stack
void http_api_types(api_doc *doc);

// ---- settings.cpp: ot.settings ----
bool settings_load(plugin &p, bool *enabled, std::string *err);  // *enabled only changes when the host's file says so
void build_settings_api(lua_State *L, const plugin &p, api_doc *doc);  // the opentruck table is on top of the stack

// ---- bundle.cpp: client plugin bundles (docs/18 "Client plugins") ----
void bundles_rebuild(const std::vector<plugin *> &running);  // re-pack, and push the manifest to everyone when it changed
void bundles_log();                                          // for `plugin list`

// ---- api_raycast.cpp: ot.world.raycast ----
void build_raycast_api(lua_State *L, api_doc *doc);
void raycast_api_types(api_doc *doc);

// ---- api_props.cpp: ot.props ----
void build_props_api(lua_State *L, api_doc *doc);
void props_api_types(api_doc *doc);

// ---- api_world.cpp: ot.jobs, ot.weather, ot.traffic, ot.ghost (+ the Player traffic/ghost members in api.cpp) ----
void build_world_api(lua_State *L, api_doc *doc);  // the opentruck table is on top of the stack
void world_api_types(api_doc *doc);
void world_release(const plugin &p);  // unloading: its jobs go, traffic / ghost claims are released

// ---- api_net.cpp: ot.net (PLUGIN_MSG with the plugin's own client part; onClientMessage is an event) ----
void build_net_api(lua_State *L, api_doc *doc);  // the opentruck table is on top of the stack
void net_release(const plugin &p);               // unloading: its message links go
void net_tick();                                 // resends, gap skips, links of players who left

// ---- api_menu.cpp: ot.menu (MENU_*; onMenu is an event: EVENTS above) ----
void build_menu_api(lua_State *L, api_doc *doc);  // the opentruck table is on top of the stack
bool menu_shown_by(const player_slot &slot);      // p.hasMenus
void menu_release(const plugin &p);               // unloading: its pages go
void menu_tick();                                 // from plugins_tick

// ---- api_contact.cpp: onContact (an event: EVENTS above), ot.beforeContact ----
void build_contact_api(lua_State *L, api_doc *doc);  // the opentruck table is on top of the stack
void contact_api_types(api_doc *doc);
void contact_release(plugin &p);  // unloading: its beforeContact registrations go
void contact_tick();              // from plugins_tick: only does work while some plugin listens

// ---- api_zones.cpp: ot.zones (onZoneEnter / onZoneExit are events: EVENTS above) ----
void build_zones_api(lua_State *L, api_doc *doc);  // the opentruck table is on top of the stack
void zones_api_types(api_doc *doc);
void zones_release(plugin &p);  // unloading: its zones go
void zones_tick();              // from plugins_tick

// ---- api_rules.cpp: ot.rules ----
void build_rules_api(lua_State *L, api_doc *doc);

// ---- api_store.cpp: ot.store ----
void build_store_api(lua_State *L, api_doc *doc);  // the opentruck table is on top of the stack
void store_api_types(api_doc *doc);
void build_db_api(lua_State *L, api_doc *doc);  // api_db.cpp: ot.db
int job_offer(lua_State *L);     // api_world.cpp: p:offerJob(job)
int player_gps(lua_State *L);    // api_jobs.cpp: p:setGps(x, z) / p:setGps(), p.job, what the job events get
void push_player_job(lua_State *L, const player_job &job, const job_result *result = nullptr);
void jobs_api_types(api_doc *doc);
int money_add(lua_State *L);
int money_fine(lua_State *L);     // api_money.cpp: (player or key, amount), also p:addMoney / p:setMoney
int money_assign(lua_State *L);
void build_money_api(lua_State *L, api_doc *doc);
void store_export(const std::string &id);       // store_files.cpp: `plugin export` / `plugin import`
void store_import(const std::string &id, const std::function<void()> &stop, const std::function<void()> &start);
void store_release(plugin &p);  // unloading: saves and closes its file
void store_tick();              // from plugins_tick: saves what plugins set since the last one

// ---- api_chat.cpp: onCommand, ot.say (onChat is an event: EVENTS above) ----
void build_chat_api(lua_State *L, api_doc *doc);  // the opentruck table is on top of the stack
int load_chunk(lua_State *L, const std::string &chunk_name, const std::string &source);  // LUA_OK: the function is on L
}  // namespace plugin_host
