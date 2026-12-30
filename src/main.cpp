// opentruck relay server (OTP v1, docs/04-our-protocol.md). Single thread, one UDP socket (Winsock or POSIX, plat.h).
//   opentruck_server [--bind 127.0.0.1] [--port 42870] [--max 32] [--timeout 5000] [--name "text"] [--time HH:MM] [--rate 20]
//                    [--verbose] [--layouts <dir>] [--cmd <file>] [--http 127.0.0.1:42880|off] [--admin-token <text>]
// Default bind is loopback only; pass --bind 0.0.0.0 (or a LAN address) to accept LAN clients.
// Admin web page + JSON API (kick/ban, player list): http://127.0.0.1:42880/ (docs/04 "Admin").
#include "plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <string>
#include <vector>
#include <map>

#include "otp.h"
#include "hex.h"
#include "monocypher.h"
#include "password.h"
#include "ot_rev.h"  // OT_GIT_REV (generated, cmake/git_rev.cmake)
#include "server.h"
#include "web.h"

SOCKET g_udp_socket = INVALID_SOCKET;
uint32_t g_send_seq;
static volatile bool g_quit_requested;
bool g_verbose;
const char *g_server_name = "opentruck server";
games::id_t g_game = games::ATS;

std::vector<player_slot> g_players;
uint16_t g_next_player_id = 1;

// Shared time of day (docs/08): set by --time, or adopted from the first client's WORLD_TIME report; then runs at
// g_world_time_rate.
static bool g_world_time_known;
static double g_world_time_secs;  // at g_world_time_base_ms
static uint64_t g_world_time_base_ms;
// The rate is ours, never a client's: a game that is still loading reports 1. 20 = the game on open roads (3 in its cities).
constexpr float DEFAULT_TIME_RATE = 20.0f, MAX_TIME_RATE = 100.0f;
static float g_world_time_rate = DEFAULT_TIME_RATE;  // --rate, live `rate <n>`
static double world_time_now() {
    double secs = g_world_time_secs + (now_ms() - g_world_time_base_ms) / 1000.0 * g_world_time_rate;
    return fmod(secs, otp::DAY_SECS);
}

void log_line(const char *fmt, ...) {
    SYSTEMTIME now;
    GetLocalTime(&now);
    char text[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);  // longer lines are cut (plugin tracebacks fit)
    va_end(args);
    printf("%02d:%02d:%02d.%03d %s\n", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, text);
    fflush(stdout);
    activity_log(text);
}
bool world_time_get(double *day_secs, float *rate) {
    if (!g_world_time_known) return false;
    *day_secs = fmod(world_time_now(), otp::DAY_SECS);
    *rate = g_world_time_rate;
    return true;
}
const char *server_rev() { return OT_GIT_REV; }

const char *addr_str(const sockaddr_in &addr) {
    static char ring[4][64];  // a few results can be used in one log line
    static int next;
    char ip[INET_ADDRSTRLEN] = "?";
    inet_ntop(AF_INET, &addr.sin_addr, ip, sizeof ip);
    char *out = ring[next++ & 3];
    snprintf(out, 64, "%s:%u", ip, ntohs(addr.sin_port));
    return out;
}

static void send_world_time_all();
void world_time_set(double day_secs) {  // from here on, for everyone
    g_world_time_known = true;
    g_world_time_secs = day_secs;
    g_world_time_base_ms = now_ms();
    send_world_time_all();
}
bool world_time_set_rate(double rate) {  // the time of day carries on from here at the new rate; false = out of range
    if (!(rate > 0 && rate <= MAX_TIME_RATE)) return false;
    if ((float)rate == g_world_time_rate) return true;
    g_world_time_secs = world_time_now();
    g_world_time_base_ms = now_ms();
    g_world_time_rate = (float)rate;
    send_world_time_all();
    return true;
}
void send_world_time(const sockaddr_in &to) {
    if (!g_world_time_known) return;
    otp::world_time_body world_time = {world_time_now(), g_world_time_rate};
    send_msg(to, otp::WORLD_TIME, 0, &world_time, sizeof world_time);
}
static void send_world_time_all() {
    for (auto &player : g_players)
        if (player.used) send_world_time(player.addr);
}


// A packet from a session we removed (it missed the notice): repeat it, at most once a second.
static void repeat_removal_notice(const sockaddr_in &from) {
    uint64_t now = now_ms();
    for (auto &session : g_removed_sessions)
        if (same_addr(session.addr, from) && now < session.until_ms && now - session.last_notice_ms >= 1000) {
            session.last_notice_ms = now;
            uint8_t body[2 + otp::MAX_SERVER_TEXT];
            send_msg(from, otp::PLAYER_REMOVE, session.id, body, reason_body(body, session.kind, session.reason));
            return;
        }
}
static void expire_removed_sessions() {
    uint64_t now = now_ms();
    for (size_t i = g_removed_sessions.size(); i-- > 0;)
        if (now >= g_removed_sessions[i].until_ms) g_removed_sessions.erase(g_removed_sessions.begin() + i);
}

