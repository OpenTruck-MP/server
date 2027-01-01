// What a server plugin sees (docs/18 "API"): the Player class (LuaBridge), the opentruck module, and require() limited to
// the plugin's own server/ and shared/ files.
#include <stdio.h>
#include <string.h>
#include <algorithm>

#include "luacode.h"
#include "plugin_host.h"  // lua.h first: LuaBridge detects Luau from it
#pragma warning(push)
#pragma warning(disable : 4702)  // unreachable code in LuaBridge's templates
#include "LuaBridge/LuaBridge.h"
#pragma warning(pop)

namespace plugin_host {
// SERVER_TEXT body text: no control characters, <= MAX_SERVER_TEXT bytes, not cut inside a UTF-8 sequence.
std::string clean_text(const char *in, size_t len) {
    std::string out(in, len);
    for (auto &ch : out)
        if ((unsigned char)ch < 0x20 || ch == 0x7f) ch = ' ';
    if (out.size() > (size_t)otp::MAX_SERVER_TEXT) {
        size_t cut = otp::MAX_SERVER_TEXT;
        while (cut && ((unsigned char)out[cut] & 0xC0) == 0x80) cut--;
        out.resize(cut);
    }
    return out;
}
void send_server_text(const sockaddr_in &to, const std::string &text) {
    uint8_t body[1 + otp::MAX_SERVER_TEXT];
    body[0] = (uint8_t)text.size();
    memcpy(body + 1, text.data(), text.size());
    send_msg(to, otp::SERVER_TEXT, 0, body, 1 + body[0]);
}

// ---- Player (LuaBridge class): a handle by id + session nonce, so it never points at a later player in the same slot ----
struct left_key {
    uint16_t id;
    uint32_t nonce;
    std::string key;
};
static std::vector<left_key> g_left_keys;  // the last players who left, oldest first
void remember_key(uint16_t id, uint32_t nonce, const std::string &key) {
    if (key.empty()) return;
    if (g_left_keys.size() >= 256) g_left_keys.erase(g_left_keys.begin());
    g_left_keys.push_back({id, nonce, key});
}
struct lua_player {
    uint16_t id = 0;
    uint32_t nonce = 0;
    std::string name;  // as it was when the handle was made (players who left keep their name)

