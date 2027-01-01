// The admin page's JSON API (docs/04 "Admin"), behind the admin token (http.cpp checks it). Single thread.
//   GET  /api/status    server, world (time, weather, traffic), net counters, process CPU/RAM, counts
//   GET  /api/players   [{id, name, ip, port, online_s, state, x, y, z, speed_ms, paused, trailer, state_age_s, key, role,
//                         parked, q, vel, rpm, drive, trailer_pos, traffic, ghost, muted, heard_s, states, relayed, colours}]
//   GET  /api/bans | /api/mutes | /api/jobs | /api/plugins | /api/zones | /api/props | /api/roles | /api/sessions | /api/cities
//   GET  /api/modlog | /api/reports   newest first (modlog.cpp, reports.cpp)
//   GET  /api/log?after=<seq> | /api/chat?after=<seq>   lines newer than seq
//   POST /api/kick     id, reason
//   POST /api/ban      id | ip | name | key, reason, duration (30m 12h 7d 2w perm)   (id: their key, and their IP for a day)
//   POST /api/unban    ban
//   POST /api/update   [id | name] [build]   (no id/name = everyone; CLIENT_UPDATE, docs/04 "Client update")
//   POST /api/cmd      line   any server_cmd.txt line; replies with the log lines it caused
#include <stdlib.h>
#include <math.h>

#include "../server.h"
#include "json.h"

static std::string ban_json(const ban_entry &ban) {
    return "{\"id\":" + std::to_string(ban.id) + ",\"ip\":" + json_str(ban.ip) + ",\"name\":" + json_str(ban.name) +
           ",\"key\":" + json_str(ban.key) + ",\"reason\":" + json_str(ban.reason) + ",\"when\":" + std::to_string(ban.when) +
           ",\"until\":" + std::to_string(ban.until) + ",\"ip_until\":" + std::to_string(ban.ip_until) + ",\"who\":" +
           json_str(ban.who) + "}";
}
static std::string vec_json(const float *v, int n) {
    std::string json = "[";
    for (int i = 0; i < n; i++) json += (i ? "," : "") + json_num(v[i]);
    return json + "]";
}
static std::string rgb_hex(uint32_t rgb) {
    char text[8];
    snprintf(text, sizeof text, "#%06x", rgb & 0xffffff);
    return text;
}

static std::string status_json() {
    int online = 0;
    for (auto &player : g_players) online += player.used;
    double day_secs = 0;
    float rate = 0;
    bool time_known = world_time_get(&day_secs, &rate);
    uint32_t joins = 0, peak = 0;
    activity_counts(&joins, &peak);
    size_t saved_props = 0, plugin_props = 0, attached_props = 0;
    std::vector<uint32_t> ids = prop_ids();
    for (uint32_t id : ids) {
        prop_spec spec;
        std::string plugin;
        uint16_t owner;
        if (!prop_get(id, &spec, &plugin, &owner)) continue;
        saved_props += spec.save, plugin_props += !plugin.empty(), attached_props += spec.attached;
    }
    size_t plugins_running = 0, plugin_count = 0;
    for (auto &info : plugins_info()) plugin_count++, plugins_running += info.running;
    return "{\"name\":" + json_str(g_server_name) + ",\"rev\":" + json_str(server_rev()) + ",\"players\":" + json_int(online) +
           ",\"max\":" + json_int((long long)g_players.size()) + ",\"uptime_s\":" + json_int((long long)((now_ms() - g_start_ms) / 1000)) +
           ",\"proto\":" + json_int(otp::VERSION) + ",\"joins\":" + json_int(joins) + ",\"peak\":" + json_int(peak) +
           ",\"time_known\":" + json_bool(time_known) + ",\"day_secs\":" + json_num(day_secs) + ",\"time_rate\":" + json_num(rate) +
           ",\"rain\":" + json_bool(weather_rain()) + ",\"weather_left_s\":" + json_num(weather_seconds_left()) +
           ",\"rain_chance\":" + json_num(g_rain_chance) + ",\"traffic_mode\":" + json_int(g_traffic_mode) +
           ",\"traffic_auto\":" + json_bool(g_traffic_auto) + ",\"traffic_shared\":" + json_bool(traffic_shared_on()) +
           ",\"handover\":" + json_bool(g_traffic_handover) + ",\"traffic_owner\":" + json_int(g_traffic_owner) +
           ",\"traffic_cars\":" + json_int((long long)g_traffic_creates.size()) +
           ",\"traffic_states\":" + json_int((long long)g_traffic_states_relayed) + ",\"traffic_plugin\":" + json_str(g_traffic_plugin) +
           ",\"ghost_plugin\":" + json_str(g_ghost_plugin) + ",\"remote_mode\":" + json_int(g_remote_mode) +
           ",\"rules\":" + rules_json() + ",\"state_hz\":" + json_int(g_state_hz) + ",\"net\":{\"in_packets\":" + json_int((long long)g_net_in_packets) +
           ",\"in_bytes\":" + json_int((long long)g_net_in_bytes) + ",\"out_packets\":" + json_int((long long)g_net_out_packets) +
           ",\"out_bytes\":" + json_int((long long)g_net_out_bytes) + "},\"cpu_ms\":" + json_num(plat_cpu_ms()) +
           ",\"mem_bytes\":" + json_int(plat_mem_bytes()) + ",\"props\":" + json_int((long long)ids.size()) +
           ",\"props_saved\":" + json_int((long long)saved_props) + ",\"props_plugin\":" + json_int((long long)plugin_props) +
           ",\"props_attached\":" + json_int((long long)attached_props) + ",\"jobs\":" + json_int((long long)g_jobs.size()) +
           ",\"bans\":" + json_int((long long)g_bans.size()) + ",\"mutes\":" + json_int((long long)chat_mutes().size()) +
           ",\"reports\":" + json_int(reports_open()) +
           ",\"plugins\":" + json_int((long long)plugin_count) + ",\"plugins_running\":" + json_int((long long)plugins_running) +
           ",\"companies\":" + json_int((long long)g_company_points.size()) + ",\"log_seq\":" + json_int((long long)activity_log_seq()) +
           ",\"http_conns\":" + json_int((long long)g_http_conns.size()) + "}";
}