static const std::string AUTOSAVE_SET;  // layout_write filter: props saved to the autosave (not a plugin's own layout)
static std::string g_cmd_file;
static void server_cmd(const char *line, const char *by) {
    if (!strncmp(line, "hz", 2) && (line[2] == 0 || line[2] == ' ')) {  // hz [n]: the STATE rate clients send at, live
        int hz = line[2] ? atoi(line + 3) : 0;
        if (hz >= 1 && hz <= otp::MAX_STATE_HZ && hz != g_state_hz) {
            g_state_hz = (uint16_t)hz;
            for (auto &player : g_players)
                if (player.used) send_traffic_owner(player);
        } else if (line[2] && (hz < 1 || hz > otp::MAX_STATE_HZ)) {
            log_line("usage: hz [1..%d]", otp::MAX_STATE_HZ);
            return;
        }
        log_line("clients send STATE at %u Hz", g_state_hz);
        return;
    }
    if (!strncmp(line, "plugin", 6) && (line[6] == 0 || line[6] == ' ' || line[6] == 's')) {  // plugin list|reload|unload
        plugins_cmd(line);
        return;
    }
    if (modlog_cmd(line)) return;  // modlog [text]
    if (reports_cmd(line, by)) return;  // reports [all] | report <number> | report close <number> [note]
    if (chat_cmd(line)) return;  // say <text> | mute <id> [minutes] | unmute <id, key or ip> | mutes
    if (money_cmd(line)) return;  // money [<id or key>] | money add|set <id or key> <amount>
    if (allowlist_cmd(line)) return;  // allow [<id or key> [name]] | disallow <id or key>
    if (weather_cmd(line)) return;  // weather [rain|clear [minutes]] | weather chance <0..1>
    if (!strncmp(line, "role", 4) && (line[4] == 0 || line[4] == ' ' || (line[4] == 's' && (line[5] == 0 || line[5] == ' ')))) {
        role_cmd(line);
        return;
    }
    // admin: kick <id> [reason] | ban <id> [time] [reason] | ban ip|name|key <value> [time] [reason] | unban <ban#>
    //        | bans | players   (time: 30m, 12h, 7d, 2w or perm; reason = the rest of the line, shown to the player)
    {
        char verb[16] = {}, arg[64] = {};
        int rest_at = 0;
        sscanf(line, "%15s %63s %n", verb, arg, &rest_at);
        std::string err;
        if (!strcmp(verb, "kick") || !strcmp(verb, "ban")) {
            bool ban = verb[0] == 'b';
            if (ban && (!strcmp(arg, "ip") || !strcmp(arg, "name") || !strcmp(arg, "key"))) {  // ban ip|name|key <value> [time] [reason]
                char value[64] = {};
                int reason_at = 0;
                if (!rest_at || sscanf(line + rest_at, "%63s %n", value, &reason_at) < 1) {
                    log_line("cmd: usage: ban %s <value> [30m|12h|7d|2w|perm] [reason]", arg);
                    return;
                }
                std::string reason = reason_at ? line + rest_at + reason_at : "";
                long long secs = take_ban_duration(&reason);
                if (!admin_ban(0, arg[0] == 'i' ? value : "", arg[0] == 'n' ? value : "", reason, &err,
                               arg[0] == 'k' ? value : "", secs))
                    log_line("cmd: %s", err.c_str());
                return;
            }
            unsigned id = (unsigned)strtoul(arg, nullptr, 10);
            if (!id || id > 0xffff) {
                log_line("cmd: usage: %s <player id> [reason]%s", verb, ban ? " | ban ip|name|key <value> [reason]   (a time before the reason: 30m, 12h, 7d, 2w or perm)" : "");
                return;
            }
            std::string reason = rest_at ? line + rest_at : "";
            long long secs = ban ? take_ban_duration(&reason) : 0;
            if (!(ban ? admin_ban((uint16_t)id, "", "", reason, &err, "", secs) != nullptr : admin_kick((uint16_t)id, reason, &err)))
                log_line("cmd: %s", err.c_str());
            return;
        }
        if (!strcmp(verb, "update")) {  // update [all|<player id|name>] [build]: CLIENT_UPDATE (docs/04 "Client update")
            char build[otp::MAX_BUILD_ID + 2] = {};
            if (rest_at) sscanf(line + rest_at, "%96s", build);
            if (admin_update(arg, build, &err) <= 0) log_line("cmd: update: %s", err.c_str());
            return;
        }
        if (!strcmp(verb, "unban")) {
            if (!admin_unban((uint32_t)strtoul(arg, nullptr, 10))) log_line("cmd: no ban #%s (bans lists them)", arg);
            return;
        }
        if (!strcmp(verb, "bans")) {
            log_line("bans: %zu", g_bans.size());
            for (auto &ban : g_bans)
                log_line("  #%u ip %s%s name '%s' key %s%s, %s, reason '%s'", ban.id, ban.ip.empty() ? "-" : ban.ip.c_str(),
                         ban.ip_until ? (" (" + ban_left(ban.ip_until) + ")").c_str() : "", ban.name.c_str(),
                         ban.key.empty() ? "-" : ban.key.c_str(), ban.who.empty() ? "" : (" (" + ban.who + ")").c_str(),
                         ban_left(ban.until).c_str(), ban.reason.c_str());
            return;
        }
        if (!strcmp(verb, "players")) {
            for (auto &player : g_players)
                if (player.used)
                    log_line("  player %u '%s' %s key %s%s%s: (%.0f, %.0f, %.0f) %.0f km/h", player.id, player.name.c_str(),
                             addr_str(player.addr), player.key_id.empty() ? "-" : player.key_id.c_str(),
                             role_of(player)[0] ? " role " : "", role_of(player), player.pos[0], player.pos[1], player.pos[2],
                             fabsf(player.speed) * 3.6f);
            return;
        }
    }
    char words[9][64] = {};
    int count = sscanf(line, "%63s %63s %63s %63s %63s %63s %63s %63s %63s", words[0], words[1], words[2], words[3], words[4],
                       words[5], words[6], words[7], words[8]);
    char desc[160];
    if (count >= 2 && !strcmp(words[0], "job") && !strcmp(words[1], "post")) {
        if (count < 7) {
            log_line("cmd: usage: job post <src_co> <src_city> <dst_co> <dst_city> <cargo> [hours] [urgency]");
            return;
        }
        otp::job_body job = {0, otp::token(words[2]), otp::token(words[3]), otp::token(words[4]), otp::token(words[5]),
                             otp::token(words[6]), (uint16_t)(count >= 8 ? atoi(words[7]) : 72),
                             (uint8_t)(count >= 9 ? atoi(words[8]) : 2)};
        std::string err;
        if (!job_post(job, "", &err)) log_line("cmd: %s", err.c_str());
    } else if (count >= 3 && !strcmp(words[0], "job") && !strcmp(words[1], "remove")) {
        uint32_t id = strcmp(words[2], "all") ? (uint32_t)strtoul(words[2], nullptr, 10) : 0;
        if ((!id && strcmp(words[2], "all")) || !job_remove(id)) log_line("cmd: no job %s", words[2]);
    } else if (count >= 2 && !strcmp(words[0], "job") && !strcmp(words[1], "list")) {
        log_line("jobs: %zu", g_jobs.size());
        for (auto &job : g_jobs) {
            job_desc(job, desc, sizeof desc);
            log_line("  %s%s%s", desc, job_owner(job.id).empty() ? "" : " (plugin ", job_owner(job.id).empty() ? "" : (job_owner(job.id) + ")").c_str());
        }
    } else if (count >= 2 && !strcmp(words[0], "time")) {  // time HH:MM: set the shared time of day now (everyone follows)
        int hours = 0, minutes = 0;
        if (sscanf(words[1], "%d:%d", &hours, &minutes) < 1 || hours < 0 || hours > 23 || minutes < 0 || minutes > 59) {
            log_line("cmd: usage: time HH:MM");
            return;
        }
        world_time_set(hours * 3600.0 + minutes * 60.0);
        log_line("time of day set to %02d:%02d (rate %.2f)", hours, minutes, g_world_time_rate);
    } else if (count >= 1 && !strcmp(words[0], "rate")) {  // rate [n]: game seconds per real second, live (until a restart)
        float rate = count >= 2 ? (float)atof(words[1]) : g_world_time_rate;
        if (!world_time_set_rate(rate)) {
            log_line("cmd: usage: rate [n]  (above 0, up to %.0f; 20 = open roads, 3 = cities)", MAX_TIME_RATE);
            return;
        }
        log_line("time runs at rate %.2f (a day takes %.1f real hours); --rate keeps it across restarts", rate, 24.0 / rate);
    } else {
        log_line("cmd: unknown '%s' (job post|remove|list, time HH:MM, rate [n], kick, ban, unban, bans, allow [<id|key> [name]], disallow <id|key>, players, plugin list|reload|unload, update [all|<id|name>] "
                 "[build], say <text>, mute <id> [min], unmute <id|key|ip>, mutes, modlog [text], reports [all], report <n>, report close <n> [note], weather, roles, role, hz)",
                 line);
    }
}
void server_cmd_run(const char *line) {
    log_line("cmd (admin page): %s", line);
    server_cmd(line, "admin page");
}
static void poll_server_cmds() {
    mod_actor acting("console");
    std::string taken = g_cmd_file + ".taken";
    DeleteFileA(taken.c_str());
    if (!MoveFileA(g_cmd_file.c_str(), taken.c_str())) return;
    FILE *in = fopen(taken.c_str(), "r");
    if (!in) return;
    char line[256];
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        log_line("cmd: %s", line);
        server_cmd(line, "console");
    }
    fclose(in);
}

