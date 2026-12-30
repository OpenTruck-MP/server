// Web requests for plugins (docs/18 "Web requests"). web.cpp: addresses, which sites are allowed, redirects, the queue and its
// threads. web_send.cpp: one request over WinHTTP (Windows) or libcurl (Linux). web_start and web_poll are for the server
// thread, the rest runs on the workers and touches nothing else of the server.
#pragma once
#include <stdint.h>

#include <functional>
#include <string>
#include <utility>
#include <vector>

constexpr size_t WEB_MAX_BODY = 1 << 20;  // sent and received

struct web_url {
    bool tls = true;
    std::string host;  // lower case
    int port = 443;
    std::string path;  // with the query, starts with /
};
using web_headers = std::vector<std::pair<std::string, std::string>>;
struct web_request {
    std::string owner;  // the plugin: two of its requests run at the same time, the rest wait
    std::string method, url, body;
    web_headers headers;
    int timeout_ms = 10000;                     // for everything together, redirects too
    std::vector<std::string> sites, own_sites;  // the plugin's list, and what the host added (http and local addresses are fine there)
};
struct web_reply {
    std::string err;  // "" = there was an answer, whatever its status
    int status = 0;
    web_headers headers;  // names in lower case
    std::string body, url;
};

bool web_available();                                                // false: built without libcurl
bool web_url_parse(const std::string &text, web_url *out, std::string *err);
bool web_site_ok(const std::string &site);                           // "example.com", "*.example.com", "*", each with :port if need be
bool web_allowed(const web_request &request, const web_url &url, bool *own, std::string *err);  // *own: the host added it
size_t web_waiting(const std::string &owner);                        // requests not answered yet
void web_start(web_request request, std::function<void(const web_reply &)> done);
void web_poll();                                                     // runs `done` for what came back
void web_stop(int wait_ms);                                          // at shutdown: what is still going out gets this long

// web_send.cpp: one hop, no redirects, to `address` (the checked IP of url.host)
void web_send(const web_request &request, const web_url &url, const std::string &address, int timeout_ms, web_reply *reply);
