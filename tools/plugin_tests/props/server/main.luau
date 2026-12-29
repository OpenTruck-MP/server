-- Props API test (docs/18 "Props"). See ../README.md for what it should log.
local ot = require("@opentruck")

local CONE = "/model/road_sign/cone_01.pmd" -- any model path works for the server; clients skip a missing one

local plain = ot.props.spawn({ model = CONE, x = 10, y = 0, z = 20, heading = 90 })
local saved = ot.props.spawn({ model = CONE, x = 11, y = 0, z = 20, save = true })
ot.log("plain:", plain, "saved:", saved)
ot.log("layout before load:", ot.props.spawn({ model = CONE, x = 0, y = 0, z = 0, save = true, layout = "plugtest" }))
ot.log("loadLayout:", ot.props.loadLayout("plugtest"))
local inlayout = ot.props.spawn({ model = CONE, x = 12, y = 0, z = 20, save = true, layout = "plugtest" })
ot.log("in layout:", inlayout, "again:", ot.props.loadLayout("plugtest"))
ot.log("bad model:", ot.props.spawn({ model = "cone", x = 0, y = 0, z = 0 }))
ot.log("bad light:", pcall(ot.props.spawn, { model = CONE, x = 0, y = 0, z = 0, light = "disco" } :: any))
ot.log("layout without save:", pcall(ot.props.spawn, { model = CONE, x = 0, y = 0, z = 0, layout = "x" } :: any))
local got = plain and ot.props.get(plain)
if got then
    ot.log("get:", got.model, got.x, math.floor(got.heading + 0.5), got.light, got.owner, got.saved)
end
ot.log("count:", #ot.props.list())

local t = 0
ot.onTick(function(dt)
    t += dt
    if plain then
        ot.props.update(plain, { x = 10 + 5 * math.cos(t), z = 20 + 5 * math.sin(t), heading = math.deg(t) })
    end
end)

ot.onPlayerJoin(function(p)
    local id, err = ot.props.spawn({ model = CONE, x = 0, y = 0, z = 0, attach = { player = p, part = "truck", up = 3.5, ahead = 1 } })
    ot.log("attached to", p.name, id, err)
    if id then
        local info = ot.props.get(id)
        ot.log("attachedTo:", info and info.attachedTo, info and info.part)
        ot.after(2, function()
            ot.log("detach:", ot.props.update(id, { attach = false, x = 5, y = 1, z = 5 }))
        end)
    end
end)

ot.after(4, function()
    if inlayout then
        ot.props.update(inlayout, { x = 13 })
    end
    ot.after(3, function()
        ot.log("unloadLayout:", ot.props.unloadLayout("plugtest"), "count:", #ot.props.list())
    end)
end)
