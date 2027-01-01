// Tells each player which chat commands they may use, so their game can fill them in while they type (COMMANDS, docs/04 "Chat"): the
// built-in ones, those of their role, and the plugins'. Looked at once a second per player, sent when it changed. Single thread.
#include <string.h>

#include "server.h"

constexpr uint64_t LOOK_MS = 1000, REPEAT_MS = 15000;
constexpr size_t MAX_LINE = 250, MAX_PAGES = 16, MAX_VALUES = 60;

struct command_line {
    const char *permission;  // nullptr = everyone
    const char *usage, *help;
};
// <player> and <zone> are filled in with names. What chat.cpp, groups.cpp, reports.cpp and host_zones.cpp take.
static const command_line LINES[] = {
    {nullptr, "help", "Lists the commands"},
    {nullptr, "list", "Who is online"},
    {nullptr, "msg <player> <text>", "A private message"},
    {nullptr, "report <player> <reason>", "Tell the people who run this server"},
    {nullptr, "g <text>", "To your group only"},
    {nullptr, "group invite <player>", "Ask someone into your group"},
    {nullptr, "group join [player]", "Take an invite"},
    {nullptr, "group leave", "Leave your group"},
    {nullptr, "group kick <player>", "Take someone out of your group"},
    {"server.reports", "reports", "Open reports"},
    {"server.reports", "reports close <number> [note]", "Close a report"},
    {"server.zones", "zones", "Every zone"},
    {"server.zones", "zone add <name> <radius>", "A circle where you are, in metres"},
    {"server.zones", "zone corner <zone>", "A corner where you are"},
    {"server.zones", "zone corner <zone> undo", "Takes the last corner back"},
    {"server.zones", "zone remove <zone>", "Deletes it"},
    {"server.zones", "zone ghost <zone> on|off", "Players in it drive through each other"},
    {"server.zones", "zone map <zone> on|off", "Shows it on the map"},
    {"server.zones", "zone speed <zone> <km/h|off>", "A speed limit in it"},
    {"server.zones", "zone enter <zone> <text>", "A chat line for who drives in"},
    {"server.zones", "zone leave <zone> <text>", "A chat line for who drives out"},
    {"server.zones", "zone label <zone> <text>", "Shown on the screen of who drives in"},
};

struct command_receiver {
    uint32_t version = 0;
    sockaddr_in addr = {};
    std::vector<std::string> pages;
    bool again = false;
    size_t sent = 0;
    uint64_t look_ms = 0, next_ms = 0;
};
static std::map<uint32_t, command_receiver> g_receivers;  // by session nonce

// A plugin's help text starts with what the command takes, if anything: "[sides] - roll a die" -> "[sides]" and "roll a die"
static std::string plugin_line(const std::string &name, const std::string &help) {
    std::string usage = name;
    size_t at = 0;
    while (at < help.size() && (help[at] == '<' || help[at] == '[')) {
        size_t end = help.find(help[at] == '<' ? '>' : ']', at);
        if (end == std::string::npos) break;
        usage += " " + help.substr(at, end + 1 - at);
        at = help.find_first_not_of(' ', end + 1);
        if (at == std::string::npos) at = help.size();
    }
    std::string rest = chat_clean(help.substr(at));
    if (!rest.compare(0, 2, "- ")) rest.erase(0, 2);
    return usage + (rest.empty() ? "" : "\t" + rest);
}

static std::vector<std::string> lines_for(const player_slot &player) {
    std::vector<std::string> out;
    auto plugins = plugins_commands();
    auto taken = [&](const std::string &usage) { return plugins.count(usage.substr(0, usage.find(' '))) != 0; };  // the plugin's runs, not ours
    bool zones = player_can(player, "server.zones");
    for (const command_line &line : LINES)
        if (!taken(line.usage) && (!line.permission || player_can(player, line.permission))) out.push_back(std::string(line.usage) + "\t" + line.help);
    for (auto &[name, help] : plugins) out.push_back(plugin_line(name, help));
    if (zones) {
        size_t count = 0;
        std::string names = "<zone>";
        for (auto &z : host_zones()) {
            if (count++ == MAX_VALUES) break;
            if (names.size() + 1 + z.name.size() > MAX_LINE) out.push_back(names), names = "<zone>";
            names += "\t" + z.name;
        }
        if (count) out.push_back(names);
    }
    for (auto &line : out)
        if (line.size() > MAX_LINE) {
            size_t end = MAX_LINE;
            while (end && ((uint8_t)line[end] & 0xc0) == 0x80) end--;  // not in the middle of a letter
            line.resize(end);
        }
    return out;
}

static void look(const player_slot &player, command_receiver *to) {
    std::vector<std::string> pages(1);
    std::vector<uint8_t> counts(1);
    for (const std::string &line : lines_for(player)) {
        if (sizeof(otp::commands_head) + pages.back().size() + 1 + line.size() > (size_t)otp::MAX_BODY || counts.back() == 255) {
            if (pages.size() == MAX_PAGES) break;
            pages.emplace_back(), counts.push_back(0);
        }
        pages.back() += (char)(uint8_t)line.size();
        pages.back() += line;
        counts.back()++;
    }
    uint32_t version = 2166136261u;  // FNV-1a
    for (auto &page : pages)
        for (char c : page) version = (version ^ (uint8_t)c) * 16777619u;
    bool moved = to->addr.sin_port != player.addr.sin_port || to->addr.sin_addr.s_addr != player.addr.sin_addr.s_addr;  // their mod started again
    if (version == to->version && !to->pages.empty() && !moved) return;
    to->version = version;
    to->addr = player.addr;
    to->pages.clear();
    for (size_t i = 0; i < pages.size(); i++) {
        otp::commands_head head = {version, (uint8_t)i, (uint8_t)pages.size(), counts[i]};
        to->pages.push_back(std::string((const char *)&head, sizeof head) + pages[i]);
    }
    to->sent = 0;
    to->again = true;
    to->next_ms = 0;
}

void command_list_tick() {
    uint64_t now = now_ms();
    std::map<uint32_t, command_receiver> receivers;  // built again, so who left drops out
    for (auto &player : g_players) {
        if (!player.used) continue;
        command_receiver &to = receivers[player.nonce];
        auto was = g_receivers.find(player.nonce);
        if (was != g_receivers.end()) to = std::move(was->second);
        if (now >= to.look_ms) {
            to.look_ms = now + LOOK_MS;
            look(player, &to);
        }
        if (now < to.next_ms) continue;
        size_t count = to.again ? to.pages.size() : 1;  // all of them twice, then one page now and then
        bool first = to.sent == 0;
        for (size_t i = 0; i < count; i++) {
            const std::string &page = to.pages[to.sent++ % to.pages.size()];
            send_msg(player.addr, otp::COMMANDS, 0, page.data(), (int)page.size());
        }
        to.next_ms = now + (first ? LOOK_MS : REPEAT_MS);
        to.again = first;
    }
    g_receivers.swap(receivers);
}
