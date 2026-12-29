// Server jobs (docs/11 "Server jobs"): the freight job list every client puts into its freight market, kept in
// <layouts>\_jobs.txt across restarts. Single thread.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

void send_job(const sockaddr_in &to, const otp::job_body &job) { send_msg(to, otp::JOB_POST, 0, &job, sizeof job); }
void send_jobs(const sockaddr_in &to) {
    for (auto &job : g_jobs) send_job(to, job);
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
uint32_t job_post(otp::job_body job, const std::string &owner, std::string *err) {
    if (!job.src_company || !job.src_city || !job.dst_company || !job.dst_city || !job.cargo || job.urgency > 2 || !job.hours) {
        *err = "bad job (names: a-z 0-9 _, <= 12 chars; hours > 0; urgency 0..2)";
        return 0;
    }
    job.id = g_next_job_id++;
    g_jobs.push_back(job);
    if (owner.empty()) jobs_save();
    else g_job_owner[job.id] = owner;
    for (auto &player : g_players)
        if (player.used) send_job(player.addr, job);
    char desc[160];
    job_desc(job, desc, sizeof desc);
    log_line("jobs: posted %s%s%s", desc, owner.empty() ? "" : " by plugin ", owner.c_str());
    return job.id;
}
size_t job_remove(uint32_t id) {  // 0 = all; returns how many went
    size_t removed = 0;
    bool saved_one = false;
    for (size_t i = g_jobs.size(); i-- > 0;)
        if (!id || g_jobs[i].id == id) {
            saved_one = saved_one || !g_job_owner.count(g_jobs[i].id);
            g_job_owner.erase(g_jobs[i].id);
            g_jobs.erase(g_jobs.begin() + i);
            removed++;
        }
    if (!removed) return 0;
    if (saved_one) jobs_save();
    for (auto &player : g_players)
        if (player.used) send_msg(player.addr, otp::JOB_REMOVE, 0, &id, 4);
    log_line("jobs: removed %s (%zu left)", id ? std::to_string(id).c_str() : "all", g_jobs.size());
    return removed;
}
void jobs_remove_owned(const std::string &owner) {
    std::vector<uint32_t> ids;
    for (auto &[id, who] : g_job_owner)
        if (who == owner) ids.push_back(id);
    for (uint32_t id : ids) job_remove(id);
}
const std::string &job_owner(uint32_t id) {
    static const std::string none;
    auto it = g_job_owner.find(id);
    return it == g_job_owner.end() ? none : it->second;
}
