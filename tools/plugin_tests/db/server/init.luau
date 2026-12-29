-- ot.db test (docs/18 "Storage"), run by tools/db_test.py, which reads these log lines.
local ot = require("@opentruck")
local db = ot.db

local function check(ok: boolean, what: string)
    ot.log(if ok then "PASS" else "FAIL", what)
end
local function fails(what: string, want: string, fn: any, ...: any)
    local ok, err = pcall(fn, ...)
    check(not ok and string.find(tostring(err), want, 1, true) ~= nil, `{what}: {if ok then "it worked" else tostring(err)}`)
end

local function slow()
    local SLOW = "WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c) "
    ot.after(0.5, function()
        ot.store.set("waiting", 1)
        db.query(SLOW .. "SELECT count(*) FROM c")
    end)
    ot.after(1, function()
        ot.store.set("waiting2", 1)
        db.exec(SLOW .. "INSERT INTO fines(who) SELECT x FROM c")
    end)
    ot.after(1.5, function()
        check(ot.store.get("waiting") == 1 and ot.store.get("waiting2") == 1 and #db.query("SELECT 1 FROM fines") == 2, "a stopped query loses nothing else")
        for _, sql in { "VACUUM", "VACUUM INTO 'stolen.sqlite'" } do -- now nothing else is open
            local ok, err = pcall(db.exec, sql)
            check(not ok, `not allowed: {sql} ({err})`)
        end
        ot.log("done")
    end)
end

ot.onLoad(function()
    local starts = (ot.store.get("starts") or 0) + 1
    ot.store.set("starts", starts)
    ot.log("start", starts, ot.store.get("from"))
    if starts > 1 then
        check(#db.query("SELECT * FROM fines") == 2, "rows after a restart")
        return
    end
    check(db.exec("CREATE TABLE fines(id INTEGER PRIMARY KEY, who TEXT NOT NULL, amount REAL, paid, note)") == 0, "make a table")
    check(db.exec("INSERT INTO fines(who, amount, paid, note) VALUES(?, ?, ?, ?)", "a'; DROP TABLE fines; --", 1 / 3, true, nil) == 1, "insert with values")
    local row = db.query("SELECT * FROM fines")[1]
    check(row.who == "a'; DROP TABLE fines; --" and row.amount == 1 / 3 and row.paid == 1 and row.note == nil and row.id == 1, "a row comes back the same")
    check(db.query("INSERT INTO fines(who, amount) VALUES(?, ?) RETURNING id", "ü€🚚", 2 ^ 53)[1].id == 2, "RETURNING")
    check(db.query("SELECT amount FROM fines WHERE who = ?", "ü€🚚")[1].amount == 2 ^ 53, "text and a big number")
    check(db.exec("UPDATE fines SET note = 'x'") == 2 and db.exec("CREATE INDEX by_who ON fines(who)") == 0, "how many rows changed")
    check(#db.query("SELECT * FROM fines WHERE id > 99") == 0, "no rows is an empty list")
    check(db.query("SELECT value FROM kv WHERE key = 'starts'")[1].value == "1", "ot.store can be read with SQL")

    fails("wrong SQL", "syntax error", db.query, "SELEC 1")
    fails("two statements", "one statement at a time", db.exec, "DELETE FROM fines; DELETE FROM fines")
    fails("too few values", "1 parameters, got 0", db.query, "SELECT ?")
    fails("a function as a value", "can't be a function", db.query, "SELECT ?", print)
    fails("nan", "finite", db.query, "SELECT ?", 0 / 0)
    fails("a constraint", "NOT NULL", db.exec, "INSERT INTO fines(who) VALUES(NULL)")
    for _, sql in {
        "ATTACH 'other.sqlite' AS o", "PRAGMA journal_mode = DELETE", "PRAGMA max_page_count = 999999999", "VACUUM INTO 'stolen.sqlite'",
        "VACUUM", "BEGIN", "COMMIT", "SAVEPOINT a", "CREATE TEMP TABLE t(x)", "CREATE VIRTUAL TABLE v USING fts5(x)",
        "DELETE FROM kv", "UPDATE kv SET value = 1", "DROP TABLE kv", "DROP TABLE KV", "ALTER TABLE kv RENAME TO x", "INSERT INTO main.kv VALUES('','a','1')",
        "CREATE TRIGGER t AFTER INSERT ON kv BEGIN SELECT 1; END", "SELECT load_extension('x')", "DELETE FROM sqlite_master",
        "SELECT * FROM pragma_database_list",
    } do
        local ok, err = pcall(db.exec, sql)
        check(not ok, `not allowed: {sql} ({err})`)
    end
    db.exec("CREATE TRIGGER sneaky AFTER INSERT ON fines BEGIN DELETE FROM kv; END")
    check(not pcall(db.exec, "INSERT INTO fines(who) VALUES('t')") and ot.store.get("starts") == 1, "a trigger can't change kv either")
    db.exec("DROP TRIGGER sneaky")

    ot.store.set("before", 1)
    fails("an error in a transaction", "oops", db.transaction, function()
        db.exec("DELETE FROM fines")
        ot.store.set("inside", 1)
        error("oops")
    end)
    check(#db.query("SELECT 1 FROM fines") == 2 and ot.store.get("inside") == nil and ot.store.get("before") == 1, "undoes all of it, and only that")
    local a, b = db.transaction(function()
        for i = 1, 500 do
            db.exec("INSERT INTO fines(who) VALUES(?)", `t{i}`)
        end
        ot.store.set("inside", 2)
        return "a", 2
    end)
    check(a == "a" and b == 2 and ot.store.get("inside") == 2, "a transaction returns what its function returned")
    check(db.exec("DELETE FROM fines WHERE id > 2") == 500, "and saves it")
    fails("a transaction in a transaction", "already in a transaction", db.transaction, function()
        db.transaction(function() end)
    end)
    check(db.transaction(function()
        return pcall(db.exec, "INSERT INTO fines(who) VALUES(NULL)")
    end) == false, "a caught SQL error doesn't end a transaction")
    slow()
end)
ot.onUnload(function()
    ot.store.set("from", "unload")
end)
