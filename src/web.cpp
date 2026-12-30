#include "web.h"

#include <string.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include "plat.h"
#ifndef _WIN32
#include <netdb.h>
#endif

namespace {
constexpr int WORKERS = 4, PER_OWNER = 2, MAX_REDIRECTS = 5;

struct job {
    web_request request;
    std::function<void(const web_reply &)> done;
    web_reply reply;
    bool running = false;
};
struct state {  // never freed: at exit a worker can still be in a slow request
    std::mutex lock;
    std::condition_variable wake, idle;
    std::deque<job *> jobs, finished;  // jobs: waiting and running
    bool started = false;
};
state &shared() {
    static state *s = new state;
    return *s;
}

std::string lower(std::string text) {
    for (char &c : text)
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return text;
}
bool host_ok(const std::string &host) {
    if (host.empty() || host.size() > 253 || host.front() == '.' || host.back() == '.' || host.find("..") != std::string::npos) return false;
    for (char c : host)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_')) return false;
    return true;
}
bool port_ok(const std::string &text, int *port) {
    if (text.empty() || text.size() > 5) return false;
    for (char c : text)
        if (c < '0' || c > '9') return false;
    *port = atoi(text.c_str());
    return *port > 0 && *port <= 65535;
}
bool matches(const std::string &site, const web_url &url) {
    std::string host = site;
    int port = url.tls ? 443 : 80;
    size_t colon = site.find(':');
    if (colon != std::string::npos) {
        host = site.substr(0, colon);
        port = atoi(site.c_str() + colon + 1);
    }
    if (port != url.port) return false;
    if (host == "*") return true;
    if (!host.compare(0, 2, "*.")) {
        size_t tail = host.size() - 1;  // ".example.com"
        return url.host.size() > tail && !url.host.compare(url.host.size() - tail, tail, host, 1, tail);
    }
    return host == url.host;
}

// Only addresses out on the internet: not this PC, the network it is in, or the ranges with a special meaning.
bool public_v4(uint32_t ip) {  // host order
    static const struct { uint32_t net; int bits; } CLOSED[] = {
        {0x00000000, 8},  {0x0a000000, 8},  {0x64400000, 10}, {0x7f000000, 8},  {0xa9fe0000, 16}, {0xac100000, 12}, {0xc0000000, 24},
        {0xc0000200, 24}, {0xc0586300, 24}, {0xc0a80000, 16}, {0xc6120000, 15}, {0xc6336400, 24}, {0xcb007100, 24}, {0xe0000000, 3}};
    for (auto &range : CLOSED)
        if ((ip ^ range.net) >> (32 - range.bits) == 0) return false;
    return true;
}
bool public_address(const sockaddr *addr) {
    if (addr->sa_family == AF_INET) return public_v4(ntohl(((const sockaddr_in *)addr)->sin_addr.s_addr));
    if (addr->sa_family != AF_INET6) return false;
    const uint8_t *b = (const uint8_t *)&((const sockaddr_in6 *)addr)->sin6_addr;
    if ((b[0] & 0xe0) != 0x20) return false;                    // 2000::/3 is what's in use, the rest is local or special
    if (b[0] == 0x20 && b[1] == 0x02) return false;             // 6to4: an IPv4 address inside
    if (b[0] == 0x20 && b[1] == 0x01 && b[2] < 0x02) return false;  // 2001:0000::/23, Teredo and other special ones
    return !(b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0d && b[3] == 0xb8);  // documentation
}
bool resolve(const web_url &url, bool any, std::string *address, std::string *err) {
    addrinfo hints = {}, *found = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(url.host.c_str(), std::to_string(url.port).c_str(), &hints, &found) || !found) {
        *err = "can't find " + url.host;
        return false;
    }
    bool ok = true;
    const addrinfo *best = found;
    for (addrinfo *at = found; at; at = at->ai_next) {
        if (!any && !public_address(at->ai_addr)) ok = false;  // one is enough: the next lookup could give only that one
        if (at->ai_family == AF_INET && best->ai_family != AF_INET) best = at;
    }
    char text[64] = "";
    if (ok) getnameinfo(best->ai_addr, (socklen_t)best->ai_addrlen, text, sizeof text, nullptr, 0, NI_NUMERICHOST);
    freeaddrinfo(found);
    if (!ok) *err = url.host + " is a local address, only the host can add those";
    else if (!text[0]) *err = "can't find " + url.host;
    *address = text;
    return ok && text[0];
}
const std::string *header(const web_reply &reply, const char *name) {
    for (auto &[key, value] : reply.headers)
        if (key == name) return &value;
    return nullptr;
}
std::string origin(const web_url &url) { return (url.tls ? "https://" : "http://") + url.host + ":" + std::to_string(url.port); }