    player_slot *live() const {
        player_slot *slot = find_player(id);
        return slot && slot->nonce == nonce ? slot : nullptr;
    }
    int get_id() const { return id; }
    std::string get_name() const { return name; }
    bool get_online() const { return live() != nullptr; }
    std::string get_key() const {  // "" only with --auth optional, until (or unless) the client proves a key
        if (player_slot *slot = live()) return slot->key_id;
        for (size_t i = g_left_keys.size(); i-- > 0;)
            if (g_left_keys[i].id == id && g_left_keys[i].nonce == nonce) return g_left_keys[i].key;
        return "";
    }
    bool get_has_menus() const { return live() && menu_shown_by(*live()); }
    bool get_jobs_known() const { return live() && live()->jobs_known; }
    luabridge::LuaRef get_job(lua_State *L) const {
        player_slot *slot = live();
        const player_job *job = slot ? job_now(*slot) : nullptr;
        if (job) push_player_job(L, *job);
        else lua_pushnil(L);
        return luabridge::LuaRef::fromStack(L);
    }
    double get_money() const { return money_get(get_key()); }
    double get_hours_driven() const { return playtime_driven(get_key()) / 3600; }
    double get_hours_online() const { return playtime_online(get_key()) / 3600; }
    int get_group() const {
        player_slot *slot = live();
        return slot ? groups_id(*slot) : 0;
    }
    bool get_guest() const {
        player_slot *slot = live();
        return slot && playtime_guest(*slot);
    }
    std::string get_role() const {
        player_slot *slot = live();
        return slot ? role_of(*slot) : "";
    }
    int can(lua_State *L) {  // p:can(permission) -> bool
        std::string permission = luaL_checkstring(L, 2);
        if (!permission_ok(permission)) luaL_error(L, "can: '%s' isn't a permission name (like jobs.post: a-z 0-9 _ - and dots, up to 48)", permission.c_str());
        player_slot *slot = live();
        lua_pushboolean(L, slot && player_can(*slot, permission));
        return 1;
    }
    std::string get_ip() const {
        player_slot *slot = live();
        return slot ? ip_str(slot->addr) : "";
    }
    double get_x() const { return live() ? live()->pos[0] : 0; }
    double get_y() const { return live() ? live()->pos[1] : 0; }
    double get_z() const { return live() ? live()->pos[2] : 0; }
    double get_speed() const { return live() ? fabsf(live()->speed) : 0; }  // m/s
    // Driver inputs from the STATE drive block (0 when their client doesn't send it: hasInputs false)
    bool get_has_inputs() const { return live() && live()->have_drive; }
    double get_throttle() const { return live() && live()->have_drive ? live()->drive.throttle / 255.0 : 0; }
    double get_brake() const { return live() && live()->have_drive ? live()->drive.brake / 255.0 : 0; }
    double get_clutch() const { return live() && live()->have_drive ? live()->drive.clutch / 255.0 : 0; }
    int get_gear() const { return live() && live()->have_drive ? live()->drive.gear : 0; }
    double get_rpm() const { return live() ? live()->rpm : 0; }
    std::string get_truck() const { return live() ? live()->truck_model : ""; }
    std::string get_truck_name() const { return live() ? truck_name(live()->truck_model) : ""; }
    std::string get_trailer() const { return live() && live()->trailer ? live()->trailer_type : ""; }
    std::string get_cargo() const { return live() && live()->trailer ? live()->cargo : ""; }
    bool get_paused() const { return live() && (live()->state_flags & otp::SF_PAUSED); }
    bool get_has_position() const { return live() && live()->have_state; }
    std::string get_traffic() const {  // what their game runs now (TRAFFIC_OWNER byte 2)
        player_slot *slot = live();
        if (!slot) return "off";
        uint8_t mode = g_traffic_auto || !g_traffic_plugin.empty() ? slot->traffic_mode : g_traffic_mode;
        return mode == otp::TM_LOCAL ? "local" : "off";
    }
    int set_traffic(lua_State *L) {  // p:setTraffic("local"|"off") -> bool: only for the plugin that took the policy over
        const char *mode = luaL_checkstring(L, 2);
        if (strcmp(mode, "local") && strcmp(mode, "off")) luaL_error(L, "setTraffic: \"local\" or \"off\", not '%s'", mode);
        player_slot *slot = live();
        lua_pushboolean(L, slot && g_traffic_plugin == plugin_of(L)->id &&
                               traffic_set_player(*slot, strcmp(mode, "local") ? otp::TM_OFF : otp::TM_LOCAL,
                                                  ("plugin " + plugin_of(L)->id).c_str()));
        return 1;
    }

