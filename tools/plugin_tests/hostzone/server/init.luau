-- Used by tools/host_zone_test.py: /mine takes over who is a ghost, /back gives it back, /ghost makes the player one.
local ot = require("./opentruck")

ot.onCommand("mine", function(p)
    p:send(`mine {ot.ghost.takeOver()} {p.ghost}`)
    ot.log("mine", p.ghost)
end)
ot.onCommand("back", function()
    ot.ghost.release()
end)
ot.onCommand("ghost", function(p)
    ot.log("ghost", p:setGhost(true))
end)
