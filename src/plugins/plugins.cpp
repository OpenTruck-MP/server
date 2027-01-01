// Server plugins, phase 1 (Plugins-Plan.md, docs/18): one sandboxed Luau VM per plugin in <plugins dir>\<id>\.
//   plugin.toml      id (= the folder name), name, version, author, api = 1, main = "server/main.luau" (or init.luau, .lua), enabled
//   server/*.luau    the entry point (main) and modules it require()s; shared/*.luau is require-able too
// Sandbox: luaL_sandbox (read-only builtins, a writable global table per plugin), no io/files/os.execute in Luau at all,
// a CPU budget per call (interrupt callback), a memory cap (allocator). A plugin that errors MAX_FAULTS times within
// FAULT_WINDOW_MS is unloaded until `plugin reload <id>`. Single thread, called from the server loop only.
// Events that a plugin call causes (a kick inside onTick -> onPlayerLeave) are queued and run after that call returns, so
// no VM is ever re-entered.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <memory>

#include "plugin_host.h"
#include "toml.h"

using namespace plugin_host;

namespace {
std::string g_dir;
std::vector<std::unique_ptr<plugin>> g_list;
int g_depth;  // > 0 while a plugin call runs
std::vector<std::function<void()>> g_deferred;
int64_t g_qpf;
uint64_t g_last_tick_ms, g_last_positions_ms;
bool g_bundles_dirty;  // a plugin loaded or unloaded: re-pack the client bundles (bundle.cpp) outside the call

int64_t qpc() { return plat_qpc(); }

void *plugin_alloc(void *ud, void *ptr, size_t osize, size_t nsize) {
    plugin *p = (plugin *)ud;
    if (!ptr) osize = 0;
    if (nsize == 0) {
        free(ptr);
        p->mem_used -= osize;
        return nullptr;
    }
    if (p->mem_limited && nsize > osize && p->mem_used - osize + nsize > MEM_CAP) return nullptr;  // Luau raises "not enough memory"
    void *out = realloc(ptr, nsize);
    if (out) {
        p->mem_used = p->mem_used - osize + nsize;
        p->mem_peak = std::max(p->mem_peak, p->mem_used);
    }
    return out;
}
void plugin_interrupt(lua_State *L, int gc) {
    if (gc >= 0) return;  // GC step: not a safe point to raise from
    plugin *p = plugin_of(L);
    if (over_budget(*p))  // stays past the deadline: a script that pcall()s the error is stopped again
        luaL_error(L, "cpu budget exceeded (%d ms)", p->budget_ms);
}

// ---- calls ----
void flush_deferred();
void fault(plugin &p, const char *what, const std::string &message) {
    log_line("[%s] error in %s: %s", p.id.c_str(), what, message.c_str());
    p.last_error = message;
    uint64_t now = now_ms();
    p.fault_ms.push_back(now);
    p.fault_ms.erase(std::remove_if(p.fault_ms.begin(), p.fault_ms.end(), [&](uint64_t at) { return now - at > FAULT_WINDOW_MS; }),
                     p.fault_ms.end());
    if (p.fault_ms.size() >= MAX_FAULTS && !p.unload_pending) {
        p.unload_pending = true;
        p.unload_why = "disabled: " + std::to_string(MAX_FAULTS) + " errors within " + std::to_string(FAULT_WINDOW_MS / 1000) +
                       " s (last: " + message + ")";
    }
}
// The function and its arguments are on p.T. Results (nresults) are left on p.T on success.
bool call(plugin &p, int nargs, int nresults, const char *what, int budget_ms = CALL_BUDGET_MS) {
    int64_t start = qpc();
    p.budget_ms = budget_ms;
    p.deadline = start + g_qpf * budget_ms / 1000;
    g_depth++;
    int status = lua_pcall(p.T, nargs, nresults, 0);
    g_depth--;
    p.deadline = 0;
    p.cpu_ms += (qpc() - start) * 1000.0 / g_qpf;
    p.calls++;
    if (status == LUA_OK) return true;
    const char *message = lua_tostring(p.T, -1);
    std::string text = message ? message : "(error object is not a string)";
    lua_pop(p.T, 1);
    fault(p, what, text);
    return false;
}

void announce_unload(plugin &leaving, bool tell_itself);
void unload(plugin &p, const std::string &why, bool run_on_unload) {
    if (p.client_only) {
        p.client_only = false;
        p.status = why;
        g_bundles_dirty = true;
        log_line("plugins: %s %s", p.id.c_str(), why.c_str());
        return;
    }
    if (!p.L || p.unloading) return;
    g_bundles_dirty = true;
    p.unloading = true;
    if (p.status == "running") announce_unload(p, run_on_unload);
    if (run_on_unload)
        for (int ref : std::vector<int>(p.handlers[EV_UNLOAD])) {
            lua_settop(p.T, 0);
            lua_getref(p.T, ref);
            call(p, 0, 0, "onUnload");
        }
    lua_close(p.L);
    p.L = p.T = nullptr;
    world_release(p);
    net_release(p);
    menu_release(p);
    contact_release(p);
    zones_release(p);
    store_release(p);
    bus_release(p);
    for (auto &list : p.handlers) list.clear();
    p.commands.clear();
    p.timers.clear();
    p.modules.clear();
    p.loading.clear();
    p.module_ref = LUA_NOREF;
    p.mem_limited = false;
    p.unload_pending = p.unloading = false;
    p.status = why;
    log_line("plugins: %s %s", p.id.c_str(), why.c_str());
}
void finish(plugin &p) {  // a plugin that hit the fault limit goes once its call is over
    if (p.unload_pending && !g_depth) unload(p, p.unload_why, false);
}

template <class Push> void fire(plugin &p, event_id event, Push push_args) {
    if (!p.L || p.unloading) return;
    for (int ref : std::vector<int>(p.handlers[event])) {  // a copy: handlers may add handlers
        if (!p.L || p.unload_pending) break;
        lua_settop(p.T, 0);
        lua_getref(p.T, ref);
        call(p, push_args(p.T), 0, EVENTS[event].name);
        lua_settop(p.T, 0);
    }
    finish(p);
}
void announce_unload(plugin &leaving, bool tell_itself) {  // onPluginShutdown
    if (tell_itself)
        for (int ref : std::vector<int>(leaving.handlers[EV_PLUGIN_SHUTDOWN])) {
            lua_settop(leaving.T, 0);
            lua_getref(leaving.T, ref);
            lua_pushboolean(leaving.T, 1);
            lua_pushstring(leaving.T, leaving.id.c_str());
            call(leaving, 2, 0, "onPluginShutdown");
        }
    for (auto &other : g_list)
        if (other.get() != &leaving)
            fire(*other, EV_PLUGIN_SHUTDOWN, [&](lua_State *T) {
                lua_pushboolean(T, 0);
                lua_pushstring(T, leaving.id.c_str());
                return 2;
            });
}
template <class Push> void fire_all(event_id event, Push push_args) {
    for (auto &p : g_list) fire(*p, event, push_args);
    flush_deferred();
}
void flush_deferred() {
    while (!g_depth && !g_deferred.empty()) {
        auto next = std::move(g_deferred.front());
        g_deferred.erase(g_deferred.begin());
        next();
    }
}

// ---- loading ----
bool load(plugin &p) {
    p.last_error.clear();
    p.fault_ms.clear();
    std::string text, err;
    std::map<std::string, toml_value> toml;
    auto fail = [&](const std::string &why) {
        if (p.L) unload(p, "failed: " + why, false);
        else {
            p.status = "failed: " + why;
            log_line("plugins: %s %s", p.id.c_str(), p.status.c_str());
        }
        return false;
    };
    if (!read_file(p.dir + OT_SLASH "plugin.toml", &text)) return fail("no plugin.toml");
    if (!toml_parse(text, &toml, &err)) return fail("plugin.toml " + err);
    auto str = [&](const char *key, const std::string &fallback) {
        auto it = toml.find(key);
        return it != toml.end() && it->second.kind == toml_value::STRING ? it->second.text : fallback;
    };
    if (str("id", "") != p.id) return fail("plugin.toml id '" + str("id", "") + "' must match the folder name");
    auto api = toml.find("api");
    if (api == toml.end() || api->second.kind != toml_value::NUMBER || api->second.number != API_VERSION)
        return fail("plugin.toml needs api = " + std::to_string(API_VERSION));
    auto enabled = toml.find("enabled");
    bool on = enabled == toml.end() || enabled->second.kind != toml_value::BOOL || enabled->second.flag, was_on = on;
    if (!http_setup(p, toml, &err)) return fail("plugin.toml " + err);
    if (!settings_load(p, &on, &err)) return fail(err);
    if (!on) {
        p.status = was_on ? "off (enabled = false in plugin_settings/" + p.id + ".toml)" : "off (enabled = false in plugin.toml)";
        log_line("plugins: %s %s", p.id.c_str(), p.status.c_str());
        return false;
    }
    p.name = str("name", p.id);
    p.version = str("version", "0");
    p.author = str("author", "");
    p.main = str("main", "");
    if (p.main.empty()) {  // default entry: the first of server/main.luau, init.luau, main.lua, init.lua
        p.main = "server/main.luau";
        for (const char *entry : {"server/main.luau", "server/init.luau", "server/main.lua", "server/init.lua"}) {
            std::string path = p.dir + OT_SLASH + entry;
            std::replace(path.begin(), path.end(), '/', OT_SLASH_C);
            if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                p.main = entry;
                break;
            }
        }
    }
    bool client_entry = false;
    for (const char *entry : {"client" OT_SLASH "main.luau", "client" OT_SLASH "init.luau", "client" OT_SLASH "main.lua", "client" OT_SLASH "init.lua"})
        client_entry = client_entry || GetFileAttributesA((p.dir + OT_SLASH + entry).c_str()) != INVALID_FILE_ATTRIBUTES;
    std::string server_entry = p.dir + OT_SLASH + p.main;
    std::replace(server_entry.begin(), server_entry.end(), '/', OT_SLASH_C);
    if (client_entry && toml.find("main") == toml.end() && GetFileAttributesA(server_entry.c_str()) == INVALID_FILE_ATTRIBUTES) {
        p.client_only = true;  // nothing runs here; bundle.cpp offers its client/ part
        p.status = "running (client only)";
        g_bundles_dirty = true;
        log_line("plugins: loaded %s %s '%s' (client only)", p.id.c_str(), p.version.c_str(), p.name.c_str());
        return true;
    }
    http_log(p);
    std::string source, main_path = p.dir + OT_SLASH + p.main;
    std::replace(main_path.begin(), main_path.end(), '/', OT_SLASH_C);
    if (p.main.find("..") != std::string::npos || !read_file(main_path, &source)) return fail("no " + p.main);

