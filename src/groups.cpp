// Groups (docs/04 "Groups"): players who drive together, with their own chat. /group invites, joins, leaves and kicks, /g writes to
// the group. Kept in memory only. Who loses the connection keeps their place for KEEP_MS and is found again by their key.
// The leader is the first member who is on. Single thread.
#include <stdlib.h>
#include <string.h>
#include <algorithm>

#include "server.h"

constexpr size_t MAX_MEMBERS = 32;
constexpr uint64_t KEEP_MS = 10 * 60000, INVITE_MS = 2 * 60000;

struct member {
    std::string key, name;
    uint32_t nonce;
    uint64_t seen_ms;
};
struct group {
    uint16_t id;
    std::vector<member> members;  // in the order they joined
};
struct invite {
    uint32_t from, to;  // nonces
    uint16_t group;
    uint64_t until_ms;
};
static std::vector<group> g_groups;
static std::vector<invite> g_invites;
static uint16_t g_next_id = 1;

static bool is(const member &m, const player_slot &player) { return m.nonce == player.nonce || (!m.key.empty() && m.key == player.key_id); }
static player_slot *slot_of(const member &m) {
    for (auto &player : g_players)
        if (player.used && is(m, player)) return &player;
    return nullptr;
}
static group *group_of(const player_slot &player) {
    for (auto &g : g_groups)
        for (auto &m : g.members)
            if (is(m, player)) return &g;
    return nullptr;
}
static group *by_id(uint16_t id) {
    for (auto &g : g_groups)
        if (g.id == id) return &g;
    return nullptr;
}
static std::vector<const player_slot *> online(const group &g) {
    std::vector<const player_slot *> out;
    for (auto &m : g.members)
        if (player_slot *slot = slot_of(m)) out.push_back(slot);
    return out;
}
static void tell(const group &g, const std::string &text) {
    for (auto *slot : online(g)) chat_system(*slot, text);
}
static void add(group &g, const player_slot &player) { g.members.push_back({player.key_id, player.name, player.nonce, now_ms()}); }

uint16_t groups_id(const player_slot &player) {
    group *g = group_of(player);
    return g ? g->id : 0;
}

static std::string invite_player(player_slot &sender, const std::string &who) {
    player_slot *target = chat_find_player(who);
    if (!target) return "No player '" + who + "' (or more than one matches). /list shows who is online.";
    if (target == &sender) return "You can't invite yourself.";
    if (chat_refused(sender)) return "";
    group *mine = group_of(sender), *theirs = group_of(*target);
    if (theirs) return target->name + (theirs == mine ? " is in your group already." : " is in another group.");
    if (mine && mine->members.size() >= MAX_MEMBERS) return "Your group is full, " + std::to_string(MAX_MEMBERS) + " is the most.";
    for (auto &i : g_invites)
        if (i.from == sender.nonce && i.to == target->nonce) return "You invited " + target->name + " a moment ago.";
    if (!mine) {
        while (!g_next_id || by_id(g_next_id)) g_next_id++;
        g_groups.push_back({g_next_id++, {}});
        mine = &g_groups.back();
        add(*mine, sender);
    }
    g_invites.push_back({sender.nonce, target->nonce, mine->id, now_ms() + INVITE_MS});
    log_line("groups: [%u] %s invited [%u] %s to group %u", sender.id, sender.name.c_str(), target->id, target->name.c_str(), mine->id);
    chat_system(*target, sender.name + " invites you to a group. /group join to accept");
    return "Invited " + target->name + ".";
}

static std::string join(player_slot &sender, const std::string &who) {
    if (group_of(sender)) return "You are in a group already, /group leave first.";
    player_slot *from = who.empty() ? nullptr : chat_find_player(who);
    if (!who.empty() && !from) return "No player '" + who + "' (or more than one matches). /list shows who is online.";
    for (size_t i = g_invites.size(); i-- > 0;) {  // the newest one
        if (g_invites[i].to != sender.nonce || (from && g_invites[i].from != from->nonce)) continue;
        group *g = by_id(g_invites[i].group);
        if (!g) continue;
        if (g->members.size() >= MAX_MEMBERS) return "That group is full.";
        add(*g, sender);
        for (size_t k = g_invites.size(); k-- > 0;)
            if (g_invites[k].to == sender.nonce) g_invites.erase(g_invites.begin() + k);
        log_line("groups: [%u] %s joined group %u", sender.id, sender.name.c_str(), g->id);
        tell(*g, sender.name + " joined the group. /g <text> writes to it");
        return "";
    }
    return "Nobody has invited you, or it's too long ago.";
}

