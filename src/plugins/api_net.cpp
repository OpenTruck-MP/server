// ot.net for server plugins (docs/18 "Plugin messages"): Luau values to and from the plugin's own client part, over
// PLUGIN_MSG / PLUGIN_ACK (codec and resend rules in common/plugin_msg.h, the same file the client uses). One link per
// player session and plugin. Everything a client sends is hostile: malformed bodies, unknown plugins, plugins without an
// onClientMessage handler and floods are dropped without an ACK, and the plugin still has to check every field itself.
#include <iterator>
#include <random>

#include "plugin_host.h"
#include "plugin_msg.h"

namespace plugin_host {
namespace {
struct link_key {
    uint16_t player;
    uint32_t nonce;
    std::string plugin;
    bool operator<(const link_key &o) const {
        if (player != o.player) return player < o.player;
        if (nonce != o.nonce) return nonce < o.nonce;
        return plugin < o.plugin;
    }
};
std::map<link_key, plugin_msg::link> g_links;
uint64_t g_dropped_logged_ms;
unsigned g_dropped_quiet;  // drops not logged since the last line

double now_s() { return now_ms() / 1000.0; }
uint32_t random_stream() {
    static std::mt19937 rng{std::random_device{}()};
    uint32_t v;
    do v = rng();
    while (!v);
    return v;
}
plugin_msg::link &link_for(const player_slot &slot, const std::string &id) {
    auto [it, fresh] = g_links.try_emplace(link_key{slot.id, slot.nonce, id});
    if (fresh) it->second.out_stream = random_stream();
    return it->second;
}
void pump(const link_key &key, plugin_msg::link &l) {
    player_slot *slot = find_player(key.player);
    if (!slot || !slot->used || slot->nonce != key.nonce) return;
    l.pump(now_s(), [&](uint32_t mid, const std::string &value) {
        uint8_t body[otp::MAX_PACKET];
        int len = plugin_msg::write_body(body, sizeof body - otp::HEADER_SIZE, key.plugin, l.out_stream, mid, &value);
        if (len) send_msg(slot->addr, otp::PLUGIN_MSG, 0, body, len);
    });
}
plugin *receiver(const std::string &id) {  // a loaded plugin with a server VM that listens for its client part
    for (plugin *p : plugins_loaded())
        if (p->id == id && p->L && !p->handlers[EV_CLIENT_MESSAGE].empty()) return p;
    return nullptr;
}
struct pending_delivery {
    std::string plugin;
    uint16_t id;
    uint32_t nonce;
    std::string name, value;
};
void deliver(const pending_delivery &d) {  // every onClientMessage handler of that plugin, if it still listens
    plugin *p = receiver(d.plugin);
    if (!p) return;
    for (int ref : std::vector<int>(p->handlers[EV_CLIENT_MESSAGE]))
        plugins_call_ref(*p, ref, [&](lua_State *T) {
            push_player(T, d.id, d.nonce, d.name);
            if (!plugin_msg::decode(T, (const uint8_t *)d.value.data(), d.value.size())) lua_pushnil(T);
            return 2;
        }, "onClientMessage");
}
void log_drop(const player_slot &sender, const char *why) {  // at most one line per 10 s: a flood must not flood the log
    if (g_dropped_logged_ms && now_ms() - g_dropped_logged_ms < 10000) {
        g_dropped_quiet++;
        return;
    }
    g_dropped_logged_ms = now_ms();
    log_line("plugins: player %u '%s': PLUGIN_MSG dropped (%s)%s", sender.id, sender.name.c_str(), why,
             g_dropped_quiet ? (" (+" + std::to_string(g_dropped_quiet) + " more since the last line)").c_str() : "");
    g_dropped_quiet = 0;
}

const char *queue(plugin &p, const player_slot &slot, std::string &&value) {
    plugin_msg::link &l = link_for(slot, p.id);
    const char *err = l.queue(std::move(value), now_s());
    if (!err) pump(link_key{slot.id, slot.nonce, p.id}, l);
    return err;
}
int l_send(lua_State *L) {  // send(p, msg) -> (boolean, string?)
    player_slot *slot = player_arg(L, 1);
    std::string value;
    const char *err = plugin_msg::encode(L, 2, &value);
    if (!err && !slot) err = "player is gone";
    if (!err) err = queue(*plugin_of(L), *slot, std::move(value));
    lua_pushboolean(L, !err);
    if (!err) return 1;
    lua_pushstring(L, err);
    return 2;
}
int l_broadcast(lua_State *L) {  // broadcast(msg) -> (number, string?): how many players it was queued for
    std::string value;
    const char *err = plugin_msg::encode(L, 1, &value);
    int count = 0;
    if (!err)
        for (auto &slot : g_players)
            if (slot.used && !queue(*plugin_of(L), slot, std::string(value))) count++;
    lua_pushinteger(L, count);
    if (!err) return 1;
    lua_pushstring(L, err);
    return 2;
}
const sub_fn NET[] = {
    {"send", l_send, "(p: Player, msg: any) -> (boolean, string?)",
     "Send a value to this plugin's client part in p's game (its ot.onMessage). msg: nil, boolean, number, string or a "
     "table of those (an array, or string keys), at most 1000 bytes encoded, 8 levels, 256 values. Reliable and in order; "
     "false + why when it can't be queued (too big, 20 per second per player, 32 waiting, player gone). A player without "
     "the client part (declined, older client) never acknowledges it: it is dropped after 5 s."},
    {"broadcast", l_broadcast, "(msg: any) -> (number, string?)",
     "ot.net.send to everyone online. Returns how many players it was queued for (and why not, for a value that can't be sent)."},
};
}  // namespace

void build_net_api(lua_State *L, api_doc *doc) {
    add_table(L, doc, "net", "Messages with this plugin's own client part (docs/18 \"Plugin messages\").", NET, std::size(NET));
}

void net_release(const plugin &p) {
    for (auto it = g_links.begin(); it != g_links.end();)
        it = it->first.plugin == p.id ? g_links.erase(it) : std::next(it);
}

void net_tick() {
    double now = now_s();
    std::vector<pending_delivery> ready;  // delivered after the loop: a handler may unload a plugin (erasing links)
    for (auto it = g_links.begin(); it != g_links.end();) {
        player_slot *slot = find_player(it->first.player);
        if (!slot || !slot->used || slot->nonce != it->first.nonce) {
            it = g_links.erase(it);
            continue;
        }
        pump(it->first, it->second);
        it->second.check_gap(now, [&](const std::string &value) {
            ready.push_back({it->first.plugin, slot->id, slot->nonce, slot->name, value});
        });
        ++it;
    }
    for (auto &d : ready) deliver(d);
}
}  // namespace plugin_host

