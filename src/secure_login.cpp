// The secure login (shared/secure.h, PROTOCOL.md "Secure login"): our lasting key, the logins that are under way, and the session
// of every address whose packets are sealed. What happens to a player once they are proven is in players.cpp. Single thread.
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <memory>
#include <unordered_map>
#include <unordered_set>

#include "server.h"
#include "hex.h"
#include "password.h"
#include "secure.h"

bool g_secure_only = false;

namespace {
constexpr char KEY_HEAD[] = "opentruck-server-key 1";
constexpr uint64_t COOKIE_MS = 60000, LOGIN_MS = 10000, LINGER_MS = otp::KICK_REJOIN_MS + 10000, AGAIN_MS = 250;
constexpr size_t MAX_LOGINS = 512, MAX_LOGINS_PER_IP = 16;
constexpr int MAX_BAD_AUTH = 10;

bool g_on = false;
uint8_t g_secret_key[64], g_public_key[32], g_cookie_key[32];
std::unordered_set<std::string> g_used_by;  // player keys that did a secure login here: the old one is closed for them

struct login {  // JOIN with a good cookie came, waiting for SECURE_AUTH
    sockaddr_in addr;
    uint8_t session_key[32];  // the client's
    secure_player player;
    uint8_t master[secure::HASH];
    struct hello_sent {
        otp::secure_hello_body body;
        uint8_t flags;  // otp::hello_flags
    } hello;
    uint64_t since_ms;
    int bad = 0;
};
static_assert(sizeof(login::hello_sent) == sizeof(otp::secure_hello_body) + 1, "no gap before the flags");
std::vector<login> g_logins;  // oldest first

struct peer {
    secure::session session;
    std::unique_ptr<secure::joiner> joiner;
    uint8_t auth_hash[32];  // of the SECURE_AUTH that made it, to know a repeat
    std::vector<uint8_t> refusal;
    bool confirmed = false;  // they know their player id, so they got our answer
    uint64_t last_ms = 0, last_answer_ms = 0;
};
std::unordered_map<uint64_t, peer> g_peers;  // by address
const sockaddr_in *g_plain_for;
uint32_t g_split_id;

uint64_t addr_id(const sockaddr_in &addr) { return (uint64_t)addr.sin_addr.s_addr << 16 | addr.sin_port; }
std::string key_path() { return g_layout_dir + OT_SLASH "_server.key"; }
std::string used_path() { return g_layout_dir + OT_SLASH "_secure_keys.txt"; }

void send_plain_msg(const sockaddr_in &to, uint8_t type, const void *body, int body_len) {
    uint8_t packet[otp::MAX_PACKET];
    int len = otp::write_header(packet, type, ++g_send_seq, 0);
    memcpy(packet + len, body, (size_t)body_len);
    send_plain(to, packet, len + body_len);
}

// The cookie needs no memory here: only we can make one, and it only fits this address, nonce and minute.
void make_cookie(const sockaddr_in &from, uint32_t nonce, uint64_t minute, uint8_t out[otp::COOKIE_SIZE]) {
    uint8_t text[4 + 2 + 4 + 8];
    memcpy(text, &from.sin_addr.s_addr, 4);
    memcpy(text + 4, &from.sin_port, 2);
    memcpy(text + 6, &nonce, 4);
    memcpy(text + 10, &minute, 8);
    crypto_blake2b_keyed(out, otp::COOKIE_SIZE, g_cookie_key, sizeof g_cookie_key, text, sizeof text);
}
bool cookie_ok(const sockaddr_in &from, uint32_t nonce, const uint8_t cookie[otp::COOKIE_SIZE]) {
    uint64_t minute = now_ms() / COOKIE_MS;
    for (uint64_t back = 0; back < 2 && back <= minute; back++) {
        uint8_t good[otp::COOKIE_SIZE];
        make_cookie(from, nonce, minute - back, good);
        if (!crypto_verify16(good, cookie)) return true;
    }
    return false;
}
void drop_login(size_t at) {
    crypto_wipe(g_logins[at].master, sizeof g_logins[at].master);
    g_logins.erase(g_logins.begin() + at);
}
void auth_hash(const uint8_t *body, int body_len, uint8_t out[32]) { crypto_blake2b(out, 32, body, (size_t)body_len); }

void used_load() {
    FILE *in = fopen(used_path().c_str(), "r");
    if (!in) return;
    char line[128], key[64];
    while (fgets(line, sizeof line, in))
        if (sscanf(line, "%63s", key) == 1 && key_id_ok(key)) g_used_by.insert(key);
    fclose(in);
}
void used_add(const std::string &key) {
    if (!g_used_by.insert(key).second) return;
    FILE *out = fopen(used_path().c_str(), "a");
    if (!out) {
        log_line("secure login: can't write %s, after a restart the old login works for key %s again", used_path().c_str(), key.c_str());
        return;
    }
    fprintf(out, "%s\n", key.c_str());
    fclose(out);
}
bool used_save() {
    std::string path = used_path(), next = path + ".new";
    FILE *out = fopen(next.c_str(), "w");
    if (!out) return false;
    for (auto &key : g_used_by) fprintf(out, "%s\n", key.c_str());
    bool ok = !ferror(out);
    ok = !fclose(out) && ok;
    return ok && MoveFileExA(next.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}
}  // namespace

// Clients remember this key, so it's never replaced by itself: a file we can't read stops the server.
bool secure_start() {
    plat_random(g_cookie_key, sizeof g_cookie_key);
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    uint8_t seed[32];
    std::string path = key_path();
    if (FILE *in = fopen(path.c_str(), "r")) {
        char head[64] = {}, digits[128] = {};
        bool ok = fgets(head, sizeof head, in) && fgets(digits, sizeof digits, in);
        fclose(in);
        head[strcspn(head, "\r\n")] = digits[strcspn(digits, "\r\n")] = 0;
        ok = ok && !strcmp(head, KEY_HEAD) && strlen(digits) == 64 && hex::decode(digits, 32, seed);
        crypto_wipe(digits, sizeof digits);
        if (!ok) {
            log_line("%s is damaged. Put it back from a backup: players' games know this server by it. Without a backup delete it, "
                     "then everyone who was here has to accept the new key", path.c_str());
            return false;
        }
    } else if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        log_line("can't read %s, it belongs to another account", path.c_str());
        return false;
    } else {
        char digits[65];
        plat_random(seed, sizeof seed);
        hex::encode(seed, 32, digits);
        bool ok = plat_write_secret(path, std::string(KEY_HEAD) + "\n" + digits + "\nKeep this file secret and keep a backup. Players' games know this server by it.\n");
        crypto_wipe(digits, sizeof digits);
        if (!ok) {
            crypto_wipe(seed, sizeof seed);
            log_line("secure login: off, can't write %s", path.c_str());
            return !g_secure_only;
        }
        log_line("secure login: made this server's key, %s. Keep a backup of it", path.c_str());
    }
    crypto_eddsa_key_pair(g_secret_key, g_public_key, seed);  // wipes seed
    g_on = true;
    used_load();
    log_line("secure login: on%s, server key %s", g_secure_only ? " and required" : "", secure_server_id().c_str());
    return true;
}
std::string secure_server_id() {
    char id[33] = "";
    uint8_t hash[32];
    crypto_blake2b(hash, sizeof hash, g_public_key, sizeof g_public_key);
    if (g_on) hex::encode(hash, 16, id);
    return id;
}
bool secure_on() { return g_on; }
bool secure_used_by(const std::string &key) { return g_used_by.count(key) != 0; }

