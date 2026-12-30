// The command line and server_config.toml (options.cpp), for main.cpp. What other files need goes into their own globals.
#pragma once
#include <stdint.h>
#include <string>

struct server_options {
    std::string bind = "127.0.0.1", http = "127.0.0.1:42880", admin_token;
    std::string plugins, companies, cmd;  // "" = next to the exe
    int port, max_players = 32;
    uint32_t timeout_ms;
    double start_secs = -1;  // --time, -1 = the first player's clock
    float rate = 20;         // --rate: 20 = the game on open roads (3 in its cities)
    int weather = -1;        // --weather: 0 clear, 1 rain, -1 rolled
    std::string note;        // for the log: what came from the file
};
constexpr float MAX_TIME_RATE = 100.0f;
std::string exe_dir();  // with a slash at the end
int options_parse(int argc, char **argv, server_options *out);  // -1 = start, else the exit code (it said why)
