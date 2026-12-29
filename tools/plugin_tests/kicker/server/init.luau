-- Re-entrancy: kicking inside onPlayerJoin queues onPlayerLeave until the handler returns. Kicks names starting with "kickme".
local ot = require("opentruck")
local ok, err = pcall(require, "../../welcome/server/init")
ot.log("require outside the plugin refused:", not ok, err)
ot.onPlayerJoin(function(p)
    if string.sub(p.name, 1, 6) == "kickme" then
        ot.log("kicking", p, "->", p:kick("kicked by the kicker test plugin"), "still online?", p.online)
        ot.log("after kick, handler continues")
    end
end)
ot.onPlayerLeave(function(p, why)
    ot.log("leave seen:", p, why, "online:", p.online)
end)
