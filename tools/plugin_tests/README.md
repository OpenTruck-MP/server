# Plugin sandbox tests

Test plugins for the server plugin host (docs/18). Not for a live server. Run a test server with this folder plus the
example plugin (the plugins repo cloned next to this one):

    xcopy /e /i ..\plugins\welcome tools\plugin_tests\welcome   (or copy by hand; welcome\ is gitignored here)
    build\server\Release\opentruck_server.exe --port 42990 --http off --plugins tools\plugin_tests

| Plugin | Expect in the server log |
|---|---|
| bad_toml | `failed: plugin.toml line 3: bad value 'oops'` |
| cpu_hog | nil sandbox globals, "can write builtins? false", three `cpu budget exceeded (50 ms)` errors, then `disabled` |
| mem_hog | `memory bomb: false not enough memory`, then `still alive` |
| tick_error | three `boom on tick` errors, then `disabled` |
| requires | `util same: true consts same: true answer: 42 dir module: lib/init`, then five `refused ... true` lines |
| world | `post ok: <id> nil`, `bad post: nil bad job ...`, `missing field: false ...`, a forced roll to rain then one to clear, `pause`/`resume` with `--pause-every`, `positions: ... set without claim: false` |
| contact | Two `line` fake players with `--drive` heading at a parked one: `warning: A -> P gap ... throttle 1.00` once each, `contact: ...` for the one that doesn't brake, none for the one that brakes (`--brake-at`); `inputs: ... has true` lines while they drive |
| props | `plain: 1 saved: 2`, `layout before load: nil ... not loaded`, errors for a bad model/light/layout, `get: ... 90 default props false`; with a fake client: `attached to A`, `detach: true`, `unloadLayout: 1` |
| raycast | run with `fake_client.py idle --center 100,50,200`: `nobody near: false`, `hit y 49 normal y 1 by 1`, `short ray: nil no ground there`, `grounded prop y: 49.25` |
| kicker | require outside the plugin refused; a `kickme*` player is kicked; the leave event runs after the join handler |