// Every number in a STATE that places a truck or trailer. The caller checked that a flagged trailer pose fits.
static bool state_finite(const otp::state_body &state, const uint8_t *body) {
    bool finite = isfinite(state.speed) && isfinite(state.steer) && isfinite(state.rpm);
    for (double v : state.pos) finite = finite && isfinite(v);
    for (float v : state.q) finite = finite && isfinite(v);
    for (float v : state.vel) finite = finite && isfinite(v);
    if (state.flags & otp::SF_TRAILER) {
        otp::trailer_pose trailer;
        memcpy(&trailer, body + sizeof state, sizeof trailer);
        for (double v : trailer.pos) finite = finite && isfinite(v);
        for (float v : trailer.q) finite = finite && isfinite(v);
    }
    return finite;
}
// The rest of a STATE for plugins (contact events, p.throttle ...): orientation, velocity, trailer pose, and the drive block when
// the client sends one (docs/04). Non-finite numbers are dropped.
static void read_state_extra(player_slot &player, const otp::state_body &state, const uint8_t *body, int body_len) {
    bool finite = true;
    for (float v : state.q) finite = finite && isfinite(v);
    for (float v : state.vel) finite = finite && isfinite(v);
    if (finite) {
        memcpy(player.q, state.q, sizeof player.q);
        memcpy(player.vel, state.vel, sizeof player.vel);
    }
    player.rpm = isfinite(state.rpm) ? state.rpm : 0;
    int at = (int)sizeof state;
    player.trailer = false;
    if (state.flags & otp::SF_TRAILER) {
        otp::trailer_pose trailer;
        memcpy(&trailer, body + at, sizeof trailer);
        at += (int)sizeof trailer;
        bool ok = isfinite(trailer.pos[0]) && isfinite(trailer.pos[1]) && isfinite(trailer.pos[2]);
        for (float v : trailer.q) ok = ok && isfinite(v);
        if (ok) {
            player.trailer = true;
            memcpy(player.trailer_pos, trailer.pos, sizeof player.trailer_pos);
            memcpy(player.trailer_q, trailer.q, sizeof player.trailer_q);
        }
    }
    if (state.flags & otp::SF_EXTRAS) at += (int)sizeof(otp::state_extras);
    player.have_drive = (state.flags & otp::SF_DRIVE) && body_len >= at + (int)sizeof(otp::state_drive);
    if (player.have_drive) memcpy(&player.drive, body + at, sizeof player.drive);
}

