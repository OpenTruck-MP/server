// Prop layout files (docs/07 "Layouts"): the autosave, players' named layouts (PROP_LAYOUT) and plugins' own layouts
// (ot.props save = true, layout = "name"). Single thread.
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <map>
#include <set>

#include "props_internal.h"

// ---- prop layouts on disk (docs/07 "Layouts") ----
// Text, one prop per line: x y z qw qx qy qz look(hex) variant(hex) owner path [light]. '#' lines are comments.
// light (otp::prop_light) is optional: files from before it load with 0 (the model's default).
// The optional last column is the plugin that owns the prop (ot.props save = true).
// <dir>/_autosave.props mirrors the live list (written 2 s after a change, loaded at start); <dir>/<name>.props are named
// saves. A plugin's own layout (save = true, layout = "name") is <dir>/<name>.props too: rewritten 2 s after one of its
// props changes, and only while it is loaded (ot.props.loadLayout); names are shared with players' layouts.
std::string g_layout_dir;  // --layouts <dir>, default "layouts" next to the exe

static bool layout_name_ok(const std::string &name) {
    if (name.empty() || name.size() > otp::MAX_LAYOUT_NAME) return false;
    for (char c : name)
        if (!isalnum((unsigned char)c) && c != '_' && c != '-') return false;
    return true;
}
std::string layout_path(const std::string &name) { return g_layout_dir + OT_SLASH + name + ".props"; }

