-- onPropPlace test (docs/18 "Props"), run by tools/place_test.py. What happens depends on the model. place_b runs after this one.
local ot = require("@opentruck")

ot.onCommand("allowed", function(_, model)
    ot.log(`{model} allowed {ot.props.allowed(model)}`)
end)
ot.onPropPlace(function(p, prop)
    local name = string.match(prop.model, "([%w_]+)%.pmd$")
    ot.log(`{p.name} wants {name} id {prop.id} at {prop.x} heading {math.round(prop.heading)} light {prop.light} on {prop.attachedTo} {prop.part}`)
    if name == "no" then
        return false
    elseif name == "why" then
        return "Not in this city"
    elseif name == "yes" then
        return true
    elseif name == "edit" then
        return { x = prop.x + 5, heading = 90, solid = true, light = "on", save = false }
    elseif name == "swap" then
        return { model = "/model/other.pmd" }
    elseif name == "onto" then
        return { attach = { player = p, part = "cabin", up = 2 } }
    elseif name == "error" then
        error("broken on purpose")
    elseif name == "bad_type" then
        return { x = "far" } :: any
    elseif name == "bad_model" then
        return { model = "no slash" }
    elseif name == "bad_number" then
        return { x = 0 / 0 }
    elseif name == "forever" then
        return setmetatable({}, {
            __index = function()
                while true do
                end
            end,
        }) :: any
    elseif name == "spawn" then
        for i = 1, 40 do
            ot.props.spawn({ model = "/model/extra.pmd", x = i, y = 0, z = 0 })
        end
    elseif name == "kick" then
        p:kick("no props today")
    end
    return nil
end)
