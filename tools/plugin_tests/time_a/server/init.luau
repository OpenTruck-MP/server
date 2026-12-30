-- ot.time, onShutdown and onPluginShutdown test, run by tools/time_test.py, which reads these log lines.
local ot = require("@opentruck")

local function clock(): string
    local now = ot.time.get()
    return if now then string.format("%02d:%02d x%g", now.hour, now.minute, now.rate) else "unknown"
end

ot.onLoad(function()
    ot.log("at load", clock())
    for _, bad in { { 24 }, { -1 }, { 0 / 0 }, { 5, 60 }, { 5, -1 }, { 23.99, 59 } } do
        if pcall(ot.time.set, bad[1], bad[2]) then
            ot.log("FAIL set", bad[1], bad[2])
        end
    end
    for _, bad in { 0, -5, 101, 0 / 0 } do
        if pcall(ot.time.setRate, bad) then
            ot.log("FAIL rate", bad)
        end
    end
    ot.log("after the wrong ones", clock())
end)
ot.onPlayerJoin(function()
    ot.time.set(23, 59)
    ot.time.setRate(100)
    ot.log("set", clock())
    ot.after(1.5, function()
        ot.log("later", clock())
        ot.time.setRate(20)
        ot.log("slower", clock())
    end)
end)
ot.onShutdown(function()
    ot.store.set("bye", #ot.players())
    ot.broadcast("bye everyone")
    ot.log(`shutdown with {#ot.players()} online`)
end)
ot.onPluginShutdown(function(self, id)
    ot.log(`goes: {id} {self}`)
end)
ot.onUnload(function()
    ot.log("unload, bye is", ot.store.get("bye"))
end)
