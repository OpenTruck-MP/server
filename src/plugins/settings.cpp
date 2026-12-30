// Settings per plugin (docs/18 "Settings"). The plugin ships settings.toml with its defaults; the host changes them in
// <layouts>\plugin_settings\<id>.toml, which an update never touches. We make that file with everything commented out, so a
// default the host left alone still follows the plugin. ot.settings is both together, read when the plugin loads.
#include <stdio.h>

#include "plugin_host.h"

namespace plugin_host {
namespace {
const char *const KINDS[] = {"\"text\"", "a number", "true or false", "a list like [\"a\", \"b\"]"};

void make_file(const plugin &p, const std::string &path, const std::string &defaults) {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    CreateDirectoryA((g_layout_dir + OT_SLASH "plugin_settings").c_str(), NULL);
    FILE *out = fopen(path.c_str(), "w");
    if (!out) {
        log_line("plugins: cannot write %s", path.c_str());
        return;
    }
    fprintf(out, "# Your settings for the plugin %s. An update doesn't change this file.\n", p.id.c_str());
    fprintf(out, "# Take the # away in front of a setting to change it, save, then run: plugin reload %s\n\n", p.id.c_str());
    fprintf(out, "# false = don't load this plugin\n#enabled = false\n");
    size_t at = defaults.compare(0, 3, "\xef\xbb\xbf") ? 0 : 3;
    if (at < defaults.size()) fputc('\n', out);
    while (at < defaults.size()) {
        size_t end = defaults.find('\n', at);
        if (end == std::string::npos) end = defaults.size();
        std::string line = defaults.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t first = line.find_first_not_of(" \t");
        fprintf(out, "%s%s\n", first == std::string::npos || line[first] == '#' ? "" : "#", line.c_str());
    }
    if (fclose(out)) log_line("plugins: cannot write %s", path.c_str());
}
}  // namespace

bool settings_load(plugin &p, bool *enabled, std::string *err) {
    p.settings.clear();
    std::string defaults, text, path = g_layout_dir + OT_SLASH "plugin_settings" OT_SLASH + p.id + ".toml";
    if (read_file(p.dir + OT_SLASH "settings.toml", &defaults)) {
        if (!toml_parse(defaults, &p.settings, err)) return *err = "settings.toml " + *err, false;
        if (p.settings.count("enabled")) return *err = "settings.toml can't have a setting named enabled", false;
    }
    if (!read_file(path, &text)) {
        make_file(p, path, defaults);
        return true;
    }
    std::map<std::string, toml_value> changed;
    std::string name = "plugin_settings/" + p.id + ".toml";
    if (!toml_parse(text, &changed, err)) return *err = name + " " + *err, false;
    for (auto &[key, value] : changed) {
        auto known = p.settings.find(key);
        if (key != "enabled" && known == p.settings.end()) {
            log_line("plugins: %s: %s has '%s', which this plugin doesn't know", p.id.c_str(), name.c_str(), key.c_str());
            continue;
        }
        toml_value::kind_t want = key == "enabled" ? toml_value::BOOL : known->second.kind;
        if (value.kind != want) return *err = name + ": " + key + " must be " + KINDS[want], false;
        if (key == "enabled") *enabled = value.flag;
        else known->second = value;
    }
    return true;
}
void build_settings_api(lua_State *L, const plugin &p, api_doc *doc) {
    lua_createtable(L, 0, (int)p.settings.size());
    for (auto &[key, value] : p.settings) {
        switch (value.kind) {
        case toml_value::STRING: lua_pushlstring(L, value.text.data(), value.text.size()); break;
        case toml_value::NUMBER: lua_pushnumber(L, value.number); break;
        case toml_value::BOOL: lua_pushboolean(L, value.flag); break;
        case toml_value::LIST:
            lua_createtable(L, (int)value.list.size(), 0);
            for (size_t i = 0; i < value.list.size(); i++) {
                lua_pushlstring(L, value.list[i].data(), value.list[i].size());
                lua_rawseti(L, -2, (int)i + 1);
            }
            lua_setreadonly(L, -1, true);
        }
        lua_setfield(L, -2, key.c_str());
    }
    lua_setreadonly(L, -1, true);
    lua_setfield(L, -2, "settings");
    if (doc)
        doc->module.push_back({"settings", "{ [string]: any }",
                               "This plugin's settings: the defaults in its settings.toml, with what the host changed in "
                               "plugin_settings/<id>.toml. Read-only, and read again when the plugin is loaded."});
}
}  // namespace plugin_host
