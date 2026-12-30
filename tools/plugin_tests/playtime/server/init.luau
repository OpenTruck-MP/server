-- Used by tools/playtime_test.py: /me logs what plugins see.
local ot = require("./opentruck")

ot.onCommand("me", function(p)
    ot.log(`me {p.name} guest {p.guest} ghost {p.ghost} drove {p.hoursDriven > 0} on {p.hoursOnline > p.hoursDriven}`)
end)
