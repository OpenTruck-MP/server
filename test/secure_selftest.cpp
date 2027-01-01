// shared/secure.h: both sides against each other, and everything somebody in between could try. Exit code = failures.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <initializer_list>

#include "hex.h"
#include "recovery.h"
#include "secure.h"

static int g_failed;
static void check(bool ok, const char *what) {
    printf("%s %s\n", ok ? "ok    " : "FAILED", what);
    g_failed += !ok;
}
static void random_bytes(uint8_t *out, int size) {  // not random at all, it's a test
    for (int i = 0; i < size; i++) out[i] = (uint8_t)(rand() >> 4);
}
struct person {
    uint8_t secret[64], key[32], session_secret[32], session_key[32];
    person() {
        uint8_t seed[32];
        random_bytes(seed, 32);
        crypto_eddsa_key_pair(secret, key, seed);
        random_bytes(session_secret, 32);
        crypto_x25519_public_key(session_key, session_secret);
    }
};
struct exchange {  // one login, as the client and the server see it
    uint8_t join[89] = {}, hello[sizeof(otp::secure_hello_body)] = {};
    static constexpr int COOKIE_AT = 73;
    exchange(const person &client, const person &server) {
        random_bytes(join, 41);
        memcpy(join + 41, client.session_key, 32);
        memcpy(hello + 64, server.session_key, 32);
        memcpy(hello + 96, server.key, 32);
        uint8_t both[64];
        hash(both);
        secure::sign_hello(server.secret, both, hello);
    }
    void hash(uint8_t out[64]) const { secure::transcript(join, sizeof join, COOKIE_AT, hello + 64, sizeof hello - 64, out); }
};

static void test_login() {
    person client, server, other;
    exchange said(client, server);
    uint8_t both[64], again[64], ours[64], theirs[64], password[32] = {7}, auth[secure::AUTH_SIZE];
    said.hash(both);
    check(secure::hello_ok(server.key, both, said.hello), "the server's signature");
    memset(said.join + exchange::COOKIE_AT, 9, 16);
    said.hash(again);
    check(!memcmp(both, again, 64), "the cookie doesn't change the transcript");
    bool refused = true;
    for (int i = 0; i < exchange::COOKIE_AT; i++) {
        said.join[i] ^= 1;
        said.hash(again);
        refused = refused && !secure::hello_ok(server.key, again, said.hello);
        said.join[i] ^= 1;
    }
    for (int i = 64; i < (int)sizeof said.hello; i++) {
        said.hello[i] ^= 1;
        said.hash(again);
        refused = refused && !secure::hello_ok(server.key, again, said.hello);
        said.hello[i] ^= 1;
    }
    check(refused, "any changed byte in JOIN or SECURE_HELLO breaks the signature");
    check(secure::shared_secret(client.session_secret, client.session_key, server.session_key, false, both, ours) &&
              secure::shared_secret(server.session_secret, client.session_key, server.session_key, true, both, theirs) &&
              !memcmp(ours, theirs, 64),
          "both get the same secret");
    uint8_t zero[32] = {}, one[32] = {1}, unused[64];
    check(!secure::shared_secret(client.session_secret, client.session_key, zero, false, both, unused) &&
              !secure::shared_secret(client.session_secret, client.session_key, one, false, both, unused),
          "keys with a known result are refused");
    secure::make_auth(ours, both, client.secret, client.key, password, auth);
    otp::secure_identity identity;
    check(secure::open_auth(theirs, both, auth, sizeof auth, &identity) && !memcmp(identity.key, client.key, 32) && identity.password[0] == 7,
          "the server reads who it is");
    bool all = true;
    for (int i = 0; i < (int)sizeof auth; i++) {
        auth[i] ^= 0x10;
        all = all && !secure::open_auth(theirs, both, auth, sizeof auth, &identity);
        auth[i] ^= 0x10;
    }
    for (int len = 0; len < (int)sizeof auth; len++) all = all && !secure::open_auth(theirs, both, auth, len, &identity);
    check(all, "a changed or cut SECURE_AUTH is refused");
    // a bad server passes the login on to another one: it has to make its own session there
    exchange elsewhere(client, other);
    uint8_t both_other[64], secret_other[64];
    elsewhere.hash(both_other);
    secure::shared_secret(client.session_secret, client.session_key, other.session_key, false, both_other, secret_other);
    check(!secure::open_auth(secret_other, both_other, auth, sizeof auth, &identity), "a login for one server is worth nothing at another");
    uint8_t key[32], nonce[24] = {}, moved[secure::AUTH_SIZE];
    bool read = secure::open_auth(theirs, both, auth, sizeof auth, &identity);
    secure::derive(secret_other, "client auth", nullptr, 0, key);
    crypto_aead_lock(moved + 16, moved, key, nonce, both_other, 64, (const uint8_t *)&identity, sizeof identity);
    check(read && !secure::open_auth(secret_other, both_other, moved, sizeof moved, &identity), "also when it is encrypted again");
}