plain_answers::plain_answers(const sockaddr_in &to) : addr(to) { g_plain_for = &addr; }
plain_answers::~plain_answers() { g_plain_for = nullptr; }

bool secure_send(const sockaddr_in &to, const uint8_t *packet, int len) {
    auto found = g_peers.find(addr_id(to));
    if (found == g_peers.end() || (g_plain_for && same_addr(*g_plain_for, to))) return false;
    secure::session &session = found->second.session;
    uint8_t sealed[otp::MAX_PACKET];
    if (len + otp::SEAL_SIZE <= otp::MAX_PACKET) {
        memcpy(sealed, packet, (size_t)len);
        if (int size = secure::seal(session, sealed, len)) send_plain(to, sealed, size);
        return true;
    }
    uint8_t parts[otp::MAX_SPLIT][otp::MAX_PACKET];
    int sizes[otp::MAX_SPLIT], count = secure::split(packet, len, ++g_split_id, g_send_seq + 1, parts, sizes);
    g_send_seq += (uint32_t)count;
    for (int i = 0; i < count; i++)
        if (int size = secure::seal(session, parts[i], sizes[i])) send_plain(to, parts[i], size);
    return true;
}
int secure_open(const sockaddr_in &from, uint8_t *packet, int len) {
    auto found = g_peers.find(addr_id(from));
    if (found == g_peers.end()) return -1;
    peer &sender = found->second;
    len = secure::open(sender.session, packet, len);
    if (!len) return 0;
    sender.last_ms = now_ms();
    otp::header header;
    memcpy(&header, packet, sizeof header);
    if (header.player) sender.confirmed = true;
    if (header.type != otp::SPLIT) return len;
    if (!sender.joiner) sender.joiner = std::make_unique<secure::joiner>();
    return sender.joiner->add(packet + otp::HEADER_SIZE, len - otp::HEADER_SIZE, packet);
}
void secure_forget(const sockaddr_in &addr) { g_peers.erase(addr_id(addr)); }

