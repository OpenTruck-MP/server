// Server jobs (docs/11 "Server jobs"): the freight job list every client puts into its freight market, kept in
// <layouts>\_jobs.txt across restarts. Single thread.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>

#include "server.h"

// ---- server jobs (docs/11 "Server jobs") ----
// The server owns a list of freight jobs; every client puts each one into its freight market (tagged "[SERVER JOB]").
// Admin input: lines in <exe dir>\server_cmd.txt (consumed, like the client's cmd.txt; --cmd <file> to change):
//   job post <src_co> <src_city> <dst_co> <dst_city> <cargo> [hours=72] [urgency=2]
//   job remove <id> | job remove all | job list
//   time HH:MM                     (set the shared time of day; broadcast at once)
// The list is kept in <layouts>\_jobs.txt across restarts.
std::vector<otp::job_body> g_jobs;
uint32_t g_next_job_id = 1;
extern std::map<uint32_t, std::string> g_job_owner;
constexpr size_t MAX_OFFERS = 10;  // for one player at a time: each one takes the place of one in their market

static std::map<uint32_t, uint32_t> g_job_pay;
uint32_t job_pay(uint32_t id) {
    auto it = g_job_pay.find(id);
    return it == g_job_pay.end() ? 0 : it->second;
}
static void send_job(const sockaddr_in &to, const otp::job_body &job) {
    uint8_t body[sizeof job + 4];
    uint32_t pay = job_pay(job.id);
    memcpy(body, &job, sizeof job);
    memcpy(body + sizeof job, &pay, 4);
    send_msg(to, otp::JOB_POST, 0, body, sizeof body);
}
// Offers for one player (p:offerJob): job id -> their session nonce. Everything else is for everyone.
static std::map<uint32_t, uint32_t> g_job_for;
static bool job_is_for(uint32_t id, const player_slot &player) {
    auto it = g_job_for.find(id);
    return it == g_job_for.end() || it->second == player.nonce;
}
const otp::job_body *job_match(const player_slot &player, const otp::job_report_body &report) {
    for (auto &job : g_jobs)
        if (job.src_company == report.src_company && job.src_city == report.src_city && job.dst_company == report.dst_company &&
            job.dst_city == report.dst_city && job.cargo == report.cargo && job_is_for(job.id, player) && !job_hidden(player, job.id))
            return &job;
    return nullptr;
}
void send_jobs(const player_slot &to) {
    for (auto &job : g_jobs)
        if (job_is_for(job.id, to) && !job_hidden(to, job.id)) send_job(to.addr, job);
    if (g_jobs.size() > (size_t)otp::MAX_JOB_LIST) return;
    std::vector<uint32_t> ids;
    for (auto &job : g_jobs)
        if (job_is_for(job.id, to) && !job_hidden(to, job.id)) ids.push_back(job.id);
    uint8_t body[otp::MAX_BODY];
    uint16_t count = (uint16_t)ids.size();
    memcpy(body, &count, 2);
    if (count) memcpy(body + 2, ids.data(), 4 * ids.size());
    send_msg(to.addr, otp::JOB_LIST, 0, body, 2 + 4 * count);
}
const player_slot *job_only_for(uint32_t id) {
    auto it = g_job_for.find(id);
    if (it != g_job_for.end())
        for (auto &player : g_players)
            if (player.used && player.nonce == it->second) return &player;
    return nullptr;
}
static std::string jobs_path() { return g_layout_dir + OT_SLASH "_jobs.txt"; }
void job_desc(const otp::job_body &job, char *out, size_t out_size) {
    char src_company[13], src_city[13], dst_company[13], dst_city[13], cargo[13];
    snprintf(out, out_size, "#%u %s %s.%s -> %s.%s, %u h, urgency %u", job.id, otp::token_str(job.cargo, cargo),
             otp::token_str(job.src_company, src_company), otp::token_str(job.src_city, src_city),
             otp::token_str(job.dst_company, dst_company), otp::token_str(job.dst_city, dst_city), job.hours, job.urgency);
}
void jobs_save() {
    CreateDirectoryA(g_layout_dir.c_str(), NULL);
    FILE *out = fopen(jobs_path().c_str(), "w");
    if (!out) {
        log_line("jobs: cannot write %s", jobs_path().c_str());
        return;
    }
    fprintf(out, "# opentruck jobs v1: id src_co src_city dst_co dst_city cargo hours urgency\n");
    for (auto &job : g_jobs) {
        char src_company[13], src_city[13], dst_company[13], dst_city[13], cargo[13];
        fprintf(out, "%u %s %s %s %s %s %u %u\n", job.id, otp::token_str(job.src_company, src_company),
                otp::token_str(job.src_city, src_city), otp::token_str(job.dst_company, dst_company),
                otp::token_str(job.dst_city, dst_city), otp::token_str(job.cargo, cargo), job.hours, job.urgency);
    }
    fclose(out);
}
void jobs_load() {
    FILE *in = fopen(jobs_path().c_str(), "r");
    if (!in) return;
    char line[256];
    while (fgets(line, sizeof line, in)) {
        if (line[0] == '#') continue;
        unsigned id, hours, urgency;
        char src_company[64], src_city[64], dst_company[64], dst_city[64], cargo[64];
        if (sscanf(line, "%u %63s %63s %63s %63s %63s %u %u", &id, src_company, src_city, dst_company, dst_city, cargo, &hours,
                   &urgency) != 8)
            continue;
        otp::job_body job = {id, otp::token(src_company), otp::token(src_city), otp::token(dst_company), otp::token(dst_city),
                             otp::token(cargo), (uint16_t)hours, (uint8_t)urgency};
        if (!job.src_company || !job.src_city || !job.dst_company || !job.dst_city || !job.cargo) continue;
        g_jobs.push_back(job);
        if (id >= g_next_job_id) g_next_job_id = id + 1;
    }
    fclose(in);
    log_line("jobs: %zu restored from %s", g_jobs.size(), jobs_path().c_str());
}

