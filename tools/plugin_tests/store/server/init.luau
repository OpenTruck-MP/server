-- Storage test (docs/18 "Storage"), run by tools/store_test.py, which reads these log lines.
local ot = require("@opentruck")

local function check(ok: boolean, what: string)
    ot.log(if ok then "PASS" else "FAIL", what)
end
local function refused(what: string, value: any)
    local ok, why = ot.store.set("bad", value)
    check(not ok and why ~= nil and ot.store.get("bad") == nil, `refused: {what} ({why})`)
end

ot.onLoad(function()
    local starts = (ot.store.get("starts") or 0) + 1
    ot.store.set("starts", starts)
    ot.log("start", starts)
    if starts > 1 then
        local t = ot.store.get("table")
        check(t.list[3] == "c" and t.deep.er.x == 0.1 and t.yes == true and t.text == 'q"\\\n\tü€🚚', "a table after a restart")
        check(ot.store.get("gone") == nil, "a removed value stays removed")
        return
    end
    check(ot.store.get("nothing") == nil and #ot.store.keys() == 1, "an empty store")
    local value = { list = { "a", "b", "c" }, deep = { er = { x = 0.1 } }, yes = true, text = 'q"\\\n\tü€🚚' }
    check((ot.store.set("table", value)), "a table can be saved")
    value.yes = false
    check(ot.store.get("table").yes == true, "what is saved is a copy")
    for _, n in { 0, -1, 1 / 3, 1e300, 2 ^ 53, 123456789.125 } do
        ot.store.set("number", n)
        if ot.store.get("number") ~= n then
            check(false, `number {n} comes back as {ot.store.get("number")}`)
        end
    end
    ot.store.set("number", nil)
    ot.store.set("no", false)
    check(ot.store.get("no") == false, "false is a value")
    ot.store.set("empty", {})
    check(type(ot.store.get("empty")) == "table", "an empty table")
    ot.store.set("gone", 1)
    check((ot.store.set("gone", nil)) and ot.store.get("gone") == nil, "nil removes")
    check(table.concat(ot.store.keys(), ",") == "empty,no,starts,table", "keys are sorted")
    check(table.concat(ot.store.keys("st"), ",") == "starts" and #ot.store.keys("%") == 0, "keys with a prefix")
    ot.store.set("x' OR 1=1 --", 1)
    check(ot.store.get("x' OR 1=1 --") == 1 and #ot.store.keys() == 5, "SQL in a key is only text")

    refused("a function", print)
    refused("nan", 0 / 0)
    refused("a list with a gap", { [1] = 1, [3] = 3 })
    refused("mixed keys", { 1, 2, x = 3 })
    refused("text that isn't UTF-8", "\xff\xfe")
    refused("too big", string.rep("x", 70000))
    local loop: any = {}
    loop.loop = loop
    refused("a table in itself", loop)
    check(not pcall(ot.store.get, ""), "an empty key is an error")
    check(not pcall(ot.store.player, "../../x"), "a made-up player key is an error")

    local other = ot.store.player("0123456789abcdef")
    other.set("starts", 99)
    check(other.get("starts") == 99 and ot.store.get("starts") == 1 and #other.keys() == 1, "players' values are apart from the plugin's")
end)

ot.onPlayerJoin(function(p)
    local mine = ot.store.player(p)
    ot.log(`join {p.name} visits {mine.get("visits")} left {mine.get("left")}`)
    ot.log(`set {mine.set("visits", (mine.get("visits") or 0) + 1)}`)
end)

ot.onPlayerLeave(function(p)
    ot.log(`leave {p.name} saved {ot.store.player(p).set("left", true)}`)
end)

ot.onCommand("fill", function()
    local big, n = string.rep("x", 60000), 0
    for i = 1, 40 do
        if not ot.store.set(`fill{ot.now()}{i}`, big) then
            ot.log("full")
            break
        end
        n += 1
    end
    ot.log("filled", n)
end)
