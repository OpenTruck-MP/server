-- The plugin that bus_a asks (docs/18 "Plugins and each other"), run by tools/bus_test.py.
local ot = require("@opentruck")
local plugins = ot.plugins

plugins.provide("echo", function(from: string, ...: any)
    return from, ...
end)
plugins.provide("who", function(_, p: ot.Player)
    return p.name, p.online, p
end)
plugins.provide("change", function(_, t: any)
    t.x = "changed"
    return t
end)
plugins.provide("fail", function()
    error("no such account")
end)
plugins.provide("function", function()
    return print
end)
plugins.provide("slow", function()
    while true do
    end
end)
plugins.provide("back", function(from: string)
    return plugins.call(from, "hello")
end)
plugins.provide("big", function()
    return string.rep("x", 300000)
end)
local hog = {}
plugins.provide("hog", function(_, text: string)
    table.insert(hog, text .. #hog)
    return #hog
end)
plugins.on("bus_a", "ping", function(n: number, p: ot.Player?)
    ot.log("ping", n, p and p.name)
    plugins.emit("pong", n + 1)
end)
plugins.on("bus_a", "bad", function()
    error("listener broke")
end)
