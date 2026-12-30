// The web API for outside tools: Discord bots, company trackers, stream overlays (docs/04 "Web API"). It's on the admin page's port under
// /api/v1/, with tokens that can do less than the admin token. No token, no API: the host makes one with `api add <name> <rights>`,
// and it's a line in <layouts>\_api_tokens.txt: <name> <token> <rights with commas>. Never sends an IP address. Single thread.
//   GET  /api/v1/server                          read
//   GET  /api/v1/players                         read
//   GET  /api/v1/events?after=<seq>&wait=<secs>  read: joins and leaves, chat: what players and the server said. Waits for something new
//   GET  /api/v1/jobs                            read
//   POST /api/v1/say          text, [name]       chat
//   POST /api/v1/jobs         srcCompany srcCity dstCompany dstCity cargo [hours] [urgency]   jobs
//   POST /api/v1/jobs/remove  id                 jobs: only ones it posted
//   POST /api/v1/kick         id, [reason]       kick
#include <math.h>
#include <string.h>
#include <deque>

#include "../list_file.h"
#include "../server.h"
#include "json.h"

enum right : uint8_t { CAN_READ = 1, CAN_CHAT = 2, CAN_JOBS = 4, CAN_KICK = 8 };
static const std::pair<const char *, uint8_t> RIGHTS[] = {{"read", CAN_READ}, {"chat", CAN_CHAT}, {"jobs", CAN_JOBS}, {"kick", CAN_KICK}};
constexpr size_t MAX_TOKENS = 50, MIN_TOKEN = 16, KEEP = 500, MAX_WAITING = 2;  // MAX_WAITING: per token, the admin page needs connections too
constexpr double BURST = 20, PER_SECOND = 5;
constexpr unsigned MAX_WAIT = 25;  // seconds

struct token {
    std::string name, secret;
    uint8_t rights = 0;
    double left = BURST;  // requests it may make now
    uint64_t filled_ms = 0;
};
struct event {
    uint64_t seq;
    uint8_t needs;
    std::string json;
};
static list_file g_file = {"_api_tokens.txt"};
static std::vector<token> g_tokens;
static std::deque<event> g_events;
static uint64_t g_seq;

static std::vector<std::string> words_of(const std::string &text, const char *between) {
    std::vector<std::string> out;
    for (size_t at = 0; (at = text.find_first_not_of(between, at)) != std::string::npos;) {
        size_t end = std::min(text.find_first_of(between, at), text.size());
        out.push_back(text.substr(at, end - at));
        at = end;
    }
    return out;
}
static bool rights_of(const std::string &text, uint8_t *out) {
    for (auto &word : words_of(text, ",")) {
        uint8_t bit = 0;
        for (auto &known : RIGHTS)
            if (word == known.first) bit = known.second;
        if (!bit) return false;
        *out |= bit;
    }
    return *out != 0;
}
static std::string rights_text(uint8_t rights) {
    std::string text;
    for (auto &known : RIGHTS)
        if (rights & known.second) text += (text.empty() ? "" : ",") + std::string(known.first);
    return text;
}
static token *find(const std::string &name) {
    for (auto &t : g_tokens)
        if (t.name == name) return &t;
    return nullptr;
}
static bool name_ok(const std::string &name) {
    for (char c : name)
        if (!isalnum((unsigned char)c) && c != '_' && c != '-') return false;
    return !name.empty() && name.size() <= 24;
}
static void use() {
    std::vector<token> old;
    old.swap(g_tokens);
    for (auto &[line_no, line] : g_file.lines()) {
        std::vector<std::string> words = words_of(line, " \t");
        token t;
        const char *why = words.size() != 3 ? "it needs a name, a token and what it may do" : nullptr;
        if (!why) t.name = words[0], t.secret = words[1];
        if (!why && !name_ok(t.name)) why = "the name can have up to 24 letters, digits, _ and -";
        if (!why && t.secret.size() < MIN_TOKEN) why = "the token needs 16 characters or more";
        if (!why && !rights_of(words[2], &t.rights)) why = "it can have read, chat, jobs and kick, with commas between";
        if (!why && find(t.name)) why = "there is one with this name already";
        if (!why && g_tokens.size() >= MAX_TOKENS) why = "50 tokens is the most";
        if (why) {
            log_line("api: line %d ignored, %s", line_no, why);
            continue;
        }
        for (auto &was : old)
            if (was.name == t.name) t.left = was.left, t.filled_ms = was.filled_ms;
        g_tokens.push_back(t);
    }
}
void webapi_load() {
    if (!g_file.load()) return;
    use();
    log_line("api: %zu tokens from %s", g_tokens.size(), g_file.path().c_str());
}
void webapi_tick() {
    if (!g_file.changed()) return;
    use();
    log_line("api: the file changed, %zu tokens", g_tokens.size());
}
static bool write_file(const std::string &text) {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    std::string tmp = g_file.path() + ".tmp";
    FILE *out = fopen(tmp.c_str(), "wb");
    bool ok = out && fwrite(text.data(), 1, text.size(), out) == text.size();
    if (out) ok = !fclose(out) && ok;
    if (!ok || !MoveFileExA(tmp.c_str(), g_file.path().c_str(), MOVEFILE_REPLACE_EXISTING)) {
        log_line("api: cannot write %s", g_file.path().c_str());
        return false;
    }
    g_file.text = text;
    g_file.found = true;
    g_file.waiting = false;
    use();
    return true;
}