static void take_out(group &g, size_t at, const char *why) {
    std::string name = g.members[at].name;
    g.members.erase(g.members.begin() + at);
    log_line("groups: %s %s group %u", name.c_str(), why, g.id);
    tell(g, name + " " + why + " the group.");
}
static std::string leave(const player_slot &sender) {
    group *g = group_of(sender);
    if (!g) return "You aren't in a group.";
    for (size_t i = 0; i < g->members.size(); i++)
        if (is(g->members[i], sender)) {
            take_out(*g, i, "left");
            break;
        }
    return "You left the group.";
}
static std::string kick(player_slot &sender, const std::string &who) {
    group *g = group_of(sender);
    if (!g) return "You aren't in a group.";
    auto on = online(*g);
    if (on.empty() || on[0] != &sender) return "Only the leader can do that" + (on.empty() ? "." : ", and that's " + on[0]->name + ".");
    player_slot *target = chat_find_player(who);
    for (size_t i = 0; i < g->members.size(); i++) {
        member &m = g->members[i];
        if (target ? !is(m, *target) : _stricmp(m.name.c_str(), who.c_str()) != 0) continue;  // by name when they are offline
        if (is(m, sender)) return "Use /group leave.";
        if (target) chat_system(*target, sender.name + " took you out of the group.");
        take_out(*g, i, "was taken out of");
        return "";
    }
    return "'" + who + "' isn't in your group.";
}
static std::string list(const player_slot &sender) {
    group *g = group_of(sender);
    if (!g) return "You aren't in a group. /group invite <player> starts one";
    std::string line;
    bool leader = true;
    for (auto &m : g->members) {
        bool on = slot_of(m) != nullptr;
        std::string item = m.name + (!on ? " (offline)" : leader ? " (leader)" : "");
        if (on) leader = false;
        if (line.size() + item.size() > (size_t)otp::MAX_CHAT - 24) {
            chat_system(sender, line);
            line.clear();
        }
        line += (line.empty() ? "" : ", ") + item;
    }
    return "Your group: " + line;
}

static void write_line(player_slot &sender, std::string text) {
    group *g = group_of(sender);
    if (!g) return chat_system(sender, "You aren't in a group. /group invite <player> starts one");
    if (text.empty()) return chat_system(sender, "Usage: /g <text>");
    if (chat_refused(sender) || !chat_filter(sender, &text)) return;
    chat_to_group(sender, g->id, online(*g), text);
}

bool groups_from_player(player_slot &sender, const std::string &cmd, const std::string &args) {
    if (cmd == "g") {
        write_line(sender, args);
        return true;
    }
    size_t space = args.find(' ');
    std::string verb = args.substr(0, space), who = space == std::string::npos ? "" : chat_clean(args.substr(space + 1)), answer;
    for (auto &c : verb) c = (char)tolower((unsigned char)c);
    if (verb.empty()) answer = list(sender);
    else if (verb == "invite" && !who.empty()) answer = invite_player(sender, who);
    else if (verb == "join") answer = join(sender, who);
    else if (verb == "leave") answer = leave(sender);
    else if (verb == "kick" && !who.empty()) answer = kick(sender, who);
    else answer = "Usage: /group, /group invite <player>, /group join, /group leave, /group kick <player>, /g <text>";
    if (!answer.empty()) chat_system(sender, answer);
    return true;
}

void groups_tick() {
    uint64_t now = now_ms();
    for (size_t i = g_invites.size(); i-- > 0;)
        if (now >= g_invites[i].until_ms) g_invites.erase(g_invites.begin() + i);
    for (size_t n = g_groups.size(); n-- > 0;) {
        group &g = g_groups[n];
        for (size_t i = g.members.size(); i-- > 0;) {
            member &m = g.members[i];
            if (player_slot *slot = slot_of(m)) m = {slot->key_id, slot->name, slot->nonce, now};
            else if (now - m.seen_ms > KEEP_MS) take_out(g, i, "left");
        }
        bool asked = std::any_of(g_invites.begin(), g_invites.end(), [&](const invite &i) { return i.group == g.id; });
        if (g.members.size() > 1 || (asked && !g.members.empty())) continue;
        log_line("groups: group %u ended", g.id);
        tell(g, "Your group ended, nobody else is in it.");
        g_groups.erase(g_groups.begin() + n);
    }
}

bool groups_cmd(const char *line) {  // groups
    if (strcmp(line, "groups")) return false;
    log_line("groups: %zu", g_groups.size());
    for (auto &g : g_groups) {
        std::string names;
        for (auto &m : g.members) names += (names.empty() ? "" : ", ") + m.name + (slot_of(m) ? "" : " (offline)");
        log_line("  %u: %s", g.id, names.c_str());
    }
    return true;
}
