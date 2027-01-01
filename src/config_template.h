// The server_config.toml a server makes when it has none (options.cpp fills in @BIND@ and @NAME@). tools/config_test.py starts
// a server with every line in it switched on.
#pragma once

static const char *const CONFIG_TEMPLATE = R"TOML(# Settings for this opentruck server. Restart it after you change something.
# Take the # away in front of a line to use it. The lines with a # are examples, not always the default.
# What each one does: https://opentruck.xyz/docs/server-options

# "0.0.0.0" = everyone can reach it, "127.0.0.1" = only this PC
bind = @BIND@
name = @NAME@

# port = 42870
# description = "Convoys every evening at 20:00"
# freeroam, convoy, company or roleplay
# mode = "freeroam"
# max = 16
# "ats" or "ets2"
# game = "ats"

# Who gets in, and what they can do
# allowlist = true
# max-per-ip = 4
# New players are ghosts and can't place props until they have driven this many hours here
# guest-hours = 3
# opentruck.xyz/map shows your server, also with an allowlist. "minimal" shows only how many are on, false nothing
# public-map = false
# Show an address there too, so people can join. Nothing is shown without this line
# map-address = "play.example.com:42870"
# Show new zones on that map. You can change it for each zone with: zone map <name> on|off
# zones-on-map = true
# prop-roles = ["owner", "admin"]

# Time and weather
# time = "08:00"
# rate = 20
# weather = "clear"
# rain-chance = 0.3

# AI cars: "off", "local", "auto" or "shared"
# traffic = "local"

# Game settings that are the same for everyone. Leave one out and players keep their own
# fatigue = false
# fines = true
# fuel = true
# In km/h, or like "65mph"
# speed-limit = 90
# How much AI traffic, 0 to 10
# traffic-density = 5
# The game's own job offers. With false the lists only have jobs from this server (job board, plugins)
# game-jobs = false

# How often players send their position, per second
# hz = 20
# Trucks that stand still are passed on less often. false = always all of it
# slow-parked = false
# Also trucks further apart than this many metres. 0 = always all of it
# near = 3000

# The admin page, false turns it off
# http = "127.0.0.1:42880"
# plugins = "plugins"
# layouts = "layouts"
# verbose = true
)TOML";
