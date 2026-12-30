// Zones the host makes without a plugin (docs/04 "Host zones"): <layouts>\_zones.txt, one circle per line:
//   <name> <x> <z> <radius> [ghost] [map] [| text when someone drives in [| text when they drive out]]
// In a `ghost` zone players drive through each other (ghost.cpp), a `map` zone is on the public map (mapfeed.cpp), the texts go to
// that player's chat. Changed by hand (it's read
// again), with the `zone` command, or in the game with /zone by roles that may server.zones. Plugins have their own zones
// (plugins/api_zones.cpp). Single thread.
#include <math.h>

#include "list_file.h"

static const char *const STAFF = "server.zones";
constexpr size_t MAX_ZONES = 200, MAX_NAME = 24;
constexpr double MIN_RADIUS = 10, MAX_RADIUS = 100000, MAX_COORD = 1e7;
constexpr double EXIT_MARGIN = 2;           // metres past the edge before someone is out, so parking on it doesn't flicker
constexpr uint64_t SAY_AGAIN_MS = 30000;    // the same text to the same player: driving in circles on the edge isn't spam

struct visit {
    bool in = false;
    uint64_t entered_said = 0, left_said = 0;
};
struct zone {
    host_zone_info info;
    int line_no = 0;
    std::map<uint32_t, visit> visits;  // by session nonce
};
bool g_zones_on_map = false;  // --zones-on-map: what a new zone starts with
static list_file g_file = {"_zones.txt"};
static std::vector<zone> g_zones;

static bool number(const std::string &text, double *out) {
    char *end = nullptr;
    *out = strtod(text.c_str(), &end);
    return !text.empty() && !*end && isfinite(*out);
}
static std::vector<std::string> split(const std::string &text) {  // by spaces
    std::vector<std::string> out;
    for (size_t at = 0; (at = text.find_first_not_of(" \t", at)) != std::string::npos;) {
        size_t end = std::min(text.find_first_of(" \t", at), text.size());
        out.push_back(text.substr(at, end - at));
        at = end;
    }
    return out;
}
static std::string lower(std::string text) {
    for (char &c : text) c = (char)tolower((unsigned char)c);
    return text;
}
static bool name_ok(const std::string &name) {
    for (char c : name)
        if (!isalnum((unsigned char)c) && c != '_' && c != '-') return false;
    return !name.empty() && name.size() <= MAX_NAME;
}
static const char *check(const host_zone_info &z) {  // nullptr = fine
    if (!name_ok(z.name)) return "the name can have up to 24 letters, digits, _ and -";
    if (fabs(z.x) > MAX_COORD || fabs(z.z) > MAX_COORD) return "that position isn't on the map";
    if (!(z.r >= MIN_RADIUS && z.r <= MAX_RADIUS)) return "the radius has to be 10 to 100000 metres";
    return nullptr;
}
static const char *parse(const std::string &line, host_zone_info *z) {
    size_t bar = line.find('|'), bar2 = bar == std::string::npos ? bar : line.find('|', bar + 1);
    std::vector<std::string> words = split(line.substr(0, bar));
    if (words.size() < 4 || !number(words[1], &z->x) || !number(words[2], &z->z) || !number(words[3], &z->r)) return "it needs a name, x, z and a radius";
    z->name = lower(words[0]);
    for (size_t i = 4; i < words.size(); i++) {
        std::string word = lower(words[i]);
        if (word != "ghost" && word != "map") return "only `ghost` and `map` can follow the radius, texts go after a |";
        (word == "ghost" ? z->ghost : z->map) = true;
    }
    if (bar != std::string::npos) z->enter = chat_clean(line.substr(bar + 1, bar2 == std::string::npos ? bar2 : bar2 - bar - 1));
    if (bar2 != std::string::npos) z->leave = chat_clean(line.substr(bar2 + 1));
    return check(*z);
}
static std::string to_line(const host_zone_info &z) {
    char head[160];
    snprintf(head, sizeof head, "%s %.1f %.1f %.10g%s%s", z.name.c_str(), z.x, z.z, z.r, z.ghost ? " ghost" : "", z.map ? " map" : "");
    return head + (z.enter.empty() && z.leave.empty() ? "" : " | " + z.enter) + (z.leave.empty() ? "" : " | " + z.leave);
}
static zone *find(const std::string &name) {
    for (auto &z : g_zones)
        if (z.info.name == name) return &z;
    return nullptr;
}

