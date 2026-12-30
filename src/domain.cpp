// The host's own domain: does its SRV record lead players here? `domain <name>` in the console, and once at the start for a
// --map-address without a port. We only look and say what's there, players find the record through DNS and not through us.
//   _opentruck._udp.example.com.  300  IN  SRV  0 5 42871 play.example.com.
// DNS can take seconds, so a thread asks and domain_tick() writes the answer to the log.
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <mutex>
#include <thread>
#include <vector>

#include "server.h"

#ifdef _WIN32
#include <windns.h>
#pragma comment(lib, "dnsapi.lib")
#else
#include <arpa/nameser.h>
#include <netdb.h>
#include <resolv.h>
#endif

namespace {
struct srv_record {
    int priority, weight, port;
    std::string target;
};
enum lookup_result { FOUND, NO_RECORD, NO_ANSWER };
constexpr size_t MAX_RUNNING = 4;
int g_port;
size_t g_running;
std::mutex g_mutex;
std::vector<std::string> g_lines;  // for the log

bool name_ok(const std::string &name) {
    if (name.empty() || name.size() > 200) return false;
    for (char c : name)
        if ((unsigned char)c > 127 || (!isalnum((unsigned char)c) && c != '.' && c != '-' && c != '_')) return false;
    return true;
}

#ifdef _WIN32
lookup_result find_srv(const std::string &name, std::vector<srv_record> *out) {
    PDNS_RECORDA records = nullptr;
    DNS_STATUS status = DnsQuery_A(name.c_str(), DNS_TYPE_SRV, DNS_QUERY_STANDARD, nullptr, (PDNS_RECORD *)&records, nullptr);
    if (status) return status == DNS_ERROR_RCODE_NAME_ERROR || status == DNS_INFO_NO_RECORDS ? NO_RECORD : NO_ANSWER;
    for (PDNS_RECORDA r = records; r; r = r->pNext)
        if (r->wType == DNS_TYPE_SRV && r->Flags.S.Section == DnsSectionAnswer && r->Data.SRV.pNameTarget)
            out->push_back({r->Data.SRV.wPriority, r->Data.SRV.wWeight, r->Data.SRV.wPort, r->Data.SRV.pNameTarget});
    if (records) DnsRecordListFree((PDNS_RECORD)records, DnsFreeRecordList);
    return out->empty() ? NO_RECORD : FOUND;
}
#else
lookup_result find_srv(const std::string &name, std::vector<srv_record> *out) {
    unsigned char answer[4096];
    int len = res_query(name.c_str(), C_IN, T_SRV, answer, sizeof answer);
    if (len < 0) return h_errno == HOST_NOT_FOUND || h_errno == NO_DATA ? NO_RECORD : NO_ANSWER;
    ns_msg message;
    if (ns_initparse(answer, std::min(len, (int)sizeof answer), &message) < 0) return NO_ANSWER;
    for (int i = 0; i < ns_msg_count(message, ns_s_an); i++) {
        ns_rr record;
        char target[256];
        if (ns_parserr(&message, ns_s_an, i, &record) < 0 || ns_rr_type(record) != ns_t_srv || ns_rr_rdlen(record) < 7) continue;
        const unsigned char *data = ns_rr_rdata(record);
        if (dn_expand(ns_msg_base(message), ns_msg_end(message), data + 6, target, sizeof target) < 0) continue;
        out->push_back({(int)ns_get16(data), (int)ns_get16(data + 2), (int)ns_get16(data + 4), target});
    }
    return out->empty() ? NO_RECORD : FOUND;
}
#endif

std::string ip_of(const std::string &host) {  // "" = no IPv4 address
    addrinfo hints = {}, *found = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &found) || !found) return "";
    char ip[INET_ADDRSTRLEN] = "";
    inet_ntop(AF_INET, &((sockaddr_in *)found->ai_addr)->sin_addr, ip, sizeof ip);
    freeaddrinfo(found);
    return ip;
}

std::vector<std::string> check(const std::string &domain, int our_port) {
    std::vector<srv_record> records;
    std::vector<std::string> lines;
    std::string name = domain[0] == '_' ? domain : "_opentruck._udp." + domain;  // also the whole name, as it stands in the DNS settings
    lookup_result result = find_srv(name, &records);
    if (result == NO_ANSWER) return {"domain: DNS doesn't answer for " + name + ". Players use port 42870 of " + domain + " then"};
    if (result == NO_RECORD) {
        std::string ip = ip_of(domain);
        lines.push_back("domain: no SRV record " + name + ". Players who only type " + domain + " go " + (ip.empty() ? "nowhere, it has no A record" : "to " + ip + ", port 42870"));
        if (our_port != otp::DEFAULT_PORT || ip.empty())
            lines.push_back("domain: this server is on port " + std::to_string(our_port) + ". The record for it: " + name + ". 300 IN SRV 0 5 " + std::to_string(our_port) +
                            " <name of this machine>. See opentruck.xyz/docs/domain");
        return lines;
    }
    std::sort(records.begin(), records.end(), [](const srv_record &a, const srv_record &b) { return a.priority < b.priority; });
    bool ours = false;
    for (auto &record : records) {
        std::string target = record.target, line = "domain: " + domain + " is ";
        if (!target.empty() && target.back() == '.') target.pop_back();
        if (!name_ok(target) || !record.port) {
            lines.push_back("domain: the record " + name + " says there is no server");
            continue;
        }
        in_addr literal;
        std::string ip = inet_pton(AF_INET, target.c_str(), &literal) == 1 ? "" : ip_of(target);
        line += target + ":" + std::to_string(record.port) + (ip.empty() ? "" : " (" + ip + ")");
        if (records.size() > 1) line += ", priority " + std::to_string(record.priority) + ", weight " + std::to_string(record.weight);
        if (inet_pton(AF_INET, target.c_str(), &literal) == 1) line += ". That's wrong: the target has to be a name, not an IP";
        else if (ip.empty()) line += ". That's wrong: " + target + " has no A record";
        else ours |= record.port == our_port;
        lines.push_back(line);
    }
    lines.push_back(ours ? "domain: the port is right. Check that the IP is this machine's" : "domain: none of this leads to port " + std::to_string(our_port) + ", where this server is");
    return lines;
}

void start(const std::string &domain) {
    {
        std::lock_guard<std::mutex> hold(g_mutex);
        if (g_running >= MAX_RUNNING) {
            log_line("domain: still looking up the last ones");
            return;
        }
        g_running++;
    }
    std::thread([domain, port = g_port] {
        std::vector<std::string> lines = check(domain, port);
        std::lock_guard<std::mutex> hold(g_mutex);
        g_lines.insert(g_lines.end(), lines.begin(), lines.end());
        g_running--;
    }).detach();
}
}  // namespace

void domain_start(int port, const std::string &map_address) {
    g_port = port;
    in_addr literal;
    if (map_address.find(':') == std::string::npos && map_address.find('.') != std::string::npos && inet_pton(AF_INET, map_address.c_str(), &literal) != 1)
        start(map_address);
}
void domain_tick() {
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> hold(g_mutex);
        lines.swap(g_lines);
    }
    for (auto &line : lines) log_line("%s", line.c_str());
}
bool domain_cmd(const char *line) {  // domain <name>
    char verb[16] = "", name[256] = "";
    int count = sscanf(line, "%15s %255s", verb, name);
    if (count < 1 || strcmp(verb, "domain")) return false;
    if (count < 2 || !name_ok(name) || !strchr(name, '.')) log_line("cmd: usage: domain <name>, like domain example.com");
    else start(name);
    return true;
}
