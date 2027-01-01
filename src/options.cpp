// Options: the command line, and server_config.toml next to the exe (or --config <file>). A line in the file is an option
// without its dashes: max-per-ip = 4 (max_per_ip works too). true and false mean on and off, "" leaves the default. The
// command line wins. A server without that file makes one. Both go through the same table, so an option works in both as soon as it's in there.
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <functional>
#include <map>

#include "config_template.h"
#include "options.h"
#include "plugins/toml.h"
#include "server.h"

static const char *const CONFIG_NAME = "server_config.toml";

std::string exe_dir() {
    char exe[MAX_PATH];
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    std::string dir = exe;
    return dir.substr(0, dir.find_last_of("\\/") + 1);
}

static bool number(const std::string &text, double low, double high, double *out) {
    char *end = nullptr;
    *out = strtod(text.c_str(), &end);
    return !text.empty() && !*end && *out >= low && *out <= high;
}
static bool whole(const std::string &text, int low, int high, int *out) {
    double value;
    if (!number(text, low, high, &value) || value != floor(value)) return false;
    *out = (int)value;
    return true;
}
static bool on_off(const std::string &text, bool *out) {
    if (text != "on" && text != "off") return false;
    *out = text == "on";
    return true;
}

struct option {
    const char *name, *takes;  // takes: what a good value is, for the error
    std::function<bool(const std::string &)> set;
};
static option rule_entry(const char *name) {
    return {name, rule_takes(name), [=](const std::string &v) { return rule_option(name, v); }};
}
static std::vector<option> option_table(server_options *o) {
    return {
        {"bind", "an address like 0.0.0.0", [=](const std::string &v) { in_addr ip; return o->bind = v, inet_pton(AF_INET, v.c_str(), &ip) == 1; }},
        {"port", "1..65535", [=](const std::string &v) { return whole(v, 1, 65535, &o->port); }},
        {"max", "1..255", [=](const std::string &v) { return whole(v, 1, 255, &o->max_players); }},
        {"max-per-ip", "a number, 0 = no limit", [](const std::string &v) { return whole(v, 0, 255, &g_max_per_ip); }},
        {"recovery-wait", "0..365", [](const std::string &v) { return whole(v, 0, 365, &g_recovery_wait_days); }},
        {"staff-devices", "on|off", [](const std::string &v) { return on_off(v, &g_staff_devices); }},
        {"timeout", "1000..600000", [=](const std::string &v) { int ms; return whole(v, 1000, 600000, &ms) && (o->timeout_ms = (uint32_t)ms, true); }},
        {"name", "one line", [](const std::string &v) { static std::string name; name = v; g_server_name = name.c_str(); return v.find_first_of("\r\n") == std::string::npos; }},
        {"description", "one line, up to 120 bytes", [](const std::string &v) { return info_set_description(v.c_str()); }},
        {"mode", "none|freeroam|convoy|company|roleplay", [](const std::string &v) { return info_set_mode(v.c_str()); }},
        {"game", "ats|ets2", [](const std::string &v) { const games::game_t *game = games::find(v.c_str()); return game && (g_game = game->id, true); }},
        {"auth", "required|optional|secure", [](const std::string &v) { return g_secure_only = v == "secure", g_auth_required = v != "optional", g_secure_only || v == "required" || v == "optional"; }},
        {"allowlist", "on|off", [](const std::string &v) { return on_off(v, &g_allowlist_on); }},
        {"guest-hours", "0..1000, 0 = off", [](const std::string &v) { return number(v, 0, 1000, &g_guest_hours); }},
        {"zones-on-map", "on|off", [](const std::string &v) { return on_off(v, &g_zones_on_map); }},
        {"public-map", "on, minimal, off or an address", [](const std::string &v) { return mapfeed_set(v.c_str()); }},
        {"map-address", "off, or an address like play.example.com or play.example.com:42870", [](const std::string &v) { return mapfeed_set_address(v); }},
        {"password", "1 to 64 characters: English letters, digits, spaces and signs", [](const std::string &v) { return password_set(v); }},
        {"prop-roles", "roles with commas between, or all", [](const std::string &v) { return g_prop_roles = v, true; }},
        {"hz", "1..60", [](const std::string &v) { int hz; return whole(v, 1, otp::MAX_STATE_HZ, &hz) && (g_state_hz = (uint16_t)hz, true); }},
        {"slow-parked", "on|off", [](const std::string &v) { return on_off(v, &g_slow_parked); }},
        {"near", "0..1000000", [](const std::string &v) { return whole(v, 0, 1000000, &g_near_m); }},
        {"remote", "rv|clone|client", [](const std::string &v) {
             g_remote_mode = v == "rv" ? otp::RMODE_RV : v == "clone" ? otp::RMODE_CLONE : otp::RMODE_CLIENT;
             return v == "rv" || v == "clone" || v == "client";
         }},
        {"time", "HH:MM", [=](const std::string &v) {
             int hours = 0, minutes = 0;
             if (sscanf(v.c_str(), "%d:%d", &hours, &minutes) < 1 || hours < 0 || hours > 23 || minutes < 0 || minutes > 59) return false;
             return o->start_secs = hours * 3600.0 + minutes * 60.0, true;
         }},
        {"rate", "above 0, up to 100", [=](const std::string &v) { double rate; return number(v, 0, MAX_TIME_RATE, &rate) && (o->rate = (float)rate) > 0; }},
        {"weather", "clear|rain", [=](const std::string &v) { return o->weather = v == "rain", v == "rain" || v == "clear"; }},
        {"rain-chance", "0..1", [](const std::string &v) { double chance; return number(v, 0, 1, &chance) && (g_rain_chance = (float)chance, true); }},
        {"traffic", "off|local|shared|auto", [](const std::string &v) {
             g_traffic_auto = v == "auto";      // no owner relay
             g_traffic_shared = v == "shared";  // every player sends its own cars (docs/09 phase 3)
             g_traffic_mode = v == "local" || v == "shared" ? otp::TM_LOCAL : otp::TM_OFF;
             return v == "off" || v == "local" || v == "shared" || v == "auto";
         }},
        rule_entry("fatigue"),
        rule_entry("fines"),
        rule_entry("fuel"),
        rule_entry("speed-limit"),
        rule_entry("traffic-density"),
        rule_entry("game-jobs"),
        {"handover", "on|off", [](const std::string &v) { return on_off(v, &g_traffic_handover); }},
        {"handover-pause", "on|off", [](const std::string &v) { return on_off(v, &g_traffic_handover_pause); }},
        {"http", "ip:port or off", [=](const std::string &v) { return o->http = v, true; }},
        {"admin-token", "a text", [=](const std::string &v) { return o->admin_token = v, true; }},
        {"plugins", "a folder or off", [=](const std::string &v) { return o->plugins = v, true; }},
        {"layouts", "a folder", [](const std::string &v) { return g_layout_dir = v, true; }},
        {"companies", "a file", [=](const std::string &v) { return o->companies = v, true; }},
        {"cmd", "a file", [=](const std::string &v) { return o->cmd = v, true; }},
        {"verbose", "on|off", [](const std::string &v) { return on_off(v, &g_verbose); }},
    };
}
static void usage() {
    printf("usage: opentruck_server [--bind 127.0.0.1] [--port %u] [--max 32] [--timeout %u] [--name \"text\"]\n"
           "                        [--time HH:MM] [--rate 20] [--weather clear|rain] [--rain-chance 0.3] [--traffic off|local|shared|auto] [--handover on|off] [--handover-pause on|off] [--remote rv|clone|client]\n"
           "                        [--description \"text\"] [--mode none|freeroam|convoy|company|roleplay] [--layouts dir] [--verbose] [--config file|off]\n"
           "  --config: a file with these options, one per line like max = 16 (default: server_config.toml next to the exe, made\n"
           "            on the first start). What's on the command line wins\n"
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
           "                        [--auth required|optional|secure] [--allowlist on|off] [--password text] [--max-per-ip 8] [--recovery-wait 14] [--staff-devices on|off] [--guest-hours 0] [--prop-roles owner,admin]\n"
           "  --auth: required (default): players without a player key are refused; optional lets them in;\n"
           "          secure = only the new login, which players from before it can't do\n"
           "  --allowlist: on = only the player keys in _allowlist.txt get in (add them with `allow <key> [name]`)\n"
           "  --password: players have to type this to join (needs a client that knows passwords and --auth required)\n"
           "  --max-per-ip: how many players may join from one address (0 = no limit)\n"
           "  --recovery-wait: a recovery key gets an account back by itself once it's known here for this many days, before that you\n"
           "          have to allow it (the recovery command)\n"
           "  --staff-devices: on = a role only counts on a PC that you allowed (the device command), so a stolen player key\n"
           "          isn't enough. Players with an older client have no role then (default off)\n"
           "  --prop-roles: roles that may change props and layouts, with commas between; all = every player\n"
           "                        [--fatigue on|off] [--fines on|off] [--fuel on|off] [--speed-limit 90|65mph|off] [--traffic-density 0..10] [--game-jobs on|off]\n"
           "  --fatigue ... --game-jobs: game settings that are the same for everyone. Without one (or with player) each\n"
           "            player keeps their own. --speed-limit is in km/h. --game-jobs off: only jobs from the server\n"
           "  --handover: under --traffic shared, a car moves to the player next to it when its owner drives\n"
           "              away (default on, docs/09 \"Handover\")\n"
           "  --handover-pause: and when its owner pauses the game (default off; live: `handover-pause on` in server_cmd.txt)\n"
           "  --remote: how clients show other players: rv (default; the game's own convoy vehicles, with trailers),\n"
           "            clone (a full copy of a player vehicle) or client (each player's config.ini remote_mode)\n"
           "  --hz: how often each client sends its position (1..60, default 20; live: `hz <n>` in server_cmd.txt)\n"
           "  --slow-parked: on (default) = trucks that stand still are passed on every 2 s, which saves upload\n"
           "  --near: the same for trucks further apart than this many metres (default 3000, 0 = all at the full rate)\n"
           "  --http: admin web page + API (kick/ban); token from --admin-token or admin_token.txt next to the exe\n"
           "  --plugins: Luau plugin folder (default: plugins next to the exe) or off (Plugins-Plan.md, docs/18)\n"
           "  --companies: job point table for ot.jobs.nearest (default: companies.txt next to the exe, docs/11;\n"
           "               companies_ets2.txt with --game ets2)\n"
           "  --guest-hours: who has driven less than this here is a ghost for the others and can't place props (default 0 = off,\n"
           "                 `trust <id>` lets someone skip it, and so does a role)\n"
           "  --zones-on-map: on = zones you make from now on are shown on that map too (default off, `zone map` changes one)\n"
           "  --public-map: on (default) shows this server and its players on opentruck.xyz/map, minimal only how many are on,\n"
           "                off nothing\n"
           "  --map-address: the address to show there, like play.example.com:42870, or a domain with an SRV record (default off, nobody sees one)\n"
           "  --game: ats (default) or ets2; clients of the other game are refused\n"
           "  --cmd: the file that takes admin commands (default: server_cmd.txt next to the exe)\n"
           "  --api-stub <dir>: write the plugin IDE typings (opentruck.luau, opentruck.d.luau) there and exit\n",
           otp::DEFAULT_PORT, otp::TIMEOUT_MS);
}