static void use(bool tell = true) {  // tell = name the lines that don't work
    std::vector<zone> old;
    old.swap(g_zones);
    for (auto &[line_no, line] : g_file.lines()) {
        zone made;
        made.line_no = line_no;
        const char *why = parse(line, &made.info);
        if (!why && find(made.info.name)) why = "there is one with this name already";
        if (!why && g_zones.size() >= MAX_ZONES) why = "200 zones is the most";
        if (why) {
            if (tell) log_line("zones: line %d ignored, %s", line_no, why);
            continue;
        }
        for (auto &was : old)
            if (was.info.name == made.info.name) made.visits = was.visits;  // who is in it isn't greeted again
        g_zones.push_back(std::move(made));
    }
}
void host_zones_load() {
    if (!g_file.load()) return;
    use();
    log_line("zones: %zu from %s", g_zones.size(), g_file.path().c_str());
}

// Replaces one line of the file (0 = a new one at the end), "" takes it out. The rest stays as the host wrote it.
static bool save_line(int line_no, const std::string &line, std::string *err) {
    std::string text = g_file.text, nl = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    if (text.empty()) text = "# <name> <x> <z> <radius> [ghost] [map] [| text when someone drives in [| text when they drive out]]\n";
    size_t at = 0, end = text.size();
    if (line_no) {
        for (int i = 1; i < line_no; i++) at = text.find('\n', at) + 1;
        end = text.find('\n', at);
        end = end == std::string::npos ? text.size() : end + 1;
    } else {
        if (text.back() != '\n') text += nl;
        at = end = text.size();
    }
    text.replace(at, end - at, line.empty() ? "" : line + nl);
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    std::string tmp = g_file.path() + ".tmp";
    FILE *out = fopen(tmp.c_str(), "wb");
    bool ok = out && fwrite(text.data(), 1, text.size(), out) == text.size();
    if (out) ok = !fclose(out) && ok;
    if (!ok || !MoveFileExA(tmp.c_str(), g_file.path().c_str(), MOVEFILE_REPLACE_EXISTING)) {
        *err = "the server can't write " + g_file.path();
        log_line("zones: cannot write %s", g_file.path().c_str());
        if (out) DeleteFileA(tmp.c_str());
        return false;
    }
    g_file.text = text;
    g_file.found = true;
    g_file.waiting = false;
    use(false);
    return true;
}

static std::string describe(const host_zone_info &z) {
    char text[160];
    snprintf(text, sizeof text, "%s: %.0f m around %.0f, %.0f%s%s", z.name.c_str(), z.r, z.x, z.z, z.ghost ? ", ghost" : "", z.map ? ", on the public map" : "");
    return text;
}
// What follows `zone`. `me` = who wrote it in the game, null on the console. Returns the answer.
static std::string edit(const std::string &args, const player_slot *me) {
    std::string usage = me ? "Usage: /zone add <name> <radius> (where you are), /zone remove <name>, /zone ghost|map <name> on|off, /zone enter|leave <name> <text>"
                           : "usage: zones | zone add <name> <radius> <player id> | zone add <name> <radius> <x> <z> | zone remove <name> | "
                             "zone ghost|map <name> on|off | zone enter|leave <name> [text]";
    std::vector<std::string> words = split(args);
    if (words.size() < 2) return usage;
    std::string verb = lower(words[0]), name = lower(words[1]), err;
    std::string now_text;  // the host may have it open and just saved: never write over that
    if (g_file.read(&now_text) && now_text != g_file.text) {
        g_file.text = now_text;
        g_file.found = true;
        g_file.waiting = false;
        use();
    }
    zone *z = find(name);
    if (verb == "add") {
        host_zone_info made;
        made.name = name;
        made.map = g_zones_on_map;
        double id = 0;
        const player_slot *at = me;
        if (words.size() < 3 || !number(words[2], &made.r)) return usage;
        if (words.size() == 5) {
            if (!number(words[3], &made.x) || !number(words[4], &made.z)) return usage;
            at = nullptr;
        } else {
            if (words.size() == 4) {
                if (!number(words[3], &id) || !(id >= 1 && id <= 0xffff)) return usage;
                at = find_player((uint16_t)id);
                if (!at) return "no player with this id";
            } else if (words.size() != 3 || !me) return usage;
            if (!at->have_state) return "the server doesn't know where that truck is yet";
            made.x = at->pos[0], made.z = at->pos[2];
        }
        if (z) return "there is a zone " + name + " already";
        if (const char *why = check(made)) return why;
        if (g_zones.size() >= MAX_ZONES) return "200 zones is the most";
        return save_line(0, to_line(made), &err) ? "added " + describe(made) : err;
    }
    if (verb != "remove" && verb != "ghost" && verb != "map" && verb != "enter" && verb != "leave") return usage;
    if (!z) return "no zone " + name;
    if (verb == "remove") {
        if (words.size() != 2) return usage;
        return save_line(z->line_no, "", &err) ? "removed " + name : err;
    }
    host_zone_info changed = z->info;
    if (verb == "ghost" || verb == "map") {
        std::string on = words.size() == 3 ? lower(words[2]) : "";
        if (on != "on" && on != "off") return usage;
        (verb == "ghost" ? changed.ghost : changed.map) = on == "on";
    } else {
        size_t at = args.find(words[1], args.find(words[0]) + words[0].size()) + words[1].size();
        std::string text = chat_clean(args.substr(at));
        if (text.find_first_of("|#") != std::string::npos) return "the text can't have | or # in it";
        (verb == "enter" ? changed.enter : changed.leave) = text;
    }
    if (!save_line(z->line_no, to_line(changed), &err)) return err;
    if (verb == "ghost" || verb == "map") return "changed " + describe(changed);
    const std::string &text = verb == "enter" ? changed.enter : changed.leave;
    return name + (verb == "enter" ? ", driving in: " : ", driving out: ") + (text.empty() ? "nothing" : text);
}

