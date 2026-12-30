-- ot.http test (docs/18 "Web requests"), run by tools/http_test.py, which has a small website on port 43190 and reads these lines.
local ot = require("@opentruck")
local http = ot.http
local SITE = "http://127.0.0.1:43190"

local function check(ok: any, what: string)
    ot.log(if ok then "PASS" else "FAIL", what)
end
local function refused(url: string, want: string)
    local ok, why = http.get(url, function() end)
    check(not ok and string.find(tostring(why), want, 1, true) ~= nil, `{url}: {why}`)
end
local function broken(what: string, want: string, options: any)
    local ok, why = pcall(http.post, SITE .. "/echo", options)
    check(not ok and string.find(tostring(why), want, 1, true) ~= nil, `{what}: {why}`)
end

if not http.enabled() then
    local ok, why = http.get("https://example.com/", function() end)
    ot.log(`off: {ok} {why}`)
    return
end

local left = 0
local function get(what: string, url: string, want: (reply: any, err: string?) -> any, options: any?)
    left += 1
    local ok, why = http.get(url, function(reply, err)
        left -= 1
        check(want(reply, err), `{what}: {if reply then reply.status else err}`)
    end, options)
    if not ok then
        left -= 1
        check(false, `{what}: {why}`)
    end
end
local function fails(want: string): (any, string?) -> boolean
    return function(reply, err)
        return reply == nil and string.find(err or "", want, 1, true) ~= nil
    end
end

refused("https://google.com/", "isn't in allowed_hosts")
refused("https://example.org/", "isn't in allowed_hosts")
refused("https://example.com.evil.net/", "isn't in allowed_hosts")
refused("https://example.com:8443/", "isn't in allowed_hosts")
refused("http://example.com/", "only https")
refused("ftp://example.com/", "has to start with https://")
refused("https://me:pw@example.com/", "name and password")
refused("https://example.com\\@127.0.0.1/", "%XX")
refused("https://example.com/a b", "%XX")
refused("https://[::1]/", "IPv6")
refused("https://example.com:99999/", "bad port")
refused("http://127.0.0.1:43191/", "only https")
broken("Host header", "can't set the header", { headers = { Host = "x" } })
broken("line break", "line breaks", { headers = { X = "a\r\nB: c" } })
broken("both", "not both", { body = "a", json = {} })
broken("timeout", "1 to 30", { timeout = 99 })
broken("json", "json:", { json = { f = print } })
broken("big", "too big", { body = string.rep("x", 1048577) })

local inside = true
http.post(SITE .. "/echo", { json = { text = "hé", n = 3 }, headers = { ["X-Key"] = "k1" } }, function(reply, err)
    check(not inside, "the answer comes later")
    local got = reply and reply.json
    check(got and got.method == "POST" and got.body == '{"n":3,"text":"hé"}' or got and got.body == '{"text":"hé","n":3}', `json is sent: {got and got.body or err}`)
    check(got and got.type == "application/json" and got.key == "k1", "with its type and my header")
    check(reply and reply.ok and reply.headers["x-test"] == "yes", "and the answer's headers")
end)
http.request("PUT", SITE .. "/echo?a=1&b=%20", { body = "raw\0text" }, function(reply)
    local got = reply and reply.json
    check(got and got.method == "PUT" and got.size == 8 and got.path == "/echo?a=1&b=%20", "PUT, bytes and the query stay as they are")
end)
inside = false
get("404", SITE .. "/nothing", function(reply)
    return reply and reply.status == 404 and not reply.ok and reply.json == nil
end)
get("text with a JSON type", SITE .. "/badjson", function(reply)
    return reply and reply.ok and reply.json == nil and reply.body == "{oops"
end)
get("redirect", SITE .. "/redirect", function(reply)
    return reply and reply.json and reply.json.path == "/echo" and reply.json.key == "k2" and reply.url == SITE .. "/echo"
end, { headers = { ["X-Key"] = "k2" } })
get("redirect to a port nobody allowed", SITE .. "/to_other", fails("only https"))
get("redirect to a site nobody allowed", SITE .. "/to_site", fails("isn't in allowed_hosts"))
get("redirect to a local address", SITE .. "/to_local", fails("local address"))
get("redirects for ever", SITE .. "/loop", fails("too many redirects"))
get("localhost", "https://localhost/", fails("local address"))
get("localhost with a port", "https://localhost:43191/", fails("local address"))
get("too big", SITE .. "/big", fails("too big"))
get("slow", SITE .. "/slow", fails("too long"), { timeout = 1 })
get("drips", SITE .. "/drip", fails("too long"), { timeout = 1 })
get("nobody there", "http://127.0.0.1:43192/", fails("can't connect"), { timeout = 5 })
http.post(SITE .. "/nothing")

local start = ot.now()
ot.onTick(function(dt)
    if dt > 0.3 then
        check(false, `a tick took {dt} s`)
    end
    if left == 0 then
        left = -1
        check(ot.now() - start < 25, "the server kept running")
        local sent, why = 0, nil
        for _ = 1, 40 do
            local ok, err = http.get(SITE .. "/count", function() end)
            if ok then
                sent += 1
            else
                why = err
            end
        end
        check(sent < 30 and why == "too many requests (60 a minute)", `{sent} more, then: {why}`)
        ot.after(1, function()
            ot.log("done")
        end)
    end
end)
ot.onUnload(function()
    http.post(SITE .. "/bye", { body = "bye" })
end)