    static uint32_t loads;
    p.generation = ++loads;
    p.mem_used = p.mem_peak = 0;
    p.cpu_ms = 0;
    p.calls = 0;
    p.L = lua_newstate(plugin_alloc, &p);
    if (!p.L) return fail("lua_newstate");
    lua_callbacks(p.L)->userdata = &p;
    lua_callbacks(p.L)->interrupt = plugin_interrupt;
    luaL_openlibs(p.L);
    build_api(p);
    luaL_sandbox(p.L);
    p.T = lua_newthread(p.L);
    lua_ref(p.L, -1);  // kept until lua_close
    lua_pop(p.L, 1);
    luaL_sandboxthread(p.T);
    p.mem_limited = true;

    if (load_chunk(p.T, p.id + "/" + p.main, source) != LUA_OK) {
        std::string message = lua_tostring(p.T, -1);
        return fail(message);
    }
    if (!call(p, 0, 0, p.main.c_str(), LOAD_BUDGET_MS)) return fail(p.last_error);
    p.status = "running";
    g_bundles_dirty = true;
    log_line("plugins: loaded %s %s '%s'%s%s", p.id.c_str(), p.version.c_str(), p.name.c_str(), p.author.empty() ? "" : " by ",
             p.author.c_str());
    for (int ref : std::vector<int>(p.handlers[EV_LOAD])) {
        lua_settop(p.T, 0);
        lua_getref(p.T, ref);
        if (!call(p, 0, 0, "onLoad", LOAD_BUDGET_MS)) return fail("onLoad: " + p.last_error);
    }
    finish(p);
    flush_deferred();
    return p.L != nullptr;
}