    int kick(lua_State *L) {  // p:kick([reason]) -> bool
        std::string reason = luaL_optstring(L, 2, ""), err;
        mod_actor acting("plugin " + plugin_of(L)->id);
        lua_pushboolean(L, live() && admin_kick(id, reason, &err));
        return 1;
    }
    int ban(lua_State *L) {  // p:ban([reason], [hours]) -> bool: like `ban <id>`
        std::string reason = luaL_optstring(L, 2, ""), err;
        double hours = luaL_optnumber(L, 3, 0);
        if (!lua_isnoneornil(L, 3) && !(hours > 0 && hours <= 87600)) luaL_error(L, "ban: hours must be above 0, up to 87600");
        long long secs = hours > 0 ? (long long)(hours * 3600) : BAN_DEFAULT;
        if (hours > 0 && secs < 1) secs = 1;
        mod_actor acting("plugin " + plugin_of(L)->id);
        lua_pushboolean(L, live() && admin_ban(id, "", "", reason, &err, "", secs) != nullptr);
        return 1;
    }
    int send(lua_State *L) {  // p:send(text) -> bool: a line in the player's log (SERVER_TEXT)
        size_t len = 0;
        const char *text = luaL_checklstring(L, 2, &len);
        player_slot *slot = live();
        if (slot) send_server_text(slot->addr, clean_text(text, len));
        lua_pushboolean(L, slot != nullptr);
        return 1;
    }
    bool get_ghost() const { return live() && ghost_get(id); }
    int set_ghost(lua_State *L) {  // p:setGhost(bool) -> bool: only for the plugin that took the ghost policy over
        luaL_checktype(L, 2, LUA_TBOOLEAN);
        player_slot *slot = live();
        lua_pushboolean(L, slot && g_ghost_plugin == plugin_of(L)->id &&
                               ghost_set(*slot, lua_toboolean(L, 2) != 0, ("plugin " + plugin_of(L)->id).c_str()));
        return 1;
    }
    // Map dot (mapstyle.cpp): any plugin may set it; the last one to set it owns it until it unloads
    uint32_t get_role_color() const {
        player_slot *slot = live();
        std::string role;
        uint32_t role_rgb = 0xffffff, name_rgb;
        if (slot) role_info(*slot, &role, &role_rgb, &name_rgb);
        return role_rgb;
    }
    uint32_t get_map_color() const {
        bool hidden, has_color;
        uint32_t rgb;
        map_style_get(id, &hidden, &has_color, &rgb);
        return live() && has_color ? rgb : otp::MAP_RGB_DEFAULT;
    }
    bool get_map_hidden() const {
        bool hidden, has_color;
        uint32_t rgb;
        return live() && map_style_get(id, &hidden, &has_color, &rgb) && hidden;
    }
    int set_map_color(lua_State *L) {  // p:setMapColor(rgb | nil) -> bool
        bool has_color = !lua_isnoneornil(L, 2);
        double rgb = has_color ? luaL_checknumber(L, 2) : 0;
        if (has_color && !(rgb >= 0 && rgb <= 0xffffff)) luaL_error(L, "setMapColor: 0xRRGGBB (0..0xFFFFFF) or nil");
        player_slot *slot = live();
        lua_pushboolean(L, slot && map_style_set_color(*slot, has_color, (uint32_t)rgb, plugin_of(L)->id));
        return 1;
    }
    int set_map_hidden(lua_State *L) {  // p:setMapHidden(bool) -> bool
        luaL_checktype(L, 2, LUA_TBOOLEAN);
        player_slot *slot = live();
        lua_pushboolean(L, slot && map_style_set_hidden(*slot, lua_toboolean(L, 2) != 0, plugin_of(L)->id));
        return 1;
    }
    std::string to_string() const { return "Player " + std::to_string(id) + " '" + name + "'"; }
    bool equals(const lua_player &other) const { return id == other.id && nonce == other.nonce; }
};
void push_player(lua_State *L, const player_slot &slot) {
    (void)luabridge::push(L, lua_player{slot.id, slot.nonce, slot.name});
}
void push_player(lua_State *L, uint16_t id, uint32_t nonce, const std::string &name) {
    (void)luabridge::push(L, lua_player{id, nonce, name});
}
bool player_handle(lua_State *L, int idx, uint16_t *id, uint32_t *nonce, std::string *name) {
    auto handle = luabridge::Stack<const lua_player *>::get(L, idx);
    if (!handle || !*handle) return false;
    *id = (*handle)->id, *nonce = (*handle)->nonce, *name = (*handle)->name;
    return true;
}
player_slot *player_arg(lua_State *L, int idx) {
    auto handle = luabridge::Stack<const lua_player *>::get(L, idx);
    if (!handle || !*handle) luaL_argerror(L, idx, "Player expected");
    return (*handle)->live();
}
std::string player_key_arg(lua_State *L, int idx) {
    auto handle = luabridge::Stack<const lua_player *>::get(L, idx);
    if (!handle || !*handle) luaL_argerror(L, idx, "Player expected");
    return (*handle)->get_key();
}

// ---- the opentruck module ----
int l_log(lua_State *L) {
    std::string line;
    for (int i = 1, n = lua_gettop(L); i <= n; i++) {
        size_t len;
        const char *text = luaL_tolstring(L, i, &len);
        if (i > 1) line += ' ';
        line.append(text, len);
        lua_pop(L, 1);
    }
    log_line("[%s] %s", plugin_of(L)->id.c_str(), line.c_str());
    return 0;
}
int l_players(lua_State *L) {
    lua_newtable(L);
    int n = 0;
    for (auto &slot : g_players)
        if (slot.used) {
            push_player(L, slot);
            lua_rawseti(L, -2, ++n);
        }
    return 1;
}
int l_player(lua_State *L) {
    player_slot *slot = find_player((uint16_t)luaL_checkinteger(L, 1));
    if (slot) push_player(L, *slot);
    else lua_pushnil(L);
    return 1;
}
int l_broadcast(lua_State *L) {
    size_t len;
    const char *text = luaL_checklstring(L, 1, &len);
    std::string clean = clean_text(text, len);
    for (auto &slot : g_players)
        if (slot.used) send_server_text(slot.addr, clean);
    return 0;
}
int l_now(lua_State *L) {
    lua_pushnumber(L, (now_ms() - g_start_ms) / 1000.0);
    return 1;
}
int add_timer(lua_State *L, bool repeat) {
    plugin *p = plugin_of(L);
    double secs = luaL_checknumber(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (!(secs >= 0 && secs < 1e7)) luaL_error(L, "bad delay %f", secs);
    if (p->timers.size() >= MAX_TIMERS) luaL_error(L, "too many timers (%d)", (int)MAX_TIMERS);
    uint64_t ms = (uint64_t)(secs * 1000);
    if (repeat && ms < 100) ms = 100;  // the server ticks at 10 Hz
    uint32_t id = p->next_timer++;
    p->timers.push_back({id, now_ms() + ms, repeat ? ms : 0, lua_ref(L, 2)});
    lua_pushinteger(L, id);
    return 1;
}
int l_after(lua_State *L) { return add_timer(L, false); }
int l_every(lua_State *L) { return add_timer(L, true); }
int l_cancel(lua_State *L) {
    plugin *p = plugin_of(L);
    uint32_t id = (uint32_t)luaL_checkinteger(L, 1);
    for (size_t i = 0; i < p->timers.size(); i++)
        if (p->timers[i].id == id) {
            lua_unref(L, p->timers[i].ref);
            p->timers.erase(p->timers.begin() + i);
            lua_pushboolean(L, 1);
            return 1;
        }
    lua_pushboolean(L, 0);
    return 1;
}
int l_on(lua_State *L) {  // onX(fn): upvalue 1 = the event
    int event = (int)lua_tointeger(L, lua_upvalueindex(1));
    luaL_checktype(L, 1, LUA_TFUNCTION);
    plugin_of(L)->handlers[event].push_back(lua_ref(L, 1));
    return 0;
}

bool read_file(const std::string &path, std::string *out) {
    FILE *in = fopen(path.c_str(), "rb");
    if (!in) return false;
    out->clear();
    char buf[16384];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, in)) > 0) out->append(buf, got);
    fclose(in);
    return true;
}
// Compile + load a chunk onto L's stack (the function, or the error message). LUA_OK on success.
int load_chunk(lua_State *L, const std::string &chunk_name, const std::string &source) {
    lua_CompileOptions options = {};
    options.optimizationLevel = 1;
    options.debugLevel = 1;
    size_t size = 0;
    char *bytecode = luau_compile(source.data(), source.size(), &options, &size);
    int status = luau_load(L, ("=" + chunk_name).c_str(), bytecode, size, 0);
    free(bytecode);
    return status;
}

