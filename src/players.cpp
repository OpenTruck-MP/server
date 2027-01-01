// Player sessions (docs/04): JOIN (bans, replaced sessions, the roster for the newcomer), PLAYER_ADD / PLAYER_REMOVE, and
// relaying a client's packets to everyone else. Single thread.
#include <stdio.h>
#include <string.h>

#include "monocypher.h"
#include "server.h"

void send_player_add(const sockaddr_in &to, const player_slot &player) {
    uint8_t body[1 + otp::MAX_NAME];
    body[0] = (uint8_t)player.name.size();
    memcpy(body + 1, player.name.data(), player.name.size());
    send_msg(to, otp::PLAYER_ADD, player.id, body, 1 + (int)player.name.size());
}

player_slot *find_player_by_addr(const sockaddr_in &addr) {
    for (auto &player : g_players)
        if (player.used && same_addr(player.addr, addr)) return &player;
    return nullptr;
}
static player_slot *find_player_by_nonce(uint32_t nonce) {
    for (auto &player : g_players)
        if (player.used && player.nonce == nonce) return &player;
    return nullptr;
}

// Sticky ids: whoever left in the last 10 min gets their old id back if they rejoin from the same ip with the same name,
// so a flaky connection doesn't rack up a new id per rejoin. The id carries no rights (roles/bans use the player key).
struct recent_id {
    std::string ip, name;
    uint16_t id;
    uint64_t until_ms;
};
static std::vector<recent_id> g_recent_ids;
constexpr uint64_t STICKY_ID_MS = 10 * 60 * 1000;

// Joined but still without a valid AUTH_PROOF (--auth required). Kept out of g_players, so nothing else in the server knows
// them. What their client sends once on joining (accessories, traffic caps, time) is held back and handled once they are in.
bool g_auth_required = true;
int g_max_per_ip = 8;
struct waiting_player {
    player_slot slot;
    std::vector<std::vector<uint8_t>> early;
    int proofs = 0;
    bool moving = false;  // a session that is in already, joining from another address (core hot reload, new port)
};
static std::vector<waiting_player> g_waiting;
constexpr size_t MAX_WAITING = 512, MAX_WAITING_PER_IP = 16, MAX_EARLY = 12;
constexpr int MAX_PROOFS = 30;
constexpr uint64_t PROOF_TIMEOUT_MS = 10000, CHALLENGE_AGAIN_MS = 500;
constexpr uint64_t QUIET_MS = 3000;  // clients send something every second

static bool id_in_use(uint16_t id) {
    for (auto &waiting : g_waiting)
        if (waiting.slot.id == id) return true;
    for (auto &player : g_players)
        if (player.used && player.id == id) return true;
    return false;
}
static uint16_t take_sticky_id(const std::string &ip, const std::string &name) {
    uint64_t now = now_ms();
    uint16_t id = 0;
    for (size_t i = g_recent_ids.size(); i-- > 0;) {
        recent_id &recent = g_recent_ids[i];
        bool match = !id && recent.ip == ip && recent.name == name;
        if (match && !id_in_use(recent.id)) id = recent.id;
        if (match || now >= recent.until_ms) g_recent_ids.erase(g_recent_ids.begin() + i);
    }
    return id;
}

void remove_player(player_slot &player, uint8_t reason) {
    static const char *reason_names[] = {"left", "timeout", "replaced", "shutdown", "kicked", "banned"};
    log_line("player %u '%s' %s removed (%s)", player.id, player.name.c_str(), addr_str(player.addr),
             reason < 6 ? reason_names[reason] : "?");
    activity_leave(player, reason);
    g_recent_ids.push_back({ip_str(player.addr), player.name, player.id, now_ms() + STICKY_ID_MS});
    player.used = false;
    props_player_left(player.id);
    for (int pass = 0; pass < 2; pass++)  // twice: UDP (clients also expire silent remotes, docs/04 "Session rules")
        for (auto &other : g_players)
            if (other.used) send_msg(other.addr, otp::PLAYER_REMOVE, player.id, &reason, 1);
    player_slot gone = player;
    player = player_slot();
    validate_player_left(gone.id);
    traffic_player_left(gone.id);
    ghost_player_left(gone);
    map_style_player_left(gone);
    jobs_player_left(gone.nonce);
    plugins_player_left(gone, reason);
    webapi_left(gone, reason);
    chat_player_left(gone);
}
// Tell `player` about everyone else (names + their cached accessories), and the time of day, weather, props and traffic.
void send_roles(const sockaddr_in &to);  // player keys and roles, below
static void send_roster(const player_slot &player) {
    send_world_time(player.addr);
    send_weather(player.addr);
    send_props(player.addr);
    send_traffic_roster(player);
    send_ghost_maybe(player.addr);
    send_rules_maybe(player.addr);
    send_map_style_maybe(player.addr);
    send_client_plugins(player.addr);
    for (auto &other : g_players) {
        if (!other.used || other.id == player.id) continue;
        send_player_add(player.addr, other);
        for (auto &cache : other.accessories)
            for (auto &part : cache.parts) send_raw(player.addr, part.data(), (int)part.size());
    }
    send_roles(player.addr);
}

