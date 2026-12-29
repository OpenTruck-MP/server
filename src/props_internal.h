// Shared by props.cpp (the live list, PROP_* from players, plugin props) and props_layouts.cpp (layout files). Single thread.
#pragma once
#include "server.h"

struct server_prop {
    uint32_t id;
    uint16_t owner;
    std::vector<uint8_t> body;  // prop_body + path, as broadcast
    std::string plugin;         // "" = a player's (or a layout's) prop
    bool save = true;           // in layouts / the autosave (a plugin's prop only with save = true)
    std::string layout;         // saved plugin props: "" = the autosave, else <layouts>\<layout>.props (ot.props layout =)
};
extern std::vector<server_prop> g_props;
extern uint32_t g_next_prop_id;
server_prop *find_prop(uint32_t id);
bool props_allowed(player_slot &sender);  // --prop-roles; tells them why not, now and then
void send_prop(const sockaddr_in &to, const server_prop &prop);
void props_changed();                            // the autosave is due (2 s after the last change)
void prop_saved_changed(const server_prop &prop);  // a saved prop changed: the autosave or its own layout file is due
bool prop_attached_to(const server_prop &prop, uint16_t *player);
