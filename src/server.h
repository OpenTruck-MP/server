// What the server's files share (Split-Plan.md): player slots, the socket and send helpers (`static inline` so every file
// inlines them as server.cpp did), and the globals/functions used by more than one file. Single thread.
#pragma once
#include "plat.h"
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
#include <map>
#include <functional>

#include "otp.h"
#include "games.h"
#include "zone_shape.h"

extern SOCKET g_udp_socket;
extern uint32_t g_send_seq;
void log_line(const char *fmt, ...);

struct accessory_cache {  // last ACCESSORIES set per kind, replayed to players who join later
    uint32_t hash = 0;
    std::vector<std::vector<uint8_t>> parts;
};
struct passed_state {  // what of a STATE other players see (parked.cpp)
    otp::state_body state;
    otp::trailer_pose trailer;
    otp::state_extras extras;
    otp::trailer_pose more[otp::MAX_MORE_TRAILERS];
};
struct player_slot {
    bool used = false;
    uint16_t id = 0;
    sockaddr_in addr{};
    uint32_t nonce = 0;
    std::string name;
    uint64_t last_receive_ms = 0, last_keepalive_ms = 0;
    uint64_t states_received = 0, packets_relayed = 0;
    accessory_cache accessories[otp::ACC_KINDS];
    std::string truck_model, trailer_type, cargo;  // from those: "peterbilt.389", "box", "apples" (vehicle_info.cpp). The trailer's stay when it's uncoupled
    uint64_t joined_ms = 0, last_state_ms = 0;  // for the admin page
    bool have_state = false;
    uint8_t traffic_mode = otp::TM_OFF;  // --traffic auto: the traffic setting last sent to this player
    bool traffic_shared = false;         // sent TC_SHARED: gets every player's traffic under --traffic shared
    uint8_t traffic_caps = 0;            // the otp::TC_* it sent (TC_HANDOVER: takes and gives away cars, traffic_handover.cpp)
    bool on_map = false;                 // its last MAP_SHARE: may be on the public map (mapfeed.cpp)
    uint8_t state_flags = 0;
    uint64_t paused_ms = 0;  // when SF_PAUSED last came on
    double pos[3] = {};
    float speed = 0;
    float q[4] = {1, 0, 0, 0}, vel[3] = {};  // last STATE: orientation (w, x, y, z), world m/s
    bool trailer = false;                    // a coupled trailer in the last STATE (SF_TRAILER)
    double trailer_pos[3] = {};
    float trailer_q[4] = {1, 0, 0, 0};
    bool have_drive = false;                 // SF_DRIVE in the last STATE (pedals, gear, size estimates; docs/18 "Contact")
    otp::state_drive drive{};
    float rpm = 0;
    passed_state passed{};  // the last one passed on to everyone (parked.cpp)
    bool have_passed = false, parked = false, have_far = false;
    uint32_t far_time_ms = 0;  // time_ms of the last one that also went to players far away
    uint64_t changed_ms = 0;
    // player key (docs/04 "Player keys and roles")
    uint8_t challenge[otp::AUTH_CHALLENGE_SIZE] = {};
    bool have_challenge = false;
    int challenges_sent = 0;
    uint64_t last_challenge_ms = 0;
    bool secure = false;  // came in through the secure login: its packets are sealed
    std::string key_id;  // their account, 16 hex digits once the key is proven; empty = no key (only under --auth optional)
    std::string login_key;  // the key they logged in with. Another one than key_id after a recovery (recovery.cpp)
    uint8_t login_public[otp::AUTH_KEY_SIZE] = {};  // the same as the whole public key, only after the secure login
    uint64_t last_recovery_ms = 0;
    uint8_t both[64] = {};   // the transcript of their secure login, for DEVICE
    std::string device_key;  // their PC, "" = didn't say (devices.cpp)
    uint8_t device_state = 0;
    uint64_t last_device_ms = 0;
    bool sends_ping = false;
    uint16_t ping = otp::NO_PING;  // ms, as their client measured it
    struct prop_request {
        uint32_t request, prop;  // prop 0 = refused
    };
    std::vector<prop_request> prop_requests;  // the last ones, so a repeat doesn't make a second prop
    bool jobs_known = false, on_job = false;  // JOB_REPORT: said what they're on, and on one now (job_reports.cpp)
    uint32_t job_seq = 0;
    uint64_t last_prop_refusal_ms = 0;  // the "only staff" line goes out every few seconds at most
};