static void test_packets(bool encrypted) {
    printf("%s:\n", encrypted ? "encrypted" : "not encrypted");
    uint8_t master[64], both[64], auth[10] = {1}, packet[otp::MAX_PACKET], copy[otp::MAX_PACKET];
    random_bytes(master, 64);
    random_bytes(both, 64);
    secure::session client, server, other;
    secure::start(master, both, auth, sizeof auth, false, encrypted, &client);
    secure::start(master, both, auth, sizeof auth, true, encrypted, &server);
    secure::session wrong_way;
    secure::start(master, both, auth, sizeof auth, true, !encrypted, &wrong_way);
    auth[0] = 2;
    secure::start(master, both, auth, sizeof auth, true, encrypted, &other);
    memset(packet, 3, sizeof packet);
    int body = otp::write_header(packet, otp::STATE, 5, 1) + 73;
    uint8_t before[otp::MAX_PACKET], sealed[otp::MAX_PACKET];
    memcpy(before, packet, sizeof before);
    int len = secure::seal(client, packet, body), same = 0;
    memcpy(sealed, packet, sizeof sealed);
    for (int i = otp::HEADER_SIZE; i < body; i++) same += packet[i] == before[i];
    check(!memcmp(packet, before, otp::HEADER_SIZE) && (encrypted ? same < 5 : same == 73), "what can be read on the way");
    check(!secure::open(wrong_way, packet, len), "the other kind isn't taken");
    check(len == body + 20 && !secure::open(other, packet, len), "another login has other keys");
    check(!secure::open(client, packet, len), "a packet can't be sent back to who made it");
    bool all = true;
    for (int i = 0; i < len; i++) {
        packet[i] ^= 4;
        all = all && !secure::open(server, packet, len);
        packet[i] ^= 4;
    }
    for (int cut = 0; cut < len; cut++) all = all && !secure::open(server, packet, cut);
    check(all && !memcmp(packet, sealed, sizeof sealed), "a changed or cut packet is refused and left alone");
    check(secure::open(server, packet, len) == body && !memcmp(packet, before, (size_t)body), "the packet itself is fine");
    check(!secure::open(server, sealed, len), "but only once");
    bool sizes_ok = true;
    for (int size = otp::HEADER_SIZE; size <= otp::MAX_PACKET; size++) {
        random_bytes(packet, sizeof packet);
        memcpy(before, packet, sizeof before);
        int out = secure::seal(client, packet, size);
        sizes_ok = sizes_ok && (size > otp::MAX_PACKET - otp::SEAL_SIZE ? !out && !memcmp(packet, before, sizeof before)
                                                                       : secure::open(server, packet, out) == size && !memcmp(packet, before, (size_t)size));
    }
    check(sizes_ok && !secure::seal(client, packet, otp::HEADER_SIZE - 1), "every size, and none that doesn't fit");
    // out of order, with gaps, everything twice
    static uint8_t sent[6000][64];
    static int sizes[6000];
    for (int i = 0; i < 6000; i++) sizes[i] = secure::seal(client, sent[i], otp::write_header(sent[i], otp::KEEPALIVE, (uint32_t)i, 0));
    int opened = 0, repeats = 0;
    static uint8_t again[6000][64];
    memcpy(again, sent, sizeof again);
    for (int block = 0; block < 6000; block += 500)
        for (int i = 499; i >= 0; i--) {
            opened += secure::open(server, sent[block + i], sizes[block + i]) > 0;
            repeats += secure::open(server, again[block + i], sizes[block + i]) > 0;
        }
    check(opened == 6000 && !repeats, "packets that overtake each other are fine, repeats aren't");
    repeats = 0;
    for (int i = 0; i < 6000; i++) repeats += secure::open(server, again[i], sizes[i]) > 0;
    check(!repeats, "none of them works later either");
    constexpr int WINDOW = secure::replay_window::WINDOW;
    secure::replay_window window;
    window.mark(10);
    window.mark(10 + WINDOW - 1);
    check(!window.fresh(10) && window.fresh(11) && !window.fresh(9) && !window.fresh(0), "the edges of the window");
    window.mark(10 + WINDOW);
    check(!window.fresh(10) && window.fresh(11) && !window.fresh(10 + WINDOW - 1), "it moves on by one");
    window.mark(1000000);
    check(window.fresh(999999) && !window.fresh(1000000) && !window.fresh(1000), "and jumps");
    client.out.next = 0xffffffff;
    check(secure::seal(client, packet, body) && !secure::seal(client, packet, body), "no counter twice after 4 billion packets");
    // full packets in two parts
    random_bytes(packet, sizeof packet);
    otp::write_header(packet, otp::TRAFFIC_LANE, 9, 3);
    static uint8_t parts[2][otp::MAX_PACKET];
    int part_len[2];
    bool good = true;
    static secure::joiner joiner;
    for (int size = otp::MAX_PACKET - 19; size <= otp::MAX_PACKET; size++) {
        secure::split(packet, size, (uint32_t)size, 1, parts, part_len);
        good = good && part_len[0] + 20 <= otp::MAX_PACKET && part_len[1] + 20 <= otp::MAX_PACKET;
        int first = size & 1;
        for (int twice = 0; twice < 2; twice++) good = good && !joiner.add(parts[first] + 12, part_len[first] - 12, copy);
        good = good && joiner.add(parts[!first] + 12, part_len[!first] - 12, copy) == size && !memcmp(copy, packet, (size_t)size);
    }
    check(good, "a full packet in two parts");
    int came_out = 0;
    for (int i = 0; i < 200000; i++) {
        static uint8_t junk[otp::MAX_PACKET];
        random_bytes(junk, 20);
        junk[0] &= 3, junk[1] = junk[2] = junk[3] = 0, junk[4] &= 1, junk[5] = 2;
        came_out += joiner.add(junk, rand() % otp::MAX_PACKET, copy) > 0;
    }
    check(!came_out, "junk parts");
}

