// Ground raycasts for plugins (docs/18 "Raycast"): the server has no world geometry, so it asks the player nearest the spot
// (only a game near it has that physics loaded) with RAYCAST and gets RAYCAST_HIT back. Resent while unanswered, failed
// after RAY_TIMEOUT_MS. Callbacks run from the server loop (never inside a plugin call). Single thread.
#include <math.h>
#include <string.h>

#include "server.h"

namespace {
constexpr double RAY_RANGE = 1000;  // metres (x/z) from the asked player: farther, their game may not have it loaded
constexpr uint64_t RAY_RESEND_MS = 400, RAY_TIMEOUT_MS = 2000;
struct ray_request {
    otp::raycast_body body;
    uint16_t player;
    uint32_t nonce;
    uint64_t sent_ms, deadline_ms;
    std::function<void(const ray_result &)> done;
};
std::vector<ray_request> g_rays;
uint32_t g_next_ray = 1;
constexpr int MAX_ASKS_PER_PLAYER = 4;  // RAY_ASKs in flight per client (a `tp` sends one, resent at most twice)
}  // namespace

uint32_t raycast_request(double x, double z, double top, float len, std::function<void(const ray_result &)> done,
                         std::string *err) {
    if (!isfinite(x) || !isfinite(z)) {
        *err = "x and z must be numbers";
        return 0;
    }
    player_slot *best = nullptr;
    double best_dist = RAY_RANGE;
    for (auto &player : g_players) {
        if (!player.used || !player.have_state) continue;
        double dist = hypot(player.pos[0] - x, player.pos[2] - z);
        if (dist <= best_dist) {
            best = &player;
            best_dist = dist;
        }
    }
    if (!best) {
        *err = "no player within 1000 m of that spot (only their game has the world loaded there)";
        return 0;
    }
    if (!isfinite(top)) top = best->pos[1] + 200;  // well above anything near them
    if (!(len > 0)) len = 600;
    if (len > otp::MAX_RAY_LEN) len = otp::MAX_RAY_LEN;
    ray_request request = {{g_next_ray++, x, top, z, len}, best->id, best->nonce, now_ms(), now_ms() + RAY_TIMEOUT_MS, done};
    send_msg(best->addr, otp::RAYCAST, 0, &request.body, sizeof request.body);
    g_rays.push_back(request);
    return request.body.req;
}

void on_raycast_hit(player_slot &sender, const uint8_t *body, int body_len) {
    otp::raycast_hit_body reply;
    if (body_len < (int)sizeof reply) return;
    memcpy(&reply, body, sizeof reply);
    for (size_t i = 0; i < g_rays.size(); i++) {
        if (g_rays[i].body.req != reply.req || g_rays[i].player != sender.id || g_rays[i].nonce != sender.nonce) continue;
        ray_request request = std::move(g_rays[i]);
        g_rays.erase(g_rays.begin() + i);
        ray_result result = {};
        result.ok = true;
        result.hit = reply.hit && isfinite(reply.y);
        result.y = reply.y;
        memcpy(result.normal, reply.normal, sizeof result.normal);
        result.by = sender.id;
        request.done(result);
        return;
    }
}

// RAY_ASK: a client's own ground ray (a far `tp` target, docs/18 "Raycast"), cast by the player nearest the spot; the answer goes
// back as RAY_ANSWER with the client's req (hit RAY_FAILED when nobody is near or nobody answered).
void on_ray_ask(player_slot &sender, const uint8_t *body, int body_len) {
    otp::raycast_body ask;
    if (body_len < (int)sizeof ask) return;
    memcpy(&ask, body, sizeof ask);
    if (!isfinite(ask.x) || !isfinite(ask.top) || !isfinite(ask.z) || !(ask.len > 0 && ask.len <= otp::MAX_RAY_LEN)) return;
    static std::vector<std::pair<uint16_t, int>> in_flight;  // (player id, asks waiting)
    auto count = [](uint16_t id) -> int & {
        for (auto &entry : in_flight)
            if (entry.first == id) return entry.second;
        in_flight.push_back({id, 0});
        return in_flight.back().second;
    };
    if (count(sender.id) >= MAX_ASKS_PER_PLAYER) return;
    uint16_t asker = sender.id;
    uint32_t nonce = sender.nonce, req = ask.req;
    auto answer = [asker, nonce, req](const ray_result &result) {
        for (auto &entry : in_flight)
            if (entry.first == asker && entry.second > 0) entry.second--;
        player_slot *player = find_player(asker);
        if (!player || player->nonce != nonce) return;
        otp::raycast_hit_body reply = {req, (uint8_t)(!result.ok ? otp::RAY_FAILED : result.hit ? 1 : 0), result.y, {0, 1, 0}};
        memcpy(reply.normal, result.normal, sizeof reply.normal);
        send_msg(player->addr, otp::RAY_ANSWER, 0, &reply, sizeof reply);
    };
    std::string err;
    count(asker)++;
    if (!raycast_request(ask.x, ask.z, ask.top, ask.len, answer, &err)) {
        ray_result failed;
        failed.err = err;
        answer(failed);
    }
}

void raycast_tick() {  // 100 ms: resend, time out
    uint64_t now = now_ms();
    for (size_t i = 0; i < g_rays.size();) {
        ray_request &request = g_rays[i];
        player_slot *player = find_player(request.player);
        bool gone = !player || player->nonce != request.nonce;
        if (gone || now >= request.deadline_ms) {
            ray_request failed = std::move(request);
            g_rays.erase(g_rays.begin() + i);
            ray_result result = {};
            result.err = gone ? "the player asked left" : "no answer (their client may be older than this server)";
            failed.done(result);
            continue;
        }
        if (now - request.sent_ms >= RAY_RESEND_MS) {
            request.sent_ms = now;
            send_msg(player->addr, otp::RAYCAST, 0, &request.body, sizeof request.body);
        }
        i++;
    }
}
