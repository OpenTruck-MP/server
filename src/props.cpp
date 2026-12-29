// World props on the server (docs/07): the shared list (PROP_SET / PROP_REMOVE from any joined player), props attached to
// a player, and plugins' props (ot.props). Layout files: props_layouts.cpp. Single thread.
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>

#include <algorithm>

#include "props_internal.h"

// World props (docs/07, PROP_*): the server's list. Players with a role in --prop-roles may create, move or remove props,
// except a plugin's props (ot.props, docs/18 "Props"): those only change through the plugin. Unsaved ones (the default)
// stay out of layouts and the autosave, survive a layout load and go away when the plugin unloads. Saved ones (save = true)
// are written with the plugin id, stay when it unloads, come back after a restart and belong to layouts like players' props.
std::vector<server_prop> g_props;
uint32_t g_next_prop_id = 1;
server_prop *find_prop(uint32_t id) {
    for (auto &prop : g_props)
        if (prop.id == id) return &prop;
    return nullptr;
}
void send_prop(const sockaddr_in &to, const server_prop &prop) {
    send_msg(to, otp::PROP_SET, prop.owner, prop.body.data(), (int)prop.body.size());
}
static void send_prop_list(const sockaddr_in &to) {
    uint8_t body[2 + 4 * otp::MAX_PROPS];
    uint16_t count = (uint16_t)g_props.size();
    memcpy(body, &count, 2);
    for (size_t i = 0; i < g_props.size(); i++) memcpy(body + 2 + 4 * i, &g_props[i].id, 4);
    send_msg(to, otp::PROP_LIST, 0, body, 2 + 4 * count);
}
void send_props(const sockaddr_in &to) {
    for (auto &prop : g_props) send_prop(to, prop);
    send_prop_list(to);
}
bool g_props_dirty;  // autosave pending (docs/07 "Layouts")
uint64_t g_props_changed_ms;
void props_changed() {  // the autosave
    g_props_dirty = true;
    g_props_changed_ms = now_ms();
}
std::string g_prop_roles = "owner,admin";
bool props_allowed(player_slot &sender) {
    if (g_prop_roles == "all") return true;
    std::string role = role_of(sender);
    if (!role.empty())
        for (size_t at = 0; at <= g_prop_roles.size();) {
            size_t end = std::min(g_prop_roles.find(',', at), g_prop_roles.size());
            if (!_stricmp(g_prop_roles.substr(at, end - at).c_str(), role.c_str())) return true;
            at = end + 1;
        }
    if (now_ms() - sender.last_prop_refusal_ms > 5000) {
        sender.last_prop_refusal_ms = now_ms();
        log_line("player %u '%s': prop change refused (role '%s', --prop-roles %s)", sender.id, sender.name.c_str(), role.c_str(),
                 g_prop_roles.c_str());
        chat_system(sender, "Only staff can change props on this server.");
    }
    return false;
}
void on_prop_set(player_slot &sender, const uint8_t *body, int body_len) {
    otp::prop_body prop_msg;
    if (body_len < (int)sizeof prop_msg) return;
    memcpy(&prop_msg, body, sizeof prop_msg);
    if (!prop_msg.path_len || prop_msg.path_len > otp::MAX_PROP_PATH || body_len < (int)sizeof prop_msg + prop_msg.path_len ||
        body[sizeof prop_msg] != '/')
        return;
    for (int i = 0; i < prop_msg.path_len; i++)  // it ends up as a line in the layout files
        if (body[sizeof prop_msg + i] <= ' ' || body[sizeof prop_msg + i] == '\\') return;
    if (!props_allowed(sender)) {
        if (const server_prop *prop = find_prop(prop_msg.id)) send_prop(sender.addr, *prop);  // put it back on their side
        return;
    }
    for (int i = 0; i < 3; i++)
        if (!isfinite(prop_msg.pos[i])) return;
    for (int i = 0; i < 4; i++)
        if (!isfinite(prop_msg.q[i])) return;
    server_prop *prop;
    bool created = prop_msg.id == 0;
    if (created) {
        if (g_props.size() >= otp::MAX_PROPS) {
            log_line("player %u: prop refused (limit %d)", sender.id, otp::MAX_PROPS);
            return;
        }
        g_props.push_back({g_next_prop_id++, sender.id, {}, "", true});
        prop = &g_props.back();
        prop_msg.id = prop->id;
    } else if (!(prop = find_prop(prop_msg.id))) {
        return;  // removed meanwhile
    } else if (!prop->plugin.empty()) {
        log_line("player %u: prop %u belongs to plugin %s; not moved", sender.id, prop->id, prop->plugin.c_str());
        return;
    }
    // attachment block (docs/07 "Attachment"): kept only when valid and the target player is here; else a world prop
    otp::prop_attach attach = {};
    bool attached = false;
    if ((prop_msg.flags & otp::PF_ATTACHED) && body_len >= (int)(sizeof prop_msg + prop_msg.path_len + sizeof attach)) {
        memcpy(&attach, body + sizeof prop_msg + prop_msg.path_len, sizeof attach);
        attached = attach.part >= otp::PP_TRUCK && attach.part <= otp::PP_TRAILER;
        for (float v : attach.off) attached &= isfinite(v) && fabsf(v) <= otp::MAX_ATTACH_OFF;
        for (float v : attach.q) attached &= isfinite(v) != 0;
        bool target_here = false;
        for (auto &other : g_players) target_here |= other.used && other.id == attach.player;
        if (attached && !target_here)
            log_line("player %u: prop attached to absent player %u; kept as a world prop", sender.id, attach.player);
        attached &= target_here;
        attach.pad = 0;
    }
    uint8_t light = (prop_msg.flags & otp::PF_LIGHT_MASK) >> otp::PF_LIGHT_SHIFT;
    if (light > otp::PL_NOT_BEACONS) light = 0;
    prop_msg.flags = (uint8_t)((attached ? otp::PF_ATTACHED : 0) | (light << otp::PF_LIGHT_SHIFT) | (prop_msg.flags & otp::PF_SOLID));
    prop->body.assign((const uint8_t *)&prop_msg, (const uint8_t *)&prop_msg + sizeof prop_msg);
    prop->body.insert(prop->body.end(), body + sizeof prop_msg, body + sizeof prop_msg + prop_msg.path_len);
    if (attached) prop->body.insert(prop->body.end(), (const uint8_t *)&attach, (const uint8_t *)&attach + sizeof attach);
    log_line("prop %u %s by player %u '%s': %.*s at (%.1f, %.1f, %.1f)", prop->id, created ? "created" : "moved", sender.id,
             sender.name.c_str(), prop_msg.path_len, (const char *)body + sizeof prop_msg, prop_msg.pos[0], prop_msg.pos[1],
             prop_msg.pos[2]);
    if (attached)
        log_line("prop %u attached to player %u's %s, offset (%.2f, %.2f, %.2f)", prop->id, attach.player,
                 attach.part == otp::PP_TRUCK ? "truck" : attach.part == otp::PP_CABIN ? "cabin" : "trailer", attach.off[0],
                 attach.off[1], attach.off[2]);
    props_changed();
    for (auto &other : g_players)
        if (other.used) send_prop(other.addr, *prop);
}
bool prop_attached_to(const server_prop &prop, uint16_t *player) {
    otp::prop_body prop_msg;
    memcpy(&prop_msg, prop.body.data(), sizeof prop_msg);
    if (!(prop_msg.flags & otp::PF_ATTACHED) ||
        prop.body.size() < sizeof prop_msg + prop_msg.path_len + sizeof(otp::prop_attach))
        return false;
    otp::prop_attach attach;
    memcpy(&attach, prop.body.data() + sizeof prop_msg + prop_msg.path_len, sizeof attach);
    *player = attach.player;
    return true;
}
// A player's escort signs etc. go with them (their ids don't come back; a core hot reload keeps the id, so it isn't a leave).
void props_player_left(uint16_t id) {
    for (size_t i = 0; i < g_props.size();) {
        uint16_t attached_to;
        if (!prop_attached_to(g_props[i], &attached_to) || attached_to != id) {
            i++;
            continue;
        }
        otp::prop_remove_body remove = {g_props[i].id};
        log_line("prop %u removed: attached to player %u, who left", remove.id, id);
        g_props.erase(g_props.begin() + i);
        props_changed();
        for (auto &other : g_players)
            if (other.used) send_msg(other.addr, otp::PROP_REMOVE, 0, &remove, sizeof remove);
    }
}
void on_prop_remove(player_slot &sender, const uint8_t *body, int body_len) {
    otp::prop_remove_body remove;
    if (body_len < (int)sizeof remove) return;
    memcpy(&remove, body, sizeof remove);
    if (!props_allowed(sender)) {
        send_props(sender.addr);  // their client already dropped them
        return;
    }
    if (remove.id == 0) {  // all players' props; plugin props stay (the clients drop them too, then get them back below)
        size_t before = g_props.size();
        g_props.erase(std::remove_if(g_props.begin(), g_props.end(), [](const server_prop &prop) { return prop.plugin.empty(); }),
                      g_props.end());
        log_line("player %u '%s' removed all %zu prop(s)", sender.id, sender.name.c_str(), before - g_props.size());
    } else {
        server_prop *prop = find_prop(remove.id);
        if (!prop) return;
        if (!prop->plugin.empty()) {
            log_line("player %u: prop %u belongs to plugin %s; not removed", sender.id, prop->id, prop->plugin.c_str());
            send_prop(sender.addr, *prop);  // their client already dropped it
            return;
        }
        g_props.erase(g_props.begin() + (prop - g_props.data()));
        log_line("player %u '%s' removed prop %u", sender.id, sender.name.c_str(), remove.id);
    }
    props_changed();
    for (auto &other : g_players)
        if (other.used) {
            send_msg(other.addr, otp::PROP_REMOVE, sender.id, &remove, sizeof remove);
            if (!remove.id) send_props(other.addr);
        }
}

