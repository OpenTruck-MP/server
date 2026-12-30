-- Used by tools/offer_test.py: /offer gives whoever writes it a job, /all posts one for everyone, /jobs lists them, /drop removes one.
local ot = require("./opentruck")

local function job(cargo: string)
    return { srcCompany = "sf_port", srcCity = "san_francisc", dstCompany = "port_la", dstCity = "los_angeles", cargo = cargo }
end
local last

ot.onCommand("offer", function(p, args)
    last = p
    local id, err = p:offerJob(job(args))
    ot.log("offer", id ~= nil, err)
end)
ot.onCommand("many", function(p)
    local got, why = 0, nil
    for _ = 1, 20 do
        local id, err = p:offerJob(job("milk"))
        got += if id then 1 else 0
        why = err
    end
    ot.log("many", got, why)
end)
ot.onCommand("all", function(_, args)
    ot.log("all", (ot.jobs.post(job(args))) ~= nil)
end)
ot.onCommand("jobs", function()
    local out = {}
    for _, j in ot.jobs.list() do
        table.insert(out, `{j.cargo}:{if j.onlyFor then j.onlyFor.name else "-"}`)
    end
    table.sort(out)
    ot.log("jobs", table.concat(out, " "))
end)
ot.onCommand("drop", function(_, args)
    for _, j in ot.jobs.list() do
        if j.cargo == args then
            ot.log("drop", ot.jobs.remove(j.id))
        end
    end
end)
ot.onCommand("bad", function(p)
    ot.log("bad", pcall(p.offerJob, p, { srcCompany = "sf_port" } :: any))
end)
ot.onCommand("gone", function()
    ot.log("gone", last:offerJob(job("late")))
end)
