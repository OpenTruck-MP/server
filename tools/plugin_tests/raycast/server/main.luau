-- ot.world.raycast + spawn{ground = true} test (docs/18 "Raycast"). Run with a fake client at y = 50 near (100, 200).
local ot = require("@opentruck")

ot.log("nobody near:", ot.world.raycast(0, 0, function() end))

ot.onPlayerJoin(function(p)
    ot.after(1, function()
        ot.log("far away:", ot.world.raycast(p.x + 5000, p.z, function() end))
        ot.log("asked:", ot.world.raycast(p.x + 10, p.z, function(hit, err)
            if hit then
                ot.log("hit y", hit.y, "normal y", hit.normal.y, "by", hit.by)
            else
                ot.log("miss", err)
            end
        end))
        ot.world.raycast(p.x, p.z, function(hit, err)
            ot.log("short ray:", hit, err)
        end, { top = p.y + 0.5, length = 1 })
        local id = ot.props.spawn({ model = "/model/road_sign/cone_01.pmd", x = p.x + 3, y = 0.25, z = p.z, ground = true })
        ot.after(1, function()
            local prop = id and ot.props.get(id)
            ot.log("grounded prop y:", prop and prop.y)
        end)
    end)
end)
