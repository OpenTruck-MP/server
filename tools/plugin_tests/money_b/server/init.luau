-- The second plugin of the money test: it must see what money_a did.
local ot = require("@opentruck")

ot.onPlayerJoin(function(p)
    ot.log(`b sees {p.name} {p.money}`)
end)