// The folder ./ means in the chunk that called require: "server" for "=<id>/server/main.luau", and the plugin root for
// "=<id>/server/init.luau" (Luau: init.luau stands for its folder).
std::string caller_dir(lua_State *L, const plugin &p) {
    lua_Debug ar = {};
    std::string prefix = "=" + p.id + "/";
    if (!lua_getinfo(L, 1, "s", &ar) || !ar.source || strncmp(ar.source, prefix.c_str(), prefix.size())) return "server";
    std::string file = ar.source + prefix.size();
    size_t slash = file.find_last_of('/');
    std::string dir = slash == std::string::npos ? "" : file.substr(0, slash);
    std::string base = slash == std::string::npos ? file : file.substr(slash + 1);
    if (base == "init.luau" || base == "init.lua") {  // Luau: init.luau stands for its folder, so ./ = the folder's parent
        slash = dir.find_last_of('/');
        dir = slash == std::string::npos ? "" : dir.substr(0, slash);
    }
    return dir;
}
// dir + "/" + rel with . and .. resolved; false when it would leave the plugin folder.
bool join_path(const std::string &dir, const std::string &rel, std::string *out) {
    std::vector<std::string> parts;
    for (const std::string *piece : {&dir, &rel}) {
        size_t at = 0;
        while (at <= piece->size()) {
            size_t slash = piece->find('/', at);
            if (slash == std::string::npos) slash = piece->size();
            std::string part = piece->substr(at, slash - at);
            at = slash + 1;
            if (part.empty() || part == ".") continue;
            if (part == "..") {
                if (parts.empty()) return false;
                parts.pop_back();
            } else parts.push_back(part);
        }
    }
    out->clear();
    for (auto &part : parts) *out += (out->empty() ? "" : "/") + part;
    return !out->empty();
}