using namespace plugin_host;

void on_plugin_msg(player_slot &sender, const uint8_t *body, int body_len) {
    plugin_msg::parsed msg;
    if (!plugin_msg::read_body(body, body_len, true, &msg)) return log_drop(sender, "malformed");
    plugin *p = receiver(msg.id);
    if (!p) return log_drop(sender, ("no server plugin '" + msg.id + "' listening").c_str());
    // Check the value before taking it (no ACK for garbage): decode once on the plugin's thread and throw it away.
    int top = lua_gettop(p->T);
    bool ok = plugin_msg::decode(p->T, msg.value, msg.len);
    lua_settop(p->T, top);
    if (!ok) return log_drop(sender, "bad value");
    std::vector<pending_delivery> ready;
    bool ack = link_for(sender, msg.id).received(msg.stream, msg.mid, msg.value, msg.len, now_s(), [&](const std::string &value) {
        ready.push_back({msg.id, sender.id, sender.nonce, sender.name, value});
    });
    if (!ack) return log_drop(sender, "rate limit or too far ahead");
    uint8_t reply[64];
    int len = plugin_msg::write_body(reply, sizeof reply, msg.id, msg.stream, msg.mid, nullptr);
    if (len) send_msg(sender.addr, otp::PLUGIN_ACK, 0, reply, len);
    for (auto &d : ready) deliver(d);  // after the ACK: a handler may kick the sender
}

void on_plugin_ack(player_slot &sender, const uint8_t *body, int body_len) {
    plugin_msg::parsed ack;
    if (!plugin_msg::read_body(body, body_len, false, &ack)) return;
    auto it = g_links.find(link_key{sender.id, sender.nonce, ack.id});
    if (it != g_links.end()) it->second.acked(ack.stream, ack.mid);
}
