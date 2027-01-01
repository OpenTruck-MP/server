# opentruck server

Run your own opentruck server for American Truck Simulator. It's one program for Windows or Linux, and it doesn't need the game installed.

It's in public beta. So far it has had two real PCs on it plus scripted players, and I don't know yet how it does with a full server.

## Build it on Windows

You need Visual Studio 2022 with the C++ workload, and CMake.

```powershell
git clone --recursive https://github.com/OpenTruck-MP/server
cd server
shared\tools\fetch_monocypher.ps1
shared\tools\fetch_luau.ps1
tools\build_server.ps1
```

You get `build\server\Release\opentruck_server.exe`.

## Build it on Linux

You need `g++`, `cmake`, `curl` and `python3`. My own server runs on Ubuntu. Install `libcurl4-openssl-dev` too if plugins should be able to use the web, it builds without it.

```sh
git clone --recursive https://github.com/OpenTruck-MP/server
cd server
bash tools/linux/server.sh build
```

You get `build/server/opentruck_server`. (`server.sh restart` and `run_server.sh` are for my own server, you don't need them.)

If CMake says `shared/ is empty`, run `git submodule update --init`.

## Run it

```
opentruck_server --bind 0.0.0.0 --name "My server"
```

The first start makes `server_config.toml` next to the server, you can put your settings in there instead.

Without `--bind` only your own PC can join. For players outside your network, forward UDP port 42870.

- `--traffic shared` gives everyone the same AI cars (still being tested, the default is no AI cars)
- `--prop-roles all` lets everyone place props (the default is only the owner and admin roles)
- `--game ets2` is for an ETS2 server (not tried in the game yet)

[Every option](https://opentruck.xyz/docs/server-options) is on the site.

## Admin page

It's at `http://127.0.0.1:42880/` on the server's PC. The token is in `admin_token.txt` next to the server.

It's plain HTTP, so keep it inside your network.

## Security

- With a new enough client the game traffic is encrypted and nobody can impersonate the player. Names and packet sizes can still be seen on the way. With older clients nothing is encrypted, and what others write in chat reaches them in the clear too.
- You can read everything on your own server, private messages too.
- The server makes `layouts/_server.key` on the first start. Players' games know your server by it, so keep it secret and keep a backup.
- `--auth secure` only lets in players with the new login. Without it, older clients can still join, and their login is weaker.
- `--allowlist on` only lets in the players you add. `--password` works on the server, but no released client can send one yet, so nobody could join.
- Players are recognised by a key their client makes, and they can't join without one. Roles and bans use it, but someone who deletes their key gets a new one.
- A player who made a recovery code can get their account back with a new key, and the lost or stolen key stops working. In the first 14 days after a player's first join with a code you have to allow it: `recovery` shows who asks, `recovery move` allows it. Check first that it's really them. `--recovery-wait` changes the 14 days.
- With `--staff-devices on` a role only counts on a PC you allowed, so somebody with a copy of an admin's key gets nothing. Join with your own PC first, then type `device` in the console: it shows who is waiting and what to type.

## Plugins

Copy plugins into a `plugins` folder next to the server. The ones I made are in the [plugins repo](https://github.com/OpenTruck-MP/plugins).

## Test it

The scripts in `tools/` need Python 3 and nothing else. These start their own server, so run them one at a time:

```
python tools/chat_test.py
python tools/mod_test.py
python tools/config_test.py
python tools/parked_test.py
python tools/truck_test.py
python tools/layout_test.py
python tools/attach_test.py
python tools/guard_test.py
python tools/password_test.py
python tools/secure_test.py
python tools/recovery_test.py
python tools/device_test.py
python tools/trailers_test.py
python tools/flood_test.py
python tools/ping_test.py
python tools/near_test.py
python tools/handover_test.py
python tools/info_test.py
python tools/fuzz_accessories.py server
python tools/zone_test.py
python tools/host_zone_test.py
python tools/zone_list_test.py
python tools/offer_test.py
python tools/store_test.py
python tools/db_test.py
python tools/money_test.py
python tools/permission_test.py
python tools/settings_test.py
python tools/time_test.py
python tools/bus_test.py
python tools/place_test.py
python tools/tick_test.py
python tools/http_test.py
```

`admin_test.py` and `prop_test.py` need a test server started with `--auth optional --prop-roles all`, the top of each file says how. `fake_client.py` is a fake player you can drive around.

## Uses

- [Luau](https://github.com/luau-lang/luau) and [LuaBridge3](https://github.com/kunitoki/LuaBridge3) for plugins
- [Monocypher](https://github.com/LoupVaillant/Monocypher) for player keys
- [SQLite](https://sqlite.org) for what plugins save (CMake downloads it)

## License

GPL v3, see [LICENSE](LICENSE).