static void test_vector() {  // made with tools/otsecure.py, which is written from PROTOCOL.md
    uint8_t master[64], both[64], auth[10], packet[64], good[64];
    for (int i = 0; i < 64; i++) master[i] = (uint8_t)i, both[i] = (uint8_t)(i * 3);
    memset(auth, 9, sizeof auth);
    for (bool encrypted : {true, false}) {
        secure::session client;
        secure::start(master, both, auth, sizeof auth, false, encrypted, &client);
        client.out.next = 0x01020304;
        int len = otp::write_header(packet, otp::CHAT_SEND, 7, 2);
        memcpy(packet + len, "hello there", 11);
        len = secure::seal(client, packet, len + 11);
        hex::decode(encrypted ? "4f5401600700000002000000d7ecf3d46ba09778136c7f04030201b4ad4fbd368d07b0303ce6c419a841ef" : "4f540160070000000200000068656c6c6f20746865726504030201bd70b52fa13d0d5ddf0dd0b5faebd2ab", 43, good);
        check(len == 43 && !memcmp(packet, good, 43), encrypted ? "the same bytes as the Python one, encrypted" : "and not encrypted");
    }
}

static void test_recovery() {
    uint8_t code[recovery::CODE_BYTES], back[recovery::CODE_BYTES], seed[32], secret[64], key[32], good_sig[64], good_key[32];
    char text[recovery::CODE_TEXT], typed[80];
    for (int i = 0; i < recovery::CODE_BYTES; i++) code[i] = (uint8_t)i;
    memset(seed, 7, sizeof seed);
    crypto_eddsa_key_pair(secret, key, seed);
    recovery::code_text(code, text);
    otp::recovery_set_body body;
    recovery::vouch(code, key, 1700000000, &body);
    // made with tools/otsecure.py
    hex::decode("c4379ec157cfe9088997fd4147c8ba547cdb4f869ca46ff0e93056b8a8360de2", 32, good_key);
    hex::decode("3370776db027bc84a083fcd5f2798c91be71da5a9e6ea06f5244f9dc5c418659"
                "c4fd8a718e63aec059934fa6035ad1a79e74a8104e3c86d164114483cf46ff0e", 64, good_sig);
    check(!strcmp(text, "000G-40R4-0M30-E209-185G-R38E-1W81-24GK-7Y3Q"), "recovery: the code as text");
    check(!memcmp(body.recovery_key, good_key, 32) && !memcmp(body.sig, good_sig, 64) && recovery::good(body, key), "recovery: key and statement");
    bool ok = true;
    for (int i = 0; i < (int)sizeof body; i++) {
        ((uint8_t *)&body)[i] ^= 1;
        ok = ok && !recovery::good(body, key);
        ((uint8_t *)&body)[i] ^= 1;
    }
    key[3] ^= 1;
    check(ok && !recovery::good(body, key), "recovery: a changed statement, or for another player key");
    int let_through = 0;
    ok = true;
    for (int n = 0; n < 2000; n++) {
        random_bytes(code, sizeof code);
        recovery::code_text(code, text);
        snprintf(typed, sizeof typed, "  %s\n", text);
        for (char *c = typed; *c; c++) *c = *c == '0' ? 'o' : *c == '1' ? 'l' : *c == '-' && n % 2 ? ' ' : *c >= 'A' && *c <= 'Z' && n % 3 ? (char)(*c + 32) : *c;
        ok = ok && recovery::code_read(typed, back) && !memcmp(code, back, sizeof code);
        char &digit = text[n % 9 * 5 + n % 4], was = digit;
        digit = was == 'Z' ? 'A' : 'Z';
        let_through += recovery::code_read(text, back);
        digit = was;
        text[43] = 0;
        ok = ok && !recovery::code_read(text, back);
    }
    check(ok, "recovery: typed codes, in small letters and with O and L, and one that's too short");
    check(!let_through, "recovery: a typo is noticed");
    check(!recovery::code_read("", back) && !recovery::code_read("U", back) && !recovery::code_read("\xff\xfe", back), "recovery: junk");
}

int main() {
    test_login();
    test_packets(true);
    test_packets(false);
    test_vector();
    test_recovery();
    printf("%d failed\n", g_failed);
    return g_failed;
}