// The same paths luau-lsp resolves (with the plugin's .luaurc aliases), all inside the plugin's own folder:
//   require("./opentruck") / require("@opentruck")  the API: any path to a module named opentruck (that file is the
//                          IDE stub, never run); plain "opentruck" too
//   require("./x"), require("../shared/x")   relative to the requiring file
//   require("@shared/x"), require("@server/x")   from the plugin's shared/ or server/ folder
//   require("x")   (no prefix) server/x, then shared/x
// Each path tries <path>.luau, <path>.lua, <path>/init.luau, <path>/init.lua.
int l_require(lua_State *L) {
    plugin *p = plugin_of(L);
    std::string name = luaL_checkstring(L, 1);
    for (const char *ext : {".luau", ".lua"}) {
        size_t ext_len = strlen(ext);
        if (name.size() > ext_len && !name.compare(name.size() - ext_len, ext_len, ext)) name.resize(name.size() - ext_len);
    }
    if (name == "@opentruck" || name == "opentruck") {
        lua_getref(L, p->module_ref);
        return 1;
    }
    bool ok = !name.empty() && name.find("//") == std::string::npos;
    for (char ch : name) ok = ok && (isalnum((unsigned char)ch) || ch == '_' || ch == '-' || ch == '.' || ch == '/' || ch == '@');
    if (!ok) luaL_error(L, "require: bad module path '%s' (letters, digits, _ - . / @)", name.c_str());
    std::vector<std::string> bases;
    std::string joined;
    if (name[0] == '@') {
        size_t slash = name.find('/');
        std::string alias = name.substr(1, slash == std::string::npos ? std::string::npos : slash - 1);
        if ((alias != "shared" && alias != "server") || slash == std::string::npos ||
            !join_path(alias, name.substr(slash + 1), &joined) || joined.compare(0, alias.size() + 1, alias + "/"))
            luaL_error(L, "require: unknown alias in '%s' (@opentruck, @shared/..., @server/...)", name.c_str());
        bases = {joined};
    } else if (!name.compare(0, 2, "./") || !name.compare(0, 3, "../")) {
        if (!join_path(caller_dir(L, *p), name, &joined)) luaL_error(L, "require: '%s' leaves the plugin folder", name.c_str());
        bases = {joined};
    } else {
        if (!join_path("", name, &joined) || joined != name) luaL_error(L, "require: bad module path '%s'", name.c_str());
        if (!name.compare(0, 7, "server/") || !name.compare(0, 7, "shared/")) bases = {name};
        else bases = {"server/" + name, "shared/" + name};
    }
    // A module named opentruck anywhere ("./opentruck", "../opentruck") is the API: that file is the IDE stub, never run.
    if (bases[0] == "opentruck" || (bases[0].size() > 10 && !bases[0].compare(bases[0].size() - 10, 10, "/opentruck"))) {
        lua_getref(L, p->module_ref);
        return 1;
    }
    std::vector<std::string> candidates;
    for (auto &base : bases)
        for (const char *suffix : {".luau", ".lua", "/init.luau", "/init.lua"}) candidates.push_back(base + suffix);
    std::string file, source;
    for (auto &candidate : candidates) {
        std::string path = p->dir + OT_SLASH + candidate;
        std::replace(path.begin(), path.end(), '/', OT_SLASH_C);
        if (read_file(path, &source)) {
            file = candidate;
            break;
        }
    }
    if (file.empty()) luaL_error(L, "require: no module '%s' (tried %s.luau and the like)", name.c_str(), bases[0].c_str());
    auto cached = p->modules.find(file);
    if (cached != p->modules.end()) {
        lua_getref(L, cached->second);
        return 1;
    }
    if (std::find(p->loading.begin(), p->loading.end(), file) != p->loading.end())
        luaL_error(L, "require: cycle through %s", file.c_str());
    if (load_chunk(L, p->id + "/" + file, source) != LUA_OK) lua_error(L);
    struct pop_on_exit {  // errors unwind as C++ exceptions in Luau
        std::vector<std::string> &loading;
        ~pop_on_exit() { loading.pop_back(); }
    } guard{p->loading};
    p->loading.push_back(file);
    lua_call(L, 0, 1);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_pushboolean(L, 1);
    }
    p->modules[file] = lua_ref(L, -1);
    return 1;
}

