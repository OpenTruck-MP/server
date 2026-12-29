// Contact events for plugins (docs/18 "Contact"): onContact (two players' trucks/trailers touch) and ot.beforeContact(metres, fn)
// (someone is about to run into someone and shows no sign of slowing down). Server-side, from the STATEs it already gets: each
// truck and trailer is an oriented box in XZ, sized by the client's estimate (STATE drive block) or a generic size. Checked at
// the 10 Hz plugin tick, only while some plugin listens. A hit shorter than a tick between two packets can be missed.
#include <math.h>
#include <set>
#include <tuple>

#include "plugin_host.h"

namespace plugin_host {
namespace {
// Generic sizes (metres along forward from the placement, half width) for clients that send no estimate; rv.cpp's ghost-hold
// footprints without their margin.
constexpr double TRUCK_BACK = -3.0, TRUCK_FRONT = 6.5, TRAILER_BACK = -3.0, TRAILER_FRONT = 12.5, HALF_WIDTH = 1.3;
constexpr uint64_t STALE_MS = 2000;   // no STATE for this long: left out
constexpr double CULL = 60;           // centre distance beyond which a pair can't be near (truck + trailer ~25 m each)
constexpr double CONTACT_RELEASE = 0.5;  // onContact again only after the gap opened this far
constexpr double CLOSING_MIN = 1.0;   // m/s: slower than this isn't "about to hit"
constexpr float BRAKE_MAX = 0.1f;     // pedal 0..1: more is a sign of slowing down
constexpr double DECEL_MAX = 1.0;     // m/s^2 measured: more is a sign of slowing down (also covers clients without pedals)
constexpr double HORIZON = 10, STEP = 0.1;  // seconds: how far ahead a collision course is projected, and in what steps

struct box {
    double cx, cz, fx, fz, half_len, half_width;
};
struct body {  // one player's snapshot for this tick
    uint16_t id;
    uint32_t nonce;
    std::string name;
    box parts[2];
    int count;
    double vx, vz;
    bool ghost, braking;
    float throttle;
};
struct watch {  // one ot.beforeContact registration
    double metres;
    int ref;
    std::set<std::tuple<uint32_t, uint32_t>> fired;  // (aggressor nonce, other nonce) warned and not yet apart again
};
std::map<plugin *, std::vector<watch>> g_watches;
std::set<std::tuple<uint32_t, uint32_t>> g_touching;  // nonce pairs, lower first
struct speed_track {
    uint32_t nonce;
    float speed;
    uint64_t at;
    double decel;
};
std::map<uint16_t, speed_track> g_speeds;

box make_box(const double pos[3], const float q[4], double back, double front, double half_width) {
    double fx = -2.0 * (q[1] * q[3] + q[0] * q[2]), fz = -(1.0 - 2.0 * (q[1] * q[1] + q[2] * q[2]));  // quat.h quat_forward
    double len = sqrt(fx * fx + fz * fz);
    if (len < 1e-6) fx = 0, fz = -1, len = 1;
    fx /= len, fz /= len;
    double mid = (back + front) / 2;
    return {pos[0] + fx * mid, pos[2] + fz * mid, fx, fz, (front - back) / 2, half_width};
}
bool overlap(const box &a, const box &b) {  // separating axis test, as rv.cpp footprints_overlap
    double dx = b.cx - a.cx, dz = b.cz - a.cz;
    const double axes[4][2] = {{a.fx, a.fz}, {-a.fz, a.fx}, {b.fx, b.fz}, {-b.fz, b.fx}};
    for (const auto &axis : axes) {
        auto radius = [&](const box &f) {
            return f.half_len * fabs(f.fx * axis[0] + f.fz * axis[1]) + f.half_width * fabs(-f.fz * axis[0] + f.fx * axis[1]);
        };
        if (fabs(dx * axis[0] + dz * axis[1]) > radius(a) + radius(b)) return false;
    }
    return true;
}
void corners(const box &b, double out[4][2]) {
    double rx = -b.fz, rz = b.fx;
    for (int i = 0; i < 4; i++) {
        double l = (i & 1) ? b.half_len : -b.half_len, w = (i & 2) ? b.half_width : -b.half_width;
        out[i][0] = b.cx + b.fx * l + rx * w;
        out[i][1] = b.cz + b.fz * l + rz * w;
    }
}
double point_segment(const double p[2], const double a[2], const double b[2]) {
    double ex = b[0] - a[0], ez = b[1] - a[1], len2 = ex * ex + ez * ez;
    double t = len2 > 0 ? ((p[0] - a[0]) * ex + (p[1] - a[1]) * ez) / len2 : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    double dx = p[0] - (a[0] + ex * t), dz = p[1] - (a[1] + ez * t);
    return sqrt(dx * dx + dz * dz);
}
double gap(const box &a, const box &b) {  // 0 when they overlap, else the shortest distance between the rectangles
    if (overlap(a, b)) return 0;
    double ca[4][2], cb[4][2];
    corners(a, ca);
    corners(b, cb);
    static const int EDGES[4][2] = {{0, 1}, {1, 3}, {3, 2}, {2, 0}};
    double best = 1e30;
    for (int i = 0; i < 4; i++)
        for (auto &e : EDGES) {
            best = fmin(best, point_segment(ca[i], cb[e[0]], cb[e[1]]));
            best = fmin(best, point_segment(cb[i], ca[e[0]], ca[e[1]]));
        }
    return best;
}
bool sized(const int16_t b[3]) { return b[0] || b[1] || b[2]; }

std::vector<body> snapshot(uint64_t now) {
    std::vector<body> out;
    for (auto &slot : g_players) {
        if (!slot.used || !slot.have_state || now - slot.last_state_ms > STALE_MS) continue;
        body b{slot.id, slot.nonce, slot.name};
        const otp::state_drive &d = slot.drive;
        bool known = slot.have_drive;
        b.parts[0] = known && sized(d.truck_box)
                         ? make_box(slot.pos, slot.q, d.truck_box[0] / 100.0, d.truck_box[1] / 100.0, d.truck_box[2] / 100.0)
                         : make_box(slot.pos, slot.q, TRUCK_BACK, TRUCK_FRONT, HALF_WIDTH);
        b.count = 1;
        if (slot.trailer)
            b.parts[b.count++] = known && sized(d.trailer_box)
                                     ? make_box(slot.trailer_pos, slot.trailer_q, d.trailer_box[0] / 100.0,
                                                d.trailer_box[1] / 100.0, d.trailer_box[2] / 100.0)
                                     : make_box(slot.trailer_pos, slot.trailer_q, TRAILER_BACK, TRAILER_FRONT, HALF_WIDTH);
        b.vx = slot.vel[0], b.vz = slot.vel[2];
        b.ghost = ghost_get(slot.id) || (slot.state_flags & otp::SF_PAUSED);
        b.throttle = known ? d.throttle / 255.f : 0;
        // Slowing down: the brake pedal (when the client sends it), or measured deceleration (any client).
        speed_track &t = g_speeds[slot.id];
        float speed = fabsf(slot.speed);
        if (t.nonce != slot.nonce || !t.at) t = {slot.nonce, speed, now, 0};
        else if (now - t.at >= 100) {
            double decel = (t.speed - speed) / ((now - t.at) / 1000.0);
            t.decel += (decel - t.decel) * 0.5;
            t.speed = speed, t.at = now;
        }
        b.braking = (known && d.brake / 255.f > BRAKE_MAX) || t.decel > DECEL_MAX;
        out.push_back(std::move(b));
    }
    for (auto it = g_speeds.begin(); it != g_speeds.end();) {  // players who left
        player_slot *slot = find_player(it->first);
        it = slot && slot->nonce == it->second.nonce ? std::next(it) : g_speeds.erase(it);
    }
    return out;
}
struct near_pair {  // the closest parts of two bodies
    double gap, nx, nz;  // n: unit direction from a's part to b's part
    int a_part, b_part;
};
near_pair nearest(const body &a, const body &b) {
    near_pair best{1e30, 0, 0, 0, 0};
    for (int i = 0; i < a.count; i++)
        for (int k = 0; k < b.count; k++) {
            double g = gap(a.parts[i], b.parts[k]);
            if (g >= best.gap) continue;
            double dx = b.parts[k].cx - a.parts[i].cx, dz = b.parts[k].cz - a.parts[i].cz, len = sqrt(dx * dx + dz * dz);
            best = {g, len > 1e-6 ? dx / len : 0, len > 1e-6 ? dz / len : 0, i, k};
        }
    return best;
}
// Both keep their velocity: when do their boxes first meet (seconds, within `horizon`)? -1 = they pass / never meet.
double time_to_hit(const body &from, const body &to, double horizon) {
    double rx = from.vx - to.vx, rz = from.vz - to.vz;
    for (double t = STEP; t <= horizon + 1e-9; t += STEP)
        for (int i = 0; i < from.count; i++) {
            box moved = from.parts[i];
            moved.cx += rx * t, moved.cz += rz * t;
            for (int k = 0; k < to.count; k++)
                if (overlap(moved, to.parts[k])) return t;
        }
    return -1;
}
void push_body(lua_State *T, const body &b) { push_player(T, b.id, b.nonce, b.name); }

int l_before_contact(lua_State *L) {  // beforeContact(metres, fn)
    double metres = luaL_checknumber(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (!(metres > 0 && metres <= 500)) luaL_error(L, "beforeContact: metres must be 0 < m <= 500, not %f", metres);
    plugin *p = plugin_of(L);
    auto &list = g_watches[p];
    if (list.size() >= 32) luaL_error(L, "beforeContact: at most 32 per plugin");
    list.push_back({metres, lua_ref(L, 2), {}});
    return 0;
}
}  // namespace

void build_contact_api(lua_State *L, api_doc *doc) {
    lua_pushcfunction(L, l_before_contact, "beforeContact");
    lua_setfield(L, -2, "beforeContact");
    if (doc)
        doc->module.push_back(
            {"beforeContact", "(metres: number, handler: (p: Player, other: Player, warning: ContactWarning) -> ()) -> ()",
             "`p` is about to run into `other`: the gap between them (truck and trailer boxes) is at most `metres`, they "
             "close in at >= 1 m/s with `p` moving towards `other`, their boxes meet within 10 s if both keep their "
             "velocity (passing alongside doesn't count), and `p` shows no sign of slowing down (no brake pedal, no measured "
             "deceleration). Once per approach: it fires again only after the gap opened past `metres` + 25% "
             "(at least 2 m). A head-on approach fires for both. Checked 10 times a second. 0 < metres <= 500, up to 32 "
             "registrations per plugin."});
}
void contact_api_types(api_doc *doc) {
    doc->types.push_back({"VehiclePart", "\"truck\" | \"trailer\"", "Which part of a player's vehicle (onContact, beforeContact)."});
    doc->types.push_back({"Contact", "{ ghosted: boolean, closing: number, part: VehiclePart, otherPart: VehiclePart }",
                          "onContact details (p = the one that moved towards the other more). ghosted: either is a ghost (plugin policy) or paused, so they pass through each "
                          "other. closing: how fast they came together, m/s. part/otherPart: what touched."});
    doc->types.push_back({"ContactWarning",
                          "{ gap: number, closing: number, seconds: number, throttle: number, part: VehiclePart, otherPart: VehiclePart, ghosted: boolean }",
                          "beforeContact details. gap: metres between them; closing: m/s; seconds: until the boxes meet if "
                          "both keep their velocity; throttle: p's pedal 0..1 (0 when their client doesn't send it)."});
}
void contact_release(plugin &p) { g_watches.erase(&p); }

void contact_tick() {
    bool any = false;
    for (plugin *p : plugins_loaded()) any = any || !p->handlers[EV_CONTACT].empty() || g_watches.count(p);
    if (!any) {
        g_touching.clear();
        return;
    }
    std::vector<body> bodies = snapshot(now_ms());
    struct contact_event {
        size_t a, b;
        near_pair n;
        double closing;
    };
    std::vector<contact_event> contacts;  // a = the one that moved towards the other more
    std::set<std::tuple<uint32_t, uint32_t>> touching;
    struct warn_event {
        plugin *p;
        uint32_t generation;
        int ref;
        size_t a, b;
        near_pair n;
        double closing, seconds;
    };
    std::vector<warn_event> warnings;
    std::map<std::pair<plugin *, size_t>, std::set<std::tuple<uint32_t, uint32_t>>> fired;  // the new fired sets
    double reach = CULL;
    for (auto &[p, list] : g_watches)
        for (auto &w : list) reach = fmax(reach, CULL + w.metres);
    for (size_t i = 0; i < bodies.size(); i++)
        for (size_t k = i + 1; k < bodies.size(); k++) {
            const body &a = bodies[i], &b = bodies[k];
            double dx = b.parts[0].cx - a.parts[0].cx, dz = b.parts[0].cz - a.parts[0].cz;
            if (dx * dx + dz * dz > reach * reach) continue;
            near_pair n = nearest(a, b);
            double closing = (a.vx - b.vx) * n.nx + (a.vz - b.vz) * n.nz;  // > 0: coming together
            auto key = std::make_tuple(std::min(a.nonce, b.nonce), std::max(a.nonce, b.nonce));
            bool was = g_touching.count(key) != 0;
            if (n.gap <= 0 || (was && n.gap < CONTACT_RELEASE)) {
                touching.insert(key);
                if (!was) {
                    double a_towards = a.vx * n.nx + a.vz * n.nz, b_towards = -(b.vx * n.nx + b.vz * n.nz);
                    if (b_towards > a_towards) contacts.push_back({k, i, {n.gap, -n.nx, -n.nz, n.b_part, n.a_part}, closing});
                    else contacts.push_back({i, k, n, closing});
                }
            }
            for (auto &[p, list] : g_watches)
                for (size_t w = 0; w < list.size(); w++) {
                    const watch &watch = list[w];
                    double release = watch.metres + fmax(2.0, watch.metres * 0.25);
                    for (int dir = 0; dir < 2; dir++) {  // a towards b, then b towards a
                        const body &from = dir ? b : a, &to = dir ? a : b;
                        double nx = dir ? -n.nx : n.nx, nz = dir ? -n.nz : n.nz;
                        auto pair = std::make_tuple(from.nonce, to.nonce);
                        if (watch.fired.count(pair)) {
                            if (n.gap <= release) fired[{p, w}].insert(pair);
                            continue;
                        }
                        double towards = from.vx * nx + from.vz * nz;
                        if (!(n.gap > 0 && n.gap <= watch.metres && closing >= CLOSING_MIN && towards >= CLOSING_MIN &&
                              !from.braking))
                            continue;
                        double seconds = time_to_hit(from, to, HORIZON);
                        if (seconds >= 0) {
                            fired[{p, w}].insert(pair);
                            near_pair as_seen = n;
                            if (dir) as_seen = {n.gap, -n.nx, -n.nz, n.b_part, n.a_part};
                            warnings.push_back({p, p->generation, watch.ref, dir ? k : i, dir ? i : k, as_seen, closing, seconds});
                        }
                    }
                }
        }
    g_touching.swap(touching);
    for (auto &[p, list] : g_watches)
        for (size_t w = 0; w < list.size(); w++) list[w].fired = fired[{p, w}];

    auto part = [](int i) { return i ? "trailer" : "truck"; };
    for (auto &c : contacts) {
        const body &a = bodies[c.a], &b = bodies[c.b];
        log_line("contact: %s and %s (%s/%s, %.1f m/s%s)", a.name.c_str(), b.name.c_str(), part(c.n.a_part), part(c.n.b_part),
                 c.closing, a.ghost || b.ghost ? ", ghosted" : "");
        plugins_each_handler(
            EV_CONTACT,
            [&](plugin &, lua_State *T) {
                push_body(T, a);
                push_body(T, b);
                lua_createtable(T, 0, 4);
                lua_pushboolean(T, a.ghost || b.ghost);
                lua_setfield(T, -2, "ghosted");
                lua_pushnumber(T, c.closing > 0 ? c.closing : 0);
                lua_setfield(T, -2, "closing");
                lua_pushstring(T, part(c.n.a_part));
                lua_setfield(T, -2, "part");
                lua_pushstring(T, part(c.n.b_part));
                lua_setfield(T, -2, "otherPart");
                return 3;
            },
            [](plugin &, lua_State *) { return true; });
    }
    for (auto &w : warnings) {
        bool alive = false;
        for (plugin *p : plugins_loaded()) alive = alive || p == w.p;
        if (!alive || w.p->generation != w.generation) continue;  // unloaded / reloaded by an earlier handler
        const body &a = bodies[w.a], &b = bodies[w.b];
        plugins_call_ref(*w.p, w.ref,
                         [&](lua_State *T) {
                             push_body(T, a);
                             push_body(T, b);
                             lua_createtable(T, 0, 7);
                             lua_pushnumber(T, w.n.gap);
                             lua_setfield(T, -2, "gap");
                             lua_pushnumber(T, w.closing);
                             lua_setfield(T, -2, "closing");
                             lua_pushnumber(T, w.seconds);
                             lua_setfield(T, -2, "seconds");
                             lua_pushnumber(T, a.throttle);
                             lua_setfield(T, -2, "throttle");
                             lua_pushstring(T, part(w.n.a_part));
                             lua_setfield(T, -2, "part");
                             lua_pushstring(T, part(w.n.b_part));
                             lua_setfield(T, -2, "otherPart");
                             lua_pushboolean(T, a.ghost || b.ghost);
                             lua_setfield(T, -2, "ghosted");
                             return 3;
                         },
                         "beforeContact");
    }
}
}  // namespace plugin_host
