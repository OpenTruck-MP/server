// Chat for plugins (docs/18 "Chat"): onChat (filter / rewrite player lines, an EVENTS entry), onCommand (plugin /commands,
// tried before the built-ins), ot.say (a server announcement). chat.cpp calls plugins_chat / plugins_command.
#include <string.h>
#include <ctype.h>

#include "plugin_host.h"

namespace plugin_host {
namespace {
int l_on_command(lua_State *L) {  // onCommand(name, fn, help?)
    std::string name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    std::string help = luaL_optstring(L, 3, "");
    if (!name.empty() && name[0] == '/') name.erase(0, 1);
    for (auto &c : name) c = (char)tolower((unsigned char)c);
    bool ok = !name.empty() && name.size() <= 32;
    for (char c : name) ok = ok && (isalnum((unsigned char)c) || c == '_' || c == '-');
    if (!ok) luaL_error(L, "onCommand: bad name '%s' (a-z 0-9 _ -, <= 32)", name.c_str());
    plugin *p = plugin_of(L);
    auto old = p->commands.find(name);
    if (old != p->commands.end()) lua_unref(L, old->second.ref);
    p->commands[name] = {lua_ref(L, 2), help};
    return 0;
}
int l_say(lua_State *L) {
    size_t len;
    const char *text = luaL_checklstring(L, 1, &len);
    chat_server(std::string(text, len));
    return 0;
}
}  // namespace

void build_chat_api(lua_State *L, api_doc *doc) {
    lua_pushcfunction(L, l_on_command, "onCommand");
    lua_setfield(L, -2, "onCommand");
    lua_pushcfunction(L, l_say, "say");
    lua_setfield(L, -2, "say");
    if (doc) {
        doc->module.push_back({"onCommand", "(name: string, handler: (p: Player, args: string) -> (), help: string?) -> ()",
                               "A chat command, /name (case-insensitive; a-z 0-9 _ -). Plugin commands are tried before the "
                               "built-ins (/msg, /list, /help), with two plugins on one name, the first in id order runs. args = the rest "
                               "of the line. `help` shows in /help. Answer with p:send(text)."});
        doc->module.push_back({"say", "(text: string) -> ()",
                               "A server announcement in everyone's chat (like the console's `say`; <= 200 bytes)."});
    }
}
}  // namespace plugin_host

using namespace plugin_host;

bool plugins_chat(const player_slot &player, std::string *text) {
    bool keep = true;
    plugins_each_handler(
        EV_CHAT,
        [&](plugin &, lua_State *T) {
            push_player(T, player);
            lua_pushlstring(T, text->data(), text->size());
            return 2;
        },
        [&](plugin &p, lua_State *T) {
            if (lua_isboolean(T, -1) && !lua_toboolean(T, -1)) {
                log_line("[%s] dropped a line from %s", p.id.c_str(), player.name.c_str());
                keep = false;
            } else if (lua_type(T, -1) == LUA_TSTRING) {
                size_t len;
                const char *line = lua_tolstring(T, -1, &len);
                *text = std::string(line, len);
            }
            return keep && !text->empty();
        });
    return keep;
}

bool plugins_command(const player_slot &player, const std::string &cmd, const std::string &args) {
    for (plugin *p : plugins_loaded()) {
        auto it = p->commands.find(cmd);
        if (it == p->commands.end()) continue;
        uint16_t id = player.id;
        uint32_t nonce = player.nonce;
        std::string name = player.name;
        if (!plugins_call_ref(*p, it->second.ref,
                              [&](lua_State *T) {
                                  push_player(T, id, nonce, name);
                                  lua_pushlstring(T, args.data(), args.size());
                                  return 2;
                              },
                              ("/" + cmd).c_str()))
            if (player_slot *slot = find_player(id); slot && slot->nonce == nonce)
                chat_system(*slot, "/" + cmd + " failed (server plugin error).");
        return true;
    }
    return false;
}

std::map<std::string, std::string> plugins_commands() {
    std::map<std::string, std::string> out;
    for (plugin *p : plugins_loaded())
        for (auto &[name, command] : p->commands) out.emplace(name, command.help);  // the first plugin's runs
    return out;
}

std::string plugins_command_help() {
    std::string out;
    for (plugin *p : plugins_loaded())
        for (auto &[name, command] : p->commands) {
            if (out.find("/" + name + " ") != std::string::npos || out.find("/" + name + ",") != std::string::npos) continue;
            if (!out.empty()) out += ", ";
            out += "/" + name + (command.help.empty() ? "" : " " + command.help);
        }
    return out;
}