// The file as option name -> value. false = it said why.
static bool config_read(const std::string &path, bool must_exist, bool *found, std::map<std::string, std::string> *out) {
    FILE *in = fopen(path.c_str(), "rb");
    if (!in) {
        if (!must_exist && errno == ENOENT) return true;
        printf("cannot read %s: %s\n", path.c_str(), strerror(errno));
        return false;
    }
    *found = true;
    std::string text, err;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof buf, in)) > 0;) text.append(buf, n);
    fclose(in);
    std::map<std::string, toml_value> values;
    if (!toml_parse(text, &values, &err)) {
        printf("%s: %s\n", path.c_str(), err.c_str());
        return false;
    }
    for (auto &[key, value] : values) {
        std::string name = key, set = value.text;
        std::replace(name.begin(), name.end(), '_', '-');
        if (value.kind == toml_value::BOOL) set = value.flag ? "on" : "off";
        if (value.kind == toml_value::NUMBER) {
            char digits[32];
            snprintf(digits, sizeof digits, "%.10g", value.number);
            set = digits;
        }
        if (value.kind == toml_value::LIST) {
            if (name != "prop-roles") {
                printf("%s: %s takes one value, not a list\n", path.c_str(), key.c_str());
                return false;
            }
            for (auto &item : value.list) set += (set.empty() ? "" : ",") + item;
        }
        if (!out->emplace(name, set).second) {
            printf("%s: %s is in there twice\n", path.c_str(), name.c_str());
            return false;
        }
    }
    return true;
}