bool valid_id(const std::string &id) {
    if (id.empty() || id.size() > 32) return false;
    for (char ch : id)
        if (!(islower((unsigned char)ch) || isdigit((unsigned char)ch) || ch == '_' || ch == '-')) return false;
    return true;
}
// Add an entry for every <dir>\<id>\plugin.toml not listed yet (sorted by id).
void scan() {
    WIN32_FIND_DATAA found;
    HANDLE find = FindFirstFileA((g_dir + OT_SLASH "*").c_str(), &found);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        std::string id = found.cFileName;
        if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || id[0] == '.') continue;
        if (GetFileAttributesA((g_dir + OT_SLASH + id + OT_SLASH "plugin.toml").c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        bool known = false;
        for (auto &p : g_list) known = known || p->id == id;
        if (known) continue;
        if (!valid_id(id)) {
            log_line("plugins: skipped folder '%s' (ids: a-z 0-9 _ -, <= 32 chars)", id.c_str());
            continue;
        }
        auto p = std::make_unique<plugin>();
        p->id = id;
        p->dir = g_dir + OT_SLASH + id;
        g_list.push_back(std::move(p));
    } while (FindNextFileA(find, &found));
    FindClose(find);
    std::sort(g_list.begin(), g_list.end(), [](const auto &a, const auto &b) { return a->id < b->id; });
}
void rebuild_bundles() {
    if (!g_bundles_dirty || g_depth) return;
    g_bundles_dirty = false;
    std::vector<plugin *> running;
    for (auto &p : g_list)
        if ((p->L && !p->unload_pending) || p->client_only) running.push_back(p.get());
    bundles_rebuild(running);
}
}  // namespace

