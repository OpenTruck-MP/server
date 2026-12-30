// Recovery keys (shared/recovery.h, PROTOCOL.md "Recovery key"): which player key opens which account. Single thread.
//
// An account is named after the first key that had it, and everything we keep (roles, money, bans, mutes, plugin data) goes by that
// name. A recovery only changes which key opens it, so nothing has to be moved. <layouts>/_recovery.txt:
//   account <key id> <key that opens it> <public recovery key|-> <known since> <time in the statement> <ok|two>
//   gone <key id>          was replaced, never gets in again
// "two" = somebody sent another recovery key soon after the first, one of them may be a thief: only the host can move it.
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <algorithm>
#include <map>
#include <set>

#include "server.h"
#include "hex.h"
#include "recovery.h"

int g_recovery_wait_days = 14;

namespace {
constexpr uint64_t ANSWER_MS = 500;
constexpr long long DAY = 86400;
constexpr size_t MAX_ASKED = 50;

struct account {
    std::string opens;     // the key id that logs in
    std::string recovery;  // public key, 64 hex digits, "" = none
    long long since = 0;
    unsigned long long made = 0;
    bool two = false;
};
std::map<std::string, account> g_accounts;
std::map<std::string, std::string> g_moved;       // key id -> account, where they aren't the same
std::map<std::string, std::string> g_by_recovery;  // recovery key -> account
std::set<std::string> g_gone;
struct asked {
    std::string account, key, name;
};
std::vector<asked> g_asked;  // waiting for the host, until a restart (their game asks again)

std::string path() { return g_layout_dir + OT_SLASH "_recovery.txt"; }

void index() {
    g_moved.clear();
    g_by_recovery.clear();
    for (auto &[name, acc] : g_accounts) {
        if (acc.opens != name) g_moved[acc.opens] = name;
        if (!acc.recovery.empty()) g_by_recovery[acc.recovery] = name;
    }
}
bool save() {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    std::string next = path() + ".new";
    FILE *out = fopen(next.c_str(), "w");
    if (out) {
        fprintf(out, "# opentruck recovery keys: which player key opens which account. Change it with the recovery command.\n"
                     "# account <key id> <key that opens it> <recovery key|-> <known since> <made> <ok|two>\n");
        for (auto &[name, acc] : g_accounts)
            fprintf(out, "account %s %s %s %lld %llu %s\n", name.c_str(), acc.opens.c_str(), acc.recovery.empty() ? "-" : acc.recovery.c_str(),
                    acc.since, acc.made, acc.two ? "two" : "ok");
        for (auto &key : g_gone) fprintf(out, "gone %s\n", key.c_str());
        bool ok = !ferror(out);
        if (!fclose(out) && ok && MoveFileExA(next.c_str(), path().c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    }
    log_line("recovery: can't write %s, this is forgotten after a restart", path().c_str());
    return false;
}
bool read_line(const char *line) {
    char what[16] = "", name[64] = "", opens[64] = "", recovery[80] = "", state[8] = "";
    account acc;
    int count = sscanf(line, "%15s %63s %63s %79s %lld %llu %7s", what, name, opens, recovery, &acc.since, &acc.made, state);
    if (count == 2 && !strcmp(what, "gone") && key_id_ok(name)) {
        g_gone.insert(name);
        return true;
    }
    uint8_t key[32];
    bool none = !strcmp(recovery, "-");
    if (count != 7 || strcmp(what, "account") || !key_id_ok(name) || !key_id_ok(opens) || g_accounts.count(name)) return false;
    if (!none && (strlen(recovery) != 64 || !hex::decode(recovery, 32, key))) return false;
    if (strcmp(state, "ok") && strcmp(state, "two")) return false;
    acc.opens = opens;
    acc.recovery = none ? "" : recovery;
    acc.two = state[0] == 't';
    g_accounts[name] = acc;
    return true;
}

bool young(const account &acc) { return (long long)time(nullptr) - acc.since < g_recovery_wait_days * DAY; }

// From now on `key` opens `name`. The key before it is out, also when it's playing right now.
void move(const std::string &name, const std::string &key) {
    account &acc = g_accounts[name];
    std::string old = acc.opens.empty() ? name : acc.opens;
    if (key != name) g_accounts.erase(key);  // what that key had by itself so far
    acc.opens = key;
    acc.two = false;
    if (old != key) g_gone.insert(old);
    g_gone.erase(key);
    index();
    g_asked.erase(std::remove_if(g_asked.begin(), g_asked.end(), [&](const asked &a) { return a.account == name || a.key == key; }), g_asked.end());
    if (old == key) return;
    for (auto &player : g_players)
        if (player.used && player.login_key == old) {
            kick_player(player, otp::RM_KICKED, "Another player key took over this account with its recovery key.");
            g_removed_sessions.back().key_id.clear();  // the account itself may join
        }
}
void answer(const player_slot &player, uint8_t state) { send_msg(player.addr, otp::RECOVERY_STATE, 0, &state, 1); }
void ask_host(const player_slot &player, const std::string &name, const char *why) {
    for (auto &a : g_asked)
        if (a.account == name && a.key == player.login_key) return;
    if (g_asked.size() >= MAX_ASKED) g_asked.erase(g_asked.begin());
    g_asked.push_back({name, player.login_key, player.name});
    log_line("recovery: '%s' with key %s wants the account %s, %s. If it's really them: recovery move %s %s", player.name.c_str(),
             player.login_key.c_str(), name.c_str(), why, name.c_str(), player.login_key.c_str());
}
std::string when(long long unix_time) {
    char text[32] = "-";
    time_t t = (time_t)unix_time;
    if (unix_time > 0)
        if (tm *local = localtime(&t)) strftime(text, sizeof text, "%Y-%m-%d", local);
    return text;
}
std::map<std::string, account>::iterator find(const std::string &key) {  // by the account or by the key that opens it
    auto moved = g_moved.find(key);
    return g_accounts.find(moved != g_moved.end() ? moved->second : key);
}
}  // namespace

// A line that got lost could let a stolen key back in, so a file we can't read stops the server.
bool recovery_load() {
    FILE *in = fopen(path().c_str(), "r");
    if (!in) {
        if (GetFileAttributesA(path().c_str()) == INVALID_FILE_ATTRIBUTES) return true;
        log_line("can't read %s", path().c_str());
        return false;
    }
    char line[256];
    int line_no = 0;
    bool ok = true;
    while (ok && fgets(line, sizeof line, in)) {
        line_no++;
        if (line[0] == '#' || line[strspn(line, " \t\r\n")] == 0) continue;
        ok = read_line(line);
    }
    fclose(in);
    if (!ok) {
        log_line("%s: line %d is damaged. Fix it or put the file back from a backup", path().c_str(), line_no);
        return false;
    }
    index();
    if (!g_accounts.empty()) log_line("recovery: %zu accounts, %zu replaced keys", g_accounts.size(), g_gone.size());
    return true;
}
std::string recovery_account(const std::string &login_key) {
    if (g_gone.count(login_key)) return "";
    auto moved = g_moved.find(login_key);
    if (moved != g_moved.end()) return moved->second;
    auto own = g_accounts.find(login_key);
    return own != g_accounts.end() && own->second.opens != login_key ? "" : login_key;
}
bool recovery_login(player_slot &player, std::string *why) {
    player.key_id = recovery_account(player.login_key);
    if (!player.key_id.empty()) return true;
    *why = "Another player key took over this account with its recovery key.";
    return false;
}

void on_recovery_set(player_slot &player, const uint8_t *body, int body_len) {
    otp::recovery_set_body said;
    if (!player.secure || player.login_key.empty() || body_len < (int)sizeof said) return;
    if (now_ms() - player.last_recovery_ms < ANSWER_MS) return;
    player.last_recovery_ms = now_ms();
    memcpy(&said, body, sizeof said);
    if (!recovery::good(said, player.login_public)) return;
    long long now = (long long)time(nullptr);
    if (said.made > (uint64_t)(now + DAY)) return answer(player, otp::RS_TIME);
    char key[65];
    hex::encode(said.recovery_key, 32, key);

    auto known = g_by_recovery.find(key);
    if (known != g_by_recovery.end() && known->second == player.key_id) {
        account &acc = g_accounts[player.key_id];
        if (said.made > acc.made) {
            acc.made = said.made;
            save();
        }
        return answer(player, otp::RS_OK);
    }
    if (known == g_by_recovery.end()) {
        account &acc = g_accounts[player.key_id];
        if (acc.opens.empty()) acc.opens = player.login_key;
        if (!acc.recovery.empty()) {
            if (young(acc) && !acc.two) {
                acc.two = true;
                save();
                log_line("recovery: '%s' key %s has two recovery keys, one may be a thief's. Only you can move the account now", player.name.c_str(),
                         player.key_id.c_str());
            }
            return answer(player, otp::RS_OTHER);
        }
        acc.recovery = key;
        acc.since = now;
        acc.made = said.made;
        index();
        save();
        log_line("recovery: '%s' key %s has a recovery key now", player.name.c_str(), player.key_id.c_str());
        return answer(player, otp::RS_OK);
    }
    std::string name = known->second;
    account &acc = g_accounts[name];
    if (said.made <= acc.made) return answer(player, otp::RS_TIME);
    const char *why = player.key_id != player.login_key ? "but it already has another one"
                      : acc.two                         ? "but that has two recovery keys"
                      : young(acc)                      ? "but its recovery key is new here"
                                                        : nullptr;
    if (why) {
        ask_host(player, name, why);
        return answer(player, otp::RS_HOST);
    }
    acc.made = said.made;
    log_line("recovery: key %s took over the account %s from key %s, with its recovery key", player.login_key.c_str(), name.c_str(), acc.opens.c_str());
    mod_log("recovery", player.name, name, "key " + acc.opens + " replaced by " + player.login_key);
    move(name, player.login_key);
    save();
    answer(player, otp::RS_MOVED);
    remove_player(player, otp::RM_LEFT);  // everything about them starts again under the account
}

bool recovery_cmd(const char *line) {  // recovery | recovery show|reset <key> | recovery move <account> <new key>
    char verb[16] = {}, sub[16] = {}, first[64] = {}, second[64] = {};
    int count = sscanf(line, "%15s %15s %63s %63s", verb, sub, first, second);
    if (count < 1 || strcmp(verb, "recovery")) return false;
    if (count == 1) {
        size_t with = 0;
        for (auto &[name, acc] : g_accounts) with += !acc.recovery.empty();
        log_line("recovery: %zu players have a recovery key, %zu keys were replaced, a new recovery key waits %d days", with, g_gone.size(), g_recovery_wait_days);
        for (auto &a : g_asked)
            log_line("  '%s' wants the account %s: recovery move %s %s", a.name.c_str(), a.account.c_str(), a.account.c_str(), a.key.c_str());
        for (auto &[name, acc] : g_accounts)
            if (acc.two) log_line("  %s has two recovery keys, ask that player and then: recovery reset %s", name.c_str(), name.c_str());
        return true;
    }
    bool good = key_id_ok(first);
    if (good && count == 3 && !strcmp(sub, "show")) {
        auto found = find(first);
        if (found == g_accounts.end()) log_line("recovery: key %s %s", first, g_gone.count(first) ? "was replaced" : "has no recovery key");
        else log_line("recovery: account %s, opened by key %s, %s%s", found->first.c_str(), found->second.opens.c_str(),
                      found->second.recovery.empty() ? "no recovery key" : ("recovery key since " + when(found->second.since)).c_str(),
                      found->second.two ? ", somebody sent another one" : "");
    } else if (good && count == 3 && !strcmp(sub, "reset")) {
        auto found = find(first);
        if (found == g_accounts.end() || found->second.recovery.empty()) {
            log_line("cmd: key %s has no recovery key", first);
            return true;
        }
        std::string name = found->first;
        if (found->second.opens == name) g_accounts.erase(found);
        else found->second.recovery.clear(), found->second.since = 0, found->second.made = 0, found->second.two = false;
        index();
        save();
        mod_log("recovery reset", "", name, "");
        log_line("recovery: forgot the recovery key of %s, the next one that key sends counts", name.c_str());
    } else if (good && count == 4 && !strcmp(sub, "move") && key_id_ok(second)) {
        std::string name = recovery_account(first), key = second;
        if (g_accounts.count(first)) name = first;
        if (name.empty()) {
            log_line("cmd: %s was replaced, give the account's first key", first);
            return true;
        }
        if (g_moved.count(key) && g_moved[key] != name) {
            log_line("cmd: key %s already opens the account %s", second, g_moved[key].c_str());
            return true;
        }
        account &acc = g_accounts[name];
        acc.recovery.clear();  // it may have been the thief's, the new key sends its own
        acc.since = 0;
        acc.made = 0;
        move(name, key);
        save();
        mod_log("recovery", "", name, "now opened by " + key);
        log_line("recovery: key %s opens the account %s now, no other key does. If they are on, they have to join again", key.c_str(), name.c_str());
    } else {
        log_line("cmd: usage: recovery | recovery show <key> | recovery move <account> <new key> | recovery reset <account>");
    }
    return true;
}
