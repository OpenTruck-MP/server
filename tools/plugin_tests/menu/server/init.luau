-- For tools/menu_test.py: /page <name> shows a page, every event is logged.
local ot = require("@opentruck")

local cities = {}
for i = 1, 270 do
    cities[i] = { id = `city{i}`, text = `City number {i}, State` }
end
local clicks = 0

local pages = {
    form = function()
        return {
            title = "Form é",
            items = {
                { type = "text", text = "Two\nlines", style = "title" },
                { type = "input", id = "note", text = "Note", value = "hi", hint = "anything", max = 10 },
                { type = "number", id = "pay", text = "Pay", value = 100, min = 0, max = 500, step = 50 },
                { type = "toggle", id = "fast", text = "Fast", value = true },
                { type = "select", id = "city", text = "City", options = { "tucson", { id = "la", text = "Los Angeles" } }, live = true },
                { type = "line" },
                { type = "button", id = "send", text = "Send", style = "accent" },
                { type = "button", id = "off", text = "Off", disabled = true, sameLine = true },
                { type = "list", id = "drivers", rows = { { id = "1", text = "ann", detail = "near", button = "Pick" }, { id = "2", text = "bo" }, { id = "3", button = "No", disabled = true } } },
            },
        }
    end,
    big = function()
        return { title = "Big", items = { { type = "select", id = "city", text = "City", options = cities } } }
    end,
    staff = function()
        return { title = "Staff", can = "menu.staff", items = { { type = "button", id = "go", text = "Go" } } }
    end,
    reset = function()
        return { title = "Reset", reset = true, items = {} }
    end,
}
local wrong = {
    { title = "x", items = { { type = "nope" } } },
    { title = "x", items = { { type = "button", text = "no id" } } },
    { title = "x", items = { { type = "button", id = "a" }, { type = "input", id = "a" } } },
    { title = "", items = {} },
    { title = "x", items = { { type = "text", text = "\255" } } },
    { title = "x", items = { { type = "number", id = "n", min = 5, max = 1 } } },
    { title = "x", items = { { type = "number", id = "n", value = 0 / 0 } } },
    { title = "x", items = { { type = "select", id = "s" } } },
    { title = "x", items = { { type = "input", id = "s", value = 5, max = 1000 } } },
    { title = "x", items = { { type = "text", text = {} } } },
    { title = "x" },
}

ot.onCommand("page", function(p, name)
    if name == "hide" then
        ot.menu.hide(p)
    elseif name == "open" then
        ot.log(`open {ot.menu.open(p)}`)
    elseif name == "count" then
        for i = 1, 200 do
            ot.menu.show(p, { title = "Count", items = { { type = "text", text = tostring(i) .. string.rep(".", 900) } } })
        end
    elseif name == "wrong" then
        local caught = 0
        for i, page in wrong do
            local ok, why = pcall(ot.menu.show, p, page)
            caught += if ok then 0 else 1
            ot.log(`wrong {i}: {if ok then "TAKEN" else why}`)
        end
        ot.log(`caught {caught} of {#wrong}`)
    elseif name == "huge" then
        local items = {}
        for i = 1, 100 do
            items[i] = { type = "text", text = string.rep("x", 900) }
        end
        ot.log(`huge {ot.menu.show(p, { title = "Huge", items = items })}`)
    else
        ot.log(`show {name} {ot.menu.show(p, pages[name]())} menus {p.hasMenus}`)
    end
end)

ot.onMenu(function(p, event)
    clicks += 1
    local values = {}
    for id, value in event.values do
        table.insert(values, `{id}={value}:{type(value)}`)
    end
    table.sort(values)
    ot.log(`event {clicks} {p.name} {event.kind} {event.id} row {event.row} [{table.concat(values, " ")}]`)
end)