void on_secure_join(const sockaddr_in &from, const uint8_t *body, int body_len, int secure_at, const secure_player &player) {
    otp::secure_join join;
    if (body_len < secure_at + (int)sizeof join) return;
    memcpy(&join, body + secure_at, sizeof join);
    if (!cookie_ok(from, player.nonce, join.cookie)) {  // the answer is smaller than what they sent
        uint8_t cookie[otp::COOKIE_SIZE];
        make_cookie(from, player.nonce, now_ms() / COOKIE_MS, cookie);
        send_plain_msg(from, otp::SECURE_RETRY, cookie, sizeof cookie);
        return;
    }
    size_t from_ip = 0;
    for (size_t i = g_logins.size(); i-- > 0;) {
        login &known = g_logins[i];
        if (same_addr(known.addr, from)) {
            if (known.player.nonce == player.nonce && !memcmp(known.session_key, join.session_key, 32)) {  // our answer got lost
                send_plain_msg(from, otp::SECURE_HELLO, &known.hello, sizeof known.hello);
                return;
            }
            drop_login(i);
        } else {
            from_ip += known.addr.sin_addr.s_addr == from.sin_addr.s_addr;
        }
    }
    if (from_ip >= MAX_LOGINS_PER_IP) return;
    if (g_logins.size() >= MAX_LOGINS) drop_login(0);
    login next = {};
    next.addr = from;
    next.player = player;
    next.since_ms = now_ms();
    memcpy(next.session_key, join.session_key, 32);
    uint8_t secret[32];
    plat_random(secret, sizeof secret);
    crypto_x25519_public_key(next.hello.body.session_key, secret);
    memcpy(next.hello.body.server_key, g_public_key, 32);
    if (password_on()) {
        memcpy(next.hello.body.password_salt, password_salt(), sizeof next.hello.body.password_salt);
        next.hello.body.password_kb = password::SECURE_KB;
        next.hello.body.password_passes = password::SECURE_PASSES;
    }
    if (body[secure_at - 1] & otp::JF_ENCRYPT) next.hello.flags |= otp::HF_ENCRYPT;  // join_flags are right before secure_join
    const uint8_t *hello = (const uint8_t *)&next.hello;
    bool ok = secure::transcript(body, body_len, secure_at + (int)offsetof(otp::secure_join, cookie), hello + secure::HELLO_SIGNED,
                                 (int)sizeof next.hello - secure::HELLO_SIGNED, next.player.both);
    ok = ok && secure::shared_secret(secret, join.session_key, next.hello.body.session_key, true, next.player.both, next.master);
    crypto_wipe(secret, sizeof secret);
    if (!ok) return;
    secure::sign_hello(g_secret_key, next.player.both, next.hello.body.sig);
    send_plain_msg(from, otp::SECURE_HELLO, &next.hello, sizeof next.hello);
    g_logins.push_back(std::move(next));
}