static std::string player_json(const player_slot &player, uint64_t now) {
    std::string role;
    uint32_t role_rgb = 0, name_rgb = 0;
    role_info(player, &role, &role_rgb, &name_rgb);
    std::string json =
        "{\"id\":" + json_int(player.id) + ",\"name\":" + json_str(player.name) + ",\"ip\":" + json_str(ip_str(player.addr)) +
        ",\"port\":" + json_int(ntohs(player.addr.sin_port)) + ",\"online_s\":" + json_int((long long)((now - player.joined_ms) / 1000)) +
        ",\"state\":" + json_bool(player.have_state) + ",\"x\":" + json_num(player.pos[0]) + ",\"y\":" + json_num(player.pos[1]) +
        ",\"z\":" + json_num(player.pos[2]) + ",\"speed_ms\":" + json_num(player.speed) +
        ",\"paused\":" + json_bool(player.state_flags & otp::SF_PAUSED) + ",\"trailer\":" + json_bool(player.trailer) + ",\"parked\":" + json_bool(player.parked) +
        ",\"truck\":" + json_str(player.truck_model) + ",\"truck_name\":" + json_str(truck_name(player.truck_model)) +
        ",\"trailer_type\":" + json_str(player.trailer ? player.trailer_type : "") + ",\"cargo\":" + json_str(player.trailer ? player.cargo : "") +
        ",\"state_age_s\":" + json_num(player.have_state ? (now - player.last_state_ms) / 1000.0 : 0) +
        ",\"key\":" + json_str(player.key_id) + ",\"role\":" + json_str(role_of(player)) +
        ",\"role_rgb\":" + json_str(rgb_hex(role_rgb)) +
        ",\"name_rgb\":" + json_str(name_rgb == otp::NAME_RGB_DEFAULT ? "" : rgb_hex(name_rgb)) +
        ",\"q\":" + vec_json(player.q, 4) + ",\"vel\":" + vec_json(player.vel, 3) + ",\"rpm\":" + json_num(player.rpm) +
        ",\"heard_s\":" + json_num((now - player.last_receive_ms) / 1000.0) +
        ",\"states\":" + json_int((long long)player.states_received) + ",\"relayed\":" + json_int((long long)player.packets_relayed) +
        ",\"traffic_mode\":" + json_int(player.traffic_mode) + ",\"traffic_caps\":" + json_int(player.traffic_caps) +
        ",\"traffic_shared\":" + json_bool(player.traffic_shared) + ",\"traffic_owner\":" + json_bool(player.id == g_traffic_owner) +
        ",\"ghost\":" + json_bool(ghost_get(player.id)) + ",\"muted\":" + json_bool(chat_muted(player)) +
        ",\"guest\":" + json_bool(playtime_guest(player)) + ",\"group\":" + json_int(groups_id(player)) + ",\"driven_h\":" + json_num(playtime_driven(player.key_id) / 3600) +
        ",\"authed\":" + json_bool(!player.key_id.empty());
    if (player.trailer) {
        float pos[3] = {(float)player.trailer_pos[0], (float)player.trailer_pos[1], (float)player.trailer_pos[2]};
        json += ",\"trailer_pos\":" + vec_json(pos, 3) + ",\"trailer_q\":" + vec_json(player.trailer_q, 4);
    }
    if (player.have_drive)
        json += ",\"drive\":{\"throttle\":" + json_num(player.drive.throttle / 255.0) + ",\"brake\":" +
                json_num(player.drive.brake / 255.0) + ",\"clutch\":" + json_num(player.drive.clutch / 255.0) +
                ",\"gear\":" + json_int(player.drive.gear) + "}";
    return json + "}";
}

