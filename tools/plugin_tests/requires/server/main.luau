-- require paths (docs/18): every form resolves inside the plugin and returns the same cached module.
local ot = require("@opentruck")
local a = require("./lib/util")
local b = require("@server/lib/util")
local c = require("lib/util")
local consts = require("../shared/consts")
local d = require("@shared/consts")
local e = require("./lib") -- lib/init.luau
ot.log("util same:", a == b and b == c, "consts same:", consts == d, "answer:", consts.ANSWER, "dir module:", e.name)
for _, bad in { "@shared/../server/lib/util", "@nope/x", "../../x", "/etc/passwd", "a\b" } do
    local ok, err = pcall(require, bad)
    ot.log("refused", bad, not ok, err)
end
