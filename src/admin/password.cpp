// Server password (--password, docs/04 "Server password"). The check itself is shared/password.h: we send a salt with the key
// challenge and the client's AUTH_PROOF ends with a proof that it knows the password. Wrong ones are counted per address.
#include <string.h>

#include <map>

#include "../server.h"
#include "hex.h"
#include "password.h"

static bool g_on = false;
static uint8_t g_salt[otp::AUTH_SALT_SIZE], g_key[password::KEY_SIZE];  // the password itself isn't kept

namespace {
constexpr int MAX_WRONG = 5;
constexpr uint64_t WRONG_MS = 10 * 60000;
struct attempts {
    int wrong = 0;
    uint64_t until_ms = 0;  // forgotten then; with MAX_WRONG, closed until then
};
std::map<std::string, attempts> g_attempts;  // by address

bool locked(const std::string &ip) {
    auto found = g_attempts.find(ip);
    return found != g_attempts.end() && found->second.wrong >= MAX_WRONG && now_ms() < found->second.until_ms;
}
std::string locked_text(const std::string &ip) {
    int minutes = (int)((g_attempts[ip].until_ms - now_ms() + 59999) / 60000);
    return "Too many wrong passwords. Try again in " + std::to_string(minutes) + (minutes == 1 ? " minute." : " minutes.");
}
}  // namespace

bool password_set(const std::string &text) {
    if (!password::text_ok(text)) return false;
    for (int i = 0; i < otp::AUTH_SALT_SIZE; i += 4) {
        uint32_t random = plat_random_u32();
        memcpy(g_salt + i, &random, 4);
    }
    password::make_key(text, g_salt, g_key);
    g_on = true;
    return true;
}
bool password_on() { return g_on; }
const uint8_t *password_salt() { return g_salt; }

bool password_join_ok(const sockaddr_in &from, uint8_t join_flags, uint8_t *code, std::string *reason) {
    if (!g_on) return true;
    if (!(join_flags & otp::JF_PASSWORD)) {
        *code = otp::RF_KICKED;  // the only one with a text that older clients show
        *reason = "This server has a password. Update opentruck to join it.";
        return false;
    }
    *code = otp::RF_PASSWORD;
    if (!locked(ip_str(from))) return true;
    *reason = locked_text(ip_str(from));
    return false;
}
bool password_proof_ok(const player_slot &player, const uint8_t *body, int body_len, std::string *reason) {
    if (!g_on) return true;
    std::string ip = ip_str(player.addr);
    if (locked(ip)) {  // several were waiting at the same time
        *reason = locked_text(ip);
        return false;
    }
    if (body_len < (int)sizeof(otp::auth_proof_body) + otp::AUTH_PASSWORD_SIZE) {
        *reason = "This server has a password.";
        return false;
    }
    uint8_t want[otp::AUTH_PASSWORD_SIZE];
    password::make_proof(g_key, player.challenge, body, want);  // body starts with the player key
    if (!crypto_verify32(want, body + sizeof(otp::auth_proof_body))) return true;
    attempts &tries = g_attempts[ip];
    if (now_ms() >= tries.until_ms) tries.wrong = 0;
    tries.wrong++;
    tries.until_ms = now_ms() + WRONG_MS;
    *reason = tries.wrong >= MAX_WRONG ? locked_text(ip) : "Wrong password.";
    return false;
}
void password_tick() {
    static uint64_t s_next_ms;
    uint64_t now = now_ms();
    if (now < s_next_ms) return;
    s_next_ms = now + 10000;
    for (auto it = g_attempts.begin(); it != g_attempts.end();) it = now >= it->second.until_ms ? g_attempts.erase(it) : std::next(it);
}

int password_key_print(const char *text, const char *salt_hex) {  // tools/password_test.py: Python has no Argon2
    uint8_t salt[otp::AUTH_SALT_SIZE], key[password::KEY_SIZE];
    if (strlen(salt_hex) != sizeof salt * 2 || !hex::decode(salt_hex, sizeof salt, salt)) return 2;
    password::make_key(text, salt, key);
    for (uint8_t byte : key) printf("%02x", byte);
    return 0;
}