static std::vector<uint8_t> refusal(uint8_t code, const std::string &reason) {
    uint8_t body[2 + otp::MAX_SERVER_TEXT];
    return std::vector<uint8_t>(body, body + reason_body(body, code, reason));
}
static void refuse_text(const sockaddr_in &to, uint8_t code, const std::string &reason) {
    std::vector<uint8_t> body = refusal(code, reason);
    send_msg(to, otp::REFUSE, 0, body.data(), (int)body.size());
}
constexpr char OLD_LOGIN_CLOSED[] = "This player key uses the new login here, the old one is closed for it. Update opentruck.";
static void send_welcome(const sockaddr_in &to, uint16_t id) {
    otp::welcome_body head = {g_state_hz, (uint16_t)otp::TIMEOUT_MS, (uint8_t)g_players.size()};
    uint32_t features = otp::FT_PROP_ACK | otp::FT_RECOVERY | otp::FT_PING | (g_staff_devices ? otp::FT_DEVICE : 0) | otp::FT_TRAILERS | otp::FT_JOBS | otp::FT_MENUS;
    uint8_t body[sizeof head + sizeof features];
    memcpy(body, &head, sizeof head);
    memcpy(body + sizeof head, &features, sizeof features);
    send_msg(to, otp::WELCOME, id, body, sizeof body);
}
void welcome_again(const player_slot &player) {
    send_welcome(player.addr, player.id);
    send_roster(player);
    send_jobs(player);
}
static void refuse_full(const sockaddr_in &to) {
    uint8_t reason = otp::RF_FULL;
    send_msg(to, otp::REFUSE, 0, &reason, 1);
    log_line("refused %s: full", addr_str(to));
}
static int sessions_from(const sockaddr_in &from) {
    int count = 0;
    for (auto &player : g_players) count += player.used && player.addr.sin_addr.s_addr == from.sin_addr.s_addr;
    return count;
}
// Anybody can send a JOIN in somebody else's name, so the waiting ones never keep others out: the oldest makes room.
static void wait_for_proof(waiting_player &&next) {
    size_t from_ip = 0;
    for (size_t i = g_waiting.size(); i-- > 0;)
        if (g_waiting[i].slot.addr.sin_addr.s_addr == next.slot.addr.sin_addr.s_addr && ++from_ip >= MAX_WAITING_PER_IP) {
            g_waiting.erase(g_waiting.begin() + i);
            break;
        }
    if (g_waiting.size() >= MAX_WAITING) g_waiting.erase(g_waiting.begin());
    g_waiting.push_back(std::move(next));
}
static player_slot *free_slot() {
    for (auto &player : g_players)
        if (!player.used) return &player;
    return nullptr;
}
// The player is in: everyone hears about them, they get the roster.
static void admit(player_slot &player) {
    player.last_receive_ms = player.last_keepalive_ms = player.joined_ms = now_ms();
    log_line("player %u '%s' joined from %s", player.id, player.name.c_str(), addr_str(player.addr));
    activity_join(player);
    send_roster(player);
    send_jobs(player);
    for (auto &other : g_players)
        if (other.used && other.id != player.id) send_player_add(other.addr, player);
    if (!player.key_id.empty()) key_accepted(player);
    plugins_player_joined(player);
    webapi_joined(player);
}
static uint16_t new_id(const std::string &ip, const std::string &name) {
    uint16_t id = take_sticky_id(ip, name);
    while (!id) {  // next free non-zero id, not one held for a recent leaver (only matters after a wrap)
        id = g_next_player_id++;
        if (!g_next_player_id) g_next_player_id = 1;
        bool taken = id == 0 || id_in_use(id);
        for (auto &recent : g_recent_ids) taken = taken || recent.id == id;
        if (taken) id = 0;
    }
    return id;
}
static const removed_session *just_kicked(const std::string &key) {
    for (auto &session : g_removed_sessions)
        if (session.kind == otp::RM_KICKED && session.key_id == key && now_ms() < session.until_ms) return &session;
    return nullptr;
}
// A session goes on at a new address once that address proved the same player key. The nonce alone isn't enough: it is sent
// in the clear, so others may know it. False = refused.
static bool move_session(player_slot &player, const waiting_player &waiting) {
    const sockaddr_in &to = waiting.slot.addr;
    if (waiting.slot.key_id != player.key_id) {
        log_line("refused %s: key %s tried to take over player %u '%s'", addr_str(to), waiting.slot.key_id.c_str(), player.id,
                 player.name.c_str());
        refuse_text(to, otp::RF_KICKED, "that session belongs to another player");
        return false;
    }
    log_line("player %u '%s' rejoined from %s (was %s)", player.id, player.name.c_str(), addr_str(to), addr_str(player.addr));
    if (!same_addr(player.addr, to)) secure_forget(player.addr);
    player.addr = to;
    player.secure = waiting.slot.secure;
    memcpy(player.login_public, waiting.slot.login_public, sizeof player.login_public);
    memcpy(player.both, waiting.slot.both, sizeof player.both);
    player.device_key.clear();  // may be another PC
    player.device_state = 0;
    player.last_receive_ms = now_ms();
    send_roster(player);
    send_jobs(player);
    return true;
}
bool on_waiting_packet(const sockaddr_in &from, uint8_t *packet, int len) {
    size_t at = 0;
    while (at < g_waiting.size() && !same_addr(g_waiting[at].slot.addr, from)) at++;
    if (at == g_waiting.size()) return false;
    waiting_player &waiting = g_waiting[at];
    waiting.slot.last_receive_ms = now_ms();
    otp::header header;
    memcpy(&header, packet, sizeof header);
    if (header.type == otp::LEAVE) {
        g_waiting.erase(g_waiting.begin() + at);
        return true;
    }
    if (header.type != otp::AUTH_PROOF) {
        if (header.type != otp::STATE && header.type != otp::KEEPALIVE && waiting.early.size() < MAX_EARLY)
            waiting.early.emplace_back(packet, packet + len);
        return true;
    }
    if (++waiting.proofs > MAX_PROOFS || !key_proven(waiting.slot, packet + otp::HEADER_SIZE, len - otp::HEADER_SIZE)) return true;
    waiting_player ready = std::move(waiting);
    g_waiting.erase(g_waiting.begin() + at);
    std::string key = ready.slot.login_key, why;
    if (secure_used_by(key)) {
        log_line("refused %s '%s': key %s uses the secure login here, this was the old one", addr_str(from), ready.slot.name.c_str(), key.c_str());
        refuse_text(from, otp::RF_KICKED, OLD_LOGIN_CLOSED);
        return true;
    }
    if (!recovery_login(ready.slot, &why)) {
        log_line("refused %s '%s': key %s was replaced", addr_str(from), ready.slot.name.c_str(), key.c_str());
        refuse_text(from, otp::RF_KICKED, why);
        return true;
    }
    key = ready.slot.key_id;
    if (const ban_entry *ban = ban_match("", "", key, ready.slot.login_key)) {
        log_line("refused %s '%s': key %s is banned (#%u)", addr_str(from), ready.slot.name.c_str(), key.c_str(), ban->id);
        refuse_text(from, otp::RF_BANNED, ban_text(*ban));
        return true;
    }
    if (player_slot *player = ready.moving ? find_player_by_nonce(ready.slot.nonce) : nullptr) {
        if (move_session(*player, ready))
            for (auto &early : ready.early) on_packet(from, early.data(), (int)early.size());
        return true;
    }
    const uint8_t *body = packet + otp::HEADER_SIZE;  // key_proven checked its size
    bool with_password = len - otp::HEADER_SIZE > (int)sizeof(otp::auth_proof_body);
    if (!password_proof_ok(from, ready.slot.challenge, body, with_password ? body + sizeof(otp::auth_proof_body) : nullptr, false, &why)) {
        log_line("refused %s '%s': %s", addr_str(from), ready.slot.name.c_str(), why.c_str());
        refuse_text(from, otp::RF_PASSWORD, why);
        return true;
    }
    if (!allowlist_ok(key) && !allowlist_ok(ready.slot.login_key)) {
        log_line("refused %s '%s': key %s isn't on the allowlist", addr_str(from), ready.slot.name.c_str(), key.c_str());
        refuse_text(from, otp::RF_KICKED, allowlist_refusal(key));
        return true;
    }
    if (const removed_session *kicked = just_kicked(key)) {
        log_line("refused %s '%s': key %s was just kicked", addr_str(from), ready.slot.name.c_str(), key.c_str());
        refuse_text(from, otp::RF_KICKED, kicked->reason);
        return true;
    }
    if (g_max_per_ip && sessions_from(from) >= g_max_per_ip) {
        refuse_text(from, otp::RF_KICKED, "too many players from your address");
        log_line("refused %s '%s': %d sessions from this address", addr_str(from), ready.slot.name.c_str(), g_max_per_ip);
        return true;
    }
    player_slot *slot = free_slot();
    if (!slot) {
        refuse_full(from);
        return true;
    }
    *slot = std::move(ready.slot);
    slot->used = true;
    admit(*slot);
    for (auto &early : ready.early) on_packet(from, early.data(), (int)early.size());
    return true;
}
// Their address, key and everything they said are proven, and the session at `from` is the new one already.
std::vector<uint8_t> secure_proven(const sockaddr_in &from, const secure_player &joining, const std::string &login_key) {
    auto refuse = [&](uint8_t code, const std::string &reason, const std::string &why) {
        log_line("refused %s '%s' key %s: %s", addr_str(from), joining.name.c_str(), login_key.c_str(), why.c_str());
        return refusal(code, reason);
    };
    waiting_player ready;
    ready.slot.login_key = login_key;
    std::string why;
    if (!recovery_login(ready.slot, &why)) return refuse(otp::RF_KICKED, why, "was replaced by another key");
    const std::string key = ready.slot.key_id;
    // The nonce goes over the network in the clear, so it only counts together with the key: nobody can use up somebody else's.
    uint8_t text[4 + 16], hash[4];
    uint32_t nonce;
    memcpy(text, &joining.nonce, 4);
    memcpy(text + 4, login_key.data(), 16);
    crypto_blake2b(hash, sizeof hash, text, sizeof text);
    memcpy(&nonce, hash, 4);
    nonce |= 1;
    player_slot *known = find_player_by_nonce(nonce);
    if (!known) known = find_player_by_nonce(joining.nonce);  // joined with the old login before
    if (known && known->login_key != login_key) known = nullptr;
    for (size_t i = g_waiting.size(); i-- > 0;)
        if (same_addr(g_waiting[i].slot.addr, from)) g_waiting.erase(g_waiting.begin() + i);
    player_slot *here = find_player_by_addr(from);
    if (here && here != known) remove_player(*here, otp::RM_REPLACED);
    if (const ban_entry *ban = ban_match(ip_str(from), joining.name, key, login_key))
        return refuse(otp::RF_BANNED, ban_text(*ban), "banned (#" + std::to_string(ban->id) + ")");
    ready.slot.addr = from;
    ready.slot.nonce = nonce;
    ready.slot.name = joining.name;
    memcpy(ready.slot.login_public, joining.identity.key, sizeof ready.slot.login_public);
    memcpy(ready.slot.both, joining.both, sizeof ready.slot.both);
    ready.slot.secure = true;
    if (known) {
        send_welcome(from, known->id);
        move_session(*known, ready);
        return {};
    }
    static const uint8_t NO_PASSWORD[otp::AUTH_PASSWORD_SIZE] = {};
    const uint8_t *proof = memcmp(joining.identity.password, NO_PASSWORD, sizeof NO_PASSWORD) ? joining.identity.password : nullptr;
    if (!password_proof_ok(from, joining.both, joining.identity.key, proof, true, &why)) return refuse(otp::RF_PASSWORD, why, why);
    if (!allowlist_ok(key) && !allowlist_ok(login_key)) return refuse(otp::RF_KICKED, allowlist_refusal(key), "not on the allowlist");
    if (const removed_session *kicked = just_kicked(key)) return refuse(otp::RF_KICKED, kicked->reason, "was just kicked");
    if (g_max_per_ip && sessions_from(from) >= g_max_per_ip) return refuse(otp::RF_KICKED, "too many players from your address", "too many from this address");
    if (!plugins_join_request(joining.name, from, &why)) return refusal(otp::RF_KICKED, why);
    player_slot *slot = free_slot();
    if (!slot) return refuse(otp::RF_FULL, "", "full");
    ready.slot.id = new_id(ip_str(from), joining.name);
    *slot = std::move(ready.slot);
    slot->used = true;
    send_welcome(from, slot->id);
    admit(*slot);
    return {};
}
void waiting_tick() {
    uint64_t now = now_ms();
    for (size_t i = g_waiting.size(); i-- > 0;) {
        player_slot &slot = g_waiting[i].slot;
        if (now - slot.joined_ms < PROOF_TIMEOUT_MS) {
            // after 0.5, 1, 2 and 4 s. Not more: they may not be who sent the JOIN. A real client sends that again, too
            if (slot.challenges_sent < 5 && now - slot.last_challenge_ms >= CHALLENGE_AGAIN_MS << (slot.challenges_sent - 1)) send_challenge(slot);
            continue;
        }
        log_line("'%s' %s never proved a player key; dropped", slot.name.c_str(), addr_str(slot.addr));
        // still talking = a client without a key. Silent = still loading or gone: it joins again by itself, so don't refuse it.
        if (now - slot.last_receive_ms < 3000) refuse_text(slot.addr, otp::RF_KICKED, "this server needs a player key, update opentruck");
        g_waiting.erase(g_waiting.begin() + i);
    }
}