// The first start: a file with every option in it, commented out. Started with options, it must not change what a server
// without a file does, so it gets their bind and name, or the defaults. Without any (a double-click) it's a server for everyone.
static bool config_make(const std::string &path, const std::map<std::string, std::string> &given) {
    auto value = [&](const char *name, const char *alone, const char *standard) {
        std::string quoted = "\"";
        for (char c : given.count(name) ? given.at(name) : std::string(given.empty() ? alone : standard)) {
            if (c == '"' || c == '\\') quoted += '\\';
            quoted += c;
        }
        return quoted + "\"";
    };
    std::string text = CONFIG_TEMPLATE;
    text.replace(text.find("@BIND@"), 6, value("bind", "0.0.0.0", "127.0.0.1"));
    text.replace(text.find("@NAME@"), 6, value("name", "My server", g_server_name));
    std::string tmp = path + "." + std::to_string(plat_random_u32()) + ".tmp";  // so nobody reads half a file
    FILE *out = fopen(tmp.c_str(), "w");
    if (!out) return false;
    bool ok = fwrite(text.data(), 1, text.size(), out) == text.size();
    if (fclose(out)) ok = false;
    if (ok && MoveFileA(tmp.c_str(), path.c_str())) return true;
    DeleteFileA(tmp.c_str());
    return false;
}