void plugins_start(const std::string &dir) {
    g_qpf = plat_qpf();
    g_last_tick_ms = now_ms();
    g_dir = dir;
    if (dir.empty()) {
        log_line("plugins: off (--plugins off)");
        return;
    }
    if (GetFileAttributesA(dir.c_str()) == INVALID_FILE_ATTRIBUTES) {
        log_line("plugins: none (no folder %s)", dir.c_str());
        return;
    }
    scan();
    int loaded = 0;
    for (auto &p : g_list) loaded += load(*p);
    log_line("plugins: %d of %zu loaded from %s", loaded, g_list.size(), dir.c_str());
    rebuild_bundles();
}

void plugins_shutdown() {
    fire_all(EV_SHUTDOWN, [](lua_State *) { return 0; });
}
void plugins_stop() {
    for (auto &p : g_list) unload(*p, "unloaded (shutdown)", true);
}

void plugins_tick() {
    net_tick();
    menu_tick();
    uint64_t now = now_ms();
    double dt = (now - g_last_tick_ms) / 1000.0;
    g_last_tick_ms = now;
    for (auto &up : g_list) {
        plugin &p = *up;
        if (!p.L) continue;
        std::vector<std::pair<uint64_t, uint32_t>> due;
        for (auto &timer : p.timers)
            if (timer.due_ms <= now) due.push_back({timer.due_ms, timer.id});
        std::sort(due.begin(), due.end());
        for (auto &[at, id] : due) {
            if (!p.L || p.unload_pending) break;
            auto it = std::find_if(p.timers.begin(), p.timers.end(), [&](const plugin_timer &t) { return t.id == id; });
            if (it == p.timers.end()) continue;  // cancelled by an earlier timer
            lua_settop(p.T, 0);
            lua_getref(p.T, it->ref);
            if (it->every_ms) it->due_ms = std::max(it->due_ms + it->every_ms, now + 1);
            else {
                lua_unref(p.L, it->ref);
                p.timers.erase(it);
            }
            call(p, 0, 0, "timer");
            lua_settop(p.T, 0);
        }
        fire(p, EV_TICK, [&](lua_State *T) {
            lua_pushnumber(T, dt);
            return 1;
        });
    }
    flush_deferred();
    contact_tick();
    zones_tick();
    bus_tick();
    store_tick();
    http_tick();
    rebuild_bundles();  // after a fault unloaded one
    if (now - g_last_positions_ms >= 500) {  // onPositions at 2 Hz
        g_last_positions_ms = now;
        fire_all(EV_POSITIONS, [&](lua_State *T) {
            lua_newtable(T);
            int n = 0;
            for (auto &slot : g_players)
                if (slot.used && slot.have_state) {
                    push_player(T, slot);
                    lua_rawseti(T, -2, ++n);
                }
            return 1;
        });
    }
}