static std::string jobs_json() {
    std::string json = "[";
    for (auto &job : g_jobs) {
        char desc[160];
        job_desc(job, desc, sizeof desc);
        json += (json.size() > 1 ? "," : "") + std::string("{\"id\":") + json_int(job.id) + ",\"desc\":" + json_str(desc) +
                ",\"hours\":" + json_int(job.hours) + ",\"urgency\":" + json_int(job.urgency) +
                ",\"owner\":" + json_str(job_owner(job.id)) + ",\"only_for\":" + json_str(job_only_for(job.id) ? job_only_for(job.id)->name : "") + "}";
    }
    return json + "]";
}
static std::string plugins_json() {
    std::string json = "[";
    for (auto &p : plugins_info())
        json += (json.size() > 1 ? "," : "") + std::string("{\"id\":") + json_str(p.id) + ",\"name\":" + json_str(p.name) +
                ",\"version\":" + json_str(p.version) + ",\"author\":" + json_str(p.author) + ",\"status\":" + json_str(p.status) +
                ",\"error\":" + json_str(p.last_error) + ",\"running\":" + json_bool(p.running) +
                ",\"client_only\":" + json_bool(p.client_only) + ",\"mem\":" + json_int((long long)p.mem_used) +
                ",\"mem_peak\":" + json_int((long long)p.mem_peak) + ",\"handlers\":" + json_int(p.handlers) +
                ",\"commands\":" + json_int(p.commands) + ",\"timers\":" + json_int((long long)p.timers) +
                ",\"calls\":" + json_int((long long)p.calls) + ",\"cpu_ms\":" + json_num(p.cpu_ms) + "}";
    return json + "]";
}
static std::string props_json() {
    std::string json = "[";
    for (uint32_t id : prop_ids()) {
        prop_spec spec;
        std::string plugin;
        uint16_t owner;
        if (!prop_get(id, &spec, &plugin, &owner)) continue;
        json += (json.size() > 1 ? "," : "") + std::string("{\"id\":") + json_int(id) + ",\"path\":" + json_str(spec.path) +
                ",\"x\":" + json_num(spec.pos[0]) + ",\"y\":" + json_num(spec.pos[1]) + ",\"z\":" + json_num(spec.pos[2]) +
                ",\"plugin\":" + json_str(plugin) + ",\"owner\":" + json_int(owner) + ",\"attached\":" + json_bool(spec.attached) +
                ",\"saved\":" + json_bool(spec.save) + ",\"layout\":" + json_str(spec.layout) + ",\"solid\":" + json_bool(spec.solid) +
                ",\"light\":" + json_int(spec.light) + "}";
    }
    return json + "]";
}
static std::string mutes_json() {
    std::string json = "[";
    for (auto &mute : chat_mutes())
        json += (json.size() > 1 ? "," : "") + std::string("{\"name\":") + json_str(mute.name) + ",\"who\":" + json_str(mute.who) +
                ",\"left_s\":" + json_int((long long)(mute.left_ms / 1000)) + "}";
    return json + "]";
}
static std::string zones_json() {
    std::string json = "[";
    for (auto &z : host_zones())
        json += (json.size() > 1 ? "," : "") + std::string("{\"name\":") + json_str(z.name) + ",\"x\":" + json_num(z.x) + ",\"z\":" + json_num(z.z) +
                ",\"r\":" + json_num(z.r) + ",\"ghost\":" + json_bool(z.ghost) + ",\"map\":" + json_bool(z.map) + ",\"limit_kmh\":" + json_int(z.limit_kmh) + ",\"enter\":" + json_str(z.enter) + ",\"leave\":" + json_str(z.leave) + ",\"label\":" + json_str(z.label) +
                ",\"players\":" + json_int(z.players) + ",\"corners\":" + zone_corners_json(z) + "}";
    return json + "]";
}
static std::string cities_json() {  // one point per city (the mean of its company points), for the map
    struct sum {
        double x = 0, z = 0;
        int n = 0;
        std::string name;
    };
    std::map<std::string, sum> cities;
    for (auto &point : g_company_points) {
        sum &city = cities[point.city];
        city.x += point.x, city.z += point.z, city.n++;
        city.name = point.city_name.empty() ? point.city : point.city_name;
    }
    std::string json = "[";
    for (auto &entry : cities)
        json += (json.size() > 1 ? "," : "") + std::string("{\"id\":") + json_str(entry.first) + ",\"name\":" + json_str(entry.second.name) +
                ",\"x\":" + json_num(entry.second.x / entry.second.n) + ",\"z\":" + json_num(entry.second.z / entry.second.n) +
                ",\"companies\":" + json_int(entry.second.n) + "}";
    return json + "]";
}