bool layout_write(const std::string &file, size_t *count, const std::string *only_layout) {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    std::string tmp = file + ".tmp";
    FILE *out = fopen(tmp.c_str(), "w");
    if (!out) return false;
    fprintf(out, "# opentruck props v1: x y z qw qx qy qz look variant owner path [light (+8 = solid)] [plugin]\n");
    size_t written = 0;
    for (auto &prop : g_props) {
        uint16_t attached_to;
        if (prop_attached_to(prop, &attached_to)) continue;  // tied to a player's session (ids don't survive a restart)
        if (!prop.save) continue;                              // a plugin's unsaved prop
        if (only_layout && prop.layout != *only_layout) continue;
        written++;
        otp::prop_body prop_msg;
        memcpy(&prop_msg, prop.body.data(), sizeof prop_msg);
        std::string path((const char *)prop.body.data() + sizeof prop_msg, prop_msg.path_len);
        fprintf(out, "%.17g %.17g %.17g %.9g %.9g %.9g %.9g %llx %llx %u %s %u%s%s\n", prop_msg.pos[0], prop_msg.pos[1],
                prop_msg.pos[2], prop_msg.q[0], prop_msg.q[1], prop_msg.q[2], prop_msg.q[3], (unsigned long long)prop_msg.look,
                (unsigned long long)prop_msg.variant, prop.owner, path.c_str(),
                (unsigned)((prop_msg.flags & otp::PF_LIGHT_MASK) >> otp::PF_LIGHT_SHIFT) | ((prop_msg.flags & otp::PF_SOLID) ? 8u : 0u),
                prop.plugin.empty() ? "" : " ",
                prop.plugin.c_str());
    }
    bool ok = !ferror(out);
    fclose(out);
    if (!ok || !MoveFileExA(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileA(tmp.c_str());
        return false;
    }
    *count = written;
    return true;
}

// A layout file's props with new ids (plugin column as written). false if it can't be read.
static bool read_layout_file(const std::string &file, std::vector<server_prop> *loaded, size_t room) {
    FILE *in = fopen(file.c_str(), "r");
    if (!in) return false;
    char line[512];
    while (fgets(line, sizeof line, in) && loaded->size() < room) {
        if (line[0] == '#' || line[0] == '\n') continue;
        otp::prop_body prop_msg = {};
        unsigned long long look, variant;
        unsigned owner, light = 0;
        char path[otp::MAX_PROP_PATH + 1], plugin[33] = {};
        if (sscanf(line, "%lf %lf %lf %f %f %f %f %llx %llx %u %160s %u %32s", &prop_msg.pos[0], &prop_msg.pos[1], &prop_msg.pos[2],
                   &prop_msg.q[0], &prop_msg.q[1], &prop_msg.q[2], &prop_msg.q[3], &look, &variant, &owner, path, &light,
                   plugin) < 11 ||
            path[0] != '/')
            continue;
        if ((light & 7) <= otp::PL_NOT_BEACONS) prop_msg.flags = (uint8_t)((light & 7) << otp::PF_LIGHT_SHIFT);
        if (light & 8) prop_msg.flags |= otp::PF_SOLID;
        bool finite = true;
        for (double v : prop_msg.pos) finite &= isfinite(v) != 0;
        for (float v : prop_msg.q) finite &= isfinite(v) != 0;
        if (!finite) continue;
        prop_msg.look = look;
        prop_msg.variant = variant;
        prop_msg.path_len = (uint8_t)strlen(path);
        prop_msg.id = g_next_prop_id++;
        server_prop prop{prop_msg.id, (uint16_t)owner, {}, plugin, true};
        prop.body.assign((const uint8_t *)&prop_msg, (const uint8_t *)&prop_msg + sizeof prop_msg);
        prop.body.insert(prop.body.end(), path, path + prop_msg.path_len);
        loaded->push_back(prop);
    }
    fclose(in);
    return true;
}

// Replace the live list with a file's props (new ids) and tell everyone. Returns -1 if the file can't be read.
// A plugin's unsaved props and its own loaded layouts stay; everything else is replaced.
int layout_read(const std::string &file) {
    std::vector<server_prop> loaded;
    if (!read_layout_file(file, &loaded, otp::MAX_PROPS)) return -1;
    otp::prop_remove_body remove_all = {0};
    for (auto &other : g_players)
        if (other.used) send_msg(other.addr, otp::PROP_REMOVE, 0, &remove_all, sizeof remove_all);
    for (auto &prop : g_props)  // a plugin's unsaved props and its own layouts stay (its autosaved ones are part of the layout)
        if ((!prop.save || !prop.layout.empty()) && loaded.size() < otp::MAX_PROPS) loaded.push_back(prop);
    g_props = loaded;
    for (auto &other : g_players)
        if (other.used) send_props(other.addr);
    return (int)g_props.size();
}

static void send_text(const sockaddr_in &to, const char *fmt, ...) {
    char text[otp::MAX_SERVER_TEXT + 1];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    uint8_t body[1 + otp::MAX_SERVER_TEXT];
    body[0] = (uint8_t)strlen(text);
    memcpy(body + 1, text, body[0]);
    send_msg(to, otp::SERVER_TEXT, 0, body, 1 + body[0]);
}

void on_prop_layout(player_slot &sender, const uint8_t *body, int body_len) {
    otp::layout_body request;
    if (body_len < (int)sizeof request) return;
    memcpy(&request, body, sizeof request);
    if (body_len < (int)sizeof request + request.name_len) return;
    std::string name((const char *)body + sizeof request, request.name_len);
    if (request.op != otp::LO_LIST && !layout_name_ok(name)) {
        send_text(sender.addr, "layout name must be 1..32 of A-Z a-z 0-9 _ -");
        return;
    }
    if (request.op != otp::LO_LIST && !props_allowed(sender)) return;
    size_t count = 0;
    switch (request.op) {
    case otp::LO_SAVE:
        if (layout_write(layout_path(name), &count)) {
            log_line("player %u '%s' saved layout '%s' (%zu props)", sender.id, sender.name.c_str(), name.c_str(), count);
            send_text(sender.addr, "saved %zu prop(s) as layout '%s'", count, name.c_str());
        } else {
            send_text(sender.addr, "could not write layout '%s'", name.c_str());
        }
        break;
    case otp::LO_LOAD: {
        int loaded = layout_read(layout_path(name));
        if (loaded < 0) {
            send_text(sender.addr, "no layout '%s' (model layouts lists them)", name.c_str());
            break;
        }
        props_changed();
        log_line("player %u '%s' loaded layout '%s' (%d props)", sender.id, sender.name.c_str(), name.c_str(), loaded);
        for (auto &other : g_players)
            if (other.used)
                send_text(other.addr, "player %u '%s' loaded layout '%s' (%d prop(s))", sender.id, sender.name.c_str(),
                          name.c_str(), loaded);
        break;
    }
    case otp::LO_DELETE:
        if (DeleteFileA(layout_path(name).c_str())) send_text(sender.addr, "deleted layout '%s'", name.c_str());
        else send_text(sender.addr, "no layout '%s'", name.c_str());
        break;
    case otp::LO_LIST: {
        std::string list;
        WIN32_FIND_DATAA found;
        HANDLE search = FindFirstFileA((g_layout_dir + OT_SLASH "*.props").c_str(), &found);
        int layouts = 0;
        if (search != INVALID_HANDLE_VALUE) {
            do {
                std::string layout = found.cFileName;
                layout.resize(layout.size() - 6);  // ".props"
                if (layout == "_autosave") continue;
                if (!list.empty()) list += ", ";
                list += layout;
                layouts++;
            } while (FindNextFileA(search, &found));
            FindClose(search);
        }
        if (list.size() > otp::MAX_SERVER_TEXT - 24) list = list.substr(0, otp::MAX_SERVER_TEXT - 28) + "...";
        send_text(sender.addr, "%d layout(s): %s", layouts, layouts ? list.c_str() : "(none)");
        break;
    }
    default: break;
    }
}

// ---- plugins' own layouts (ot.props.loadLayout / unloadLayout, spawn{save = true, layout = "name"}) ----
static std::set<std::string> g_live_layouts;           // loaded by a plugin (only these are rewritten)
static std::map<std::string, uint64_t> g_layouts_due;  // layout -> when it changed
bool props_layout_live(const std::string &name) { return g_live_layouts.count(name) != 0; }
bool props_layout_name_ok(const std::string &name) { return layout_name_ok(name) && name != "_autosave"; }
void prop_saved_changed(const server_prop &prop) {
    if (prop.layout.empty()) props_changed();
    else if (g_live_layouts.count(prop.layout)) g_layouts_due[prop.layout] = now_ms();
}
void props_layouts_flush(bool now) {  // rewrite plugin layouts 2 s after their last change (all of them at shutdown)
    for (auto it = g_layouts_due.begin(); it != g_layouts_due.end();) {
        if (!now && now_ms() - it->second < 2000) {
            ++it;
            continue;
        }
        size_t written = 0;
        if (!layout_write(layout_path(it->first), &written, &it->first))
            log_line("props: could not write layout %s", it->first.c_str());
        it = g_layouts_due.erase(it);
    }
}
int props_layout_load(const std::string &name, const std::string &plugin, std::string *err) {
    if (!props_layout_name_ok(name)) {
        *err = "layout names: 1..32 of A-Z a-z 0-9 _ - (not _autosave)";
        return -1;
    }
    if (g_live_layouts.count(name)) {
        *err = "layout " + name + " is already loaded";
        return -1;
    }
    std::vector<server_prop> loaded;
    if (!read_layout_file(layout_path(name), &loaded, otp::MAX_PROPS - g_props.size())) {
        g_live_layouts.insert(name);  // a new, empty layout: spawn{layout = name} fills it
        return 0;
    }
    g_live_layouts.insert(name);
    for (auto &prop : loaded) {
        prop.plugin = plugin;
        prop.layout = name;
        g_props.push_back(prop);
        for (auto &other : g_players)
            if (other.used) send_prop(other.addr, prop);
    }
    log_line("props: plugin %s loaded layout %s (%zu props)", plugin.c_str(), name.c_str(), loaded.size());
    return (int)loaded.size();
}
int props_layout_unload(const std::string &name, const std::string &plugin) {  // out of the world; the file stays
    if (!g_live_layouts.count(name)) return 0;
    props_layouts_flush(true);  // pending edits first
    std::vector<uint32_t> ids;
    for (auto &prop : g_props)
        if (prop.layout == name && prop.plugin == plugin) ids.push_back(prop.id);
    for (uint32_t id : ids) {
        g_props.erase(g_props.begin() + (find_prop(id) - g_props.data()));
        otp::prop_remove_body remove = {id};
        for (auto &other : g_players)
            if (other.used) send_msg(other.addr, otp::PROP_REMOVE, 0, &remove, sizeof remove);
    }
    g_live_layouts.erase(name);
    log_line("props: plugin %s unloaded layout %s (%zu props)", plugin.c_str(), name.c_str(), ids.size());
    return (int)ids.size();
}