void plugin_host::plugins_each_handler(event_id event, const std::function<int(plugin &, lua_State *)> &push,
                                       const std::function<bool(plugin &, lua_State *)> &result) {
    bool more = true;
    for (auto &up : g_list) {
        plugin &p = *up;
        for (int ref : std::vector<int>(p.handlers[event])) {
            if (!more || !p.L || p.unload_pending) break;
            lua_settop(p.T, 0);
            lua_getref(p.T, ref);
            if (call(p, push(p, p.T), 1, EVENTS[event].name)) more = result(p, p.T);
            if (p.L) lua_settop(p.T, 0);  // result() may run plugin code, and unload it for errors
        }
        finish(p);
        if (!more) break;
    }
    flush_deferred();
}
bool plugin_host::plugins_call_ref(plugin &p, int ref, const std::function<int(lua_State *)> &push, const char *what) {
    if (!p.L || p.unload_pending) return false;
    lua_settop(p.T, 0);
    lua_getref(p.T, ref);
    bool ok = call(p, push(p.T), 0, what);
    lua_settop(p.T, 0);
    finish(p);
    flush_deferred();
    return ok;
}
static int run_body(lua_State *T) {  // a std::function at 1, inside lua_pcall
    (*(const std::function<void(lua_State *)> *)lua_tolightuserdata(T, 1))(T);
    return 0;
}
static void push_body(lua_State *T, const std::function<void(lua_State *)> &body) {
    lua_settop(T, 0);
    lua_pushcfunction(T, run_body, "call");
    lua_pushlightuserdata(T, (void *)&body);
}
bool plugin_host::plugins_run(plugin &p, const char *what, const std::function<void(lua_State *)> &body) {
    if (!p.L || p.unloading || p.unload_pending) return false;
    push_body(p.T, body);
    bool ok = call(p, 1, 0, what);
    if (p.L) lua_settop(p.T, 0);
    finish(p);
    flush_deferred();
    return ok;
}
bool plugin_host::plugins_ask(plugin &p, plugin &caller, const std::function<void(lua_State *)> &body, std::string *err) {
    int64_t start = qpc();
    p.budget_ms = caller.budget_ms;
    p.deadline = caller.deadline;
    g_depth++;
    push_body(p.T, body);
    int status = lua_pcall(p.T, 1, 0, 0);
    g_depth--;
    p.deadline = 0;
    p.cpu_ms += (qpc() - start) * 1000.0 / g_qpf;
    p.calls++;
    if (status != LUA_OK) {
        const char *message = lua_tostring(p.T, -1);
        *err = message ? message : "(error object is not a string)";
    }
    lua_settop(p.T, 0);
    return status == LUA_OK;
}
bool plugin_host::over_budget(const plugin_host::plugin &p) { return p.deadline && qpc() > p.deadline; }
std::vector<plugin *> plugin_host::plugins_loaded() {
    std::vector<plugin *> out;
    for (auto &p : g_list)
        if (p->L && !p->unload_pending) out.push_back(p.get());
    return out;
}