// ---- the binding table: registers the API and, with a doc, records it for the typings (typings.cpp) ----
const struct {
    const char *name;
    lua_CFunction fn;
    const char *type, *doc;
} FUNCTIONS[] = {
    {"log", l_log, "(...any) -> ()", "Writes `[plugin id] a b c` to the server log (tostring of each argument)."},
    {"players", l_players, "() -> { Player }", "Everyone online now."},
    {"player", l_player, "(id: number) -> Player?", "The player with this id, or nil."},
    {"broadcast", l_broadcast, "(text: string) -> ()",
     "A line in every player's log (<= 200 bytes; control characters become spaces)."},
    {"now", l_now, "() -> number", "Seconds since the server started."},
    {"after", l_after, "(seconds: number, fn: () -> ()) -> number", "Runs fn once after `seconds`. Returns a timer id."},
    {"every", l_every, "(seconds: number, fn: () -> ()) -> number",
     "Runs fn every `seconds` (at least 0.1, the server tick). Returns a timer id. At most 1000 timers per plugin."},
    {"cancel", l_cancel, "(timer: number) -> boolean", "Stops a timer. false if it already ran or never existed."},
};

template <class Class> struct player_binder {  // addProperty/addFunction plus the doc entry
    Class &cls;
    api_doc *doc;
    template <class Getter> player_binder &prop(const char *name, Getter getter, const char *type, const char *text) {
        cls.addProperty(name, getter);
        if (doc) doc->player.push_back({name, type, text});
        return *this;
    }
    template <class Fn>
    player_binder &method(const char *name, Fn fn, const char *params, const char *result, const char *text) {
        cls.addFunction(name, fn);
        if (doc)
            doc->player.push_back({name, std::string("(self: Player") + (*params ? ", " : "") + params + ") -> " + result, text,
                                   params, result});
        return *this;
    }
};

