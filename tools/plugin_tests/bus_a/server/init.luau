-- ot.plugins test (docs/18 "Plugins and each other"), run by tools/bus_test.py, which reads these log lines.
local ot = require("@opentruck")
local plugins = ot.plugins

local function check(ok: boolean, what: string)
    ot.log(if ok then "PASS" else "FAIL", what)
end
local function refused(what: string, want: string, ok: boolean, ...: any)
    local why = tostring((...))
    check(not ok and string.find(why, want, 1, true) ~= nil, `{what}: {why}`)
end

plugins.provide("hello", function()
    return "hi"
end)
ot.onLoad(function()
    refused("a plugin that loads later", "isn't running", plugins.call("bus_b", "echo"))
    check(not plugins.running("bus_b"), "and running says so")
end)

local pongs = 0
plugins.on("bus_b", "pong", function(n: number)
    pongs += 1
    if n < 1000 then
        plugins.emit("ping", n) -- round and round: one step per tick
    end
end)

ot.onPlayerJoin(function(p)
    check(plugins.running("bus_b") and not plugins.running("nothere"), "running")
    local ok, from, a, b, c, d, e = plugins.call("bus_b", "echo", 1.5, nil, "x\0y", { 1, 2, { deep = true }, [10] = "gap", k = false }, nil)
    check(ok and from == "bus_a" and a == 1.5 and b == nil and c == "x\0y" and d[3].deep == true and d[10] == "gap" and d.k == false and e == nil, "values go there and back")
    local _, name, online, same = plugins.call("bus_b", "who", p)
    check(name == p.name and online == true and same == p and same.money == 0, "players too")
    local mine = { x = "mine" }
    local _, theirs = plugins.call("bus_b", "change", mine)
    check(mine.x == "mine" and theirs.x == "changed", "tables are copies")
    refused("an error there", "no such account", plugins.call("bus_b", "fail"))
    refused("a function as an answer", "can't return that", plugins.call("bus_b", "function"))
    refused("a function as a value", "only nil", plugins.call("bus_b", "echo", print))
    refused("a big answer", "too big", plugins.call("bus_b", "big"))
    refused("a big value", "too big", plugins.call("bus_b", "echo", string.rep("x", 300000)))
    local loop: any = {}
    loop.loop = loop
    refused("a table in itself", "too deep", plugins.call("bus_b", "echo", loop))
    refused("something it doesn't have", "has no 'nothing'", plugins.call("bus_b", "nothing"))
    refused("itself", "that's this plugin", plugins.call("bus_a", "hello"))
    local ok2, inner, why = plugins.call("bus_b", "back")
    check(ok2 and inner == false and string.find(why, "in the middle of", 1, true) ~= nil, `calling back: {why}`)
    check(not pcall(plugins.provide, "hello", print) and not pcall(plugins.call, "", "x"), "a name twice and an empty name are errors")
    for _ = 1, 5 do
        plugins.call("bus_b", "fail")
    end
    check(plugins.running("bus_b"), "errors in a call don't stop the plugin that was called")
    plugins.emit("ping", 1, p)
    refused("a function in an event", "only nil", plugins.emit("ping", print))
    local sent = 0
    while plugins.emit("nobody") do
        sent += 1
    end
    check(sent == 199, `events have a limit ({sent})`)
end)
ot.after(4, function()
    -- a round is two ticks of 0.1 to 0.2 s (a quiet server is slower), and this started less than 4 s ago
    check(pongs >= 5 and pongs <= 20, `two plugins that answer each other take a tick each time ({pongs})`)
    local text, steps, timer = string.rep("y", 200000), 0, 0
    timer = ot.every(0.1, function() -- a bit at a time: the copying is on our time
        steps += 1
        for _ = 1, 20 do
            local ok, why = plugins.call("bus_b", "hog", text)
            if not ok or steps > 40 then
                ot.cancel(timer)
                check(not ok, `out of memory over there: {why}`)
                check(plugins.running("bus_b"), "it goes on")
                for _ = 1, 3 do
                    plugins.emit("bad")
                end
                ot.after(1, function()
                    check(not plugins.running("bus_b"), "a listener that breaks 3 times is stopped, that's its own fault")
                    ot.log("done")
                end)
                return
            end
        end
    end)
end)
ot.onCommand("slow", function()
    ot.log("slow", plugins.call("bus_b", "slow"))
end)
