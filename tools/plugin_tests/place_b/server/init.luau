-- The second handler of tools/place_test.py: sees what place_a left.
local ot = require("@opentruck")

ot.onPropPlace(function(_, prop)
    ot.log(`second {prop.model} at {prop.x} solid {prop.solid}`)
    return nil
end)