void plugins_fined(const player_slot &player, double amount, double paid, const std::string &reason, const std::string &by) {
    auto run = [id = player.id, nonce = player.nonce, name = player.name, amount, paid, reason, by] {
        fire_all(EV_FINE, [&](lua_State *T) {
            push_player(T, id, nonce, name);
            lua_newtable(T);
            lua_pushnumber(T, amount);
            lua_setfield(T, -2, "amount");
            lua_pushnumber(T, paid);
            lua_setfield(T, -2, "paid");
            lua_pushstring(T, reason.c_str());
            lua_setfield(T, -2, "reason");
            lua_pushstring(T, by.c_str());
            lua_setfield(T, -2, "by");
            return 2;
        });
    };
    if (g_depth) g_deferred.push_back(run);
    else run();
}
void plugins_job(const player_slot &player, const player_job &job, const job_result &result) {
    auto run = [id = player.id, nonce = player.nonce, name = player.name, job, result] {
        uint8_t kind = job.report.kind;
        fire_all(kind == otp::JR_DELIVERED ? EV_JOB_DELIVER : kind == otp::JR_CANCELLED ? EV_JOB_CANCEL : EV_JOB_START, [&](lua_State *T) {
            push_player(T, id, nonce, name);
            push_player_job(T, job, &result);
            return 2;
        });
    };
    if (g_depth) g_deferred.push_back(run);
    else run();
}
void plugins_pause(const player_slot &player, bool paused) {
    auto run = [id = player.id, nonce = player.nonce, name = player.name, paused] {
        fire_all(paused ? EV_PAUSE : EV_RESUME, [&](lua_State *T) {
            push_player(T, id, nonce, name);
            return 1;
        });
    };
    if (g_depth) g_deferred.push_back(run);
    else run();
}

bool plugins_join_request(const std::string &name, const sockaddr_in &from, std::string *reason) {
    for (auto &up : g_list) {
        plugin &p = *up;
        for (int ref : std::vector<int>(p.handlers[EV_JOIN_REQUEST])) {
            if (!p.L || p.unload_pending) break;
            lua_settop(p.T, 0);
            lua_getref(p.T, ref);
            lua_createtable(p.T, 0, 3);
            lua_pushlstring(p.T, name.data(), name.size());
            lua_setfield(p.T, -2, "name");
            lua_pushstring(p.T, ip_str(from).c_str());
            lua_setfield(p.T, -2, "ip");
            lua_pushinteger(p.T, ntohs(from.sin_port));
            lua_setfield(p.T, -2, "port");
            // Allowed: return nothing/nil/true. Refused: return false[, reason] or a reason string. An error refuses too
            // (a broken whitelist must not let everyone in); after MAX_FAULTS the plugin is unloaded and stops gating.
            bool refused = false;
            if (!call(p, 1, 2, "onJoinRequest")) {
                refused = true;
                *reason = "server plugin error, try again later";
            } else if (lua_type(p.T, -2) == LUA_TSTRING) {
                refused = true;
                *reason = lua_tostring(p.T, -2);
            } else if (lua_type(p.T, -2) == LUA_TBOOLEAN && !lua_toboolean(p.T, -2)) {
                refused = true;
                *reason = lua_type(p.T, -1) == LUA_TSTRING ? lua_tostring(p.T, -1) : "refused by the server";
            }
            lua_settop(p.T, 0);
            if (refused) {
                *reason = clean_text(reason->data(), reason->size());
                log_line("plugins: %s refused '%s' from %s: %s", p.id.c_str(), name.c_str(), addr_str(from), reason->c_str());
                finish(p);
                flush_deferred();
                return false;
            }
        }
        finish(p);
    }
    flush_deferred();
    return true;
}

void plugins_player_joined(const player_slot &player) {
    auto run = [id = player.id, nonce = player.nonce, name = player.name] {
        fire_all(EV_PLAYER_JOIN, [&](lua_State *T) {
            push_player(T, id, nonce, name);
            return 1;
        });
    };
    if (g_depth) g_deferred.push_back(run);
    else run();
}

