-- Sandbox test: growing past the memory cap raises "not enough memory"; the state stays usable.
local ot = require("opentruck")
local t
local ok, err = pcall(function()
    t = {}
    for i = 1, 1e9 do t[i] = string.rep("x", 1024) .. i end
end)
ot.log("memory bomb:", ok, err)
t = nil  -- (collectgarbage is not in the sandbox)
ot.log("still alive after the bomb")
