// Money for plugins (docs/18 "Money", kept by money.cpp): p.money, p:addMoney, p:setMoney, and ot.money for players who are offline.
#include <iterator>

#include "plugin_host.h"

namespace plugin_host {
namespace {
std::string who_arg(lua_State *L) {
    if (lua_type(L, 1) != LUA_TSTRING) return player_key_arg(L, 1);
    std::string key = lua_tostring(L, 1);
    if (!key_id_ok(key)) luaL_error(L, "money: '%s' isn't a player key (16 hex digits)", key.c_str());
    return key;
}
std::string name_of(lua_State *L) {  // a Player's name, also when they just left
    if (lua_type(L, 1) == LUA_TSTRING) return "";
    lua_getfield(L, 1, "name");
    std::string name = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
    lua_pop(L, 1);
    return name;
}
double amount_arg(lua_State *L) {
    double amount = luaL_checknumber(L, 2);
    if (!money_amount_ok(amount)) luaL_error(L, "money: an amount is a whole number, up to %.0f", MONEY_MAX);
    return amount;
}
int answer(lua_State *L, const char *why) {
    lua_pushboolean(L, why == nullptr);
    if (!why) return 1;
    lua_pushstring(L, why);
    return 2;
}
int l_get(lua_State *L) {
    lua_pushnumber(L, money_get(who_arg(L)));
    return 1;
}
const sub_fn MONEY[] = {
    {"get", l_get, "(p: Player | string) -> number", "A player's balance, also for someone offline (give p.key as text)."},
    {"add", money_add, "(p: Player | string, amount: number) -> (boolean, string?)", "p:addMoney(amount), also for someone offline."},
    {"set", money_assign, "(p: Player | string, amount: number) -> (boolean, string?)", "p:setMoney(amount), also for someone offline."},
};
}  // namespace

int money_add(lua_State *L) {
    std::string key = who_arg(L);
    double amount = amount_arg(L);
    return answer(L, money_set(key, money_get(key) + amount, name_of(L)));
}
int money_assign(lua_State *L) {
    std::string key = who_arg(L);
    double amount = amount_arg(L);
    return answer(L, money_set(key, amount, name_of(L)));
}
int money_fine(lua_State *L) {  // p:fine(amount, reason) -> what they paid, or nil and why
    std::string key = who_arg(L), name = name_of(L), reason = chat_clean(luaL_checkstring(L, 3));
    double amount = amount_arg(L), had = money_get(key), paid = amount < had ? amount : had;
    if (amount < 1) luaL_error(L, "fine: the amount is 1 or more");
    if (reason.empty()) luaL_error(L, "fine: it needs a reason");
    lua_getfield(L, 1, "id");
    player_slot *slot = find_player((uint16_t)lua_tointeger(L, -1));
    lua_pop(L, 1);
    const char *why = key.empty() ? "this player has no key" : !slot || slot->key_id != key ? "they are gone" : money_set(key, had - paid, name);
    if (why) {
        lua_pushnil(L);
        lua_pushstring(L, why);
        return 2;
    }
    char text[96];
    snprintf(text, sizeof text, "You were fined %.0f, and you have %.0f left. ", amount, had - paid);
    chat_system(*slot, text + reason);
    log_line("[%s] fined %s (%s) %.0f, paid %.0f: %s", plugin_of(L)->id.c_str(), name.c_str(), key.c_str(), amount, paid, reason.c_str());
    plugins_fined(*slot, amount, paid, reason, plugin_of(L)->id);
    lua_pushnumber(L, paid);
    return 1;
}
void build_money_api(lua_State *L, api_doc *doc) {
    if (doc)
        doc->types.push_back({"Fine", "{ amount: number, paid: number, reason: string, by: string }",
                              "onFine. paid is less than amount when they didn't have enough. by = the id of the plugin that fined them."});
    add_table(L, doc, "money", "Balances by player key, for players who are offline. For someone online: p.money, p:addMoney, p:setMoney.", MONEY,
              std::size(MONEY));
}
}  // namespace plugin_host