// api | api add <name> <rights> | api remove <name>. The token itself is never logged
bool webapi_cmd(const char *line) {
    std::vector<std::string> words = words_of(line, " \t");
    if (words.empty() || words[0] != "api") return false;
    std::string now_text;  // the host may have edited it a moment ago
    if (g_file.read(&now_text) && now_text != g_file.text) {
        g_file.text = now_text;
        g_file.found = true;
        use();
    }
    uint8_t rights = 0;
    if (words.size() == 1) {
        log_line("api: %zu tokens%s", g_tokens.size(), g_http_listener == INVALID_SOCKET ? ", but --http is off, so nothing can use them" : "");
        for (auto &t : g_tokens) log_line("  %s: %s", t.name.c_str(), rights_text(t.rights).c_str());
    } else if (words.size() == 4 && words[1] == "add" && rights_of(words[3], &rights)) {
        const std::string &name = words[2];
        if (!name_ok(name)) log_line("api: the name can have up to 24 letters, digits, _ and -");
        else if (find(name)) log_line("api: there is a token %s already, api remove %s takes it away", name.c_str(), name.c_str());
        else if (g_tokens.size() >= MAX_TOKENS) log_line("api: 50 tokens is the most");
        else {
            std::string secret, text = g_file.text;
            for (int i = 0; i < 4; i++) {
                char hex[9];
                snprintf(hex, sizeof hex, "%08x", plat_random_u32());
                secret += hex;
            }
            if (text.empty()) text = "# <name> <token> <read,chat,jobs,kick>. Whoever has a token can use it, so keep this file to yourself\n";
            if (text.back() != '\n') text += '\n';
            if (write_file(text + name + " " + secret + " " + rights_text(rights) + "\n")) {
                mod_log("api token", name, "", "added, may " + rights_text(rights));
                log_line("api: made a token for %s, it's in %s", name.c_str(), g_file.path().c_str());
            }
        }
    } else if (words.size() == 3 && words[1] == "remove") {
        std::string text;
        int gone = 0, line_no = 0;
        for (auto &[at, entry] : g_file.lines())
            if (words_of(entry, " \t")[0] == words[2]) gone = at;
        for (size_t at = 0; at < g_file.text.size();) {
            size_t end = g_file.text.find('\n', at);
            end = end == std::string::npos ? g_file.text.size() : end + 1;
            if (++line_no != gone) text += g_file.text.substr(at, end - at);
            at = end;
        }
        if (!gone) log_line("api: no token %s", words[2].c_str());
        else if (write_file(text)) {
            mod_log("api token", words[2], "", "removed");
            log_line("api: removed the token of %s", words[2].c_str());
        }
    } else log_line("cmd: usage: api | api add <name> <read,chat,jobs,kick> | api remove <name>");
    return true;
}

// ---- events ----
static void add_event(uint8_t needs, const char *type, const std::string &fields) {
    g_seq++;
    g_events.push_back({g_seq, needs, "{\"seq\":" + json_int((long long)g_seq) + ",\"time\":" + json_int(plat_unix_ms() / 1000) + ",\"type\":" + json_str(type) + fields + "}"});
    if (g_events.size() > KEEP) g_events.pop_front();
}
static std::string who(const player_slot &player) { return ",\"id\":" + json_int(player.id) + ",\"name\":" + json_str(player.name) + ",\"key\":" + json_str(player.key_id); }
void webapi_joined(const player_slot &player) { add_event(CAN_READ, "join", who(player)); }
void webapi_left(const player_slot &player, uint8_t reason) {
    static const char *const REASONS[] = {"left", "timeout", "replaced", "shutdown", "kicked", "banned"};
    add_event(CAN_READ, "leave", who(player) + ",\"reason\":" + json_str(reason < 6 ? REASONS[reason] : "left"));
}
void webapi_chat(uint8_t kind, uint16_t from, const std::string &name, const std::string &text) {  // no private lines, no answers to one player
    if (kind == otp::CK_PLAYER) add_event(CAN_CHAT, "chat", ",\"id\":" + json_int(from) + ",\"name\":" + json_str(name) + ",\"text\":" + json_str(text));
    else if (kind == otp::CK_SERVER) add_event(CAN_CHAT, "say", ",\"text\":" + json_str(text));
}
static bool events_json(uint8_t rights, uint64_t after, std::string *json) {  // false = nothing new
    if (after > g_seq) after = 0;  // from before a restart
    std::string list;
    for (auto &e : g_events)
        if (e.seq > after && (rights & e.needs)) list += (list.empty() ? "" : ",") + e.json;
    *json = "{\"last\":" + json_int((long long)g_seq) + ",\"events\":[" + list + "]}";
    return !list.empty();
}