void on_packet(const sockaddr_in &from, uint8_t *packet, int len) {
    otp::header header;
    if (len > otp::MAX_PACKET || !otp::read_header(packet, len, &header)) {
        if (g_verbose) log_line("dropped %d bytes from %s (not OTP v1)", len, addr_str(from));
        return;
    }
    const uint8_t *body = packet + otp::HEADER_SIZE;
    int body_len = len - otp::HEADER_SIZE;
    if ((header.type == otp::JOIN || header.type == otp::INFO_REQ) && !stranger_allowed(from)) return;
    if (header.type == otp::JOIN) {
        on_join(from, body, body_len);
        return;
    }
    if (header.type == otp::INFO_REQ) {
        on_info_req(from, body, body_len);
        return;
    }
    player_slot *sender = find_player_by_addr(from);
    if (!sender && on_waiting_packet(from, packet, len)) return;
    if (!sender) {  // not joined (or timed out): the client notices the missing keepalives and rejoins
        repeat_removal_notice(from);
        return;
    }
    sender->last_receive_ms = now_ms();
    if (!packet_allowed(*sender, header.type)) return;
    switch (header.type) {
    case otp::LEAVE: remove_player(*sender, otp::RM_LEFT); break;
    case otp::KEEPALIVE: break;
    case otp::AUTH_PROOF: on_auth_proof(*sender, body, body_len); break;
    case otp::CHAT_SEND: on_chat_send(*sender, body, body_len); break;
    case otp::STATE: {
        if (body_len < (int)sizeof(otp::state_body)) return;
        uint8_t flags = body[4];  // state_body.flags
        if ((flags & otp::SF_TRAILER) && body_len < (int)(sizeof(otp::state_body) + sizeof(otp::trailer_pose))) return;
        sender->states_received++;
        otp::state_body state;
        memcpy(&state, body, sizeof state);
        if (!state_finite(state, body)) return;  // never hand broken numbers to the other games
        if (isfinite(state.pos[0]) && isfinite(state.pos[1]) && isfinite(state.pos[2]) && isfinite(state.speed)) {
            memcpy(sender->pos, state.pos, sizeof sender->pos);
            sender->speed = state.speed;
            read_state_extra(*sender, state, body, body_len);
            bool pause_changed = sender->have_state ? ((sender->state_flags ^ state.flags) & otp::SF_PAUSED) != 0
                                                    : (state.flags & otp::SF_PAUSED) != 0;
            sender->state_flags = state.flags;
            sender->have_state = true;
            if (pause_changed) plugins_pause(*sender, (state.flags & otp::SF_PAUSED) != 0);
            sender->last_state_ms = now_ms();
        }
        relay(*sender, packet, len);
        break;
    }
    case otp::ACCESSORIES: on_accessories(*sender, packet, len); break;
    case otp::WORLD_TIME: {  // a client's own clock: only used while we have none
        if (g_world_time_known || body_len < (int)sizeof(otp::world_time_body)) break;
        otp::world_time_body world_time;
        memcpy(&world_time, body, sizeof world_time);
        if (!(world_time.day_secs >= 0 && world_time.day_secs < otp::DAY_SECS) || !(world_time.rate > 0 && world_time.rate <= 1000))
            break;
        g_world_time_known = true;
        g_world_time_secs = world_time.day_secs;
        g_world_time_base_ms = now_ms();
        log_line("time of day %02d:%02d from player %u '%s' (rate %.2f)", (int)(world_time.day_secs / 3600),
                 (int)fmod(world_time.day_secs / 60, 60), sender->id, sender->name.c_str(), g_world_time_rate);
        for (auto &other : g_players)
            if (other.used) send_world_time(other.addr);
        break;
    }
    case otp::PROP_SET: on_prop_set(*sender, body, body_len); break;
    case otp::PROP_REMOVE: on_prop_remove(*sender, body, body_len); break;
    case otp::PROP_LAYOUT: on_prop_layout(*sender, body, body_len); break;
    case otp::RAYCAST_HIT: on_raycast_hit(*sender, body, body_len); break;
    case otp::RAY_ASK: on_ray_ask(*sender, body, body_len); break;
    case otp::PLUGIN_GET: on_plugin_get(*sender, body, body_len); break;
    case otp::PLUGIN_MSG: on_plugin_msg(*sender, body, body_len); break;
    case otp::PLUGIN_ACK: on_plugin_ack(*sender, body, body_len); break;
    case otp::TRAFFIC_CREATE:
    case otp::TRAFFIC_STATE:
    case otp::TRAFFIC_REMOVE:
    case otp::TRAFFIC_LANE:
    case otp::TRAFFIC_TRAILERS: on_traffic(*sender, header.type, packet, len); break;
    case otp::TRAFFIC_HANDOVER:
        if (traffic_shared_on()) on_traffic_handover(*sender, packet + otp::HEADER_SIZE, len - otp::HEADER_SIZE);
        break;
    case otp::TRAFFIC_OWNER: on_traffic_caps(*sender, packet + otp::HEADER_SIZE, len - otp::HEADER_SIZE); break;
    default:
        if (g_verbose) log_line("player %u: unknown type 0x%02x", sender->id, header.type);
    }
}

