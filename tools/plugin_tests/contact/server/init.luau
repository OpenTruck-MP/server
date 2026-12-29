-- Contact events test (docs/18 "Contact"): onContact, beforeContact and the driver inputs. See ../README.md for what it should log.
local ot = require("@opentruck")

ot.onContact(function(p, other, c)
    ot.log(string.format("contact: %s hit %s (%s/%s) closing %.1f m/s ghosted %s", p.name, other.name, c.part,
        c.otherPart, c.closing, tostring(c.ghosted)))
end)

ot.beforeContact(30, function(p, other, w)
    ot.log(string.format("warning: %s -> %s gap %.1f m closing %.1f m/s in %.1f s throttle %.2f (%s/%s)", p.name,
        other.name, w.gap, w.closing, w.seconds, w.throttle, w.part, w.otherPart))
end)

ot.onPositions(function(players)
    for _, p in players do
        if p.speed > 0.1 then
            ot.log(string.format("inputs: %s %.1f m/s throttle %.2f brake %.2f clutch %.2f gear %d rpm %.0f has %s", p.name,
                p.speed, p.throttle, p.brake, p.clutch, p.gear, p.rpm, tostring(p.hasInputs)))
        end
    end
end)
