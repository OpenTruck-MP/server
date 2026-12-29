-- Fault limit: an error in onTick (10 Hz) -> 3 errors in a second -> unloaded until `plugin reload tick_error`.
local ot = require("opentruck")
local n = 0
ot.onTick(function(dt)
    n += 1
    if n > 5 then error("boom on tick " .. n) end
end)
