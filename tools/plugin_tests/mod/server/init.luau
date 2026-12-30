-- Used by tools/mod_test.py: /kickme kicks whoever writes it.
local ot = require("./opentruck")

ot.onCommand("kickme", function(p)
    p:kick("asked for it")
end)
