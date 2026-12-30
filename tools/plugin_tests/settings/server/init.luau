-- Settings test (docs/18 "Settings"), run by tools/settings_test.py: logs what it got.
local ot = require("@opentruck")

local s = ot.settings
ot.log(`got {s.count} {s.name} {s.loud} {table.concat(s.words, "+")} {s.enabled} {s.nothing}`)
local locked = not pcall(function()
    s.count = 9
end) and not pcall(function()
    table.insert(s.words, "c")
end)
ot.log("locked", locked)
