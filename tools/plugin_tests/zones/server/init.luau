-- Zones test (docs/18 "Zones"), run by tools/zone_test.py, which reads these log lines. Chat commands change the zones.
local ot = require("@opentruck")

local function inside(id: string): string
    local names = {}
    for _, p in ot.zones.players(id) do
        table.insert(names, p.name)
    end
    table.sort(names)
    return table.concat(names, ",")
end

ot.onLoad(function()
    ot.zones.create({ id = "town", shape = { circle = { x = 0, z = 0, r = 100 } }, data = { kind = "town", visits = 0 } })
    ot.zones.create({ id = "gate", shape = { circle = { x = 500, z = 0, r = 3 } } })
    ot.log("again", ot.zones.create({ id = "town", shape = { circle = { x = 9, z = 9, r = 9 } } }))
    ot.log("zero radius", (pcall(ot.zones.create, { id = "bad", shape = { circle = { x = 0, z = 0, r = 0 } } } :: any)))
    ot.log("unknown field", (pcall(ot.zones.create, { id = "bad", shape = { circle = { x = 0, z = 0, r = 5 } }, effects = {} } :: any)))
    ot.log("count", #ot.zones.list())
end)

ot.onZoneEnter(function(p, zone)
    if zone.data then
        zone.data.visits += 1
    end
    ot.log(`enter {zone.id} {p.name} visits {if zone.data then zone.data.visits else "-"} in [{inside(zone.id)}]`)
end)

ot.onZoneExit(function(p, zone)
    ot.log(`exit {zone.id} {p.name} online {p.online} in [{inside(zone.id)}]`)
end)

ot.onCommand("move", function(p, args)
    ot.log("moved", ot.zones.update("town", { shape = { circle = { x = tonumber(args) or 0, z = 0, r = 100 } } }))
end)

ot.onCommand("drop", function(p, args)
    ot.log("dropped", ot.zones.remove(args), ot.zones.remove(args), ot.zones.get(args))
end)
