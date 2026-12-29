-- Sandbox test: an endless loop (even one that pcall()s the timeout) must be stopped by the CPU budget, 3 times -> unloaded.
local ot = require("opentruck")
ot.log("os.execute:", os.execute, "io:", io, "loadstring:", loadstring, "getfenv:", getfenv)
ot.log("can write builtins?", pcall(function() string.upper = nil end))
ot.after(0.5, function()
    while true do
        pcall(function() while true do end end)
    end
end)
ot.every(1, function() while true do end end)