// ---- requests ----
static std::string server_json() {
    int online = 0;
    for (auto &player : g_players) online += player.used;
    double day_secs = 0;
    float rate = 0;
    std::string clock = "null";
    if (world_time_get(&day_secs, &rate)) {
        char text[16];
        snprintf(text, sizeof text, "\"%02d:%02d\"", (int)(day_secs / 3600) % 24, (int)(day_secs / 60) % 60);
        clock = text;
    }
    return "{\"name\":" + json_str(chat_clean(g_server_name)) + ",\"game\":" + json_str(games::get(g_game).key) + ",\"build\":" + json_str(server_rev()) +
           ",\"players\":" + json_int(online) + ",\"max\":" + json_int((long long)g_players.size()) + ",\"uptime\":" +
           json_int((long long)((now_ms() - g_start_ms) / 1000)) + ",\"time\":" + clock + ",\"rain\":" + json_bool(weather_rain()) + "}";
}
static std::string players_json() {
    std::string json;
    for (auto &player : g_players) {
        if (!player.used) continue;
        json += (json.empty() ? "" : ",") + std::string("{") + who(player).substr(1) + ",\"role\":" + json_str(role_of(player)) + ",\"online\":" +
                json_int((long long)((now_ms() - player.joined_ms) / 1000)) + ",\"hoursDriven\":" + json_num(playtime_driven(player.key_id) / 3600) +
                ",\"group\":" + json_int(groups_id(player));
        if (player.have_state)
            json += ",\"x\":" + json_num(player.pos[0]) + ",\"y\":" + json_num(player.pos[1]) + ",\"z\":" + json_num(player.pos[2]) + ",\"speed\":" + json_num(fabsf(player.speed)) +
                    ",\"paused\":" + json_bool(player.state_flags & otp::SF_PAUSED);
        json += ",\"truck\":" + json_str(player.truck_model) + ",\"truckName\":" + json_str(truck_name(player.truck_model)) + ",\"trailer\":" +
                json_str(player.trailer ? player.trailer_type : "") + ",\"cargo\":" + json_str(player.trailer ? player.cargo : "") + "}";
    }
    return "[" + json + "]";
}
static std::string jobs_json() {
    std::string json;
    char name[13];
    for (auto &job : g_jobs) {
        if (job_only_for(job.id)) continue;  // an offer between a plugin and one player
        json += (json.empty() ? "{\"id\":" : ",{\"id\":") + json_int(job.id);
        for (auto field : {std::make_pair("srcCompany", job.src_company), std::make_pair("srcCity", job.src_city), std::make_pair("dstCompany", job.dst_company),
                           std::make_pair("dstCity", job.dst_city), std::make_pair("cargo", job.cargo)})
            json += std::string(",\"") + field.first + "\":" + json_str(otp::token_str(field.second, name));
        json += ",\"hours\":" + json_int(job.hours) + ",\"urgency\":" + json_int(job.urgency) + "}";
    }
    return "[" + json + "]";
}
static token *find_secret(const std::string &given) {
    token *found = nullptr;
    for (auto &t : g_tokens) {  // the same time for every wrong one
        unsigned diff = given.size() != t.secret.size();
        for (size_t i = 0; i < given.size(); i++) diff |= (unsigned char)given[i] ^ (unsigned char)t.secret[i % t.secret.size()];
        if (!diff) found = &t;
    }
    return found;
}
static bool may_ask(token &t) {
    uint64_t now = now_ms();
    t.left = std::min(BURST, t.left + (now - t.filled_ms) / 1000.0 * PER_SECOND);
    t.filled_ms = now;
    if (t.left < 1) return false;
    t.left--;
    return true;
}