// Post / remove, for the `job post|remove` admin commands and the plugin API (ot.jobs). A job posted by a plugin
// (`owner` = plugin id) is not saved to _jobs.txt and goes away when that plugin unloads.
std::map<uint32_t, std::string> g_job_owner;
uint32_t job_post(otp::job_body job, const std::string &owner, std::string *err, const player_slot *only, uint32_t pay) {
    if (!job.src_company || !job.src_city || !job.dst_company || !job.dst_city || !job.cargo || job.urgency > 2 || !job.hours) {
        *err = "bad job (names: a-z 0-9 _, <= 12 chars; hours > 0; urgency 0..2)";
        return 0;
    }
    if (pay) {  // only for a delivery the server can check
        char company[13], city[13];
        otp::token_str(job.dst_company, company);
        otp::token_str(job.dst_city, city);
        bool known = std::any_of(g_company_points.begin(), g_company_points.end(), [&](auto &p) { return p.company == company && p.city == city; });
        if (!known) {
            *err = std::string("no pay possible: this server's company table has no ") + company + "." + city + ", so it can't check the delivery";
            return 0;
        }
    }
    if (only) {
        size_t have = 0;
        for (auto &entry : g_job_for) have += entry.second == only->nonce;
        if (have >= MAX_OFFERS) {
            *err = "they have 10 offers already, remove one first";
            return 0;
        }
    }
    job.id = g_next_job_id++;
    g_jobs.push_back(job);
    if (only) g_job_for[job.id] = only->nonce;
    if (pay) g_job_pay[job.id] = pay;
    if (owner.empty()) jobs_save();
    else g_job_owner[job.id] = owner;
    for (auto &player : g_players)
        if (player.used && job_is_for(job.id, player)) send_job(player.addr, job);
    char desc[160];
    job_desc(job, desc, sizeof desc);
    log_line("jobs: posted %s%s%s%s", desc, owner.empty() ? "" : " by plugin ", owner.c_str(), only ? (", only for " + only->name).c_str() : "");
    return job.id;
}
size_t job_remove(uint32_t id) {  // 0 = all; returns how many went
    const player_slot *only = id ? job_only_for(id) : nullptr;
    size_t removed = 0;
    bool saved_one = false;
    for (size_t i = g_jobs.size(); i-- > 0;)
        if (!id || g_jobs[i].id == id) {
            saved_one = saved_one || !g_job_owner.count(g_jobs[i].id);
            g_job_owner.erase(g_jobs[i].id);
            g_job_for.erase(g_jobs[i].id);
            g_job_pay.erase(g_jobs[i].id);
            job_reports_forget(g_jobs[i].id);
            g_jobs.erase(g_jobs.begin() + i);
            removed++;
        }
    if (!removed) return 0;
    if (saved_one) jobs_save();
    for (auto &player : g_players)
        if (player.used && (!only || only == &player)) send_msg(player.addr, otp::JOB_REMOVE, 0, &id, 4);
    log_line("jobs: removed %s (%zu left)", id ? std::to_string(id).c_str() : "all", g_jobs.size());
    return removed;
}
void jobs_remove_owned(const std::string &owner) {
    std::vector<uint32_t> ids;
    for (auto &[id, who] : g_job_owner)
        if (who == owner) ids.push_back(id);
    for (uint32_t id : ids) job_remove(id);
}
void jobs_player_left(uint32_t nonce) {  // nobody can see their offers any more
    size_t before = g_jobs.size();
    for (size_t i = g_jobs.size(); i-- > 0;) {
        auto it = g_job_for.find(g_jobs[i].id);
        if (it == g_job_for.end() || it->second != nonce) continue;
        g_job_owner.erase(it->first);
        g_job_for.erase(it);
        g_job_pay.erase(g_jobs[i].id);
        job_reports_forget(g_jobs[i].id);
        g_jobs.erase(g_jobs.begin() + i);
    }
    if (g_jobs.size() != before) log_line("jobs: %zu offers went with the player who left", before - g_jobs.size());
}
const std::string &job_owner(uint32_t id) {
    static const std::string none;
    auto it = g_job_owner.find(id);
    return it == g_job_owner.end() ? none : it->second;
}