// zones | zone ...
bool zones_cmd(const char *line) {
    if (!strcmp(line, "zones")) {
        log_line("zones: %zu", g_zones.size());
        for (auto &z : host_zones())
            log_line("  %s, %d in it%s%s%s%s", describe(z).c_str(), z.players, z.enter.empty() ? "" : ", in: ", z.enter.c_str(), z.leave.empty() ? "" : ", out: ", z.leave.c_str());
        return true;
    }
    if (strncmp(line, "zone", 4) || (line[4] && line[4] != ' ')) return false;
    log_line("zones: %s", edit(line + 4, nullptr).c_str());
    return true;
}
// /zones and /zone, for roles that may server.zones. false = they may not
bool zones_from_player(player_slot &sender, const std::string &cmd, const std::string &args) {
    if (!player_can(sender, STAFF)) return false;
    if (cmd == "zones") {
        constexpr size_t SHOW = 10;
        chat_system(sender, g_zones.empty() ? "No zones. Make one where you are with /zone add <name> <radius>" : std::to_string(g_zones.size()) + " zones");
        for (size_t i = 0; i < g_zones.size() && i < SHOW; i++) chat_system(sender, describe(g_zones[i].info));
        return true;
    }
    std::string answer = edit(args, &sender);
    log_line("zones: [%u] %s: /zone %s (%s)", sender.id, sender.name.c_str(), args.c_str(), answer.c_str());
    answer[0] = (char)toupper((unsigned char)answer[0]);
    chat_system(sender, answer);
    return true;
}

std::vector<host_zone_info> host_zones() {
    std::vector<host_zone_info> out;
    for (auto &z : g_zones) {
        out.push_back(z.info);
        for (auto &entry : z.visits) out.back().players += entry.second.in;
    }
    return out;
}

void host_zones_tick() {
    if (g_file.changed()) {
        use();
        log_line("zones: the file changed, %zu zones", g_zones.size());
    }
    std::vector<uint16_t> ghosts;
    uint64_t now = now_ms();
    for (auto &z : g_zones) {
        std::map<uint32_t, visit> visits;  // built again, so who left the server drops out
        for (auto &player : g_players) {
            if (!player.used || !player.have_state) continue;
            auto was = z.visits.find(player.nonce);
            visit v = was == z.visits.end() ? visit() : was->second;
            double distance = hypot(player.pos[0] - z.info.x, player.pos[2] - z.info.z);
            bool in = distance <= z.info.r + (v.in ? EXIT_MARGIN : 0);
            if (in != v.in) {
                uint64_t &said = in ? v.entered_said : v.left_said;
                const std::string &text = in ? z.info.enter : z.info.leave;
                if (!text.empty() && (!said || now - said >= SAY_AGAIN_MS)) {
                    chat_system(player, text);
                    said = now;
                }
                v.in = in;
            }
            if (in && z.info.ghost && std::find(ghosts.begin(), ghosts.end(), player.id) == ghosts.end()) ghosts.push_back(player.id);
            if (in || v.entered_said || v.left_said) visits[player.nonce] = v;
        }
        z.visits.swap(visits);
    }
    ghost_zones(ghosts);
}
