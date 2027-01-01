// The jobs players are on, for plugins (docs/11 "Job reports"): p.job, what onJobStart / onJobDeliver / onJobCancel get, and p:setGps.
#include <math.h>
#include <string.h>

#include "plugin_host.h"

namespace plugin_host {
void push_player_job(lua_State *L, const player_job &job, const job_result *result) {
    const otp::job_report_body &report = job.report;
    lua_createtable(L, 0, 12);
    char name[13];
    for (auto field : {std::make_pair("srcCompany", report.src_company), std::make_pair("srcCity", report.src_city),
                       std::make_pair("dstCompany", report.dst_company), std::make_pair("dstCity", report.dst_city), std::make_pair("cargo", report.cargo)}) {
        lua_pushstring(L, otp::token_str(field.second, name));
        lua_setfield(L, -2, field.first);
    }
    for (auto field : {std::make_pair("km", (double)report.km), std::make_pair("gameMoney", (double)report.money),
                       std::make_pair("damage", (double)report.damage), std::make_pair("pay", (double)job.pay),
                       std::make_pair("paid", result ? (double)result->paid : 0.0)}) {
        lua_pushnumber(L, field.second);
        lua_setfield(L, -2, field.first);
    }
    lua_pushboolean(L, report.kind == otp::JR_ACTIVE && report.loaded);
    lua_setfield(L, -2, "loaded");
    lua_pushboolean(L, result && result->checked);
    lua_setfield(L, -2, "checked");
    if (job.id) {
        lua_pushinteger(L, (int)job.id);
        lua_setfield(L, -2, "id");
    }
}
int player_gps(lua_State *L) {  // p:setGps(x, z) -> boolean; p:setGps() clears
    static uint32_t seq = (uint32_t)now_ms() | 1;
    player_slot *slot = player_arg(L, 1);
    otp::gps_set_body gps = {++seq, 0, 0, 0};
    if (!lua_isnoneornil(L, 2)) {
        gps = {seq, 1, luaL_checknumber(L, 2), luaL_checknumber(L, 3)};
        if (!(fabs(gps.x) < 1e6) || !(fabs(gps.z) < 1e6)) luaL_error(L, "setGps: x and z are a place on the map, in game metres");
    }
    for (int i = 0; slot && i < 3; i++) send_msg(slot->addr, otp::GPS_SET, 0, &gps, sizeof gps);
    lua_pushboolean(L, slot != nullptr);
    return 1;
}
void jobs_api_types(api_doc *doc) {
    doc->types.push_back({"PlayerJob",
                          "{ id: number?, srcCompany: string, srcCity: string, dstCompany: string, dstCity: string, cargo: string, km: number, "
                          "gameMoney: number, damage: number, loaded: boolean, pay: number, paid: number, checked: boolean }",
                          "A job a player is on, or just finished. id = the server job, nil for one of the game's own. km = planned, or driven once "
                          "delivered. gameMoney = what the game pays them, or the penalty of a cancelled job. damage = of the cargo, 0..1, once delivered. "
                          "pay = what the server promised on top, paid = what it gave for this delivery. checked = the server saw them far from the "
                          "destination and then at it. Without that, it's only their client's word."});
}
}  // namespace plugin_host