bool api_handle(bool get, bool post, const std::string &path, std::map<std::string, std::string> &params, int *code,
                std::string *json) {
    auto number_param = [&](const char *key) -> unsigned long {
        return params.count(key) ? strtoul(params[key].c_str(), nullptr, 10) : 0;
    };
    auto fail = [&](int status, const std::string &error) {
        *code = status;
        *json = "{\"error\":" + json_str(error) + "}";
        return true;
    };
    auto ok = [&](const std::string &body) {
        *code = 200;
        *json = body;
        return true;
    };
    static const char *const get_routes[] = {"/api/status", "/api/players", "/api/bans",  "/api/mutes", "/api/jobs",
                                             "/api/plugins", "/api/zones", "/api/props",  "/api/roles", "/api/sessions", "/api/cities",
                                             "/api/log",    "/api/chat",   "/api/modlog", "/api/reports"};
    static const char *const post_routes[] = {"/api/kick", "/api/ban", "/api/unban", "/api/update", "/api/cmd"};
    bool is_get = false, is_post = false;
    for (auto route : get_routes) is_get = is_get || path == route;
    for (auto route : post_routes) is_post = is_post || path == route;
    if (!is_get && !is_post) return false;
    if ((is_get && !get) || (is_post && !post)) return fail(405, "wrong method");

    uint64_t now = now_ms();
    std::string err;
    if (path == "/api/status") return ok(status_json());
    if (path == "/api/players") {
        std::string out = "[";
        for (auto &player : g_players)
            if (player.used) out += (out.size() > 1 ? "," : "") + player_json(player, now);
        return ok(out + "]");
    }
    if (path == "/api/bans") {
        std::string out = "[";
        for (auto &ban : g_bans) out += (out.size() > 1 ? "," : "") + ban_json(ban);
        return ok(out + "]");
    }
    if (path == "/api/mutes") return ok(mutes_json());
    if (path == "/api/jobs") return ok(jobs_json());
    if (path == "/api/plugins") return ok(plugins_json());
    if (path == "/api/zones") return ok(zones_json());
    if (path == "/api/props") return ok(props_json());
    if (path == "/api/roles") return ok(roles_json());
    if (path == "/api/sessions") return ok(activity_sessions_json());
    if (path == "/api/cities") return ok(cities_json());
    if (path == "/api/modlog") return ok(modlog_json());
    if (path == "/api/reports") return ok(reports_json());
    if (path == "/api/log") return ok(activity_log_json(strtoull(params["after"].c_str(), nullptr, 10)));
    if (path == "/api/chat") return ok(activity_chat_json(strtoull(params["after"].c_str(), nullptr, 10)));
    mod_actor acting("admin page");
    if (path == "/api/kick") {
        unsigned long id = number_param("id");
        if (!id || id > 0xffff) return fail(400, "id: player id required");
        if (!admin_kick((uint16_t)id, params["reason"], &err)) return fail(404, err);
        return ok("{\"ok\":true}");
    }
    if (path == "/api/ban") {
        unsigned long id = number_param("id");
        if (id > 0xffff) return fail(400, "bad id");
        long long secs = BAN_DEFAULT;
        if (!params["duration"].empty() && !ban_duration(params["duration"], &secs))
            return fail(400, "duration: 30m, 12h, 7d, 2w or perm");
        const ban_entry *ban = admin_ban((uint16_t)id, params["ip"], params["name"], params["reason"], &err, params["key"], secs);
        if (!ban) return fail(id ? 404 : 400, err);
        return ok("{\"ok\":true,\"ban\":" + ban_json(*ban) + "}");
    }
    if (path == "/api/update") {
        std::string target_player = params.count("id") ? params["id"] : params["name"];
        int asked = admin_update(target_player, params["build"], &err);
        if (asked < 0) return fail(400, err);
        if (!asked) return fail(404, err);
        return ok("{\"ok\":true,\"players\":" + std::to_string(asked) + "}");
    }
    if (path == "/api/unban") {
        if (!admin_unban((uint32_t)number_param("ban"))) return fail(404, "no such ban");
        return ok("{\"ok\":true}");
    }
    // /api/cmd: one line, as server_cmd.txt takes it (no newlines; the same 255-character cap)
    std::string line = params["line"];
    while (!line.empty() && (line.back() == ' ' || line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (line.empty() || line.size() > 255 || line.find_first_of("\r\n") != std::string::npos)
        return fail(400, "line: one command, 1-255 characters");
    uint64_t before = activity_log_seq();
    server_cmd_run(line.c_str());
    return ok("{\"ok\":true,\"lines\":" + activity_log_json(before) + "}");
}