// ---- plugin props (ot.props, docs/18 "Props") ----
// Validated like a player's PROP_SET. Moves are batched: a changed prop goes out with the next props_tick (100 ms).
static std::vector<uint32_t> g_props_to_send;
static bool spec_ok(const prop_spec &spec, std::string *err) {
    if (spec.path.empty() || spec.path.size() > otp::MAX_PROP_PATH || spec.path[0] != '/') {
        *err = "model must be a game path starting with / (<= 160 chars)";
        return false;
    }
    for (char c : spec.path)
        if ((unsigned char)c <= ' ' || c == '\\') {
            *err = "model path has spaces or control characters";
            return false;
        }
    bool finite = true;
    for (double v : spec.pos) finite &= isfinite(v) != 0;
    for (float v : spec.q) finite &= isfinite(v) != 0;
    if (!finite) {
        *err = "position or rotation is not a number";
        return false;
    }
    if (spec.light > otp::PL_NOT_BEACONS) {
        *err = "bad light mode";
        return false;
    }
    if (spec.attached) {
        bool ok = spec.attach.part >= otp::PP_TRUCK && spec.attach.part <= otp::PP_TRAILER;
        for (float v : spec.attach.off) ok &= isfinite(v) && fabsf(v) <= otp::MAX_ATTACH_OFF;
        for (float v : spec.attach.q) ok &= isfinite(v) != 0;
        if (!ok) {
            *err = "bad attachment (offsets within 30 m)";
            return false;
        }
        player_slot *target = find_player(spec.attach.player);
        if (!target) {
            *err = "attach: that player is not online";
            return false;
        }
    }
    return true;
}
static void spec_to_body(uint32_t id, const prop_spec &spec, std::vector<uint8_t> *body) {
    otp::prop_body prop_msg = {};
    prop_msg.id = id;
    memcpy(prop_msg.pos, spec.pos, sizeof prop_msg.pos);
    memcpy(prop_msg.q, spec.q, sizeof prop_msg.q);
    prop_msg.look = spec.look;
    prop_msg.variant = spec.variant;
    prop_msg.flags = (uint8_t)((spec.attached ? otp::PF_ATTACHED : 0) | (spec.light << otp::PF_LIGHT_SHIFT) |
                               (spec.solid ? otp::PF_SOLID : 0));
    prop_msg.path_len = (uint8_t)spec.path.size();
    body->assign((const uint8_t *)&prop_msg, (const uint8_t *)&prop_msg + sizeof prop_msg);
    body->insert(body->end(), spec.path.begin(), spec.path.end());
    if (spec.attached) {
        otp::prop_attach attach = spec.attach;
        attach.pad = 0;
        body->insert(body->end(), (const uint8_t *)&attach, (const uint8_t *)&attach + sizeof attach);
    }
}
uint32_t prop_spawn(const prop_spec &spec, const std::string &plugin, std::string *err) {
    if (!spec_ok(spec, err)) return 0;
    if (g_props.size() >= otp::MAX_PROPS) {
        *err = "the server has the most props it can send (" + std::to_string(otp::MAX_PROPS) + ")";
        return 0;
    }
    if (spec.save && !spec.layout.empty() && !props_layout_live(spec.layout)) {
        *err = "layout " + spec.layout + " is not loaded (ot.props.loadLayout first)";
        return 0;
    }
    server_prop prop{g_next_prop_id++, 0, {}, plugin, spec.save, spec.save ? spec.layout : ""};
    spec_to_body(prop.id, spec, &prop.body);
    g_props.push_back(prop);
    if (prop.save) prop_saved_changed(prop);
    g_props_to_send.push_back(prop.id);
    log_line("prop %u created by plugin %s: %s at (%.1f, %.1f, %.1f)%s", prop.id, plugin.c_str(), spec.path.c_str(), spec.pos[0],
             spec.pos[1], spec.pos[2], spec.attached ? " (attached)" : "");
    return prop.id;
}
bool prop_update(uint32_t id, const prop_spec &spec, const std::string &plugin, std::string *err) {
    server_prop *prop = find_prop(id);
    if (!prop || prop->plugin != plugin) {
        *err = "no such prop of this plugin";
        return false;
    }
    if (!spec_ok(spec, err)) return false;
    spec_to_body(id, spec, &prop->body);
    if (prop->save) prop_saved_changed(*prop);  // also when it stops being saved: rewrite without it
    prop->save = spec.save;
    if (prop->save) prop_saved_changed(*prop);
    if (std::find(g_props_to_send.begin(), g_props_to_send.end(), id) == g_props_to_send.end()) g_props_to_send.push_back(id);
    return true;
}
bool prop_get(uint32_t id, prop_spec *spec, std::string *plugin, uint16_t *owner) {
    server_prop *prop = find_prop(id);
    if (!prop) return false;
    otp::prop_body prop_msg;
    memcpy(&prop_msg, prop->body.data(), sizeof prop_msg);
    *spec = prop_spec{};
    spec->path.assign((const char *)prop->body.data() + sizeof prop_msg, prop_msg.path_len);
    memcpy(spec->pos, prop_msg.pos, sizeof spec->pos);
    memcpy(spec->q, prop_msg.q, sizeof spec->q);
    spec->look = prop_msg.look;
    spec->variant = prop_msg.variant;
    spec->light = (prop_msg.flags & otp::PF_LIGHT_MASK) >> otp::PF_LIGHT_SHIFT;
    spec->solid = (prop_msg.flags & otp::PF_SOLID) != 0;
    spec->attached = (prop_msg.flags & otp::PF_ATTACHED) &&
                     prop->body.size() >= sizeof prop_msg + prop_msg.path_len + sizeof(otp::prop_attach);
    if (spec->attached) memcpy(&spec->attach, prop->body.data() + sizeof prop_msg + prop_msg.path_len, sizeof spec->attach);
    spec->save = prop->save;
    spec->layout = prop->layout;
    *plugin = prop->plugin;
    *owner = prop->owner;
    return true;
}
std::vector<uint32_t> prop_ids() {
    std::vector<uint32_t> ids;
    for (auto &prop : g_props) ids.push_back(prop.id);
    return ids;
}
bool prop_remove_by(uint32_t id, const std::string &plugin) {
    server_prop *prop = find_prop(id);
    if (!prop || prop->plugin != plugin) return false;
    server_prop gone = *prop;
    g_props.erase(g_props.begin() + (prop - g_props.data()));
    if (gone.save) prop_saved_changed(gone);
    g_props_to_send.erase(std::remove(g_props_to_send.begin(), g_props_to_send.end(), id), g_props_to_send.end());
    otp::prop_remove_body remove = {id};
    for (auto &other : g_players)
        if (other.used) send_msg(other.addr, otp::PROP_REMOVE, 0, &remove, sizeof remove);
    return true;
}
void props_remove_owned(const std::string &plugin) {  // a plugin unloaded: its unsaved props go
    std::vector<uint32_t> ids;
    for (auto &prop : g_props)
        if (prop.plugin == plugin && !prop.save) ids.push_back(prop.id);
    for (uint32_t id : ids) prop_remove_by(id, plugin);
    if (!ids.empty()) log_line("props: %zu unsaved prop(s) of plugin %s removed", ids.size(), plugin.c_str());
}
void props_tick() {  // 100 ms: send the plugin props that changed; plugin layouts due for a rewrite
    props_layouts_flush(false);
    for (uint32_t id : g_props_to_send)
        if (server_prop *prop = find_prop(id))
            for (auto &other : g_players)
                if (other.used) send_prop(other.addr, *prop);
    g_props_to_send.clear();
}

