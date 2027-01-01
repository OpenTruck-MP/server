-- Used by tools/rules_test.py, which reads these log lines. Chat commands set rules.
local ot = require("./opentruck")

ot.onLoad(function()
    ot.log("start", ot.rules.get("fatigue"), ot.rules.get("speedLimit"), ot.rules.get("fuel"), ot.rules.get("trafficDensity"))
    local bad = ""
    for i, try in
        {
            { "speed", 5 },
            { "speedLimit", 5 },
            { "speedLimit", 0 },
            { "speedLimit", true },
            { "speedLimit", 0 / 0 },
            { "fuel", 1 },
            { "trafficDensity", 11 },
            { "trafficDensity", false },
            { "gameJobs", 0 },
        } :: any
    do
        if pcall(ot.rules.set, try[1], try[2]) then
            bad ..= i
        end
    end
    ot.log(`bad [{bad}]`)
end)

ot.onCommand("race", function()
    ot.log("race", ot.rules.set("speedLimit", false), ot.rules.set("fuel", true), ot.rules.set("trafficDensity", 0))
    ot.log("now", ot.rules.get("speedLimit"), ot.rules.get("fuel"), ot.rules.get("trafficDensity"))
end)

ot.onCommand("nojobs", function()
    ot.log("nojobs", ot.rules.set("gameJobs", false), ot.rules.get("gameJobs"))
end)

ot.onCommand("over", function()
    ot.log("over", ot.rules.set("speedLimit", nil), ot.rules.get("speedLimit"))
end)
