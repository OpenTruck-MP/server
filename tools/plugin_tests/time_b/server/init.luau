-- The plugin next to time_a that breaks: three errors when any plugin goes, which stops it.
local ot = require("@opentruck")

for _ = 1, 3 do
    ot.onPluginShutdown(function(self, id)
        error(`{id} {self}`)
    end)
end
