// Server-rolled weather (docs/08): bad (rain) with g_rain_chance per roll; rain lasts 5..15 min, clear 15..45 min (real
// time). Each roll also picks a new sky seed. A plugin can change a roll (onWeatherRoll) or set the weather (ot.weather.set, docs/18). Single thread.
#include <stdio.h>
#include <string.h>

#include "server.h"

float g_rain_chance = 0.3f;
static uint8_t g_weather_bad, g_weather_seq;
static uint64_t g_weather_next_roll_ms;
static uint32_t g_rng_state = (uint32_t)GetTickCount64() * 2654435761u + 12345;
float random_unit() {  // xorshift32, 0..1
    g_rng_state ^= g_rng_state << 13;
    g_rng_state ^= g_rng_state >> 17;
    g_rng_state ^= g_rng_state << 5;
    return (g_rng_state >> 8) / 16777216.0f;
}
float weather_native_minutes(bool rain) { return rain ? 5 + 10 * random_unit() : 15 + 30 * random_unit(); }

// The sky: clouds and light come from a variant per sun keyframe, rolled by each game with its own RNG. A new seed per roll
// makes every client roll the same variants (docs/08 "Sky"); the flag is the reroll's day flag (7 of the game's 32 days).
static otp::weather_sky g_sky;
static void sky_roll() {
    g_sky.seed = (uint32_t)(random_unit() * 16777216.0f) << 8 ^ (uint32_t)(random_unit() * 256.0f);
    g_sky.flag = random_unit() < 7 / 32.0f;
}

void send_weather(const sockaddr_in &to) {
    struct {
        otp::weather_body weather;
        otp::weather_sky sky;
    } body = {{g_weather_bad, g_weather_seq, (float)weather_seconds_left()}, g_sky};
    static_assert(sizeof body == sizeof(otp::weather_body) + sizeof(otp::weather_sky), "packed");
    send_msg(to, otp::WEATHER, 0, &body, sizeof body);
}
void weather_set(bool rain, float minutes, const char *why) {
    if (!(minutes > 0)) minutes = weather_native_minutes(rain);
    if (minutes > 24 * 60) minutes = 24 * 60;
    g_weather_bad = rain;
    g_weather_seq++;
    g_weather_next_roll_ms = now_ms() + (uint64_t)(minutes * 60000);
    sky_roll();
    log_line("weather: %s for %.1f min (%s), sky %08x%s", rain ? "rain" : "clear", minutes, why, g_sky.seed,
             g_sky.flag ? " flag" : "");
    for (auto &player : g_players)
        if (player.used) send_weather(player.addr);
}
bool weather_rain() { return g_weather_bad != 0; }
double weather_seconds_left() {
    uint64_t now = now_ms();
    return g_weather_next_roll_ms > now ? (g_weather_next_roll_ms - now) / 1000.0 : 0;
}
bool weather_tick() {  // true = a roll happened
    if (now_ms() < g_weather_next_roll_ms) return false;
    bool rain = random_unit() < g_rain_chance;
    float minutes = weather_native_minutes(rain);
    const char *why = plugins_weather_roll(&rain, &minutes) ? "roll, plugin" : "roll";
    weather_set(rain, minutes, why);
    return true;
}
// server_cmd.txt: weather [rain|clear [minutes]] | weather chance <0..1>. false = not ours
bool weather_cmd(const char *line) {
    char verb[16] = {}, what[16] = {};
    float value = 0;
    int count = sscanf(line, "%15s %15s %f", verb, what, &value);
    if (strcmp(verb, "weather")) return false;
    if (count >= 2 && (!strcmp(what, "rain") || !strcmp(what, "clear"))) {
        weather_set(what[0] == 'r', count >= 3 ? value : 0, "admin");
    } else if (count >= 3 && !strcmp(what, "chance") && value >= 0 && value <= 1) {
        g_rain_chance = value;
        log_line("weather: rain chance per roll %.2f", g_rain_chance);
    } else if (count >= 2) {
        log_line("cmd: usage: weather [rain|clear [minutes]] | weather chance <0..1>");
    } else {
        log_line("weather: %s, next roll in %.1f min, rain chance %.2f", g_weather_bad ? "rain" : "clear",
                 weather_seconds_left() / 60, g_rain_chance);
    }
    return true;
}
