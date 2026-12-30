// Approved PCs for staff (--staff-devices on, shared/device.h, PROTOCOL.md "Device key"): a role only counts on a PC that the host
// allowed, so a copied player key isn't enough to be an admin. Single thread.
//
// <layouts>/_devices.txt: device <key id of the player> <public device key> <since, unix time>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <map>

#include "server.h"
#include "device.h"
#include "hex.h"

bool g_staff_devices = false;

namespace {
constexpr uint64_t ANSWER_MS = 500;
constexpr size_t SHOWN = 16;  // digits of a device key in commands and logs
std::map<std::string, std::map<std::string, long long>> g_devices;  // account -> public device key -> since

std::string path() { return g_layout_dir + OT_SLASH "_devices.txt"; }
bool save() {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    std::string next = path() + ".new";
    FILE *out = fopen(next.c_str(), "w");
    if (out) {
        fprintf(out, "# opentruck: PCs on which a role counts, with --staff-devices on. Change it with the device command.\n"
                     "# device <player key id> <device key> <since>\n");
        for (auto &[account, keys] : g_devices)
            for (auto &[key, since] : keys) fprintf(out, "device %s %s %lld\n", account.c_str(), key.c_str(), since);
        bool ok = !ferror(out);
        if (!fclose(out) && ok && MoveFileExA(next.c_str(), path().c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    }
    log_line("devices: can't write %s, this is forgotten after a restart", path().c_str());
    return false;
}
bool approved(const player_slot &player) {
    auto keys = g_devices.find(player.key_id);
    return !player.device_key.empty() && keys != g_devices.end() && keys->second.count(player.device_key);
}
std::string wanting(const player_slot &player) {  // the line for the host
    if (player.device_key.empty()) return "'" + player.name + "' (" + player.key_id + ") has a role but an old client, it doesn't count until they update";
    std::string id = std::to_string(player.id);
    return "'" + player.name + "' (" + player.key_id + ") has a role, but this PC " + player.device_key.substr(0, SHOWN) +
           " isn't allowed yet. If it's really them: device allow " + id + " " + player.device_key.substr(0, SHOWN);
}
}  // namespace

void devices_load() {  // a line we can't read = not allowed
    FILE *in = fopen(path().c_str(), "r");
    if (!in) return;
    char line[256], what[16], account[64], key[80];
    long long since;
    int line_no = 0;
    while (fgets(line, sizeof line, in)) {
        line_no++;
        if (line[0] == '#' || line[strspn(line, " \t\r\n")] == 0) continue;
        uint8_t raw[32];
        if (sscanf(line, "%15s %63s %79s %lld", what, account, key, &since) == 4 && !strcmp(what, "device") && key_id_ok(account) && strlen(key) == 64 &&
            hex::decode(key, 32, raw))
            g_devices[account][key] = since;
        else
            log_line("devices: line %d ignored", line_no);
    }
    fclose(in);
}
bool device_holds_role(const player_slot &player) { return g_staff_devices && player.used && !approved(player); }

void device_tick(player_slot &player) {  // after a DEVICE, and every 10 s because roles change
    if (!g_staff_devices) return;
    uint8_t state = !key_has_role(player.key_id) && !key_has_role(player.login_key) ? otp::DS_NO_ROLE : approved(player) ? otp::DS_OK : otp::DS_WAITING;
    if (state == player.device_state) return;
    player.device_state = state;
    if (!player.device_key.empty()) send_msg(player.addr, otp::DEVICE_STATE, 0, &state, 1);
    if (state != otp::DS_WAITING) return;
    log_line("devices: %s", wanting(player).c_str());
    chat_system(player, player.device_key.empty() ? "Your role doesn't count here with this version, update opentruck." : "Your role doesn't count on this PC until the host allows it.");
}
void on_device(player_slot &player, const uint8_t *body, int body_len) {
    otp::device_body said;
    if (!g_staff_devices || !player.secure || body_len < (int)sizeof said || now_ms() - player.last_device_ms < ANSWER_MS) return;
    player.last_device_ms = now_ms();
    memcpy(&said, body, sizeof said);
    if (!device::good(said, player.both)) return;
    char key[65];
    hex::encode(said.key, 32, key);
    bool was = !device_holds_role(player);
    player.device_key = key;
    player.device_state = 0;  // answer again, the last one may be lost
    device_tick(player);
    if (was != !device_holds_role(player)) role_changed(player);
}

bool device_cmd(const char *line) {  // device | device allow <player id> <device> | device forget <player key> [device]
    char verb[16] = {}, sub[16] = {}, who[64] = {}, which[80] = {};
    int count = sscanf(line, "%15s %15s %63s %79s", verb, sub, who, which);
    if (count < 1 || strcmp(verb, "device")) return false;
    if (count == 1) {
        log_line("devices: %s, %zu players have an allowed PC", g_staff_devices ? "on, a role only counts on an allowed PC" : "off (--staff-devices on)", g_devices.size());
        for (auto &[account, keys] : g_devices)
            for (auto &entry : keys) log_line("  %s: %s", account.c_str(), entry.first.substr(0, SHOWN).c_str());
        if (g_staff_devices)
            for (auto &player : g_players)
                if (player.used && player.device_state == otp::DS_WAITING) log_line("  %s", wanting(player).c_str());
    } else if (count == 4 && !strcmp(sub, "allow")) {
        // both, so that somebody else who got this number in the meantime isn't let in
        player_slot *player = find_player((uint16_t)atoi(who));
        if (!player || strlen(which) < SHOWN || player->device_key.compare(0, strlen(which), which)) {
            log_line("cmd: no player %s with that PC, see: device", who);
            return true;
        }
        g_devices[player->key_id][player->device_key] = (long long)time(nullptr);
        save();
        mod_log("device allow", player->name, player->key_id, player->device_key.substr(0, SHOWN));
        log_line("devices: the role of '%s' counts on this PC now", player->name.c_str());
        device_tick(*player);
        role_changed(*player);
    } else if (count >= 3 && !strcmp(sub, "forget") && key_id_ok(who)) {
        size_t gone = 0;
        if (auto keys = g_devices.find(who); keys != g_devices.end()) {
            for (auto it = keys->second.begin(); it != keys->second.end();)
                if (it->first.compare(0, strlen(which), which)) ++it;
                else it = keys->second.erase(it), gone++;
            if (keys->second.empty()) g_devices.erase(keys);
        }
        if (gone) {
            save();
            mod_log("device forget", "", who, which);
            for (auto &player : g_players)
                if (player.used && player.key_id == who) device_tick(player), role_changed(player);
        }
        log_line("devices: forgot %zu of %s", gone, who);
    } else {
        log_line("cmd: usage: device | device allow <player id> <device> | device forget <player key> [device]");
    }
    return true;
}
