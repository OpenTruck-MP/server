// What players' clients say about their jobs (JOB_REPORT, docs/11 "Job reports"): the one they're on, and every delivered or
// cancelled one. For plugins (p.job, onJobStart / onJobDeliver / onJobCancel), and the pay of server jobs. A client can lie, so
// pay needs a delivery the server could follow: their truck was far from the destination before, and is at it now.
#include <math.h>
#include <string.h>
#include <algorithm>
#include <set>

#include "server.h"
#include "otvalid.h"

namespace {
constexpr double AT_COMPANY = 500;       // metres from a job point that still count as there
constexpr double AWAY = 1000;            // this far from the destination (or half the way, on a short job) is away
constexpr size_t MAX_REMEMBERED = 5000;  // players
// By player, also while they're gone: whoever comes back in the middle of a job is still on it. Until the server restarts.
std::map<std::string, player_job> g_jobs_by_player;
std::set<std::pair<uint32_t, std::string>> g_done;  // server jobs they delivered

std::string who(const player_slot &player) { return player.key_id.empty() ? "#" + std::to_string(player.nonce) : player.key_id; }
bool same_job(const otp::job_report_body &a, const otp::job_report_body &b) {
    return a.src_company == b.src_company && a.src_city == b.src_city && a.dst_company == b.dst_company && a.dst_city == b.dst_city && a.cargo == b.cargo;
}
const company_point *nearest_point(uint64_t company_token, uint64_t city_token, double x, double z) {  // null = not in the company table
    char company[13], city[13];
    otp::token_str(company_token, company);
    otp::token_str(city_token, city);
    const company_point *best = nullptr;
    for (auto &point : g_company_points)
        if (point.company == company && point.city == city && (!best || hypot(point.x - x, point.z - z) < hypot(best->x - x, best->z - z))) best = &point;
    return best;
}
double metres_to_target(const otp::job_report_body &job, double x, double z) {  // -1 = the table doesn't have it
    const company_point *to = nearest_point(job.dst_company, job.dst_city, x, z);
    return to ? hypot(to->x - x, to->z - z) : -1;
}
void look(const player_slot &player, player_job &job) {
    if (job.was_away || !player.have_state) return;
    const company_point *from = nearest_point(job.report.src_company, job.report.src_city, player.pos[0], player.pos[2]);
    double away = from ? std::min(AWAY, metres_to_target(job.report, from->x, from->z) / 2) : AWAY;
    job.was_away = metres_to_target(job.report, player.pos[0], player.pos[2]) > std::max(away, 1.0);
}
player_job &remember(const player_slot &player, const otp::job_report_body &report) {
    std::string key = who(player);
    if (g_jobs_by_player.size() >= MAX_REMEMBERED && !g_jobs_by_player.count(key)) g_jobs_by_player.clear();
    player_job &job = g_jobs_by_player[key];
    job = {};
    job.report = report;
    if (const otp::job_body *server_job = job_match(player, report)) {
        job.id = server_job->id;
        job.pay = job_pay(job.id);
    }
    return job;
}
uint32_t pay_out(const player_slot &player, const player_job &job) {
    if (!job.pay) return 0;
    const char *why = player.key_id.empty() ? "no player key" : money_set(player.key_id, money_get(player.key_id) + job.pay, player.name);
    if (why) {
        log_line("jobs: player %u '%s' gets nothing for job #%u: %s", player.id, player.name.c_str(), job.id, why);
        return 0;
    }
    chat_system(player, "You got " + std::to_string(job.pay) + " from the server for that job.");
    return job.pay;
}
void finished(player_slot &player, player_job job) {
    bool delivered = job.report.kind == otp::JR_DELIVERED;
    job_result result;
    if (delivered) {
        double metres = player.have_state ? metres_to_target(job.report, player.pos[0], player.pos[2]) : -1;
        result.checked = job.was_away && metres >= 0 && metres <= AT_COMPANY;
        if (result.checked) result.paid = pay_out(player, job);
        else if (job.pay) log_line("jobs: player %u '%s' gets nothing for job #%u: the server didn't see them drive there", player.id, player.name.c_str(), job.id);
    }
    g_jobs_by_player.erase(who(player));
    player.on_job = false;
    char cargo[13], city[13];
    log_line("jobs: player %u '%s' %s %s to %s%s", player.id, player.name.c_str(), delivered ? "delivered" : "cancelled",
             otp::token_str(job.report.cargo, cargo), otp::token_str(job.report.dst_city, city), job.id ? (" (#" + std::to_string(job.id) + ")").c_str() : "");
    if (delivered && job.id) {
        const player_slot *only = job_only_for(job.id);
        if (only && only->nonce == player.nonce) job_remove(job.id);
        else if (std::any_of(g_jobs.begin(), g_jobs.end(), [&](auto &other) { return other.id == job.id; })) g_done.insert({job.id, who(player)});
    }
    plugins_job(player, job, result);  // last: a plugin may kick them
}
}  // namespace

const player_job *job_now(const player_slot &player) {
    auto it = player.on_job ? g_jobs_by_player.find(who(player)) : g_jobs_by_player.end();
    return it == g_jobs_by_player.end() ? nullptr : &it->second;
}
bool job_hidden(const player_slot &player, uint32_t id) {
    const player_job *now = job_now(player);
    return (now && now->id == id) || g_done.count({id, who(player)});
}
void job_reports_forget(uint32_t id) {  // who is on it keeps it, with its pay
    for (auto it = g_done.begin(); it != g_done.end();) it = !id || it->first == id ? g_done.erase(it) : std::next(it);
}
void job_reports_tick() {
    for (auto &player : g_players) {
        if (!player.used || !player.on_job) continue;
        auto it = g_jobs_by_player.find(who(player));
        if (it != g_jobs_by_player.end()) look(player, it->second);
    }
}

void on_job_report(player_slot &player, const uint8_t *body, int body_len) {
    otp::job_report_body report;
    if (body_len < (int)sizeof report) return;
    memcpy(&report, body, sizeof report);
    bool repeat = player.job_seq && otp::seq_diff(report.seq, player.job_seq) <= 0;
    bool job = report.kind != otp::JR_NONE;
    for (uint64_t token : {report.src_company, report.src_city, report.dst_company, report.dst_city, report.cargo})
        if (job && (!token || !otv::token_ok(token))) return;
    if (report.kind > otp::JR_CANCELLED || !report.seq || !std::isfinite(report.km) || report.km < 0 || report.km > 100000 || !std::isfinite(report.damage) ||
        report.damage < 0 || report.damage > 1 || report.money < -1000000000000 || report.money > 1000000000000)
        return;
    send_msg(player.addr, otp::JOB_REPORT_ACK, 0, &report.seq, 4);
    if (repeat) return;
    player.job_seq = report.seq;
    bool first = !player.jobs_known;  // since they joined: what they were on before isn't a start
    player.jobs_known = true;
    if (!job) {  // delivered and cancelled come on their own. Kept: they may only have loaded a save
        player.on_job = false;
        return;
    }
    auto it = g_jobs_by_player.find(who(player));
    bool known = it != g_jobs_by_player.end() && same_job(it->second.report, report);
    player_job &now = known ? it->second : remember(player, report);
    now.report = report;
    look(player, now);
    if (report.kind != otp::JR_ACTIVE) {
        finished(player, now);
        return;
    }
    player.on_job = true;
    if (!known && !first) plugins_job(player, player_job(now), {});
}
