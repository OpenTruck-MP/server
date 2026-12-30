-- Used by tools/lists_test.py: /paint <n> colours the first n players' dots, /plain takes all colours away, /offer gives you a job.
local ot = require("./opentruck")

ot.onCommand("paint", function(_, args)
    local count = tonumber(args) or 0
    for i, p in ot.players() do
        if i <= count then
            p:setMapColor(0xff0000)
        end
    end
    ot.log("painted", count)
end)
ot.onCommand("plain", function()
    for _, p in ot.players() do
        p:setMapColor(nil)
    end
end)
ot.onCommand("offer", function(p)
    p:offerJob({ srcCompany = "sf_port", srcCity = "san_francisc", dstCompany = "port_la", dstCity = "los_angeles", cargo = "milk" })
end)
