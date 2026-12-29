-- Money test (docs/18 "Money"), run by tools/money_test.py, which reads these log lines.
local ot = require("@opentruck")

local KEY = "0123456789abcdef"

local function check(ok: boolean, what: string)
    ot.log(if ok then "PASS" else "FAIL", what)
end

ot.onLoad(function()
    ot.log("start", ot.money.get(KEY))
    if ot.money.get(KEY) ~= 0 then
        return
    end
    check((ot.money.add(KEY, 500)) and ot.money.get(KEY) == 500, "someone offline")
    local ok, why = ot.money.add(KEY, -501)
    check(not ok and why == "not enough money" and ot.money.get(KEY) == 500, "not below 0")
    check((ot.money.add(KEY, -500)) and ot.money.get(KEY) == 0, "down to 0")
    check((ot.money.set(KEY, 1e15)) and ot.money.get(KEY) == 1e15 and not ot.money.add(KEY, 1), "a limit at the top")
    check(not ot.money.set(KEY, -1) and ot.money.get(KEY) == 1e15, "no negative balance")
    local wrong: { [string]: number } = { half = 0.5, nan = 0 / 0, inf = math.huge, huge = 1e300 }
    for what, bad in wrong do
        check(not pcall(ot.money.set, KEY, bad) and not pcall(ot.money.add, KEY, bad), `{what} is an error`)
    end
    check(not pcall(ot.money.get, "nora"), "a made-up key is an error")
    ot.money.set(KEY, 7)
end)

ot.onPlayerJoin(function(p)
    ot.log(`join {p.name} has {p.money}`)
    if p.money == 0 then
        local ok, why = p:addMoney(100)
        ot.log(`add {ok} {why}`)
        check(p:setMoney(p.money * 2) == (p.key ~= ""), `setMoney of {p.name}`)
    end
end)

ot.onPlayerLeave(function(p)
    ot.log(`leave {p.name} {p:addMoney(5)} {p.money}`)
end)
