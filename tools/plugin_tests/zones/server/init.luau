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

local function bad(): string  -- one letter per zone that was made anyway
    local made = ""
    for name, spec in
        {
            a = { shape = { polygon = { { x = 0, z = 0 }, { x = 9, z = 0 } } } }, -- two corners
            b = { shape = { polygon = { { x = 0, z = 0 }, { x = 9, z = 0 }, { x = 20, z = 0 } } } }, -- one line
            c = { shape = { polygon = { { x = 0, z = 0 }, { x = 9, z = 0 }, { x = 9 } } } },
            d = { shape = { polygon = { { x = 0, z = 0 }, { x = 9, z = 0 }, { x = 9, z = 9 } }, circle = { x = 0, z = 0, r = 5 } } },
            e = { shape = {} },
            f = { shape = { circle = { x = 0, z = 0, r = 5 } }, effects = { ghots = true } },
            g = { shape = { circle = { x = 0, z = 0, r = 5 } }, effects = { ghost = 1 } },
            h = { shape = { polygon = { { x = 0, z = 0 }, { x = 9e6, z = 0 }, { x = 9, z = 9e6 } } } }, -- too big
            i = { shape = { circle = { x = 0, z = 0, r = 5 } }, effects = { speedLimit = 19 } },
            j = { shape = { circle = { x = 0, z = 0, r = 5 } }, effects = { speedLimit = true } },
        } :: any
    do
        spec.id = "bad"
        if pcall(ot.zones.create, spec) then
            made ..= name
        end
    end
    return `[{made}]`
end

ot.onLoad(function()
    ot.zones.create({ id = "town", shape = { circle = { x = 0, z = 0, r = 100 } }, data = { kind = "town", visits = 0 } })
    ot.zones.create({ id = "gate", shape = { circle = { x = 500, z = 0, r = 3 } } })
    ot.log("again", ot.zones.create({ id = "town", shape = { circle = { x = 9, z = 9, r = 9 } } }))
    ot.log("zero radius", (pcall(ot.zones.create, { id = "bad", shape = { circle = { x = 0, z = 0, r = 0 } } } :: any)))
    ot.log("unknown field", (pcall(ot.zones.create, { id = "bad", shape = { circle = { x = 0, z = 0, r = 5 } }, colour = 1 } :: any)))
    ot.log("bad shapes", bad())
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

-- An L: 0..100 on both axes at x 2000, without the corner at x > 2050, z > 50
local L_SHAPE = {
    { x = 2000, z = 0 },
    { x = 2100, z = 0 },
    { x = 2100, z = 50 },
    { x = 2050, z = 50 },
    { x = 2050, z = 100 },
    { x = 2000, z = 100 },
}
ot.onCommand("yard", function()
    ot.log("yard", ot.zones.create({ id = "yard", shape = { polygon = L_SHAPE }, effects = { ghost = true } }))
    local yard = ot.zones.get("yard")
    if yard and yard.shape.polygon then
        ot.log("corners", #yard.shape.polygon, yard.shape.polygon[3].x, yard.shape.circle, yard.effects.ghost)
    end
end)

ot.onCommand("solid", function()
    ot.log("solid", ot.zones.update("yard", { effects = {} }), (ot.zones.get("yard") :: any).effects.ghost)
end)

ot.onCommand("ghosts", function()
    ot.log("ghosts", ot.zones.update("yard", { effects = { ghost = true } }))
end)

ot.onCommand("round", function()
    ot.log("round", (pcall(ot.zones.update, "yard", { shape = { circle = {} }, effects = {} } :: any)), (ot.zones.get("yard") :: any).effects.ghost)
    ot.log("round", ot.zones.update("yard", { shape = { circle = { x = 2075, z = 75, r = 5 } } }))
end)

ot.onCommand("slow", function()
    ot.zones.create({ id = "road", shape = { circle = { x = 7000, z = 0, r = 100 } }, effects = { speedLimit = 60 } })
    ot.zones.create({ id = "works", shape = { circle = { x = 7000, z = 0, r = 10 } }, effects = { speedLimit = 29.6, ghost = true } })
    ot.log("slow", (ot.zones.get("works") :: any).effects.speedLimit, (ot.zones.get("gate") :: any).effects.speedLimit)
end)

ot.onCommand("fast", function()
    ot.log("fast", ot.zones.update("road", { effects = {} }))
end)

ot.onCommand("who", function(p)
    ot.log("who", p.name, p.ghost)
end)
