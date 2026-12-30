-- Used by tools/police_test.py: logs onFine, and tries wrong fines on the first one.
local ot = require("./opentruck")

ot.onFine(function(p, fine)
    ot.log(`onFine {p.name} {fine.amount} {fine.paid} {fine.by} {fine.reason}`)
    local before = p.money
    local refused = not pcall(p.fine, p, 0, "x") and not pcall(p.fine, p, 1.5, "x") and not pcall(p.fine, p, 5, " ")
    ot.log(if refused and p.money == before then "PASS bad" else "FAIL bad")
end)