void build_api(plugin &p, api_doc *doc) {
    lua_State *L = p.L;
    if (doc) {
        std::string reasons;
        for (const char *reason : LEAVE_REASONS) reasons += std::string(reasons.empty() ? "" : " | ") + '"' + reason + '"';
        doc->types.push_back({"LeaveReason", reasons, "Why a player left (onPlayerLeave)."});
        doc->types.push_back({"JoinRequest", JOIN_REQUEST_TYPE, "What onJoinRequest gets: the name and address asking to join."});
        world_api_types(doc);
        props_api_types(doc);
        raycast_api_types(doc);
        contact_api_types(doc);
        zones_api_types(doc);
        store_api_types(doc);
        http_api_types(doc);
    }
    auto cls = luabridge::getGlobalNamespace(L).beginClass<lua_player>("Player");
    player_binder<decltype(cls)>{cls, doc}
        .prop("id", &lua_player::get_id, "number", "Session id (reused after the player leaves; handles compare by session).")
        .prop("name", &lua_player::get_name, "string", "Name as they joined.")
        .prop("online", &lua_player::get_online, "boolean", "Still in this session.")
        .prop("key", &lua_player::get_key, "string",
              "Player key id (16 hex digits), stable across name changes. Still set after they left. With --auth optional it is \"\" "
              "until the client proves its key (about a second after joining), or for good if it has none.")
        .prop("role", &lua_player::get_role, "string", "Server role (roles.txt); \"\" = plain member.")
        .method("can", &lua_player::can, "permission: string", "boolean",
                "Whether the host allows them this, like p:can(\"jobs.post\"). Start the name with your plugin's id. Granted with `role allow "
                "<role> <permission>`; nobody has it until then. false if they are gone.")
        .prop("ip", &lua_player::get_ip, "string", "IP address; \"\" once gone.")
        .prop("x", &lua_player::get_x, "number", "World position (game metres), from their last state.")
        .prop("y", &lua_player::get_y, "number", "World position (height).")
        .prop("z", &lua_player::get_z, "number", "World position.")
        .prop("speed", &lua_player::get_speed, "number", "Speed in m/s (x 3.6 = km/h).")
        .prop("throttle", &lua_player::get_throttle, "number", "Throttle pedal 0..1 (effective: cruise control counts).")
        .prop("brake", &lua_player::get_brake, "number", "Brake pedal 0..1 (effective).")
        .prop("clutch", &lua_player::get_clutch, "number", "Clutch pedal 0..1 (effective).")
        .prop("gear", &lua_player::get_gear, "number", "Gear: > 0 forward, < 0 reverse, 0 neutral.")
        .prop("rpm", &lua_player::get_rpm, "number", "Engine rpm (0 = unknown).")
        .prop("hasInputs", &lua_player::get_has_inputs, "boolean",
              "Their client sends pedals and gear (2026-10-17 or newer); false = throttle/brake/clutch/gear read 0.")
        .prop("truck", &lua_player::get_truck, "string",
              "The truck they drive, like \"peterbilt.389\". \"\" until their game sent it, about a second after joining.")
        .prop("truckName", &lua_player::get_truck_name, "string", "The same to show to people, like \"Peterbilt 389\".")
        .prop("trailer", &lua_player::get_trailer, "string",
              "The type of the coupled trailer, like \"box\" or \"flatbed\". \"\" without one.")
        .prop("cargo", &lua_player::get_cargo, "string",
              "What's in the coupled trailer, named like in ot.jobs. \"\" if it's empty or there is none.")
        .prop("paused", &lua_player::get_paused, "boolean", "Their game is paused.")
        .prop("hasPosition", &lua_player::get_has_position, "boolean", "A state arrived since joining (x/y/z are valid).")
        .prop("traffic", &lua_player::get_traffic, "\"local\" | \"off\"",
              "AI traffic in their game now: \"local\" (their own, unsynced) or \"off\" (held at 0).")
        .method("setTraffic", &lua_player::set_traffic, "mode: \"local\" | \"off\"", "boolean",
                "Sets their AI traffic. Only after ot.traffic.takeOver() (false otherwise, or if they are gone).")
        .prop("ghost", &lua_player::get_ghost, "boolean", "A ghost because a plugin says so (ot.ghost), in a ghost zone, or a guest.")
        .method("setGhost", &lua_player::set_ghost, "ghost: boolean", "boolean",
                "Makes them a ghost, or solid again, for everyone. Only after ot.ghost.takeOver() (false otherwise, or if gone).")
        .prop("roleColor", &lua_player::get_role_color, "number",
              "Their role's colour as 0xRRGGBB (roles.txt); 0xFFFFFF for a plain member (role \"\").")
        .prop("mapColor", &lua_player::get_map_color, "number",
              "Colour of their dot on everyone's world map and minimap, 0xRRGGBB (default blue 0x2F80FF).")
        .method("setMapColor", &lua_player::set_map_color, "rgb: number?", "boolean",
                "Colours their map dot for everyone (0xRRGGBB); nil = back to the default blue. Undone when your plugin "
                "unloads. false if they are gone.")
        .prop("mapHidden", &lua_player::get_map_hidden, "boolean", "Their dot is hidden from other players' maps.")
        .method("setMapHidden", &lua_player::set_map_hidden, "hidden: boolean", "boolean",
                "Hides their dot from every other player's world map and minimap (they still see their own truck). Undone "
                "when your plugin unloads. false if they are gone.")
        .prop("hoursDriven", &lua_player::get_hours_driven, "number", "How many hours they have driven on this server, all visits. Standing still doesn't count.")
        .prop("hoursOnline", &lua_player::get_hours_online, "number", "How many hours they were on this server, all visits.")
        .prop("guest", &lua_player::get_guest, "boolean", "New here (--guest-hours): others drive through them and they can't place props.")
        .prop("group", &lua_player::get_group, "number", "Players with the same number drive in one group (/group). 0 = in no group. The numbers are only good until the server restarts.")
        .prop("money", &lua_player::get_money, "number",
              "Their balance on this server, shared by all plugins. Not the money in their game. 0 for a player without a key.")
        .method("offerJob", job_offer, "job: JobSpec", "(number?, string?)",
                "A job only they see in their freight market. Returns its id for ot.jobs.remove, or nil and why: they are gone, or have 10 "
                "already. It goes away when they leave or your plugin unloads.")
        .prop("job", &lua_player::get_job, "PlayerJob?", "The job they're on, a server job or one of the game's. nil = none, or their client doesn't say.")
        .prop("jobsKnown", &lua_player::get_jobs_known, "boolean", "Their client tells the server about jobs. false = p.job is always nil and there are no job events.")
        .prop("hasMenus", &lua_player::get_has_menus, "boolean", "Their client shows pages of ot.menu. Not yet in onPlayerJoin, it says so a moment later.")
        .method("setGps", player_gps, "x: number?, z: number?", "boolean",
                "Sets their GPS to this place. On a job it's a stop on the way, the destination stays. Without x and z it clears what was set. "
                "Older clients ignore it. false if they are gone.")
        .method("addMoney", money_add, "amount: number", "(boolean, string?)",
                "Adds a whole number to their balance; a negative one takes. false and why when they don't have enough: nothing changes then.")
        .method("fine", money_fine, "amount: number, reason: string", "(number?, string?)",
                "Fines them: takes the amount from their balance, or all they have if that's less, and tells them why. Returns what they paid, "
                "or nil and why: they are gone, or have no key. Never touches the money in their game.")
        .method("setMoney", money_assign, "amount: number", "(boolean, string?)", "Sets their balance, a whole number from 0.")
        .method("kick", &lua_player::kick, "reason: string?", "boolean",
                "Kick with an optional reason shown to them (60 s rejoin block). false if gone.")
        .method("ban", &lua_player::ban, "reason: string?, hours: number?", "boolean",
                "Ban their key, and their IP for a day, like `ban <id>`. No hours = permanent. false if gone.")
        .method("send", &lua_player::send, "text: string", "boolean", "A line in their log (<= 200 bytes). false if gone.");
    cls.addFunction("__tostring", &lua_player::to_string).addFunction("__eq", &lua_player::equals).endClass();

    lua_newtable(L);
    for (auto &fn : FUNCTIONS) {
        lua_pushcfunction(L, fn.fn, fn.name);
        lua_setfield(L, -2, fn.name);
        if (doc) doc->module.push_back({fn.name, fn.type, fn.doc});
    }
    for (int event = 0; event < EV_COUNT; event++) {
        lua_pushinteger(L, event);
        lua_pushcclosure(L, l_on, EVENTS[event].name, 1);
        lua_setfield(L, -2, EVENTS[event].name);
        if (doc) doc->module.push_back({EVENTS[event].name, std::string("(handler: ") + EVENTS[event].handler + ") -> ()", EVENTS[event].doc});
    }
    build_world_api(L, doc);
    build_chat_api(L, doc);
    build_props_api(L, doc);
    build_raycast_api(L, doc);
    build_net_api(L, doc);
    build_menu_api(L, doc);
    build_contact_api(L, doc);
    build_zones_api(L, doc);
    build_rules_api(L, doc);
    build_store_api(L, doc);
    build_db_api(L, doc);
    build_money_api(L, doc);
    build_settings_api(L, p, doc);
    build_bus_api(L, doc);
    build_http_api(L, doc);
    lua_pushinteger(L, API_VERSION);
    lua_setfield(L, -2, "api");
    lua_newtable(L);
    for (auto field : {std::make_pair("id", &p.id), std::make_pair("name", &p.name), std::make_pair("version", &p.version)}) {
        lua_pushstring(L, field.second->c_str());
        lua_setfield(L, -2, field.first);
    }
    lua_setfield(L, -2, "plugin");
    if (doc) {
        doc->module.push_back({"api", "number", "The API version this server runs (plugin.toml `api`)."});
        doc->module.push_back({"plugin", "{ id: string, name: string, version: string }", "This plugin, from its plugin.toml."});
    }
    p.module_ref = lua_ref(L, -1);
    lua_setglobal(L, "opentruck");
    lua_pushcfunction(L, l_require, "require");
    lua_setglobal(L, "require");
    lua_pushcfunction(L, l_log, "print");  // Luau's own goes straight to stdout: no time, no plugin id, not on the admin page
    lua_setglobal(L, "print");
}
}  // namespace plugin_host
