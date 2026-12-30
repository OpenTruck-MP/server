-- Used by tools/groups_test.py: /mygroup logs p.group, and onChat logs what it sees (never a group's lines).
local ot = require("./opentruck")

ot.onCommand("mygroup", function(p)
    ot.log(`mygroup {p.name} {p.group}`)
end)
ot.onChat(function(p, text)
    ot.log(`onchat {p.name}: {text}`)
end)