void on_secure_auth(const sockaddr_in &from, const uint8_t *body, int body_len) {
    uint8_t hash[32];
    auth_hash(body, body_len, hash);
    if (auto known = g_peers.find(addr_id(from)); known != g_peers.end() && !memcmp(known->second.auth_hash, hash, 32)) {
        peer &again = known->second;  // our answer got lost
        if (again.confirmed || now_ms() - again.last_answer_ms < AGAIN_MS) return;
        again.last_answer_ms = now_ms();
        if (!again.refusal.empty()) send_msg(from, otp::REFUSE, 0, again.refusal.data(), (int)again.refusal.size());
        else if (player_slot *player = find_player_by_addr(from)) welcome_again(*player);
        return;
    }
    size_t at = 0;
    while (at < g_logins.size() && !same_addr(g_logins[at].addr, from)) at++;
    if (at == g_logins.size()) return;
    login &pending = g_logins[at];
    if (!secure::open_auth(pending.master, pending.player.both, body, body_len, &pending.player.identity)) {
        if (++pending.bad >= MAX_BAD_AUTH) drop_login(at);
        return;
    }
    peer fresh;
    bool encrypted = secure::hello_encrypts((const uint8_t *)&pending.hello, (int)sizeof pending.hello);
    secure::start(pending.master, pending.player.both, body, body_len, true, encrypted, &fresh.session);
    memcpy(fresh.auth_hash, hash, 32);
    fresh.last_ms = fresh.last_answer_ms = now_ms();
    secure_player player = pending.player;
    drop_login(at);
    g_peers[addr_id(from)] = std::move(fresh);
    uint8_t key_hash[32];
    char key_id[17];
    crypto_blake2b(key_hash, sizeof key_hash, player.identity.key, sizeof player.identity.key);
    hex::encode(key_hash, 8, key_id);
    std::vector<uint8_t> refusal = secure_proven(from, player, key_id);
    crypto_wipe(&player.identity, sizeof player.identity);
    if (refusal.empty()) {
        used_add(key_id);
        return;
    }
    send_msg(from, otp::REFUSE, 0, refusal.data(), (int)refusal.size());
    if (auto it = g_peers.find(addr_id(from)); it != g_peers.end()) it->second.refusal = std::move(refusal);
}

void secure_tick() {
    static uint64_t s_next_ms;
    uint64_t now = now_ms();
    if (now < s_next_ms) return;
    s_next_ms = now + 1000;
    while (!g_logins.empty() && now - g_logins[0].since_ms > LOGIN_MS) drop_login(0);
    // a session outlives its player for a while, to tell them again that they were kicked
    for (auto it = g_peers.begin(); it != g_peers.end();) {
        sockaddr_in addr = {};
        addr.sin_addr.s_addr = (decltype(addr.sin_addr.s_addr))(it->first >> 16);
        addr.sin_port = (uint16_t)it->first;
        it = now - it->second.last_ms > LINGER_MS && !find_player_by_addr(addr) ? g_peers.erase(it) : std::next(it);
    }
}

bool secure_cmd(const char *line) {  // secure | secure forget <key>
    char verb[16] = {}, sub[16] = {}, key[64] = {};
    int count = sscanf(line, "%15s %15s %63s", verb, sub, key);
    if (count < 1 || strcmp(verb, "secure")) return false;
    if (count == 1) {
        int on = 0, sealed = 0, encrypted = 0;
        for (auto &player : g_players) {
            on += player.used, sealed += player.used && player.secure;
            if (auto at = player.used ? g_peers.find(addr_id(player.addr)) : g_peers.end(); at != g_peers.end()) encrypted += at->second.session.encrypted;
        }
        log_line("secure login: %s, server key %s. %d of %d players use it, %d encrypted, the old one is closed for %zu keys",
                 !g_on ? "off" : g_secure_only ? "required" : "on", g_on ? secure_server_id().c_str() : "-", sealed, on, encrypted, g_used_by.size());
    } else if (count == 3 && !strcmp(sub, "forget")) {
        if (!g_used_by.erase(key)) log_line("cmd: key %s never used the secure login here", key);
        else if (!used_save()) log_line("cmd: can't write %s", used_path().c_str());
        else log_line("key %s may use the old login again, until its next secure one", key);
    } else {
        log_line("cmd: usage: secure | secure forget <key>");
    }
    return true;
}