webapi_answer webapi_handle(http_conn &conn, bool get, bool post, const std::string &path, const std::string &given, std::map<std::string, std::string> &params) {
    auto fail = [](int code, const std::string &error) { return webapi_answer{code, "{\"error\":" + json_str(error) + "}"}; };
    token *t = find_secret(given);
    if (!t) return fail(401, "token missing or wrong");
    if (!may_ask(*t)) return fail(429, "too many requests, 5 a second is fine");

    static const struct { const char *path; bool post; uint8_t needs; } ROUTES[] = {
        {"server", false, CAN_READ}, {"players", false, CAN_READ}, {"jobs", false, CAN_READ}, {"events", false, CAN_READ | CAN_CHAT},
        {"say", true, CAN_CHAT}, {"jobs", true, CAN_JOBS}, {"jobs/remove", true, CAN_JOBS}, {"kick", true, CAN_KICK}};
    std::string route = path.substr(8);  // after /api/v1/
    bool known = false, method = false, allowed = false;
    for (auto &r : ROUTES)
        if (route == r.path) {
            known = true;
            if (r.post ? post : get) method = true, allowed = t->rights & r.needs;
        }
    if (!known) return fail(404, "not found");
    if (!method) return fail(405, "wrong method");
    if (!allowed) return fail(403, "this token may not do that");

    if (route == "server") return {200, server_json()};
    if (route == "players") return {200, players_json()};
    if (route == "jobs" && get) return {200, jobs_json()};
    if (route == "events") {
        std::string json;
        uint64_t after = params.count("after") ? strtoull(params["after"].c_str(), nullptr, 10) : g_seq;
        unsigned long wait = std::min<unsigned long>(strtoul(params["wait"].c_str(), nullptr, 10), MAX_WAIT);
        if (events_json(t->rights, after, &json) || !wait) return {200, json};
        size_t waiting = 0;
        for (auto &other : g_http_conns) waiting += other.waits_for == t->name;
        if (waiting >= MAX_WAITING) return fail(429, "this token has two requests waiting already");
        conn.waits_for = t->name;
        conn.after = after > g_seq ? 0 : after;
        conn.wait_until_ms = now_ms() + wait * 1000;
        return {0, ""};
    }
    mod_actor acting("api " + t->name);
    if (route == "say") {
        std::string name = chat_clean(params["name"]), text = chat_clean(params["text"]);
        if (text.empty()) return fail(400, "text: what to say");
        if (!name.empty()) text = name + ": " + text;
        if (text.size() > (size_t)otp::MAX_CHAT || params["text"].size() > (size_t)otp::MAX_CHAT) return fail(400, "text: 200 bytes at most, with the name");
        chat_server(text);
        return {200, "{\"ok\":true}"};
    }
    if (route == "kick") {
        unsigned long id = strtoul(params["id"].c_str(), nullptr, 10);
        std::string err;
        if (!id || id > 0xffff) return fail(400, "id: a player's id");
        if (!admin_kick((uint16_t)id, params["reason"], &err)) return fail(404, err);
        return {200, "{\"ok\":true}"};
    }
    std::string owner = "api:" + t->name;
    if (route == "jobs/remove") {
        uint32_t id = (uint32_t)strtoul(params["id"].c_str(), nullptr, 10);
        if (!id || job_owner(id) != owner || !job_remove(id)) return fail(404, "no job with this id that this token posted");
        return {200, "{\"ok\":true}"};
    }
    otp::job_body job = {0, otp::token(params["srcCompany"].c_str()), otp::token(params["srcCity"].c_str()), otp::token(params["dstCompany"].c_str()),
                         otp::token(params["dstCity"].c_str()), otp::token(params["cargo"].c_str()), 72, 2};
    for (auto field : {std::make_pair("hours", 65535ul), std::make_pair("urgency", 2ul)}) {
        if (params[field.first].empty()) continue;
        char *end = nullptr;
        unsigned long value = strtoul(params[field.first].c_str(), &end, 10);
        if (*end || value > field.second) return fail(400, std::string(field.first) + ": not a good number");
        if (field.second == 2) job.urgency = (uint8_t)value;
        else job.hours = (uint16_t)value;
    }
    size_t have = 0;
    for (auto &other : g_jobs) have += job_owner(other.id) == owner;
    if (have >= 50) return fail(400, "this token has 50 jobs on the server already, remove one first");
    std::string err;
    uint32_t id = job_post(job, owner, &err);
    if (!id) return fail(400, err);
    return {200, "{\"id\":" + json_int(id) + "}"};
}
bool webapi_waited(const http_conn &conn, std::string *json) {
    const token *t = find(conn.waits_for);
    if (!t) return *json = "{\"last\":0,\"events\":[]}", true;  // the host took the token away
    return events_json(t->rights, conn.after, json) || now_ms() >= conn.wait_until_ms;
}
