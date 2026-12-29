-- World API test (docs/18 "World"): jobs, weather rolls, pause events. See ../README.md for what it should log.
local ot = require("@opentruck")

local id, err = ot.jobs.post({ srcCompany = "sf_port", srcCity = "san_francisc", dstCompany = "port_la", dstCity = "los_angeles", cargo = "beverages", hours = 24 })
ot.log("post ok:", id, err)
local bad, why = ot.jobs.post({ srcCompany = "sf_port", srcCity = "san_francisc", dstCompany = "port_la", dstCity = "los_angeles", cargo = "beverages", urgency = 7 })
ot.log("bad post:", bad, why)
ot.log("missing field:", pcall(ot.jobs.post, { srcCompany = "sf_port" } :: any))
local mine = 0
for _, job in ot.jobs.list() do
    if job.owner == ot.plugin.id then
        mine += 1
    end
end
ot.log("jobs listed:", #ot.jobs.list(), "mine:", mine, "remove 999999:", ot.jobs.remove(999999))

ot.weather.set(false, 0.05) -- a roll in 3 s
ot.log("weather now:", ot.weather.get().rain, math.floor(ot.weather.get().secondsLeft))
local rolls = 0
ot.onWeatherRoll(function(roll)
    rolls += 1
    ot.log("roll", rolls, roll.rain, math.floor(roll.minutes))
    if rolls == 1 then
        return { rain = true, minutes = 0.05 } -- rain for 3 s, then another roll
    elseif rolls == 2 then
        return false -- clear, native length
    end
    return nil
end)

ot.log("traffic native:", ot.traffic.native(), "owner:", ot.traffic.owner())
ot.onPause(function(p) ot.log("pause", p.name, p.paused) end)
ot.onResume(function(p) ot.log("resume", p.name, p.paused) end)
local seen = false
ot.onPositions(function(players)
    if not seen and #players > 0 then
        seen = true
        ot.log("positions:", #players, players[1].name, math.floor(players[1].x), players[1].traffic, "set without claim:", players[1]:setTraffic("local"))
    end
end)