static void on_quit() { g_quit_requested = true; }

static int password_key_print(const char *text, const char *salt_hex) {  // tools/password_test.py: Python has no Argon2
    uint8_t salt[otp::AUTH_SALT_SIZE], key[password::KEY_SIZE];
    if (strlen(salt_hex) != sizeof salt * 2 || !hex::decode(salt_hex, sizeof salt, salt)) return 2;
    password::make_key(text, salt, key);
    for (uint8_t byte : key) printf("%02x", byte);
    return 0;
}
int main(int argc, char **argv) {
    const char *bind_ip = "127.0.0.1";
    int port = otp::DEFAULT_PORT, max_players = 32;
    uint32_t timeout = otp::TIMEOUT_MS;
    const char *http_spec = "127.0.0.1:42880", *admin_token = nullptr;
    std::string plugin_dir;  // --plugins <dir>|off; default: plugins next to the exe
    std::string companies_file;  // --companies <file>; default: companies.txt next to the exe
    int start_weather = -1;  // --weather: 0 clear, 1 rain, -1 rolled
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--bind") && i + 1 < argc) bind_ip = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--max") && i + 1 < argc) max_players = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--timeout") && i + 1 < argc) timeout = (uint32_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--verbose")) g_verbose = true;
        else if (!strcmp(argv[i], "--layouts") && i + 1 < argc) g_layout_dir = argv[++i];
        else if (!strcmp(argv[i], "--name") && i + 1 < argc) g_server_name = argv[++i];
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) {
            const games::game_t *game = games::find(argv[++i]);
            if (!game) {
                printf("bad --game (ats|ets2)\n");
                return 2;
            }
            g_game = game->id;
        }
        else if (!strcmp(argv[i], "--cmd") && i + 1 < argc) g_cmd_file = argv[++i];
        else if (!strcmp(argv[i], "--http") && i + 1 < argc) http_spec = argv[++i];
        else if (!strcmp(argv[i], "--admin-token") && i + 1 < argc) admin_token = argv[++i];
        else if (!strcmp(argv[i], "--plugins") && i + 1 < argc) plugin_dir = argv[++i];
        else if (!strcmp(argv[i], "--companies") && i + 1 < argc) companies_file = argv[++i];
        else if (!strcmp(argv[i], "--api-stub") && i + 1 < argc) return plugins_write_typings(argv[++i]) ? 0 : 1;  // build step
        else if (!strcmp(argv[i], "--time") && i + 1 < argc) {
            int hours = 0, minutes = 0;
            if (sscanf(argv[++i], "%d:%d", &hours, &minutes) < 1 || hours < 0 || hours > 23 || minutes < 0 || minutes > 59) {
                printf("bad --time (HH:MM)\n");
                return 2;
            }
            g_world_time_known = true;
            g_world_time_secs = hours * 3600.0 + minutes * 60.0;
        }
        else if (!strcmp(argv[i], "--rate") && i + 1 < argc) g_world_time_rate = (float)atof(argv[++i]);
        else if (!strcmp(argv[i], "--rain-chance") && i + 1 < argc) g_rain_chance = (float)atof(argv[++i]);
        else if (!strcmp(argv[i], "--weather") && i + 1 < argc) {
            const char *weather = argv[++i];
            if (!strcmp(weather, "rain")) start_weather = 1;  // applied after the arguments
            else if (!strcmp(weather, "clear")) start_weather = 0;
            else {
                printf("bad --weather (clear|rain)\n");
                return 2;
            }
        }
        else if (!strcmp(argv[i], "--traffic") && i + 1 < argc) {
            const char *mode = argv[++i];
            g_traffic_auto = g_traffic_shared = false;
            if (!strcmp(mode, "off")) g_traffic_mode = otp::TM_OFF;
            else if (!strcmp(mode, "local")) g_traffic_mode = otp::TM_LOCAL;
            else if (!strcmp(mode, "shared")) {  // every player sends its own cars (docs/09 phase 3)
                g_traffic_mode = otp::TM_LOCAL;
                g_traffic_shared = true;
            }
            else if (!strcmp(mode, "auto")) {  // no owner relay
                g_traffic_mode = otp::TM_OFF;
                g_traffic_auto = true;
            } else {
                printf("bad --traffic (off|local|shared|auto)\n");
                return 2;
            }
        }
        else if (!strcmp(argv[i], "--auth") && i + 1 < argc) {
            const char *mode = argv[++i];
            if (strcmp(mode, "required") && strcmp(mode, "optional")) {
                printf("bad --auth (required|optional)\n");
                return 2;
            }
            g_auth_required = !strcmp(mode, "required");
        }
        else if (!strcmp(argv[i], "--allowlist") && i + 1 < argc) {
            const char *mode = argv[++i];
            if (strcmp(mode, "on") && strcmp(mode, "off")) {
                printf("bad --allowlist (on|off)\n");
                return 2;
            }
            g_allowlist_on = !strcmp(mode, "on");
        }
        else if (!strcmp(argv[i], "--password") && i + 1 < argc) {
            if (!password_set(argv[++i])) {
                printf("bad --password (1 to 64 characters: English letters, digits, spaces and signs)\n");
                return 2;
            }
        }
        else if (!strcmp(argv[i], "--password-key") && i + 2 < argc) return password_key_print(argv[i + 1], argv[i + 2]);  // for the tests
        else if (!strcmp(argv[i], "--description") && i + 1 < argc) {
            if (!info_set_description(argv[++i])) {
                printf("bad --description (one line, up to %d bytes)\n", otp::MAX_DESCRIPTION);
                return 2;
            }
        }
        else if (!strcmp(argv[i], "--mode") && i + 1 < argc) {
            if (!info_set_mode(argv[++i])) {
                printf("bad --mode (none|freeroam|convoy|company|roleplay)\n");
                return 2;
            }
        }
        else if (!strcmp(argv[i], "--max-per-ip") && i + 1 < argc) g_max_per_ip = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--prop-roles") && i + 1 < argc) g_prop_roles = argv[++i];
        else if (!strcmp(argv[i], "--handover") && i + 1 < argc) {
            const char *mode = argv[++i];
            if (strcmp(mode, "on") && strcmp(mode, "off")) {
                printf("bad --handover (on|off)\n");
                return 2;
            }
            g_traffic_handover = !strcmp(mode, "on");
        }
        else if (!strcmp(argv[i], "--hz") && i + 1 < argc) {
            int hz = atoi(argv[++i]);
            if (hz < 1 || hz > otp::MAX_STATE_HZ) {
                printf("bad --hz (1..%d)\n", otp::MAX_STATE_HZ);
                return 2;
            }
            g_state_hz = (uint16_t)hz;
        }
        else if (!strcmp(argv[i], "--remote") && i + 1 < argc) {
            const char *mode = argv[++i];
            if (!strcmp(mode, "rv")) g_remote_mode = otp::RMODE_RV;
            else if (!strcmp(mode, "clone")) g_remote_mode = otp::RMODE_CLONE;
            else if (!strcmp(mode, "client")) g_remote_mode = otp::RMODE_CLIENT;
            else {
                printf("bad --remote (rv|clone|client)\n");
                return 2;
            }
        }
        else {
            printf("usage: opentruck_server [--bind 127.0.0.1] [--port %u] [--max 32] [--timeout %u] [--name \"text\"]\n"
                   "                        [--time HH:MM] [--rate 20] [--weather clear|rain] [--rain-chance 0.3] [--traffic off|local|shared|auto] [--handover on|off] [--remote rv|clone|client]\n"
                   "                        [--description \"text\"] [--mode none|freeroam|convoy|company|roleplay] [--layouts dir] [--verbose]\n"
                   "  --description, --mode: for the server list. What else it shows (password, traffic, plugins) comes from the server\n"
                   "  --layouts: prop layout folder (default: layouts next to the exe; _autosave.props is reloaded at start)\n"
                   "  --time: start the shared time of day (default: adopt the first player's clock); --rate: game s per real s\n"
                   "          (default 20 = the game on open roads, 3 = in cities; live: `rate <n>` in server_cmd.txt)\n"
                   "                        [--http 127.0.0.1:42880|off] [--admin-token text]\n"
                   "  --weather: start weather (default: rolled); --rain-chance: chance of rain per roll (0..1)\n"
                   "  --traffic: AI traffic of joined players: off (default; their game traffic is held at 0) or local (each\n"
                   "             player's own unsynced traffic, plus the phase-1 owner relay, docs/09) or auto (local while no\n"
                   "             other player is within 1500 m, off until they are all over 2000 m away; no relay) or shared\n"
                   "             (local, and every player sends its own cars; convoy's spawn rule between players, docs/09)\n"
                   "                        [--auth required|optional] [--allowlist on|off] [--password text] [--max-per-ip 8] [--prop-roles owner,admin]\n"
                   "  --auth: required (default): players without a player key are refused; optional lets them in\n"
                   "  --allowlist: on = only the player keys in _allowlist.txt get in (add them with `allow <key> [name]`)\n"
                   "  --password: players have to type this to join (needs a client that knows passwords and --auth required)\n"
                   "  --max-per-ip: how many players may join from one address (0 = no limit)\n"
                   "  --prop-roles: roles that may change props and layouts, with commas between; all = every player\n"
                   "  --handover: under --traffic shared, a car moves to the player next to it when its owner drives\n"
                   "              away (default on, docs/09 \"Handover\")\n"
                   "  --remote: how clients show other players: rv (default; the game's own convoy vehicles, with trailers),\n"
                   "            clone (a full copy of a player vehicle) or client (each player's config.ini remote_mode)\n"
                   "  --hz: how often each client sends its position (1..60, default 20; live: `hz <n>` in server_cmd.txt)\n"
                   "  --http: admin web page + API (kick/ban); token from --admin-token or admin_token.txt next to the exe\n"
                   "  --plugins: Luau plugin folder (default: plugins next to the exe) or off (Plugins-Plan.md, docs/18)\n"
                   "  --companies: job point table for ot.jobs.nearest (default: companies.txt next to the exe, docs/11;\n"
                   "               companies_ets2.txt with --game ets2)\n"
                   "  --game: ats (default) or ets2; clients of the other game are refused\n"
                   "  --api-stub <dir>: write the plugin IDE typings (opentruck.luau, opentruck.d.luau) there and exit\n",
                   otp::DEFAULT_PORT, otp::TIMEOUT_MS);
            return 2;
        }
    }
    if (!(g_world_time_rate > 0 && g_world_time_rate <= MAX_TIME_RATE)) {
        printf("bad --rate (above 0, up to %.0f)\n", MAX_TIME_RATE);
        return 2;
    }
    if (g_allowlist_on && !g_auth_required) {
        printf("--allowlist on needs --auth required\n");
        return 2;
    }
    if (password_on() && !g_auth_required) {
        printf("--password needs --auth required\n");
        return 2;
    }
    g_world_time_base_ms = now_ms();
    if (!(g_rain_chance >= 0 && g_rain_chance <= 1)) g_rain_chance = 0.3f;
    if (start_weather >= 0) weather_set(start_weather == 1, 0, "--weather");
    else weather_set(random_unit() < g_rain_chance, 0, "start");
    if (max_players < 1 || max_players > 255) max_players = 32;
    g_players.resize(max_players);

    if (g_layout_dir.empty()) {
        char exe[MAX_PATH];
        GetModuleFileNameA(NULL, exe, MAX_PATH);
        g_layout_dir = exe;
        g_layout_dir = g_layout_dir.substr(0, g_layout_dir.find_last_of("\\/")) + OT_SLASH "layouts";
    }
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) {
        printf("WSAStartup failed\n");
        return 1;
    }