static inline uint64_t now_ms() { return GetTickCount64(); }
static inline bool same_addr(const sockaddr_in &a, const sockaddr_in &b) {
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

extern uint64_t g_net_out_packets, g_net_out_bytes, g_net_in_packets, g_net_in_bytes;  // admin/activity.cpp
static inline void send_plain(const sockaddr_in &to, const uint8_t *packet, int len) {  // without a seal: send_raw decides that
    g_net_out_packets++;
    g_net_out_bytes += (uint64_t)len;
    sendto(g_udp_socket, (const char *)packet, len, 0, (const sockaddr *)&to, sizeof to);
}
bool secure_send(const sockaddr_in &to, const uint8_t *packet, int len);  // false: no secure session at that address
static inline void send_raw(const sockaddr_in &to, const uint8_t *packet, int len) {
    if (!secure_send(to, packet, len)) send_plain(to, packet, len);
}
// A server-originated message about `about` (0 = none) with an optional body.
static inline void send_msg(const sockaddr_in &to, uint8_t type, uint16_t about, const void *body = nullptr, int body_len = 0) {
    uint8_t packet[otp::MAX_PACKET];
    int len = otp::write_header(packet, type, ++g_send_seq, about);
    if (body_len) memcpy(packet + len, body, body_len);
    send_raw(to, packet, len + body_len);
}

// ---- server.cpp ----
extern std::vector<player_slot> g_players;
extern bool g_verbose;
extern const char *g_server_name;
extern games::id_t g_game;  // --game: which game this server is for; other clients are refused (RF_GAME)
extern uint16_t g_next_player_id;
void on_ping(player_slot &player, const uint8_t *body, int body_len);  // info.cpp
void pings_tick();
void send_world_time(const sockaddr_in &to);
const char *addr_str(const sockaddr_in &addr);  // "ip:port", a ring of 4 results
void remove_player(player_slot &player, uint8_t reason);
void on_packet(const sockaddr_in &from, uint8_t *packet, int len);
// To everyone else, or only who joined since then, or for whom wanted(sender, other) is true
void relay(player_slot &sender, uint8_t *packet, int len, uint64_t joined_since = 0, bool (*wanted)(const player_slot &, const player_slot &) = nullptr);
void relay_state(player_slot &sender, uint8_t *packet, int len);                       // parked.cpp: a STATE, less often while it stands still
void world_time_set(double day_secs);    // seconds since midnight, now, for everyone
bool world_time_set_rate(double rate);   // game seconds per real second; false = out of range
bool world_time_get(double *day_secs, float *rate);  // false until someone set or reported the time of day
const char *server_rev();                            // OT_GIT_REV
void server_cmd_run(const char *line);               // a server_cmd.txt line from the admin page's console

// ---- weather.cpp: server-rolled weather (docs/08) ----
extern float g_rain_chance;  // --rain-chance
float random_unit();         // xorshift32, 0..1
void send_weather(const sockaddr_in &to);
void weather_set(bool rain, float minutes, const char *why);  // minutes <= 0: the native random length; sent to everyone
bool weather_rain();
float weather_native_minutes(bool rain);  // the native random length of a roll
double weather_seconds_left();  // until the next roll
bool weather_tick();            // rolls when due (plugins may change the roll); true = rolled
bool weather_cmd(const char *line);  // server_cmd.txt: weather [rain|clear [minutes]] | weather chance <0..1>; false = not ours

// ---- ghost.cpp: who is a ghost, when a plugin owns that (docs/18 "World"; default: clients ghost paused players) ----
extern std::string g_ghost_plugin;  // "" = clients decide (rvghost auto)
void send_ghost(const sockaddr_in &to);
void send_ghost_maybe(const sockaddr_in &to);  // on join + every 5 s, once a plugin has ever owned the policy
bool ghost_claim(const std::string &plugin);   // false: another plugin has it
void ghost_release(const std::string &plugin);
bool ghost_get(uint16_t id);                   // by that plugin, or in a ghost zone
void ghost_zones(const std::vector<uint16_t> &ids);  // who is in a ghost zone, the host's or a plugin's, every tick
bool ghost_set(const player_slot &player, bool ghost, const char *why);  // false unless a plugin owns the policy
void ghost_player_left(const player_slot &player);

// ---- rules.cpp: game settings the server decides (docs/04 "Rules") ----
constexpr int RULE_PLAYER = -1;  // nobody set it: the player's own setting
bool rule_option(const char *name, const std::string &text);  // --fatigue and the others
const char *rule_takes(const char *name);
bool rule_value_ok(otp::rule_id id, int value);
int rule_get(otp::rule_id id);  // what everyone has now
bool rule_plugin_set(const std::string &plugin, otp::rule_id id, int value);  // RULE_PLAYER = take it back; false: another plugin has it
void rules_release(const std::string &plugin);
void rules_zone_limits(std::map<uint32_t, int> limits);  // by session nonce: the speed limit where they are (api_zones.cpp)
bool speed_limit_parse(const std::string &text, int *kmh);  // "50", "50 km/h", "30mph", "off" (0). Also for zones
std::string speed_limit_text(int kmh);
bool rules_cmd(const char *line);  // rules | rule <name> <value>; false = not ours
std::string rules_json();
void send_rules_maybe(const sockaddr_in &to);
void rules_tick();

// ---- host_zones.cpp: the host's own zones, <layouts>\_zones.txt (docs/04 "Host zones") ----
struct host_zone_info : zone_shape {
    std::string name;
    bool ghost = false;
    bool map = false;          // on the public map, opentruck.xyz/map
    int limit_kmh = 0;         // 0 = none. The players' mod does it (ZONES)
    std::string enter, leave;  // texts for who drives in and out
    std::string label;         // shown on the screen of who drives in (zone_label.cpp)
    int players = 0;           // in it now
};
extern bool g_zones_on_map;    // --zones-on-map: new zones are on the public map
void host_zones_load();
void host_zones_tick();
std::vector<host_zone_info> host_zones();
void zone_list_changed();       // zone_list.cpp: the zones for the players' own maps (ZONES)
void zone_list_tick();
struct zone_label {             // zone_label.cpp: what a player's screen says about the zone they're in (ZONE_LABEL)
    std::string text;
    double r = 0;               // the smallest zone counts
    uint8_t flags = 0, limit_kmh = 0;
};
using zone_labels = std::map<uint32_t, zone_label>;  // by session nonce
void zone_label_offer(zone_labels *labels, uint32_t nonce, const zone_label &label);
void host_zone_labels(zone_labels *labels);
void zone_label_tick();
std::string zone_corners_json(const zone_shape &shape);  // [x,z,x,z,...] in metres, for the maps
bool zones_cmd(const char *line);  // zones | zone ...; false = not ours
bool zones_from_player(player_slot &sender, const std::string &cmd, const std::string &args);  // /zones, /zone; false = they may not

// ---- mapfeed.cpp: the public map on opentruck.xyz/map (docs/04 "Public map") ----
bool mapfeed_set(const char *value);                       // --public-map on | minimal | off | <address>; false = bad
bool mapfeed_set_address(const std::string &value);         // --map-address host[:port] | off (default); false = bad
void mapfeed_start(const char *bind_ip);                   // on by default, except when only this PC can join
void mapfeed_tick();
const std::string &mapfeed_address();                       // "" = none
void mapfeed_stop();                                       // tells the site we're gone
void on_map_share(player_slot &sender, const uint8_t *body, int body_len);

// ---- mapstyle.cpp: players' dots on the world map / minimap, set by plugins (docs/18 "Map dots"; default blue, shown) ----
void send_map_style_maybe(const sockaddr_in &to);  // on join + every 5 s, once a plugin has ever set a style
bool map_style_get(uint16_t id, bool *hidden, bool *has_color, uint32_t *rgb);  // false = default
bool map_style_set_hidden(const player_slot &player, bool hidden, const std::string &plugin);  // false: list full
bool map_style_set_color(const player_slot &player, bool has_color, uint32_t rgb, const std::string &plugin);
void map_style_release(const std::string &plugin);  // plugin unloaded: its styles go
void map_style_tick();
void map_style_player_left(const player_slot &player);

// ---- raycast.cpp: ground rays cast by the nearest player's game, for plugins (docs/18 "Raycast") ----
struct ray_result {
    bool ok = false;  // false: err says why (nobody answered, they left)
    bool hit = false;
    double y = 0;
    float normal[3] = {0, 1, 0};
    uint16_t by = 0;  // the player whose game cast it
    std::string err;
};
// Request id, or 0 and *err (nobody within range). done runs later from the server loop. top NAN / len 0 = defaults.
uint32_t raycast_request(double x, double z, double top, float len, std::function<void(const ray_result &)> done,
                         std::string *err);
void on_raycast_hit(player_slot &sender, const uint8_t *body, int body_len);
void on_ray_ask(player_slot &sender, const uint8_t *body, int body_len);  // a client's own ray (RAY_ASK -> RAY_ANSWER)
void raycast_tick();  // 100 ms: resend, time out

// ---- traffic.cpp: AI traffic (docs/09) ----
extern uint16_t g_traffic_owner;
extern std::map<uint64_t, std::vector<uint8_t>> g_traffic_creates;  // key: player << 32 | car
extern uint64_t g_traffic_states_relayed;
extern uint8_t g_traffic_mode;  // --traffic
bool per_player_traffic();      // --traffic auto, or a plugin decides
extern uint8_t g_remote_mode;   // --remote
extern uint16_t g_state_hz;     // --hz / `hz <n>`: clients' STATE send rate
extern bool g_traffic_auto;
extern bool g_traffic_shared;   // --traffic shared: every player sends its own cars (docs/09 phase 3)
void send_traffic_owner(const player_slot &player);
void send_traffic_roster(const player_slot &player);
void traffic_auto_tick();
extern std::string g_traffic_plugin;  // plugin id that owns the per-player traffic policy, "" = native
bool traffic_claim(const std::string &plugin);  // false: another plugin has it
void traffic_release(const std::string &plugin);
bool traffic_set_player(player_slot &player, uint8_t mode, const char *why);  // false unless a plugin claimed the policy
void traffic_pick_owner();
void on_traffic(player_slot &sender, uint8_t type, uint8_t *packet, int len);
void on_traffic_caps(player_slot &sender, const uint8_t *body, int body_len);  // c->s TRAFFIC_OWNER
void traffic_player_left(uint16_t id);
bool traffic_shared_on();       // --traffic shared in effect (not paused by a plugin's policy)
// ---- traffic_handover.cpp: a car moves to the player next to it when its owner drives away (docs/09 "Handover") ----
extern bool g_traffic_handover;  // --handover on|off
extern bool g_traffic_handover_pause;  // --handover-pause on|off: a paused player's cars go to the others too
bool traffic_handover_given(const player_slot &player, uint32_t car);  // somebody else has this car of theirs now (tells them again)
void traffic_handover_saw(const player_slot &player, const uint8_t *body, int body_len);  // a relayed TRAFFIC_STATE body
void traffic_handover_forget(uint16_t player, const uint32_t *cars, int count, bool all);
void traffic_handover_tick(bool shared);  // every server tick (it runs once a second, for paused players 4 times)
void on_traffic_handover(player_slot &sender, const uint8_t *body, int body_len);
void traffic_handover_stats();

// ---- props.cpp: world props + layouts (docs/07) ----
extern bool g_props_dirty;  // autosave pending (docs/07 "Layouts")
extern uint64_t g_props_changed_ms;
extern std::string g_prop_roles;  // --prop-roles: who may change players' props and layouts ("owner,admin"), "all" = everyone
extern std::string g_layout_dir;  // --layouts <dir>, default "layouts" next to the exe
void send_props(const sockaddr_in &to);
void on_prop_set(player_slot &sender, const uint8_t *body, int body_len);
void on_prop_remove(player_slot &sender, const uint8_t *body, int body_len);
void on_prop_layout(player_slot &sender, const uint8_t *body, int body_len);
void props_player_left(uint16_t id);
void prop_models_load();  // props_rules.cpp: <layouts>\_prop_models.txt, the models players may place
void prop_models_tick();  // reads it again when it changed
bool prop_model_ok(const std::string &path);  // players may place this model
std::string layout_path(const std::string &name);
bool layout_write(const std::string &file, size_t *count, const std::string *only_layout = nullptr);  // only_layout "" = autosave set
int layout_read(const std::string &file);
struct prop_spec {  // a prop as plugins make it (ot.props): model path, world pose, look, light, optional attachment
    std::string path;
    double pos[3] = {};
    float q[4] = {1, 0, 0, 0};
    uint64_t look = 0, variant = 0;
    uint8_t light = 0;  // otp::prop_light
    bool solid = false;  // otp::PF_SOLID: players collide with it
    bool attached = false;
    otp::prop_attach attach = {};
    bool save = false;   // in layouts / the autosave, kept when the plugin unloads
    std::string layout;  // with save: "" = the autosave, else the plugin's own <layouts>\<layout>.props (must be loaded)
};
bool prop_spec_ok(const prop_spec &spec, std::string *err);
uint32_t prop_spawn(const prop_spec &spec, const std::string &plugin, std::string *err);  // id, 0 = refused (*err)
bool prop_update(uint32_t id, const prop_spec &spec, const std::string &plugin, std::string *err);  // sent at the next tick
bool prop_get(uint32_t id, prop_spec *spec, std::string *plugin, uint16_t *owner);
std::vector<uint32_t> prop_ids();
bool prop_remove_by(uint32_t id, const std::string &plugin);  // only that plugin's props
void props_remove_owned(const std::string &plugin);
void props_tick();  // 100 ms tick: plugin props that changed go out
bool props_layout_live(const std::string &name);
int props_layout_load(const std::string &name, const std::string &plugin, std::string *err);  // count, -1 = *err
int props_layout_unload(const std::string &name, const std::string &plugin);                  // props taken out
void props_layouts_flush(bool now);  // plugin layouts due for a rewrite (now: all, at shutdown)

// ---- jobs.cpp: server jobs (docs/11) ----
extern std::vector<otp::job_body> g_jobs;
extern uint32_t g_next_job_id;
void send_jobs(const player_slot &to);
void job_desc(const otp::job_body &job, char *out, size_t out_size);
void jobs_save();
void jobs_load();
// id (0 = refused, *err says why). only = one player's offer, it goes when they leave
uint32_t job_post(otp::job_body job, const std::string &owner, std::string *err, const player_slot *only = nullptr, uint32_t pay = 0);
uint32_t job_pay(uint32_t id);                        // what the server pays on top, 0 = nothing
const otp::job_body *job_match(const player_slot &player, const otp::job_report_body &report);  // the server job they took, null = the game's own
const player_slot *job_only_for(uint32_t id);         // null = for everyone
void jobs_player_left(uint32_t nonce);
size_t job_remove(uint32_t id);                       // 0 = all; how many went
void jobs_remove_owned(const std::string &owner);     // a plugin unloaded: its jobs go
const std::string &job_owner(uint32_t id);            // plugin id, "" = admin job (saved)

// ---- job_reports.cpp: the jobs players are on, delivered and cancelled (docs/11 "Job reports") ----
struct player_job {
    otp::job_report_body report{};
    uint32_t id = 0, pay = 0;  // the server job, 0 = one of the game's
    bool was_away = false;     // seen far from the destination since
};
void on_job_report(player_slot &player, const uint8_t *body, int body_len);
const player_job *job_now(const player_slot &player);       // null = on none, or their client doesn't say
bool job_hidden(const player_slot &player, uint32_t id);    // on it or done with it: not on offer to them again
void job_reports_forget(uint32_t id);                       // the job is gone, 0 = all
void job_reports_tick();

// ---- companies.cpp: company table (docs/11 "Company table") ----
struct company_point {  // a job point: one company in one city
    std::string company, city, dlc, city_name;  // game tokens; dlc "" = base game (incl. free map DLCs)
    double x = 0, y = 0, z = 0;                 // game metres, y = height
};
struct company_cargo {
    std::vector<std::string> sends, accepts;  // base cargo tokens
};
extern std::vector<company_point> g_company_points;
extern std::map<std::string, company_cargo> g_company_cargo;  // by company token
void companies_load(const std::string &path);
// the `count` points nearest to (x, z), closest first, with their straight-line distance (metres)
std::vector<std::pair<double, const company_point *>> companies_nearest(double x, double z, size_t count, bool base_only);

// ---- validate.cpp: what reaches other players' games (docs/04 "Input validation") ----
void vehicle_info_update(player_slot &player, int kind);  // vehicle_info.cpp: after a part of the set was cached, 0 truck, 1 trailer
std::string truck_name(const std::string &model);        // "peterbilt.389" -> "Peterbilt 389"
// The trailers behind the first one in a STATE: how many (0 = none), or -1 = the packet is broken.
int more_trailers(const uint8_t *body, int body_len, otp::trailer_pose out[otp::MAX_MORE_TRAILERS]);
void on_accessories(player_slot &sender, uint8_t *packet, int len);  // check, rate limit, cache and relay (or strike)
bool traffic_create_ok(player_slot &sender, const uint8_t *body, int body_len);  // false = refused (a strike; may kick)
void validate_player_left(uint16_t id);
bool packet_allowed(const player_slot &sender, uint8_t type);  // per-player rate limits by message type; false = drop
bool stranger_allowed(const sockaddr_in &from);                // JOIN / INFO_REQ, per IP

// ---- admin/bans.cpp: kick / ban (docs/04 "Admin") ----
struct ban_entry {
    uint32_t id;
    std::string ip, name, reason;  // ip or name may be empty (not matched)
    long long when;                // unix time
    std::string key;               // player key id (16 hex digits), empty = not matched
    long long until = 0;           // unix time the ban ends, 0 = permanent
    long long ip_until = 0;        // unix time the IP stops matching (an id ban blocks the IP for a short time only), 0 = as `until`
    std::string who;               // the player's name when banned by id: only shown, never matched
};
constexpr long long BAN_DEFAULT = -1;  // admin_ban without a duration: permanent, but an IP alone gets 7 days

struct removed_session {  // recently kicked/banned sessions: refuse their JOINs, repeat the notice to their stray packets
    uint16_t id;
    uint32_t nonce;
    sockaddr_in addr;
    uint8_t kind;  // RM_KICKED / RM_BANNED
    std::string reason;
    uint64_t until_ms, last_notice_ms;
    std::string key_id;  // a kick also holds for the player's key, so a new session doesn't get around it
};
extern std::vector<ban_entry> g_bans;
extern std::vector<removed_session> g_removed_sessions;
std::string ip_str(const sockaddr_in &addr);
int reason_body(uint8_t *out, uint8_t code, const std::string &reason);
void bans_load();
void bans_tick();                                  // drops bans that ended
std::string ban_text(const ban_entry &ban);        // what the player is told: the reason and when it ends
std::string ban_left(long long until);             // "3 d 4 h", "permanent" for 0
bool ban_duration(const std::string &text, long long *secs);  // 30m | 12h | 7d | 2w | perm (0)
long long take_ban_duration(std::string *reason);  // a duration at the start of the reason is cut off; else BAN_DEFAULT
const ban_entry *ban_match(const std::string &ip, const std::string &name, const std::string &key = "", const std::string &login_key = "");
bool key_id_ok(const std::string &key_id);
// admin/shared_bans.cpp: ban lists on the web that this server follows (docs/04 "Shared ban lists")
void shared_bans_load();
void shared_bans_tick();
const ban_entry *shared_ban_match(const std::string &key);  // id 0; good until the next call
bool shared_bans_cmd(const char *line);                     // banlist ...; false = not ours
player_slot *find_player(uint16_t id);
void kick_player(player_slot &player, uint8_t kind, const std::string &reason);
bool admin_kick(uint16_t id, const std::string &reason_in, std::string *err);
const ban_entry *admin_ban(uint16_t id, std::string ip, std::string name, const std::string &reason_in, std::string *err,
                           std::string key = "", long long secs = BAN_DEFAULT);
bool admin_unban(uint32_t id);
int admin_update(const std::string &target, const std::string &build, std::string *err);

// ---- admin/modlog.cpp: who did what to whom (docs/04 "Admin") ----
struct mod_actor {  // while it lives, mod_log says `who` did it; else "server"
    explicit mod_actor(const std::string &who);
    ~mod_actor();
    mod_actor(const mod_actor &) = delete;
    std::string before;
};
// action: "kick", "ban"... name: the player's, "" = not about one. who: their key, or IP without one.
void mod_log(const char *action, const std::string &name, const std::string &who, const std::string &details);
void modlog_load();
bool modlog_cmd(const char *line);        // modlog [text]; false = not ours
std::string modlog_json();                // [{when, by, action, name, who, details}], newest first
std::string when_str(long long when);     // "2026-12-29 14:03", local time

// ---- admin/reports.cpp: /report (docs/04 "Reports") ----
void reports_load();
void report_from_player(player_slot &sender, const std::string &args);
bool reports_from_player(player_slot &sender, const std::string &args);  // /reports; false = their role may not
bool reports_cmd(const char *line, const std::string &by);               // reports | report ...; false = not ours
int reports_open();
std::string reports_json();

// ---- info.cpp: INFO, for the server list ----
bool info_set_description(const char *text);  // --description; false = too long or more than a line
bool info_set_mode(const char *name);         // --mode; false = unknown
const char *info_mode();                      // "none", "convoy", ...
void on_info_req(const sockaddr_in &from, const uint8_t *body, int body_len);

// ---- admin/password.cpp: the server password (docs/04 "Server password") ----
bool password_set(const std::string &text);  // --password; false = not 1..64 plain ASCII characters
bool password_on();
const uint8_t *password_salt();              // goes out with the challenge
bool password_join_ok(const sockaddr_in &from, uint8_t join_flags, uint8_t *code, std::string *reason);  // before the challenge
// After the key is proven. proof null = they sent none. secure: made with the salt and strength of SECURE_HELLO
bool password_proof_ok(const sockaddr_in &from, const uint8_t challenge[32], const uint8_t player_key[32], const uint8_t *proof, bool secure,
                       std::string *reason);
int password_key_print(const char *text, const char *salt_hex);  // --password-key, for tools/password_test.py
void password_tick();                        // forgets old wrong tries

// ---- admin/allowlist.cpp: only listed player keys get in (docs/04 "Allowlist") ----
extern bool g_allowlist_on;                             // --allowlist on
void allowlist_load();
void allowlist_tick();                                  // reads <layouts>\_allowlist.txt again when it changed
bool allowlist_ok(const std::string &key);              // true for everyone while the list is off
std::string allowlist_refusal(const std::string &key);  // what a player who isn't on it is told
bool allowlist_cmd(const char *line);                   // allow [<id or key> [name]] | disallow <id or key>; false = not ours

// ---- money.cpp: a balance per player key (docs/18 "Money") ----
constexpr double MONEY_MAX = 1e15;                          // whole numbers this size are exact in a double
bool money_amount_ok(double amount);                        // a whole number within +-MONEY_MAX
double money_get(const std::string &key);                   // 0 for a key it doesn't know
// null = done, else why not. name: for the host's list, "" = whoever is on with that key, or as it was.
const char *money_set(const std::string &key, double balance, std::string name = "");
void money_tick();                                          // saves what changed
void money_stop();
bool money_cmd(const char *line);                           // money ...; false = not ours

// ---- playtime.cpp: hours per player key, and guests (docs/04 "Playtime") ----
extern double g_guest_hours;                                // --guest-hours: who drove less is a guest, 0 = nobody is
double playtime_driven(const std::string &key);             // seconds on this server
double playtime_online(const std::string &key);
bool playtime_guest(const player_slot &player);
void playtime_ghosts(std::vector<uint16_t> *ids);           // adds the guests
void playtime_tick();
void playtime_stop();
bool playtime_cmd(const char *line);                        // playtime | trust | untrust; false = not ours
std::string plat_utf8_path(const std::string &path);        // plat.cpp: a path as SQLite wants it

// ---- admin/roles.cpp: player keys and roles (docs/04 "Player keys and roles") ----
void roles_load();
void roles_tick();  // reads <layouts>\_roles_synced.txt again when it changed
void send_roles(const sockaddr_in &to);
bool key_has_role(const std::string &key);
void role_changed(const player_slot &player);  // tells everybody
const char *role_of(const player_slot &player);  // "" = plain member
void send_challenge(player_slot &player);
bool key_proven(player_slot &player, const uint8_t *body, int body_len);  // a valid AUTH_PROOF: sets player.key_id
void key_accepted(player_slot &player);                                    // a joined player's key: note, log, role to everyone
void on_auth_proof(player_slot &player, const uint8_t *body, int body_len);
bool permission_ok(const std::string &permission);  // "jobs.post"
bool player_can(const player_slot &player, const std::string &permission);  // by their role, or allowed for everyone
void role_cmd(const char *line);
std::string roles_json();  // for the admin page: {roles: [{name, rgb, name_rgb, may, synced}], members: [{key, role, note, online, synced}], everyone_may}
// role name ("" = member) and colours (0xRRGGBB; name_rgb NAME_RGB_DEFAULT = default), as PLAYER_ROLE sends them
void role_info(const player_slot &player, std::string *name, uint32_t *role_rgb, uint32_t *name_rgb);

// ---- chat.cpp: text chat (docs/04 "Chat") ----
// Every player line goes through chat_from_player (rate limit, mute, sanitizing, then plugins_chat / plugins_command).
void on_chat_send(player_slot &sender, const uint8_t *body, int body_len);
void chat_from_player(player_slot &sender, std::string text);
void chat_system(const player_slot &to, const std::string &text);  // a CK_SYSTEM line to one player
void chat_server(const std::string &text);                          // a CK_SERVER line to everyone (host announcement)
void chat_tick();                                                   // 100 ms tick: second copies of recent lines
void chat_player_left(const player_slot &gone);
std::string chat_clean(const std::string &text);         // valid UTF-8 without control characters, trimmed, <= MAX_CHAT bytes
player_slot *chat_find_player(const std::string &query);  // an id, a name or the start of one; null = nobody, or more than one
void command_list_tick();  // command_list.cpp: which commands each player may use, for their chat (COMMANDS)
// chat_filter.cpp: <layouts>\_chat_filter.txt. false = don't send it (they are told); may put stars in *text.
void chat_filter_load();
void chat_filter_tick();
bool chat_filter(const player_slot &sender, std::string *text);
bool chat_cmd(const char *line);  // server_cmd.txt: say <text> | mute <id> [minutes] | unmute <id, key or ip> | mutes; false = not ours
struct mute_info {
    std::string name, who;  // who: the key id, or the IP when the player had no key
    uint64_t left_ms;       // 0 = until unmute
};
void mutes_load();
std::vector<mute_info> chat_mutes();
bool chat_muted(const player_slot &player);
bool chat_refused(const player_slot &sender);  // muted, and they are told
void chat_to_group(const player_slot &sender, uint16_t group_id, const std::vector<const player_slot *> &members, const std::string &text);

// ---- groups.cpp: players who drive together, with their own chat (docs/04 "Groups") ----
uint16_t groups_id(const player_slot &player);  // 0 = in no group
bool groups_from_player(player_slot &sender, const std::string &cmd, const std::string &args);  // /group ..., /g <text>
void groups_tick();
bool groups_cmd(const char *line);              // groups; false = not ours

// ---- admin/http.cpp: admin HTTP (docs/04 "Admin") ----
struct http_conn {
    SOCKET sock;
    std::string request, response;
    size_t bytes_sent;
    uint64_t opened_ms;
    bool response_ready;
    std::string waits_for;      // the API token whose /events request waits for something new, "" = it doesn't wait
    uint64_t after = 0, wait_until_ms = 0;
};
extern SOCKET g_http_listener;
extern uint64_t g_start_ms;  // for the admin page's uptime
extern std::vector<http_conn> g_http_conns;
void http_poll(fd_set &readable);
void token_load(const char *given);  // --admin-token, else <exe dir>\admin_token.txt (made when missing)
bool http_start(const char *spec);   // "ip:port", "port" or "off"
// admin/api.cpp: the /api/* routes behind the token. false = no such route (404); *code 405 = wrong method.
bool api_handle(bool get, bool post, const std::string &path, std::map<std::string, std::string> &params, int *code,
                std::string *json);
// admin/webapi.cpp: /api/v1/*, for outside tools with their own tokens (docs/04 "Web API")
struct webapi_answer {
    int code;  // 0 = later, webapi_waited says when
    std::string json;
};
webapi_answer webapi_handle(http_conn &conn, bool get, bool post, const std::string &path, const std::string &given, std::map<std::string, std::string> &params);
bool webapi_waited(const http_conn &conn, std::string *json);  // true = answer it with this now
void webapi_load();
void webapi_tick();
bool webapi_cmd(const char *line);  // api ...; false = not ours
void webapi_joined(const player_slot &player);
void webapi_left(const player_slot &player, uint8_t reason);
void webapi_chat(uint8_t kind, uint16_t from, const std::string &name, const std::string &text);
// admin/page.cpp: the admin page (GET /)
std::string admin_page();
// admin/activity.cpp: what the admin page shows as history (log tail, chat, joins and leaves) and the net counters
void activity_log(const char *line);  // from log_line, with its timestamp
constexpr uint8_t CHAT_GROUP = 100;   // next to otp::chat_kind, a line to a group: `to` = its number
void activity_chat(uint8_t kind, uint16_t from, uint16_t to, const std::string &name, const std::string &text);
void activity_join(const player_slot &player);
void activity_leave(const player_slot &player, uint8_t reason);
uint64_t activity_log_seq();  // the newest log line's number
std::string activity_log_json(uint64_t after);  // [{seq, t, text}] newer than `after`
std::string activity_chat_json(uint64_t after);
std::string activity_sessions_json();
// what `from` wrote that `reader` could see too, the newest `count`, oldest first: unix ms, text
std::vector<std::pair<long long, std::string>> activity_chat_lines(uint16_t from, const std::string &name, uint16_t reader, size_t count);
// someone who left in the last `secs`, by name or the start of it; false = nobody, or two different players. who: key or IP
bool activity_find_left(const std::string &query, long long secs, uint16_t *id, std::string *name, std::string *who);
void activity_counts(uint32_t *joins, uint32_t *peak);  // since start

// ---- plugins/plugins.cpp: server Luau plugins (Plugins-Plan.md, docs/18) ----
void plugins_start(const std::string &dir);  // "" = off (--plugins off)
void plugins_stop();
void plugins_tick();  // from the 100 ms server tick: timers, onTick
void plugins_zone_labels(zone_labels *labels);  // the same for their labels
void plugins_zone_ghosts(std::vector<uint16_t> *ids);  // adds who is in a plugin's ghost zone (api_zones.cpp)
bool plugins_join_request(const std::string &name, const sockaddr_in &from, std::string *reason);  // false = refuse
void plugins_shutdown();  // onShutdown, before the players are removed
void plugins_player_joined(const player_slot &player);
void plugins_player_left(const player_slot &player, uint8_t reason);
void plugins_cmd(const char *line);  // server_cmd.txt: plugin list|reload|unload
struct plugin_info {  // for the admin page
    std::string id, name, version, author, status, last_error;
    bool running = false, client_only = false;
    size_t mem_used = 0, mem_peak = 0;
    int handlers = 0, commands = 0;
    size_t timers = 0;
    uint64_t calls = 0;
    double cpu_ms = 0;
};
std::vector<plugin_info> plugins_info();
// plugins/bundle.cpp: client plugins. The manifest goes out on join and every 5 s (once any client plugin ever existed).
bool client_plugins_on();  // some plugin has a client part
void send_client_plugins(const sockaddr_in &to);
void on_plugin_get(player_slot &sender, const uint8_t *body, int body_len);
// plugins/api_net.cpp: PLUGIN_MSG / PLUGIN_ACK from a client plugin (ot.net, docs/18 "Plugin messages")
void on_plugin_msg(player_slot &sender, const uint8_t *body, int body_len);
void on_plugin_ack(player_slot &sender, const uint8_t *body, int body_len);
void on_menu_hello(player_slot &sender, const uint8_t *body, int body_len);  // plugins/api_menu.cpp
void on_menu_msg(player_slot &sender, const uint8_t *body, int body_len);
void on_menu_ack(player_slot &sender, const uint8_t *body, int body_len);
void bundles_player_left(uint16_t id);
bool plugins_write_typings(const std::string &dir);  // --api-stub <dir>: opentruck.luau + opentruck.d.luau (typings.cpp)
// A player places (id 0) or moves a prop: onPropPlace may refuse it (false, *reason for the player, can be empty) or change *spec.
bool plugins_prop_place(const player_slot &player, uint32_t id, prop_spec *spec, std::string *reason);
// Chat seam (chat.cpp calls these; onChat/onCommand events come later). false = drop the line; may rewrite *text.
bool plugins_chat(const player_slot &player, std::string *text);
// A native weather roll: plugins may change *rain / *minutes (onWeatherRoll). true = a plugin changed it.
bool plugins_weather_roll(bool *rain, float *minutes);
struct job_result {
    bool checked = false;  // seen far from the destination, then at it
    uint32_t paid = 0;     // by the server
};
void plugins_job(const player_slot &player, const player_job &job, const job_result &result);  // onJobStart / Deliver / Cancel
void plugins_fined(const player_slot &player, double amount, double paid, const std::string &reason, const std::string &by);  // onFine
void plugins_pause(const player_slot &player, bool paused);  // SF_PAUSED changed in their STATE: onPause / onResume
// "/cmd args": true = a plugin handled it (else built-ins, else "Unknown command").
bool plugins_command(const player_slot &player, const std::string &cmd, const std::string &args);
std::map<std::string, std::string> plugins_commands();  // name -> help
std::string plugins_command_help();  // "/x <help>, /y" for /help; "" = no plugin commands

// ---- secure_login.cpp: the secure login (shared/secure.h) ----
struct secure_player {  // who is logging in
    uint32_t nonce;
    std::string name;
    uint8_t both[64];               // the transcript, its start is the challenge for the password
    otp::secure_identity identity;  // checked
};
extern bool g_secure_only;                 // --auth secure
bool secure_start();                       // this server's key, <layouts>/_server.key. false = can't go on
bool secure_on();
std::string secure_server_id();            // for people to compare, 32 hex digits
bool secure_used_by(const std::string &key);  // the old login is closed for this player key
struct plain_answers {                     // while it lives, this address gets its answers without a seal: it is logging in again
    explicit plain_answers(const sockaddr_in &to);
    ~plain_answers();
    plain_answers(const plain_answers &) = delete;
    sockaddr_in addr;
};
// A packet from an address with a session: its length without the seal, 0 = drop it, -1 = no session. A SPLIT comes out whole.
int secure_open(const sockaddr_in &from, uint8_t *packet, int len);
void secure_forget(const sockaddr_in &addr);
void on_secure_join(const sockaddr_in &from, const uint8_t *body, int body_len, int secure_at, const secure_player &player);
void on_secure_auth(const sockaddr_in &from, const uint8_t *body, int body_len);
// domain.cpp: does the host's SRV record lead here?
void domain_start(int port, const std::string &map_address);  // looks once if that is a domain without a port
void domain_tick();
bool domain_cmd(const char *line);         // domain <name>; false = not ours
void secure_tick();
bool secure_cmd(const char *line);         // secure ...; false = not ours

// ---- players.cpp: sessions (docs/04) ----
// ---- recovery.cpp: which player key opens which account (shared/recovery.h) ----
extern int g_recovery_wait_days;           // --recovery-wait: a recovery key works by itself once we have known it this long
bool recovery_load();                      // <layouts>/_recovery.txt. false = can't go on
std::string recovery_account(const std::string &login_key);  // the account of this key, itself when nothing moved. "" = replaced by another key
bool recovery_login(player_slot &player, std::string *why);  // login_key -> key_id. false = that key was replaced
void on_recovery_set(player_slot &player, const uint8_t *body, int body_len);  // may remove the player
bool recovery_cmd(const char *line);       // recovery ...; false = not ours
// ---- devices.cpp: PCs on which a role counts (shared/device.h) ----
extern bool g_staff_devices;               // --staff-devices on
void devices_load();                       // <layouts>/_devices.txt
bool device_holds_role(const player_slot &player);  // true = act as if they had no role
void device_tick(player_slot &player);     // tells them and the host when something changed
void on_device(player_slot &player, const uint8_t *body, int body_len);
bool device_cmd(const char *line);         // device ...; false = not ours
// The secure login checks out: lets them in (their session goes on when it's known), or gives the REFUSE body.
std::vector<uint8_t> secure_proven(const sockaddr_in &from, const secure_player &player, const std::string &key);
void welcome_again(const player_slot &player);
void send_player_add(const sockaddr_in &to, const player_slot &player);
player_slot *find_player_by_addr(const sockaddr_in &addr);
void on_join(const sockaddr_in &from, const uint8_t *body, int body_len);
// Under --auth required a JOIN only waits: nobody sees the player and nothing is relayed until AUTH_PROOF checks out.
extern bool g_auth_required;  // --auth required|optional
extern bool g_slow_parked;    // --slow-parked on|off (parked.cpp)
extern int g_max_per_ip;      // --max-per-ip: players per IP address, 0 = no limit. Who is still logging in has a limit of its own
extern int g_near_m;          // --near: trucks further apart hear from each other every 2 s. 0 = always the full rate
bool on_waiting_packet(const sockaddr_in &from, uint8_t *packet, int len);  // false: not from a waiting player
void waiting_tick();  // 100 ms: challenge again, time out