void plugins_player_left(const player_slot &player, uint8_t reason) {
    bundles_player_left(player.id);
    remember_key(player.id, player.nonce, player.key_id);
    std::string why = reason < sizeof LEAVE_REASONS / sizeof *LEAVE_REASONS ? LEAVE_REASONS[reason] : "?";
    auto run = [id = player.id, nonce = player.nonce, name = player.name, why] {
        fire_all(EV_PLAYER_LEAVE, [&](lua_State *T) {
            push_player(T, id, nonce, name);
            lua_pushstring(T, why.c_str());
            return 2;
        });
    };
    if (g_depth) g_deferred.push_back(run);  // e.g. p:kick() inside a handler
    else run();
}

std::vector<plugin_info> plugins_info() {
    std::vector<plugin_info> out;
    for (auto &p : g_list) {
        plugin_info info;
        info.id = p->id, info.name = p->name, info.version = p->version, info.author = p->author;
        info.status = p->status, info.last_error = p->last_error;
        info.running = p->L != nullptr, info.client_only = p->client_only;
        info.mem_used = p->mem_used, info.mem_peak = p->mem_peak;
        for (auto &list : p->handlers) info.handlers += (int)list.size();
        info.commands = (int)p->commands.size();
        info.timers = p->timers.size();
        info.calls = p->calls, info.cpu_ms = p->cpu_ms;
        out.push_back(info);
    }
    return out;
}
// server_cmd.txt: plugin list | plugin reload <id|all> | plugin unload <id|all> | plugin export <id> | plugin import <id>
void plugins_cmd(const char *line) {
    char verb[16] = {}, arg[64] = {};
    sscanf(line, "%*s %15s %63s", verb, arg);
    if (g_dir.empty()) {
        log_line("plugins: off (--plugins off)");
        return;
    }
    if (!strcmp(verb, "list") || !verb[0]) {
        scan();
        log_line("plugins: %zu in %s", g_list.size(), g_dir.c_str());
        for (auto &p : g_list) {
            int handlers = 0;
            for (auto &list : p->handlers) handlers += (int)list.size();
            if (p->L)
                log_line("  %s %s '%s': %s, %.1f/%zu MB (peak %.1f), %d handlers, %zu timers, %llu calls, %.1f ms cpu",
                         p->id.c_str(), p->version.c_str(), p->name.c_str(), p->status.c_str(), p->mem_used / 1048576.0,
                         MEM_CAP >> 20, p->mem_peak / 1048576.0, handlers, p->timers.size(), (unsigned long long)p->calls,
                         p->cpu_ms);
            else log_line("  %s: %s", p->id.c_str(), p->status.c_str());
        }
        bundles_log();
        return;
    }
    bool import = !strcmp(verb, "import");
    if ((import || !strcmp(verb, "export")) && valid_id(arg)) {
        plugin *running = nullptr;
        for (auto &p : g_list)
            if (p->id == arg && p->L) running = p.get();
        if (!import) store_export(arg);
        else store_import(arg, [&] { if (running) unload(*running, "unloaded for import", true); }, [&] { if (running) load(*running); });
        flush_deferred();
        rebuild_bundles();
        return;
    }
    bool reload = !strcmp(verb, "reload") || !strcmp(verb, "load");
    if ((!reload && strcmp(verb, "unload")) || !arg[0]) {
        log_line("cmd: usage: plugin list | plugin reload <id|all> | plugin unload <id|all> | plugin export <id> | plugin import <id>");
        return;
    }
    if (reload) scan();
    std::vector<plugin *> targets;
    for (auto &p : g_list)
        if (!strcmp(arg, "all") || p->id == arg) targets.push_back(p.get());
    if (targets.empty()) {
        log_line("cmd: no plugin '%s' in %s", arg, g_dir.c_str());
        return;
    }
    for (plugin *p : targets) {
        unload(*p, reload ? "unloaded for reload" : "unloaded (plugin unload)", true);
        if (reload) load(*p);
    }
    flush_deferred();
    rebuild_bundles();
}