#endif
    g_udp_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)port);
    if (inet_pton(AF_INET, bind_ip, &addr.sin_addr) != 1) {
        printf("bad --bind address '%s' (IPv4 literal)\n", bind_ip);
        return 1;
    }
    if (g_udp_socket == INVALID_SOCKET || bind(g_udp_socket, (sockaddr *)&addr, sizeof addr)) {
        printf("bind %s:%d failed (%d)\n", bind_ip, port, WSAGetLastError());
        return 1;
    }
#ifdef _WIN32
    // Windows reports an ICMP port-unreachable from an earlier sendto as WSAECONNRESET on recvfrom; turn that off.
    BOOL off = FALSE;
    DWORD returned = 0;
    WSAIoctl(g_udp_socket, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof off, NULL, 0, &returned, NULL, NULL);
#endif
    plat_on_quit(on_quit);
    log_line("opentruck server %s: OTP v%u on %s:%d, %s, max %d players, timeout %u ms", OT_GIT_REV, otp::VERSION, bind_ip,
             port, games::get(g_game).name, max_players, timeout);
    log_line("traffic: %s", g_traffic_auto                  ? "auto (local while nobody is within 1500 m, else held at 0)"
                            : g_traffic_mode == otp::TM_OFF ? "off (players' game traffic held at 0)"
                                                            : g_traffic_shared ? "shared (every player's cars relayed)"
                                                            : "local (owner relay on)");
    log_line("remote mode: %s", g_remote_mode == otp::RMODE_RV      ? "rv"
                                : g_remote_mode == otp::RMODE_CLONE ? "clone"
                                                                    : "client (config.ini decides)");
    if (g_remote_mode == otp::RMODE_CLONE) log_line("WARNING: CLONE MODE IS MARKED FOR REMOVAL PLEASE USE RV SYSTEM");
    log_line("clients send STATE at %u Hz", g_state_hz);
    int restored = layout_read(layout_path("_autosave"));
    log_line("props: %s; layouts in %s",
             restored < 0 ? "no autosave" : (std::to_string(restored) + " restored from _autosave").c_str(), g_layout_dir.c_str());
    jobs_load();
    if (companies_file.empty()) {
        char exe[MAX_PATH];
        GetModuleFileNameA(NULL, exe, MAX_PATH);
        companies_file = exe;
        companies_file = companies_file.substr(0, companies_file.find_last_of("\\/")) +
                         (g_game == games::ATS ? std::string(OT_SLASH "companies.txt")
                                               : std::string(OT_SLASH "companies_") + games::get(g_game).key + ".txt");
    }
    companies_load(companies_file);
    bans_load();
    roles_load();
    allowlist_load();
    prop_models_load();
    if (password_on()) log_line("password: on, only opentruck clients that know passwords can join");
    mutes_load();
    modlog_load();
    reports_load();
    chat_filter_load();
    g_start_ms = now_ms();
    token_load(admin_token);
    if (!http_start(http_spec)) return 1;
    if (g_cmd_file.empty()) {
        char exe[MAX_PATH];
        GetModuleFileNameA(NULL, exe, MAX_PATH);
        char *slash = strrchr(exe, OT_SLASH_C);
        if (slash) slash[1] = 0;
        g_cmd_file = std::string(exe) + "server_cmd.txt";
    }
    log_line("jobs: admin commands from %s", g_cmd_file.c_str());
    if (plugin_dir.empty()) {
        char exe[MAX_PATH];
        GetModuleFileNameA(NULL, exe, MAX_PATH);
        plugin_dir = exe;
        plugin_dir = plugin_dir.substr(0, plugin_dir.find_last_of("\\/")) + OT_SLASH "plugins";
    }
    plugins_start(plugin_dir == "off" ? "" : plugin_dir);

    uint64_t next_tick_ms = 0, next_stats_ms = now_ms() + 10000, next_resend_ms = 0, next_cmd_ms = 0, next_jobs_ms = 0;
    while (!g_quit_requested) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(g_udp_socket, &readable);
        SOCKET max_fd = g_udp_socket;  // POSIX select() needs the highest fd + 1 (Winsock ignores it)
        fd_set writable;
        FD_ZERO(&writable);
        if (g_http_listener != INVALID_SOCKET) {
            FD_SET(g_http_listener, &readable);
            if (g_http_listener > max_fd) max_fd = g_http_listener;
        }
        for (auto &conn : g_http_conns) {
            FD_SET(conn.sock, conn.response_ready ? &writable : &readable);
            if (conn.sock > max_fd) max_fd = conn.sock;
        }
        uint64_t before_wait = now_ms();  // sleep until a packet comes or the next tick is due
        timeval wait = {0, before_wait < next_tick_ms ? (long)std::min<uint64_t>(next_tick_ms - before_wait, 100) * 1000 : 0};
        int ready = select(OT_NFDS(max_fd), &readable, &writable, NULL, &wait);
        if (ready <= 0) FD_ZERO(&readable);
        http_poll(readable);
        if (ready > 0 && FD_ISSET(g_udp_socket, &readable)) {
            for (;;) {  // drain
                uint8_t packet[2048];
                sockaddr_in from{};
                socklen_t from_len = sizeof from;
                u_long pending = 0;
                ioctlsocket(g_udp_socket, FIONREAD, &pending);
                if (!pending) break;
                int len = recvfrom(g_udp_socket, (char *)packet, sizeof packet, 0, (sockaddr *)&from, &from_len);
                if (len <= 0) break;
                g_net_in_packets++;
                g_net_in_bytes += (uint64_t)len;
                on_packet(from, packet, len);
            }
        }
        uint64_t now = now_ms();
        if (now >= next_tick_ms) {
            next_tick_ms += 100;  // from when it was due, not from now: 10 a second on average
            if (next_tick_ms <= now) next_tick_ms = now + 100;  // the first one, or far behind: don't catch up in a burst
            for (auto &player : g_players) {
                if (!player.used) continue;
                if (now - player.last_receive_ms > timeout) {
                    remove_player(player, otp::RM_TIMEOUT);
                    continue;
                }
                if (now - player.last_keepalive_ms >= 1000) {
                    player.last_keepalive_ms = now;
                    send_msg(player.addr, otp::KEEPALIVE, 0);
                }
                if (player.key_id.empty() && player.challenges_sent < 5 && now - player.last_challenge_ms >= 2000)
                    send_challenge(player);  // UDP: until a proof
            }
            waiting_tick();
            bans_tick();
            roles_tick();
            allowlist_tick();
            prop_models_tick();
            chat_filter_tick();
            password_tick();
            traffic_pick_owner();
            traffic_auto_tick();
            traffic_handover_tick(traffic_shared_on());
            expire_removed_sessions();
            chat_tick();
            plugins_tick();
            money_tick();
            props_tick();
            raycast_tick();
        }
        bool rolled = weather_tick();
        if (g_props_dirty && now - g_props_changed_ms >= 2000) {
            size_t written;
            g_props_dirty = false;
            if (!layout_write(layout_path("_autosave"), &written, &AUTOSAVE_SET)) log_line("props: autosave to %s failed", g_layout_dir.c_str());
        }
        if (now >= next_resend_ms || rolled) {
            next_resend_ms = now + 5000;
            for (auto &player : g_players)
                if (player.used) {
                    send_world_time(player.addr);
                    send_weather(player.addr);
                    send_props(player.addr);
                    send_traffic_owner(player);
                    send_ghost_maybe(player.addr);
                    send_map_style_maybe(player.addr);
                    send_client_plugins(player.addr);
                    for (auto &other : g_players)  // roster re-announce: a lost PLAYER_ADD would hide `other` for good
                        if (other.used && other.id != player.id) send_player_add(player.addr, other);
                }
        }
        if (now >= next_cmd_ms) {
            next_cmd_ms = now + 500;
            poll_server_cmds();
        }
        if (now >= next_jobs_ms) {
            next_jobs_ms = now + 10000;
            for (auto &player : g_players)
                if (player.used) {
                    send_jobs(player.addr);
                    send_roles(player.addr);
                }
        }
        if (now >= next_stats_ms) {
            next_stats_ms = now + 10000;
            if (g_world_time_known) {
                double secs = world_time_now();
                log_line("time of day %02d:%02d (rate %.2f)", (int)(secs / 3600), (int)fmod(secs / 60, 60), g_world_time_rate);
            }
            if (g_traffic_owner)
                log_line("traffic: owner %u, %zu cars created, %llu car states relayed", g_traffic_owner, g_traffic_creates.size(),
                         (unsigned long long)g_traffic_states_relayed);
            traffic_handover_stats();
            for (auto &player : g_players)
                if (player.used)
                    log_line("  player %u '%s' %s: %llu states in, %llu packets relayed", player.id, player.name.c_str(),
                             addr_str(player.addr), (unsigned long long)player.states_received,
                             (unsigned long long)player.packets_relayed);
        }
    }
    log_line("shutting down");
    plugins_shutdown();  // while everyone is still here
    if (g_props_dirty) {
        size_t written;
        layout_write(layout_path("_autosave"), &written, &AUTOSAVE_SET);
    }
    props_layouts_flush(true);
    for (auto &player : g_players)
        if (player.used) {
            uint8_t reason = otp::RM_SHUTDOWN;
            send_msg(player.addr, otp::PLAYER_REMOVE, player.id, &reason, 1);  // own id: "you are no longer joined"
            remove_player(player, otp::RM_SHUTDOWN);
        }
    plugins_stop();
    money_stop();
    web_stop(3000);  // what onShutdown sent
    for (auto &conn : g_http_conns) closesocket(conn.sock);
    if (g_http_listener != INVALID_SOCKET) closesocket(g_http_listener);
    closesocket(g_udp_socket);
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}