void on_join(const sockaddr_in &from, const uint8_t *body, int body_len) {
    if (body_len < (int)sizeof(otp::join_body)) return;
    otp::join_body join;
    memcpy(&join, body, sizeof join);
    plain_answers plain(from);
    if (join.proto != otp::VERSION) {
        uint8_t reason = otp::RF_VERSION;
        send_msg(from, otp::REFUSE, 0, &reason, 1);
        log_line("refused %s: protocol %u", addr_str(from), join.proto);
        return;
    }
    bool name_ok = join.name_len >= 1 && join.name_len <= otp::MAX_NAME && body_len >= (int)sizeof join + join.name_len;
    for (int i = 0; name_ok && i < join.name_len; i++) name_ok = body[sizeof join + i] >= 0x20 && body[sizeof join + i] != 0x7f;
    if (!name_ok) {
        uint8_t reason = otp::RF_NAME;
        send_msg(from, otp::REFUSE, 0, &reason, 1);
        log_line("refused %s: bad name", addr_str(from));
        return;
    }
    std::string name((const char *)body + sizeof join, join.name_len);
    int game_at = (int)sizeof join + join.name_len;  // older clients end at the name: ATS
    games::id_t game = body_len > game_at ? (games::id_t)body[game_at] : games::ATS;
    if (game != g_game) {
        uint8_t reason = otp::RF_GAME;
        send_msg(from, otp::REFUSE, 0, &reason, 1);
        log_line("refused %s '%s': plays %s, this server is %s", addr_str(from), name.c_str(), games::get(game).short_name,
                 games::get(g_game).short_name);
        return;
    }
    int flags_at = game_at + 1;
    uint8_t flags = body_len > flags_at ? body[flags_at] : 0, code;
    std::string password_reason;
    bool secure = (flags & otp::JF_SECURE) && secure_on();
    if (const ban_entry *ban = ban_match(ip_str(from), name)) {
        uint8_t refuse[2 + otp::MAX_SERVER_TEXT];
        send_msg(from, otp::REFUSE, 0, refuse, reason_body(refuse, otp::RF_BANNED, ban_text(*ban)));
        player_slot *player = find_player_by_nonce(join.nonce);
        // (after a ban edit by hand.) Anybody can send this JOIN in their name, so it has to be about them
        if (player && same_addr(player->addr, from) && ban_match(ip_str(player->addr), player->name)) kick_player(*player, otp::RM_BANNED, ban_text(*ban));
        log_line("refused %s '%s': banned (#%u)", addr_str(from), name.c_str(), ban->id);
        return;
    }
    if (secure) {
        if (password_join_ok(from, flags, &code, &password_reason)) {
            on_secure_join(from, body, body_len, flags_at + 1, secure_player{join.nonce, name, {}, {}});
        } else {
            log_line("refused %s '%s': %s", addr_str(from), name.c_str(), password_reason.c_str());
            refuse_text(from, code, password_reason);
        }
        return;
    }
    if (g_secure_only) {
        refuse_text(from, otp::RF_KICKED, "This server only takes the new login. Update opentruck to join it.");
        log_line("refused %s '%s': old login", addr_str(from), name.c_str());
        return;
    }
    for (auto &session : g_removed_sessions)
        if (session.kind == otp::RM_KICKED && (session.nonce == join.nonce || same_addr(session.addr, from)) &&
            now_ms() < session.until_ms) {
            uint8_t refuse[2 + otp::MAX_SERVER_TEXT];
            send_msg(from, otp::REFUSE, 0, refuse, reason_body(refuse, otp::RF_KICKED, session.reason));
            log_line("refused %s '%s': kicked %llu s ago", addr_str(from), name.c_str(),
                     (unsigned long long)((now_ms() - (session.until_ms - otp::KICK_REJOIN_MS)) / 1000));
            return;
        }

    player_slot *known = find_player_by_nonce(join.nonce), *here = find_player_by_addr(from);
    if (known && known->secure) return;       // a secure session only goes on with a secure login
    if (here && here != known) {  // another session on this address. The sender may be faked, so only once that one went quiet
        if (now_ms() - here->last_receive_ms < QUIET_MS) return;
        remove_player(*here, otp::RM_REPLACED);
    }
    if (!known) secure_forget(from);
    if (known && same_addr(known->addr, from)) {  // our WELCOME got lost
        player_slot *player = known;
        player->last_receive_ms = now_ms();
        send_welcome(from, player->id);
        if (player->key_id.empty()) send_challenge(*player);
        send_roster(*player);
        send_jobs(*player);
        return;
    }
    if (known && known->key_id.empty()) return;  // nothing to prove it with (--auth optional): joins again after the timeout
    for (auto &waiting : g_waiting)
        if ((g_auth_required || known) && waiting.slot.nonce == join.nonce && same_addr(waiting.slot.addr, from)) {  // the same
            send_welcome(from, waiting.slot.id);
            send_challenge(waiting.slot);
            return;
        }
    for (size_t i = g_waiting.size(); i-- > 0;)  // the same client again (new session or new port)
        if (same_addr(g_waiting[i].slot.addr, from) ||
            (g_waiting[i].slot.nonce == join.nonce && g_waiting[i].slot.addr.sin_addr.s_addr == from.sin_addr.s_addr))
            g_waiting.erase(g_waiting.begin() + i);
    if (g_max_per_ip && !known && sessions_from(from) >= g_max_per_ip) {
        refuse_text(from, otp::RF_KICKED, "too many players from your address");
        log_line("refused %s '%s': %d sessions from this address", addr_str(from), name.c_str(), g_max_per_ip);
        return;
    }
    player_slot joining;
    joining.addr = from;
    joining.nonce = join.nonce;
    joining.last_receive_ms = joining.joined_ms = now_ms();
    if (known) {  // from a new address: move_session() once the key is proven, until then the old one stays as it is
        joining.id = known->id;
        joining.name = known->name;
        send_welcome(from, joining.id);
        send_challenge(joining);
        wait_for_proof({joining, {}, 0, true});
        return;
    }
    if (!password_join_ok(from, flags, &code, &password_reason)) {
        log_line("refused %s '%s': %s", addr_str(from), name.c_str(), password_reason.c_str());
        refuse_text(from, code, password_reason);
        return;
    }
    std::string plugin_reason;
    if (!plugins_join_request(name, from, &plugin_reason)) {  // onJoinRequest (whitelists). RF_KICKED: today's
        uint8_t refuse[2 + otp::MAX_SERVER_TEXT];             // clients show its reason text and stop auto-connecting
        send_msg(from, otp::REFUSE, 0, refuse, reason_body(refuse, otp::RF_KICKED, plugin_reason));
        return;
    }
    player_slot *slot = free_slot();
    if (!slot) {
        refuse_full(from);
        return;
    }
    joining.id = new_id(ip_str(from), name);
    joining.name = name;
    send_welcome(from, joining.id);
    send_challenge(joining);
    if (g_auth_required) {
        wait_for_proof({joining, {}, 0, false});
        return;
    }
    *slot = joining;
    slot->used = true;
    admit(*slot);
}

// Relay a client packet to everyone else with header.player rewritten to the sender's id (sender seq kept).
void relay(player_slot &sender, uint8_t *packet, int len, uint64_t joined_since, bool (*wanted)(const player_slot &, const player_slot &)) {
    otp::header header;
    memcpy(&header, packet, sizeof header);
    header.player = sender.id;
    memcpy(packet, &header, sizeof header);
    for (auto &other : g_players)
        if (other.used && other.id != sender.id && other.joined_ms >= joined_since && (!wanted || wanted(sender, other))) {
            send_raw(other.addr, packet, len);
            sender.packets_relayed++;
        }
}

