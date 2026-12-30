// ot.http (docs/18 "Web requests"): web requests for server plugins, over web.cpp. Off until the host writes http = true in
// <layouts>\plugin_settings\<id>.toml. plugin.toml asks (http = true) and lists the sites (allowed_hosts), the host can add more
// (http_hosts), also local ones. Answers come with the tick, never inside another call.
#include <math.h>
#include <string.h>

#include <algorithm>
#include <iterator>
#include <map>
#include <set>

#include "../web.h"
#include "lua_json.h"
#include "plugin_host.h"

namespace plugin_host {
namespace {
constexpr size_t MAX_WAITING = 50, MAX_HEADERS = 30;
constexpr double PER_MINUTE = 60, BURST = 20;
constexpr uint64_t NAG_MS = 10 * 60000;

struct usage {
    double tokens = BURST;
    uint64_t at_ms = 0, nag_ms = 0;
    std::set<std::string> sites;  // used so far, for the reminder about "*"
};
std::map<std::string, usage> g_usage;

bool any_site(const plugin &p) {
    return std::any_of(p.http_sites.begin(), p.http_sites.end(), [](const std::string &site) { return site[0] == '*' && (site.size() == 1 || site[1] == ':'); });
}
std::string join(const std::vector<std::string> &list) {
    std::string out;
    for (auto &item : list) out += (out.empty() ? "" : ", ") + item;
    return out.empty() ? "none" : out;
}
bool name_ok(const std::string &name) {
    if (name.empty() || name.size() > 100) return false;
    for (char c : name)
        if (!isalnum((unsigned char)c) && c != '-' && c != '_') return false;
    for (const char *ours : {"host", "content-length", "transfer-encoding", "connection", "upgrade", "expect", "te", "trailer", "keep-alive",
                             "proxy-connection", "proxy-authorization", "accept-encoding"})
        if (!_stricmp(name.c_str(), ours)) return false;
    return true;
}
bool has_header(const web_request &request, const char *name) {
    for (auto &header : request.headers)
        if (!_stricmp(header.first.c_str(), name)) return true;
    return false;
}
// Reads the options table at t. Runs inside the plugin's own call, so luaL_error is fine.
void read_options(lua_State *L, int t, web_request *request) {
    if (lua_isnoneornil(L, t)) return;
    luaL_checktype(L, t, LUA_TTABLE);
    lua_getfield(L, t, "headers");
    if (lua_istable(L, -1)) {
        int headers = lua_gettop(L);
        lua_pushnil(L);
        while (lua_next(L, headers)) {
            if (lua_type(L, -2) != LUA_TSTRING || !lua_isstring(L, -1)) luaL_error(L, "http: headers must be { [string]: string }");
            std::string name = lua_tostring(L, -2), value = lua_tostring(L, -1);
            if (!name_ok(name)) luaL_error(L, "http: can't set the header '%s'", name.c_str());
            if (value.size() > 8000 || std::any_of(value.begin(), value.end(), [](char c) { return (unsigned char)c < ' ' || c == 127; }))
                luaL_error(L, "http: the header %s has line breaks or is too long", name.c_str());
            if (request->headers.size() >= MAX_HEADERS) luaL_error(L, "http: too many headers (30 at most)");
            request->headers.push_back({name, value});
            lua_pop(L, 1);
        }
    } else if (!lua_isnil(L, -1)) luaL_error(L, "http: headers must be a table");
    lua_pop(L, 1);
    lua_getfield(L, t, "body");
    bool body = !lua_isnil(L, -1);
    if (body) {
        if (lua_type(L, -1) != LUA_TSTRING) luaL_error(L, "http: body must be a string (use json for a table)");
        size_t len;
        const char *text = lua_tolstring(L, -1, &len);
        if (len > WEB_MAX_BODY) luaL_error(L, "http: the body is too big (1 MB at most)");
        request->body.assign(text, len);
    }
    lua_pop(L, 1);
    lua_getfield(L, t, "json");
    if (!lua_isnil(L, -1)) {
        if (body) luaL_error(L, "http: give body or json, not both");
        if (const char *why = json_encode(L, lua_gettop(L), WEB_MAX_BODY, &request->body)) luaL_error(L, "http: json: %s", why);
        if (!has_header(*request, "content-type")) request->headers.push_back({"Content-Type", "application/json"});
        body = true;
    }
    lua_pop(L, 1);
    lua_getfield(L, t, "timeout");
    if (!lua_isnil(L, -1)) {
        double seconds = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : 0;
        if (!(seconds >= 1 && seconds <= 30)) luaL_error(L, "http: timeout must be 1 to 30 seconds");
        request->timeout_ms = (int)(seconds * 1000);
    }
    lua_pop(L, 1);
    if (body && (request->method == "GET" || request->method == "HEAD")) luaL_error(L, "http: a %s has no body", request->method.c_str());
}
void push_reply(lua_State *T, const web_reply &reply) {
    lua_createtable(T, 0, 6);
    lua_pushinteger(T, reply.status);
    lua_setfield(T, -2, "status");
    lua_pushboolean(T, reply.status >= 200 && reply.status < 300);
    lua_setfield(T, -2, "ok");
    lua_pushlstring(T, reply.body.data(), reply.body.size());
    lua_setfield(T, -2, "body");
    lua_pushlstring(T, reply.url.data(), reply.url.size());
    lua_setfield(T, -2, "url");
    lua_newtable(T);
    bool json = false;
    for (auto &[name, value] : reply.headers) {
        lua_pushlstring(T, value.data(), value.size());
        lua_setfield(T, -2, name.c_str());
        json |= name == "content-type" && value.find("json") != std::string::npos;
    }
    lua_setfield(T, -2, "headers");
    if (json && json_decode(T, reply.body.data(), reply.body.size())) lua_setfield(T, -2, "json");
}
int refuse(lua_State *L, const std::string &why) {
    lua_pushboolean(L, 0);
    lua_pushlstring(L, why.data(), why.size());
    return 2;
}
int start(lua_State *L, const char *method, int url_at, int options, int done) {
    plugin &p = *plugin_of(L);
    size_t len;
    const char *text = luaL_checklstring(L, url_at, &len);
    if (!lua_isnoneornil(L, done)) luaL_checktype(L, done, LUA_TFUNCTION);
    web_request request;
    request.owner = p.id;
    request.method = method;
    request.url.assign(text, len);
    read_options(L, options, &request);
    if (!p.http_on) return refuse(L, "the host hasn't turned on web requests for this plugin");
    if (!web_available()) return refuse(L, "this server was built without libcurl");
    request.sites = p.http_sites;
    request.own_sites = p.http_own_sites;
    web_url url;
    bool own;
    std::string err;
    if (!web_url_parse(request.url, &url, &err) || !web_allowed(request, url, &own, &err)) return refuse(L, err);
    if (web_waiting(p.id) >= MAX_WAITING) return refuse(L, "too many requests are still waiting (50 at most)");
    usage &used = g_usage[p.id];
    uint64_t now = now_ms();
    if (used.at_ms) used.tokens = std::min(BURST, used.tokens + (now - used.at_ms) * PER_MINUTE / 60000);
    used.at_ms = now;
    if (used.tokens < 1) return refuse(L, "too many requests (60 a minute)");
    used.tokens -= 1;
    used.sites.insert(url.host);
    int ref = LUA_NOREF;
    if (!lua_isnoneornil(L, done)) ref = lua_ref(L, done);
    web_start(std::move(request), [id = p.id, generation = p.generation, ref, host = url.host](const web_reply &reply) {
        for (plugin *live : plugins_loaded()) {
            if (live->id != id || live->generation != generation) continue;
            if (ref == LUA_NOREF) {  // nobody listens: the log should still say it went wrong. Not the address, it can hold a key
                if (!reply.err.empty()) log_line("[%s] http: %s: %s", id.c_str(), host.c_str(), reply.err.c_str());
                else if (reply.status >= 400) log_line("[%s] http: %s answered %d", id.c_str(), host.c_str(), reply.status);
                continue;
            }
            plugins_call_ref(*live, ref, [&](lua_State *T) {
                if (reply.err.empty()) return push_reply(T, reply), 1;
                lua_pushnil(T);
                lua_pushlstring(T, reply.err.data(), reply.err.size());
                return 2;
            }, "http");
            if (live->L) lua_unref(live->L, ref);
        }
    });
    lua_pushboolean(L, 1);
    return 1;
}
int l_get(lua_State *L) { return start(L, "GET", 1, 3, 2); }
int l_post(lua_State *L) { return start(L, "POST", 1, 2, 3); }
int l_request(lua_State *L) {
    std::string method = luaL_checkstring(L, 1);
    for (const char *known : {"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE"})
        if (method == known) return start(L, known, 2, 3, 4);
    luaL_error(L, "http.request: the method must be GET, HEAD, POST, PUT, PATCH or DELETE");
}
int l_enabled(lua_State *L) {
    lua_pushboolean(L, plugin_of(L)->http_on && web_available());
    return 1;
}
const sub_fn HTTP[] = {
    {"get", l_get, "(url: string, done: (reply: HttpReply?, err: string?) -> (), options: HttpOptions?) -> (boolean, string?)",
     "Asks a website. done(reply) when it answered, whatever the status (see reply.ok), done(nil, why) when it didn't. Returns "
     "false and why when it may not be sent: the host turned it off, the site isn't in allowed_hosts, or too many (60 a minute)."},
    {"post", l_post, "(url: string, options: HttpOptions?, done: ((reply: HttpReply?, err: string?) -> ())?) -> (boolean, string?)",
     "Sends something to a website: json = a table, or body = text. Without done, a failure only goes to the log."},
    {"request", l_request,
     "(method: \"GET\" | \"HEAD\" | \"POST\" | \"PUT\" | \"PATCH\" | \"DELETE\", url: string, options: HttpOptions?, "
     "done: ((reply: HttpReply?, err: string?) -> ())?) -> (boolean, string?)",
     "The same with any method."},
    {"enabled", l_enabled, "() -> boolean", "Whether the host turned on web requests for this plugin."},
};
}  // namespace

bool http_setup(plugin &p, const std::map<std::string, toml_value> &toml, std::string *err) {
    p.http_asked = p.http_on = false;
    p.http_sites.clear();
    p.http_own_sites.clear();
    auto asks = toml.find("http");
    p.http_asked = asks != toml.end() && asks->second.kind == toml_value::BOOL && asks->second.flag;
    auto sites = toml.find("allowed_hosts");
    return sites == toml.end() || http_sites_read(sites->second, "allowed_hosts", &p.http_sites, err);
}
bool http_sites_read(const toml_value &value, const char *what, std::vector<std::string> *out, std::string *err) {
    if (value.kind != toml_value::LIST) return *err = std::string(what) + " must be a list like [\"example.com\"]", false;
    for (std::string site : value.list) {
        for (char &c : site) c = (char)tolower((unsigned char)c);
        if (!web_site_ok(site)) return *err = std::string(what) + ": '" + site + "' isn't a site, write it like example.com or *.example.com", false;
        out->push_back(site);
    }
    return true;
}
void http_log(plugin &p) {
    std::string file = "plugin_settings/" + p.id + ".toml";
    if (!p.http_asked) {
        if (p.http_on) log_line("plugins: %s: http = true in %s does nothing, this plugin doesn't ask for web requests", p.id.c_str(), file.c_str());
        p.http_on = false;
        return;
    }
    if (!p.http_on) {
        log_line("plugins: %s wants to use the web (sites: %s). Write http = true in %s to allow it, then run: plugin reload %s", p.id.c_str(),
                 join(p.http_sites).c_str(), file.c_str(), p.id.c_str());
        return;
    }
    if (!web_available()) log_line("plugins: %s can't use the web, this server was built without libcurl", p.id.c_str());
    log_line("plugins: %s can use the web, sites: %s%s%s", p.id.c_str(), join(p.http_sites).c_str(), p.http_own_sites.empty() ? "" : ", and yours: ",
             p.http_own_sites.empty() ? "" : join(p.http_own_sites).c_str());
    if (any_site(p)) {
        log_line("plugins: WARNING: %s can send anything to ANY website. Its author should list the real sites in allowed_hosts", p.id.c_str());
        g_usage[p.id].nag_ms = now_ms() + NAG_MS;
    }
}
void http_tick() {
    web_poll();
    uint64_t now = now_ms();
    for (plugin *p : plugins_loaded()) {
        if (!p->http_on || !any_site(*p)) continue;
        usage &used = g_usage[p->id];
        if (now < used.nag_ms) continue;
        used.nag_ms = now + NAG_MS;
        log_line("plugins: WARNING: %s can send anything to ANY website. Used so far: %s", p->id.c_str(),
                 join(std::vector<std::string>(used.sites.begin(), used.sites.end())).c_str());
    }
}
void http_api_types(api_doc *doc) {
    doc->types.push_back({"HttpOptions", "{ headers: { [string]: string }?, json: any, body: string?, timeout: number? }",
                          "ot.http: json = a table to send as JSON, or body = text. timeout in seconds, 1 to 30 (default 10)."});
    doc->types.push_back({"HttpReply", "{ status: number, ok: boolean, body: string, json: any, headers: { [string]: string }, url: string }",
                          "A website's answer. ok = the status is 200 to 299. json = the body as a table, when the site says it's JSON. Header "
                          "names are lower case. url = where it came from, after redirects."});
}
void build_http_api(lua_State *L, api_doc *doc) {
    add_table(L, doc, "http", "Web requests, for the sites in allowed_hosts. Off until the host turns it on (docs/18 \"Web requests\").", HTTP,
              std::size(HTTP));
}
}  // namespace plugin_host
