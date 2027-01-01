// ot.menu (docs/18 "Menus"): a page of this plugin in a player's F2 menu. The server keeps the page each player has, sends the latest one, and
// checks what comes back against it: only a button that is there, is on and that they may use reaches the plugin, and every field has a
// value its page allows. Bytes and limits: shared/menu_page.h. Delivery: the link of shared/plugin_msg.h.
#include <algorithm>
#include <iterator>
#include <random>

#include "menu_page.h"
#include "plugin_host.h"
#include "plugin_msg.h"

namespace plugin_host {
namespace {
struct menu {  // one plugin's page for one player
    plugin_msg::link link;
    menu_page::sender sender;
    menu_page::receiver receiver;
    menu_page::page page;
    uint32_t version = 0, given_up = 0;
    std::string permission;  // `can`
    bool wanted = false;     // the plugin shows it
    bool shown = false;      // and they may see it
    bool dirty = false, open = false;
};
constexpr double EVENTS_BURST = 20, EVENTS_PER_S = 10;  // more than anyone clicks. What's over it is dropped
struct viewer {  // a player's session
    uint32_t session = 0, epoch = 0;  // session 0 = their client shows no menus (or hasn't said so yet)
    std::map<std::string, menu> menus;  // by plugin id
    double events_left = EVENTS_BURST, events_at = 0;
    bool may_send(double now) {
        events_left = std::min(EVENTS_BURST, events_left + (now - events_at) * EVENTS_PER_S);
        events_at = now;
        return events_left >= 1 && (events_left--, true);
    }
};
std::map<std::pair<uint16_t, uint32_t>, viewer> g_viewers;  // player id, nonce

double now_s() { return now_ms() / 1000.0; }
uint32_t random_u32() {
    static std::mt19937 rng{std::random_device{}()};
    uint32_t v;
    do v = rng();
    while (!v);
    return v;
}
viewer &viewer_of(const player_slot &slot) { return g_viewers[{slot.id, slot.nonce}]; }

void pump(const player_slot &slot, viewer &v, const std::string &id, menu &m) {
    if (!v.session) return;
    double now = now_s();
    if (m.link.given_up != m.given_up) m.given_up = m.link.given_up, m.dirty = true;  // a piece got lost for good: send it all again
    if (m.dirty && !m.sender.started()) {
        m.dirty = false;
        m.sender.waiting.clear();  // only the latest page counts
        menu_page::writer w;
        w.u8(m.shown ? menu_page::MM_SHOW : menu_page::MM_HIDE);
        w.u32(v.epoch);
        if (m.shown) w.u32(m.version), menu_page::write(w, m.page);
        m.sender.waiting.push_back(std::move(w.out));
    }
    if (m.open && !m.dirty) {
        m.open = false;
        menu_page::writer w;
        w.u8(menu_page::MM_OPEN), w.u32(v.epoch);
        if (m.shown) m.sender.waiting.push_back(std::move(w.out));
    }
    m.sender.pump([&](std::string &&part) { return m.link.out.size() < plugin_msg::WINDOW && !m.link.queue(std::move(part), now); });
    m.link.pump(now, [&](uint32_t mid, const std::string &value) {
        uint8_t body[otp::MAX_PACKET];
        int len = plugin_msg::write_body(body, otp::MAX_BODY, id, m.link.out_stream, mid, &value);
        if (len) send_msg(slot.addr, otp::MENU_MSG, 0, body, len);
    });
}
// What they may see can change while it's up (`role allow`, `role set`).
void check_permission(const player_slot &slot, menu &m) {
    bool show = m.wanted && (m.permission.empty() || player_can(slot, m.permission));
    if (show != m.shown) m.shown = show, m.dirty = true;
}

// ---- a page from Luau ----
struct page_reader {
    lua_State *L;
    const char *where;
    int number;
    [[noreturn]] void fail(const char *what) const {
        if (number) luaL_error(L, "menu: %s %d: %s", where, number, what);
        luaL_error(L, "menu: %s: %s", where, what);
    }
    std::string text(int table, const char *key) const {
        int type = lua_rawgetfield(L, table, key);
        size_t size = 0;
        const char *s = type == LUA_TSTRING || type == LUA_TNUMBER ? lua_tolstring(L, -1, &size) : nullptr;
        if (!s && type != LUA_TNIL) fail((std::string(key) + " must be a string").c_str());
        std::string out(s ? s : "", size);
        lua_pop(L, 1);
        return out;
    }
    bool flag(int table, const char *key) const {
        int type = lua_rawgetfield(L, table, key);
        if (type != LUA_TBOOLEAN && type != LUA_TNIL) fail((std::string(key) + " must be true or false").c_str());
        bool on = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        return on;
    }
    double number_of(int table, const char *key, double other) const {
        int type = lua_rawgetfield(L, table, key);
        if (type != LUA_TNUMBER && type != LUA_TNIL) fail((std::string(key) + " must be a number").c_str());
        double v = type == LUA_TNUMBER ? lua_tonumber(L, -1) : other;
        lua_pop(L, 1);
        return v;
    }
};
const char *const TYPES[menu_page::TYPE_COUNT] = {"text", "button", "input", "number", "select", "toggle", "list", "line"};
const char *const STYLES[menu_page::STYLE_COUNT] = {"plain", "title", "dim", "good", "bad", "warn", "accent"};
template <size_t N> int index_of(const char *const (&names)[N], const std::string &name) {
    for (size_t i = 0; i < N; i++)
        if (name == names[i]) return (int)i;
    return -1;
}
void read_options(const page_reader &r, int table, const char *key, menu_page::item *to) {
    lua_State *L = r.L;
    int type = lua_rawgetfield(L, table, key);
    if (type != LUA_TTABLE) r.fail((std::string("needs ") + key + ", a table").c_str());
    int list = lua_gettop(L), count = lua_objlen(L, list);
    for (int i = 1; i <= count && i <= (int)menu_page::MAX_OPTIONS + 1; i++) {
        menu_page::option o;
        lua_rawgeti(L, list, i);
        if (lua_type(L, -1) == LUA_TSTRING && to->type == menu_page::SELECT) o.id = o.text = lua_tostring(L, -1);
        else if (lua_istable(L, -1)) {
            page_reader row = {L, key, i};
            int at = lua_gettop(L);
            o.id = row.text(at, "id"), o.text = row.text(at, "text");
            if (o.text.empty()) o.text = o.id;
            if (to->type == menu_page::LIST) o.detail = row.text(at, "detail"), o.button = row.text(at, "button"), o.disabled = row.flag(at, "disabled");
        } else r.fail((std::string(key) + ": each one is a table" + (to->type == menu_page::SELECT ? " or a string" : "")).c_str());
        lua_pop(L, 1);
        to->options.push_back(std::move(o));
    }
    lua_pop(L, 1);
}
menu_page::item read_item(lua_State *L, int table, int number) {
    page_reader r = {L, "item", number};
    menu_page::item i;
    std::string name = r.text(table, "type"), style = r.text(table, "style");
    int type = index_of(TYPES, name), look = style.empty() ? 0 : index_of(STYLES, style);
    if (type < 0) r.fail("type must be text, button, input, number, select, toggle, list or line");
    if (look < 0) r.fail("style must be plain, title, dim, good, bad, warn or accent");
    i.type = (menu_page::item_type)type;
    i.style = (uint8_t)look;
    i.id = r.text(table, "id");
    i.text = r.text(table, "text");
    i.hint = r.text(table, "hint");
    i.flags = (uint8_t)((r.flag(table, "live") ? menu_page::IF_LIVE : 0) | (r.flag(table, "disabled") ? menu_page::IF_DISABLED : 0) |
                        (r.flag(table, "sameLine") ? menu_page::IF_SAME_LINE : 0) | (r.flag(table, "search") ? menu_page::IF_SEARCH : 0));
    if (i.type == menu_page::INPUT || i.type == menu_page::SELECT) i.value = r.text(table, "value");
    if (i.type == menu_page::TOGGLE) i.number = r.flag(table, "value");
    if (i.type == menu_page::INPUT) {
        double max = r.number_of(table, "max", 100);
        i.max = max >= 1 && max <= menu_page::MAX_INPUT_TEXT ? (uint16_t)max : 0;
    }
    if (i.type == menu_page::NUMBER) {
        i.lo = r.number_of(table, "min", -menu_page::MAX_NUMBER), i.hi = r.number_of(table, "max", menu_page::MAX_NUMBER);
        i.step = r.number_of(table, "step", 1);
        i.number = r.number_of(table, "value", i.lo > 0 ? i.lo : i.hi < 0 ? i.hi : 0);
    }
    if (i.type == menu_page::SELECT) read_options(r, table, "options", &i);
    if (i.type == menu_page::LIST) read_options(r, table, "rows", &i);
    if (const char *wrong = menu_page::check(i)) r.fail(wrong);
    return i;
}

int l_show(lua_State *L) {  // show(p, page) -> (boolean, string?)
    player_slot *slot = player_arg(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    page_reader r = {L, "page", 0};
    menu_page::page page;
    page.title = r.text(2, "title");
    page.reset = r.flag(2, "reset");
    std::string permission = r.text(2, "can");
    if (lua_rawgetfield(L, 2, "items") != LUA_TTABLE) r.fail("needs items, a table");
    int items = lua_gettop(L), count = lua_objlen(L, items);
    for (int i = 1; i <= count && i <= (int)menu_page::MAX_ITEMS + 1; i++) {
        lua_rawgeti(L, items, i);
        if (!lua_istable(L, -1)) r.fail("items: each one is a table");
        page.items.push_back(read_item(L, lua_gettop(L), i));
        lua_pop(L, 1);
    }
    if (const char *wrong = menu_page::check(page)) r.fail(wrong);
    menu_page::writer w;
    menu_page::write(w, page);
    const char *err = w.out.size() > menu_page::MAX_PAGE - 16 ? "too big (24000 bytes at most)" : !slot ? "player is gone" : nullptr;
    if (!err) {
        plugin &p = *plugin_of(L);
        viewer &v = viewer_of(*slot);
        auto [it, fresh] = v.menus.try_emplace(p.id);
        menu &m = it->second;
        if (fresh) m.link.out_stream = random_u32();
        // the one before is still on its way with a reset in it: the player's input has to go all the same
        if ((m.dirty || !m.sender.waiting.empty()) && m.shown && m.page.reset) page.reset = true;
        m.page = std::move(page);
        m.version++;
        m.permission = permission;
        m.wanted = true;
        check_permission(*slot, m);
        m.dirty |= m.shown;
        pump(*slot, v, p.id, m);
    }
    lua_pushboolean(L, !err);
    if (!err) return 1;
    lua_pushstring(L, err);
    return 2;
}
menu *menu_arg(lua_State *L, player_slot **slot, viewer **v) {  // the plugin's menu for the player in argument 1
    *slot = player_arg(L, 1);
    if (!*slot) return nullptr;
    auto it = g_viewers.find({(*slot)->id, (*slot)->nonce});
    if (it == g_viewers.end()) return nullptr;
    *v = &it->second;
    auto found = it->second.menus.find(plugin_of(L)->id);
    return found != it->second.menus.end() && found->second.wanted ? &found->second : nullptr;
}
int l_hide(lua_State *L) {
    player_slot *slot;
    viewer *v;
    if (menu *m = menu_arg(L, &slot, &v)) {
        m->wanted = false;
        check_permission(*slot, *m);
        pump(*slot, *v, plugin_of(L)->id, *m);
    }
    return 0;
}
int l_open(lua_State *L) {
    player_slot *slot;
    viewer *v;
    menu *m = menu_arg(L, &slot, &v);
    bool ok = m && m->shown && v->session;
    if (ok) m->open = true, pump(*slot, *v, plugin_of(L)->id, *m);
    lua_pushboolean(L, ok);
    return 1;
}
const sub_fn MENU[] = {
    {"show", l_show, "(p: Player, page: MenuPage) -> (boolean, string?)",
     "Puts a page in this player's F2 menu, or replaces the one you have there. What they're typing stays, unless you give that field "
     "another value than last time or set page.reset. false and why when they are gone or the page is too big (24000 bytes). A mistake in "
     "the page is an error. It works before their client has said that it shows menus, and it's taken away when your plugin unloads."},
    {"hide", l_hide, "(p: Player) -> ()", "Takes your page out of their F2 menu."},
    {"open", l_open, "(p: Player) -> boolean",
     "Opens their F2 menu on your page, for example after a command. While they drive or type they only get a note that it's there. "
     "false when they have no page from you or their client shows no menus."},
};

struct pending_event {
    std::string plugin, name;
    uint16_t id;
    uint32_t nonce;
    menu_page::event event;
    menu_page::page page;
};
void deliver(const pending_event &d) {
    plugin *p = nullptr;
    for (plugin *other : plugins_loaded())
        if (other->id == d.plugin && other->L) p = other;
    if (!p) return;
    for (int ref : std::vector<int>(p->handlers[EV_MENU]))
        plugins_call_ref(*p, ref, [&](lua_State *T) {
            push_player(T, d.id, d.nonce, d.name);
            lua_createtable(T, 0, 4);
            lua_pushlstring(T, d.event.id.data(), d.event.id.size());
            lua_setfield(T, -2, "id");
            lua_pushstring(T, d.event.kind == menu_page::CLICK ? "click" : "change");
            lua_setfield(T, -2, "kind");
            if (!d.event.row.empty()) lua_pushlstring(T, d.event.row.data(), d.event.row.size()), lua_setfield(T, -2, "row");
            lua_createtable(T, 0, (int)d.event.fields.size());
            for (const menu_page::field &f : d.event.fields) {
                const menu_page::item *i = d.page.find(f.id);
                if (!i || (i->type == menu_page::SELECT && f.text.empty())) continue;
                lua_pushlstring(T, f.id.data(), f.id.size());
                if (i->type == menu_page::NUMBER) lua_pushnumber(T, f.number);
                else if (i->type == menu_page::TOGGLE) lua_pushboolean(T, f.number != 0);
                else lua_pushlstring(T, f.text.data(), f.text.size());
                lua_rawset(T, -3);
            }
            lua_setfield(T, -2, "values");
            return 2;
        }, "onMenu");
}
// A whole message from the client -> the event for the plugin. False: nothing that it should hear about.
bool take_event(const player_slot &slot, const std::string &id, menu &m, pending_event *out) {
    menu_page::reader r(m.receiver.data.data(), m.receiver.data.size());
    if (r.u8() != menu_page::MM_EVENT) return false;
    r.u32();  // the version they had: what counts is the page they have now
    menu_page::event event;
    check_permission(slot, m);
    if (!menu_page::read(r, &event) || !m.shown || !menu_page::settle(m.page, &event)) return false;
    *out = {id, slot.name, slot.id, slot.nonce, std::move(event), m.page};
    return true;
}
}  // namespace

void build_menu_api(lua_State *L, api_doc *doc) {
    if (doc) {
        doc->types.push_back({"MenuOption", "{ id: string, text: string? }", "One choice of a select. text is what they see, without it the id."});
        doc->types.push_back({"MenuRow", "{ id: string, text: string?, detail: string?, button: string?, disabled: boolean? }",
                              "A row of a list: text, a second line under it, and a button with this text at its end. Without one it can't be pressed."});
        doc->types.push_back(
            {"MenuItem",
             "{ type: \"text\" | \"button\" | \"input\" | \"number\" | \"select\" | \"toggle\" | \"list\" | \"line\", id: string?, text: string?, "
             "style: (\"plain\" | \"title\" | \"dim\" | \"good\" | \"bad\" | \"warn\" | \"accent\")?, value: (string | number | boolean)?, hint: string?, "
             "min: number?, max: number?, step: number?, options: { MenuOption | string }?, rows: { MenuRow }?, live: boolean?, disabled: boolean?, "
             "sameLine: boolean?, search: boolean? }",
             "One thing on a page. All but text and line need an id, each its own. text is the text, the button's, or the label of a field. "
             "input: value, hint (shown while it's empty), max bytes (100, 300 at most). number: value, min, max, step. select: options, value = the "
             "id of the chosen one, hint; they can search in it. toggle: value true or false. list: rows, hint = the text when there are none, "
             "search = a search field above it. live = a change of this field comes as an event of its own. sameLine puts it next to the one before."});
        doc->types.push_back({"MenuPage", "{ title: string, items: { MenuItem }, can: string?, reset: boolean? }",
                              "A page in the F2 menu: title is its name there (32 bytes), 100 items at most, and 600 options and rows together. can = a "
                              "permission: who doesn't have it doesn't see the page and can't press anything on it. reset = forget what they typed."});
        doc->types.push_back({"MenuEvent", "{ id: string, kind: \"click\" | \"change\", row: string?, values: { [string]: any } }",
                              "id = the button, list or live field. row = the id of the row in a list. values = every field of the page by its id: a string, a "
                              "number or a boolean, nil for a select with nothing chosen. Checked against the page you showed last: min and max, max bytes "
                              "and the options hold, and the button is there."});
    }
    add_table(L, doc, "menu", "Your own page in a player's F2 menu (docs/18 \"Menus\"). onMenu gets what they do on it.", MENU, std::size(MENU));
}
bool menu_shown_by(const player_slot &slot) {
    auto it = g_viewers.find({slot.id, slot.nonce});
    return it != g_viewers.end() && it->second.session != 0;
}

void menu_release(const plugin &p) {
    for (auto &[who, v] : g_viewers) {
        auto it = v.menus.find(p.id);
        if (it != v.menus.end()) it->second.wanted = false;  // the tick takes it away, and a reload can put it back
    }
}

void menu_tick() {
    static uint64_t next_check;
    uint64_t now = now_ms();
    bool check = now >= next_check;
    if (check) next_check = now + 1000;
    for (auto it = g_viewers.begin(); it != g_viewers.end();) {
        player_slot *slot = find_player(it->first.first);
        if (!slot || !slot->used || slot->nonce != it->first.second) {
            it = g_viewers.erase(it);
            continue;
        }
        for (auto &[id, m] : it->second.menus) {
            if (check || !m.wanted) check_permission(*slot, m);
            pump(*slot, it->second, id, m);
            m.link.check_gap(now_s(), [](const std::string &) {});
        }
        ++it;
    }
}
}  // namespace plugin_host

using namespace plugin_host;

void on_menu_hello(player_slot &sender, const uint8_t *body, int body_len) {
    uint32_t session;
    if (body_len < 4) return;
    memcpy(&session, body, 4);
    if (!session) return;
    viewer &v = viewer_of(sender);
    if (v.session != session) {  // their mod started again, or this server did: everything from the start
        v.session = session;
        v.epoch = random_u32();
        for (auto &[id, m] : v.menus) {
            m.link = plugin_msg::link();
            m.link.out_stream = random_u32();
            m.given_up = 0;
            m.sender = menu_page::sender();
            m.receiver = menu_page::receiver();
            m.dirty = m.shown;
            m.open = false;
        }
    }
    uint32_t answer[2] = {session, v.epoch};
    send_msg(sender.addr, otp::MENU_HELLO, 0, answer, sizeof answer);
}

void on_menu_msg(player_slot &sender, const uint8_t *body, int body_len) {
    plugin_msg::parsed msg;
    if (!plugin_msg::read_body(body, body_len, true, &msg)) return;
    auto at = g_viewers.find({sender.id, sender.nonce});
    if (at == g_viewers.end() || !at->second.session) return;
    auto it = at->second.menus.find(msg.id);
    if (it == at->second.menus.end()) return;  // no page from that plugin
    menu &m = it->second;
    std::vector<pending_event> ready;
    bool ack = m.link.received(msg.stream, msg.mid, msg.value, msg.len, now_s(), [&](const std::string &value) {
        pending_event event;
        if (m.receiver.take((const uint8_t *)value.data(), value.size(), menu_page::MAX_EVENT) && at->second.may_send(now_s()) && take_event(sender, msg.id, m, &event))
            ready.push_back(std::move(event));
    });
    if (!ack) return;
    uint8_t reply[64];
    int len = plugin_msg::write_body(reply, sizeof reply, msg.id, msg.stream, msg.mid, nullptr);
    if (len) send_msg(sender.addr, otp::MENU_ACK, 0, reply, len);
    for (auto &d : ready) deliver(d);  // after the ACK, and when m isn't needed any more: a handler may kick them or unload a plugin
}

void on_menu_ack(player_slot &sender, const uint8_t *body, int body_len) {
    plugin_msg::parsed ack;
    if (!plugin_msg::read_body(body, body_len, false, &ack)) return;
    auto at = g_viewers.find({sender.id, sender.nonce});
    if (at == g_viewers.end()) return;
    auto it = at->second.menus.find(ack.id);
    if (it != at->second.menus.end()) it->second.link.acked(ack.stream, ack.mid);
}
