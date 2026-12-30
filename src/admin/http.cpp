// The admin web page + JSON API (docs/04 "Admin"): a small non-blocking HTTP/1.1 server polled from the main loop
// (routes in api.cpp, page in page.cpp), guarded by the admin token. Single thread.
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <time.h>
#include <map>

#include "../options.h"
#include "../server.h"
#include "json.h"

// ---- admin HTTP (docs/04 "Admin") ----
// A tiny HTTP/1.1 server on the same thread as the game socket (non-blocking, one request per connection). GET / is the admin
// page (page.cpp); /api/* (api.cpp) needs the admin token (Authorization: Bearer <token>, X-Admin-Token or ?token=). The
// token comes from --admin-token, else <exe dir>\admin_token.txt (created with a random one on first start).
// POST parameters come from the query string or an application/x-www-form-urlencoded body.
SOCKET g_http_listener = INVALID_SOCKET;
static std::string g_admin_token;
uint64_t g_start_ms;
std::vector<http_conn> g_http_conns;
constexpr int HTTP_MAX_CONNS = 32;
constexpr size_t HTTP_MAX_REQ = 65536;

static std::string url_decode(const std::string &text) {
    std::string out;
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == '+') {
            out += ' ';
        } else if (text[i] == '%' && i + 2 < text.size() && isxdigit((unsigned char)text[i + 1]) &&
                   isxdigit((unsigned char)text[i + 2])) {
            out += (char)strtol(text.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out;
}
static void parse_params(const std::string &query, std::map<std::string, std::string> &out) {
    for (size_t start = 0; start <= query.size();) {
        size_t amp = query.find('&', start);
        if (amp == std::string::npos) amp = query.size();
        std::string pair = query.substr(start, amp - start);
        size_t eq = pair.find('=');
        if (!pair.empty())
            out[url_decode(pair.substr(0, eq))] = eq == std::string::npos ? "" : url_decode(pair.substr(eq + 1));
        start = amp + 1;
    }
}
static std::string http_header(const std::string &head, const char *name) {  // case-insensitive, trimmed; "" if absent
    size_t name_len = strlen(name);
    for (size_t line = head.find("\r\n"); line != std::string::npos && line < head.size();) {
        line += 2;
        size_t line_end = head.find("\r\n", line);
        if (line_end == std::string::npos) line_end = head.size();
        if (line_end - line > name_len && head[line + name_len] == ':' && !_strnicmp(head.c_str() + line, name, name_len)) {
            size_t value = line + name_len + 1;
            while (value < line_end && (head[value] == ' ' || head[value] == '\t')) value++;
            size_t value_end = line_end;
            while (value_end > value && (head[value_end - 1] == ' ' || head[value_end - 1] == '\t')) value_end--;
            return head.substr(value, value_end - value);
        }
        line = line_end;
    }
    return "";
}
static void http_reply(http_conn &conn, int code, const char *content_type, const std::string &body) {
    const char *status = code == 200   ? "OK"
                         : code == 400 ? "Bad Request"
                         : code == 401 ? "Unauthorized"
                         : code == 403 ? "Forbidden"
                         : code == 404 ? "Not Found"
                         : code == 405 ? "Method Not Allowed"
                         : code == 413 ? "Payload Too Large"
                         : code == 429 ? "Too Many Requests"
                                       : "Error";
    char head[320];
    snprintf(head, sizeof head,
             "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\nCache-Control: no-store\r\n"
             "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n\r\n",
             code, status, content_type, body.size());
    conn.response = head + body;
    conn.response_ready = true;
}
static void http_json(http_conn &conn, int code, const std::string &body) {
    http_reply(conn, code, "application/json; charset=utf-8", body);
}
static void http_err(http_conn &conn, int code, const std::string &error) {
    http_json(conn, code, "{\"error\":" + json_str(error) + "}");
}
static bool token_ok(const std::string &given) {  // constant time
    if (g_admin_token.empty() || given.size() != g_admin_token.size()) return false;
    unsigned diff = 0;
    for (size_t i = 0; i < given.size(); i++) diff |= (unsigned char)given[i] ^ (unsigned char)g_admin_token[i];
    return diff == 0;
}

static void http_handle(http_conn &conn, const std::string &head, const std::string &body) {
    char method[8] = {}, target[2048] = {};
    if (sscanf(head.c_str(), "%7s %2047s", method, target) != 2) {
        http_err(conn, 400, "bad request line");
        return;
    }
    std::string path = target, query;
    size_t question = path.find('?');
    if (question != std::string::npos) {
        query = path.substr(question + 1);
        path.resize(question);
    }
    bool get = !strcmp(method, "GET"), post = !strcmp(method, "POST");
    if (path == "/" || path == "/index.html") {
        if (!get) {
            http_err(conn, 405, "GET only");
            return;
        }
        http_reply(conn, 200, "text/html; charset=utf-8", admin_page());
        return;
    }
    if (path.compare(0, 5, "/api/")) {
        http_err(conn, 404, "not found");
        return;
    }
    std::map<std::string, std::string> params;
    parse_params(query, params);
    if (post && http_header(head, "Content-Type").find("application/x-www-form-urlencoded") == 0) parse_params(body, params);
    std::string token = http_header(head, "Authorization");
    if (!_strnicmp(token.c_str(), "Bearer ", 7)) token = token.substr(7);
    else token = http_header(head, "X-Admin-Token");
    if (token.empty() && params.count("token")) token = params["token"];
    if (!path.compare(0, 8, "/api/v1/")) {
        webapi_answer answer = webapi_handle(conn, get, post, path, token, params);
        if (answer.code) http_json(conn, answer.code, answer.json);
        return;
    }
    if (!token_ok(token)) {
        if (g_verbose) log_line("http: %s %s refused (bad token)", method, path.c_str());
        http_err(conn, 401, "admin token missing or wrong");
        return;
    }
    int code = 404;
    std::string json;
    if (!api_handle(get, post, path, params, &code, &json)) http_err(conn, 404, "not found");
    else http_json(conn, code, json);
    if (g_verbose) log_line("http: %s %s -> %.12s", method, path.c_str(), conn.response.c_str() + 9);
}
// Whole request in? (headers + Content-Length bytes) Then answer it.
static void http_try(http_conn &conn) {
    size_t head_end = conn.request.find("\r\n\r\n");
    if (head_end == std::string::npos) {
        if (conn.request.size() > HTTP_MAX_REQ) http_err(conn, 413, "request too large");
        return;
    }
    std::string head = conn.request.substr(0, head_end);
    std::string content_length = http_header(head, "Content-Length");
    size_t body_len = content_length.empty() ? 0 : strtoul(content_length.c_str(), nullptr, 10);
    if (body_len > HTTP_MAX_REQ || head_end + 4 + body_len > HTTP_MAX_REQ + 8192) {
        http_err(conn, 413, "request too large");
        return;
    }
    if (conn.request.size() < head_end + 4 + body_len) return;
    http_handle(conn, head, conn.request.substr(head_end + 4, body_len));
}
void http_poll(fd_set &readable) {
    if (g_http_listener == INVALID_SOCKET) return;
    if (FD_ISSET(g_http_listener, &readable))
        for (;;) {
            SOCKET sock = accept(g_http_listener, nullptr, nullptr);
            if (sock == INVALID_SOCKET) break;
            if (g_http_conns.size() >= HTTP_MAX_CONNS) {
                closesocket(sock);
                continue;
            }
            u_long non_blocking = 1;
            ioctlsocket(sock, FIONBIO, &non_blocking);
            g_http_conns.push_back({sock, {}, {}, 0, now_ms(), false});
        }
    for (size_t i = 0; i < g_http_conns.size();) {
        http_conn &conn = g_http_conns[i];
        bool close = now_ms() - conn.opened_ms > 10000 && conn.waits_for.empty();
        std::string json;
        if (!conn.waits_for.empty() && !conn.response_ready && webapi_waited(conn, &json)) {
            http_json(conn, 200, json);
            conn.waits_for.clear();
            conn.opened_ms = now_ms();
        }
        if (!conn.response_ready && FD_ISSET(conn.sock, &readable)) {
            char chunk[4096];
            int received = recv(conn.sock, chunk, sizeof chunk, 0);
            if (received > 0) {
                if (conn.waits_for.empty()) {  // more than one request on a connection isn't a thing here
                    conn.request.append(chunk, received);
                    http_try(conn);
                }
            } else if (received == 0 || WSAGetLastError() != WSAEWOULDBLOCK) {
                close = true;
            }
        }
        if (conn.response_ready && !close) {
            int sent = send(conn.sock, conn.response.data() + conn.bytes_sent, (int)(conn.response.size() - conn.bytes_sent), 0);
            if (sent > 0) conn.bytes_sent += sent;
            else if (WSAGetLastError() != WSAEWOULDBLOCK) close = true;
            if (conn.bytes_sent >= conn.response.size()) {
                shutdown(conn.sock, SD_SEND);
                close = true;
            }
        }
        if (close) {
            closesocket(conn.sock);
            g_http_conns.erase(g_http_conns.begin() + i);
        } else {
            i++;
        }
    }
}
// --admin-token, else admin_token.txt next to the exe (a random 32-hex-digit token is written there the first time).
void token_load(const char *given) {
    if (given && *given) {
        g_admin_token = given;
        return;
    }
    std::string path = exe_dir() + "admin_token.txt";
    if (FILE *in = fopen(path.c_str(), "r")) {
        char line[256] = {};
        if (fgets(line, sizeof line, in)) {
            line[strcspn(line, "\r\n \t")] = 0;
            g_admin_token = line;
        }
        fclose(in);
    }
    if (g_admin_token.size() >= 8) {
        log_line("http: admin token from %s", path.c_str());
        return;
    }
    char hex[33];
    for (int i = 0; i < 4; i++) {
        unsigned random = plat_random_u32();
        snprintf(hex + 8 * i, 9, "%08x", random);
    }
    g_admin_token = hex;
    if (FILE *out = fopen(path.c_str(), "w")) {
        fprintf(out, "%s\n", hex);
        fclose(out);
    }
    log_line("http: new admin token written to %s", path.c_str());
}
bool http_start(const char *spec) {  // "ip:port", "port" or "off"
    if (!_stricmp(spec, "off")) {
        log_line("http: admin page off");
        return true;
    }
    std::string text = spec, ip = "127.0.0.1";
    int port = 42880;
    size_t colon = text.rfind(':');
    if (colon != std::string::npos) {
        ip = text.substr(0, colon);
        port = atoi(text.c_str() + colon + 1);
    } else if (text.find('.') != std::string::npos) {
        ip = text;
    } else {
        port = atoi(text.c_str());
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)port);
    if (port <= 0 || port > 65535 || inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
        printf("bad --http '%s' (ip:port or off)\n", spec);
        return false;
    }
    g_http_listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#ifndef _WIN32
    int reuse = 1;  // or a quick restart fails for a minute (on Windows it would let two servers have the same port)
    setsockopt(g_http_listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse);
#endif
    if (g_http_listener == INVALID_SOCKET || bind(g_http_listener, (sockaddr *)&addr, sizeof addr) || listen(g_http_listener, 16)) {
        printf("http: bind %s:%d failed (%d)\n", ip.c_str(), port, WSAGetLastError());
        if (g_http_listener != INVALID_SOCKET) closesocket(g_http_listener);
        g_http_listener = INVALID_SOCKET;
        return false;
    }
    u_long non_blocking = 1;
    ioctlsocket(g_http_listener, FIONBIO, &non_blocking);
    log_line("http: admin page on http://%s:%d/%s", ip == "0.0.0.0" ? "<this pc's address>" : ip.c_str(), port,
             ip == "127.0.0.1" ? " (this PC only; --http 0.0.0.0:<port> for the LAN)" : "");
    return true;
}