int options_parse(int argc, char **argv, server_options *out) {
    out->port = otp::DEFAULT_PORT;
    out->timeout_ms = otp::TIMEOUT_MS;
    std::map<std::string, std::string> given;  // the command line, the last one counts
    std::string config;
    std::vector<option> table = option_table(out);
    auto known = [&](const std::string &name) -> const option * {
        for (auto &entry : table)
            if (name == entry.name) return &entry;
        return nullptr;
    };
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        bool more = i + 1 < argc;
        if (arg == "--api-stub" && more) return plugins_write_typings(argv[i + 1]) ? 0 : 1;                // build step
        if (arg == "--password-key" && i + 2 < argc) return password_key_print(argv[i + 1], argv[i + 2]);  // for the tests
        if (arg == "--verbose") given["verbose"] = "on";
        else if (arg == "--config" && more) config = argv[++i];
        else if (more && !arg.compare(0, 2, "--") && known(arg.substr(2))) given[arg.substr(2)] = argv[++i];
        else {
            if (arg != "--help") printf("%s: %s\n", arg.c_str(), known(arg.size() > 2 ? arg.substr(2) : "") || arg == "--config" ? "needs a value" : "no such option");
            usage();
            return 2;
        }
    }

    std::string path = config.empty() ? exe_dir() + CONFIG_NAME : config, beaten;
    std::map<std::string, std::string> file;
    bool found = false, made = false;
    if (config != "off" && !config_read(path, !config.empty(), &found, &file)) return 2;
    if (config.empty() && !found) {
        made = config_make(path, given);
        if (!config_read(path, false, &found, &file)) return 2;
        if (!found) out->note = "config: cannot make " + path + ", so there is no settings file";
    }
    for (auto &[name, value] : file) {
        const option *entry = known(name);
        if (!entry) {
            printf("%s: there is no option '%s'\n", path.c_str(), name.c_str());
            return 2;
        }
        if (given.count(name)) beaten += (beaten.empty() ? "" : ", ") + name;
        else if (!value.empty() && !entry->set(value)) {
            printf("%s: bad %s (%s)\n", path.c_str(), name.c_str(), entry->takes);
            return 2;
        }
    }
    for (auto &[name, value] : given)
        if (!known(name)->set(value)) {
            printf("bad --%s (%s)\n", name.c_str(), known(name)->takes);
            return 2;
        }
    if ((g_allowlist_on || password_on()) && !g_auth_required) {
        printf("%s needs --auth required or secure\n", g_allowlist_on ? "--allowlist on" : "--password");
        return 2;
    }
    if (made) out->note = "config: made " + path + ", your settings go in there";
    else if (found) out->note = "config: " + std::to_string(file.size()) + " options from " + path + (beaten.empty() ? "" : ", but the command line decides " + beaten);
    return -1;
}
