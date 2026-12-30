-- Permission test (docs/18 "Permissions"), run by tools/permission_test.py: logs what everyone can do, every time that changes.
local ot = require("@opentruck")

local NAMES = { "jobs.post", "jobs.remove", "jobsx.post", "zones.edit" }
local last: { [string]: string } = {}

ot.onPlayerJoin(function(p)
    for _, bad in { "", "Jobs.Post", "jobs.*", "*", "jobs post", ".jobs", "jobs.", "a..b", string.rep("a", 49) } do
        if pcall(p.can, p, bad) then
            ot.log("FAIL took", bad)
        end
    end
end)

ot.every(0.1, function()
    for _, p in ot.players() do
        local can = {}
        for _, name in NAMES do
            if p:can(name) then
                table.insert(can, name)
            end
        end
        local text = table.concat(can, ",")
        if last[p.name] ~= text then
            last[p.name] = text
            ot.log(`{p.name} can [{text}]`)
        end
    end
end)

ot.onPlayerLeave(function(p)
    ot.log(`{p.name} left {p:can("jobs.post")}`)
end)