void run(web_request request, web_reply *reply) {
    uint64_t end = GetTickCount64() + request.timeout_ms;
    for (int hop = 0;; hop++) {
        *reply = web_reply{};
        web_url url;
        bool own = false;
        std::string address;
        if (!web_url_parse(request.url, &url, &reply->err) || !web_allowed(request, url, &own, &reply->err)) return;
        if (!resolve(url, own, &address, &reply->err)) return;
        uint64_t now = GetTickCount64();
        if (now >= end) {
            reply->err = "took too long";
            return;
        }
        reply->url = request.url;
        web_send(request, url, address, (int)(end - now), reply);
        if (!reply->err.empty()) return;
        const std::string *to = header(*reply, "location");
        bool redirect = reply->status == 301 || reply->status == 302 || reply->status == 303 || reply->status == 307 || reply->status == 308;
        if (!redirect || !to) return;
        if (hop == MAX_REDIRECTS) {
            *reply = web_reply{};
            reply->err = "too many redirects";
            return;
        }
        std::string next = *to;
        next = next.substr(0, next.find('#'));
        if (!next.compare(0, 2, "//")) next = (url.tls ? "https:" : "http:") + next;
        else if (!next.empty() && next[0] == '/') next = origin(url) + next;
        else if (next.find("://") == std::string::npos) {
            std::string path = url.path.substr(0, url.path.find('?'));
            next = origin(url) + path.substr(0, path.rfind('/') + 1) + next;
        }
        web_url target;
        if (web_url_parse(next, &target, &reply->err) && origin(target) != origin(url)) request.headers.clear();  // may hold a key for the first site
        if (reply->status < 307 && request.method != "GET" && request.method != "HEAD") {
            request.method = "GET";
            request.body.clear();
        }
        request.url = next;
    }
}
void worker() {
    state &s = shared();
    std::unique_lock<std::mutex> hold(s.lock);
    for (;;) {
        job *next = nullptr;
        for (job *at : s.jobs) {
            if (at->running) continue;
            int busy = 0;
            for (job *other : s.jobs) busy += other->running && other->request.owner == at->request.owner;
            if (busy >= PER_OWNER) continue;
            next = at;
            break;
        }
        if (!next) {
            if (s.jobs.empty()) s.idle.notify_all();
            s.wake.wait(hold);
            continue;
        }
        next->running = true;
        hold.unlock();
        run(next->request, &next->reply);
        hold.lock();
        s.jobs.erase(std::find(s.jobs.begin(), s.jobs.end(), next));
        s.finished.push_back(next);
        s.wake.notify_all();  // another one of this plugin may go now
    }
}
}  // namespace

bool web_url_parse(const std::string &text, web_url *out, std::string *err) {
    *out = web_url{};
    auto bad = [&](const char *why) {
        *err = why;
        return false;
    };
    if (text.size() > 2000) return bad("the address is too long (2000 characters at most)");
    for (char c : text)
        if ((unsigned char)c <= ' ' || (unsigned char)c >= 127 || c == '\\') return bad("the address has a character that has to be written as %XX");
    size_t start;
    if (!_strnicmp(text.c_str(), "https://", 8)) start = 8;
    else if (!_strnicmp(text.c_str(), "http://", 7)) start = 7, out->tls = false, out->port = 80;
    else return bad("the address has to start with https://");
    size_t end = std::min(text.find_first_of("/?#", start), text.size());
    std::string host = lower(text.substr(start, end - start));
    if (host.find('@') != std::string::npos) return bad("a name and password in the address don't work, use a header");
    if (!host.empty() && host[0] == '[') return bad("IPv6 addresses don't work, use a name");
    size_t colon = host.find(':');
    if (colon != std::string::npos) {
        if (!port_ok(host.substr(colon + 1), &out->port)) return bad("the address has a bad port");
        host.erase(colon);
    }
    if (!host.empty() && host.back() == '.') host.pop_back();
    if (!host_ok(host)) return bad("the address has no proper site name");
    out->host = host;
    out->path = text.substr(end, text.find('#') == std::string::npos ? std::string::npos : text.find('#') - end);
    if (out->path.empty() || out->path[0] != '/') out->path = "/" + out->path;
    return true;
}
bool web_site_ok(const std::string &site) {
    size_t colon = site.find(':');
    int port;
    if (colon != std::string::npos && !port_ok(site.substr(colon + 1), &port)) return false;
    std::string host = site.substr(0, colon);
    if (host == "*") return true;
    if (!host.compare(0, 2, "*.")) host.erase(0, 2);
    return host_ok(host);
}
bool web_allowed(const web_request &request, const web_url &url, bool *own, std::string *err) {
    auto listed = [&](const std::vector<std::string> &sites) {
        return std::any_of(sites.begin(), sites.end(), [&](const std::string &site) { return matches(site, url); });
    };
    *own = listed(request.own_sites);
    if (*own) return true;
    if (!url.tls) {
        *err = "only https:// works";
        return false;
    }
    if (listed(request.sites)) return true;
    *err = url.host + (url.port == 443 ? "" : ":" + std::to_string(url.port)) + " isn't in allowed_hosts";
    return false;
}
size_t web_waiting(const std::string &owner) {
    state &s = shared();
    std::lock_guard<std::mutex> hold(s.lock);
    size_t count = 0;
    for (auto *list : {&s.jobs, &s.finished})
        for (job *at : *list) count += at->request.owner == owner;
    return count;
}
void web_start(web_request request, std::function<void(const web_reply &)> done) {
    state &s = shared();
    std::lock_guard<std::mutex> hold(s.lock);
    if (!s.started) {  // the first request: most servers never need the threads
        s.started = true;
        for (int i = 0; i < WORKERS; i++) std::thread(worker).detach();
    }
    job *next = new job;
    next->request = std::move(request);
    next->done = std::move(done);
    s.jobs.push_back(next);
    s.wake.notify_all();
}
void web_poll() {
    state &s = shared();
    std::deque<job *> finished;
    {
        std::lock_guard<std::mutex> hold(s.lock);
        finished.swap(s.finished);
    }
    for (job *at : finished) {
        at->done(at->reply);
        delete at;
    }
}
void web_stop(int wait_ms) {
    state &s = shared();
    std::unique_lock<std::mutex> hold(s.lock);
    s.idle.wait_for(hold, std::chrono::milliseconds(wait_ms), [&] { return s.jobs.empty(); });
}
