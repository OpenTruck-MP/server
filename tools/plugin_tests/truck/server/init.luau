-- Used by tools/truck_test.py: /truck prints what the player drives and hauls.
local ot = require("./opentruck")

ot.onCommand("truck", function(p)
    print(`SEEN [{p.truck}] [{p.truckName}] [{p.trailer}] [{p.cargo}]`)
end)
