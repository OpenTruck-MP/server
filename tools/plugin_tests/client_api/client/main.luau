local ot = require("@opentruck")
local util = require("./util")
local util2 = require("@client/util")
local lib = require("./lib")
local consts = require("@shared/consts")
require("./padding")

ot.log("util same:", util == util2, "consts same:", util.consts == consts, "answer:", consts.answer, "dir module:", lib.name)
ot.log("has ui:", ot.has("ui"), "has telemetry:", ot.has("telemetry"), "me:", ot.me, "onGhostChange:", ot.onGhostChange)
ot.log("refused outside:", pcall(require, "../../x"), "refused server/:", pcall(require, "@server/x"))
ot.log("io:", io, "os.execute:", os and os.execute, "getfenv:", getfenv, "loadstring:", loadstring)
ot.log("api frozen:", pcall(function() (ot :: any).log = nil end))

ot.ui.toast("client_api loaded", { kind = "good", seconds = 3 })
ot.ui.banner("test", "client_api banner (goes in 5 s)", "info")
ot.after(5, function()
    ot.ui.banner("test", nil)
    ot.log("banner removed")
end)
local ticks = 0
local id
id = ot.every(1, function()
    ticks += 1
    if ticks == 3 then
        ot.cancel(id)
        ot.log("every: 3 runs, cancelled")
    end
end)
ot.onUnload(function() ot.log("onUnload ran") end)
ot.after(7, function()
    while true do end  -- cpu budget: must be stopped
end)
ot.after(8, function() error("boom 2") end)
ot.after(9, function() error("boom 3: now disabled") end)
ot.after(10, function() ot.log("must not run: disabled") end)
