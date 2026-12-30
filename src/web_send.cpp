// One web request to a checked address (web.h). The connection goes to that IP whatever DNS says by now, the certificate is
// still checked against the name. No proxy, cookies, logins or redirects of the library's own.
#include "web.h"

#include <string.h>

#ifdef _WIN32
#include "plat.h"
#include <winhttp.h>

#include <algorithm>

bool web_available() { return true; }

static std::wstring wide(const std::string &text) {  // addresses and headers are checked before: plain ASCII, or UTF-8 in a value
    int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0);
    std::wstring out((size_t)size, 0);
    MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), &out[0], size);
    return out;
}
static std::string narrow(const wchar_t *text, size_t len) {
    int size = WideCharToMultiByte(CP_UTF8, 0, text, (int)len, nullptr, 0, nullptr, nullptr);
    std::string out((size_t)size, 0);
    WideCharToMultiByte(CP_UTF8, 0, text, (int)len, &out[0], size, nullptr, nullptr);
    return out;
}
static std::string why(DWORD code) {
    switch (code) {
    case ERROR_WINHTTP_TIMEOUT: return "took too long";
    case ERROR_WINHTTP_CANNOT_CONNECT: return "can't connect";
    case ERROR_WINHTTP_CONNECTION_ERROR: return "the connection broke";
    case ERROR_WINHTTP_SECURE_FAILURE: return "the site's certificate isn't valid";
    case ERROR_WINHTTP_INVALID_SERVER_RESPONSE: return "the answer isn't HTTP";
    default: return "request failed (" + std::to_string(code) + ")";
    }
}
static void read_headers(HINTERNET handle, web_reply *reply) {
    DWORD size = 0;
    WinHttpQueryHeaders(handle, WINHTTP_QUERY_RAW_HEADERS_CRLF, nullptr, nullptr, &size, nullptr);
    std::wstring raw(size / 2 + 1, 0);
    if (!size || !WinHttpQueryHeaders(handle, WINHTTP_QUERY_RAW_HEADERS_CRLF, nullptr, &raw[0], &size, nullptr)) return;
    std::string text = narrow(raw.data(), size / 2);
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find("\r\n", at);
        if (end == std::string::npos) end = text.size();
        size_t colon = text.find(':', at);
        if (colon != std::string::npos && colon < end) {
            std::string name = text.substr(at, colon - at), value = text.substr(colon + 1, end - colon - 1);
            for (char &c : name) c = (char)tolower((unsigned char)c);
            value.erase(0, std::min(value.find_first_not_of(" \t"), value.size()));
            reply->headers.push_back({name, value});
        }
        at = end + 2;
    }
}
void web_send(const web_request &request, const web_url &url, const std::string &address, int timeout_ms, web_reply *reply) {
    uint64_t end = GetTickCount64() + timeout_ms;
    HINTERNET session = nullptr, connection = nullptr, handle = nullptr;
    auto fail = [&] {
        DWORD code = GetLastError();
        *reply = web_reply{};
        reply->err = why(code);
    };
    auto left = [&](HINTERNET on) {  // every step may take what is left
        uint64_t now = GetTickCount64();
        if (now >= end) return SetLastError(ERROR_WINHTTP_TIMEOUT), false;
        int ms = (int)(end - now);
        return WinHttpSetTimeouts(on, ms, ms, ms, ms) != 0;
    };
    auto go = [&] {
        session = WinHttpOpen(L"opentruck-server", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session) return false;
        connection = WinHttpConnect(session, wide(url.host).c_str(), (INTERNET_PORT)url.port, 0);
        if (!connection) return false;
        handle = WinHttpOpenRequest(connection, wide(request.method).c_str(), wide(url.path).c_str(), nullptr, WINHTTP_NO_REFERER,
                                    WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_ESCAPE_DISABLE | (url.tls ? WINHTTP_FLAG_SECURE : 0));
        if (!handle || !left(handle)) return false;
        DWORD off = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
        if (!WinHttpSetOption(handle, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off)) return false;
        std::wstring ip = wide(address);
        if (!WinHttpSetOption(handle, WINHTTP_OPTION_RESOLUTION_HOSTNAME, &ip[0], (DWORD)(ip.size() * sizeof(wchar_t)))) return false;
        for (auto &[name, value] : request.headers)
            if (!WinHttpAddRequestHeaders(handle, wide(name + ": " + value).c_str(), (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE))
                return false;
        DWORD size = (DWORD)request.body.size();
        if (!WinHttpSendRequest(handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, size ? (void *)request.body.data() : nullptr, size, size, 0)) return false;
        if (!left(handle) || !WinHttpReceiveResponse(handle, nullptr)) return false;
        DWORD status = 0, status_size = sizeof status;
        if (!WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &status_size, nullptr)) return false;
        reply->status = (int)status;
        read_headers(handle, reply);
        for (;;) {
            char part[8192];
            DWORD got = 0;
            if (!left(handle) || !WinHttpReadData(handle, part, sizeof part, &got)) return false;
            if (!got) return true;
            if (reply->body.size() + got > WEB_MAX_BODY) {
                *reply = web_reply{};
                reply->err = "the answer is too big (1 MB at most)";
                return true;
            }
            reply->body.append(part, got);
        }
    };
    if (!go()) fail();
    for (HINTERNET open : {handle, connection, session})
        if (open) WinHttpCloseHandle(open);
}

#elif defined(OT_CURL)
#include <curl/curl.h>
#include <ctype.h>

#include <algorithm>
#include <mutex>

bool web_available() { return true; }

static size_t on_body(char *data, size_t, size_t size, void *to) {
    std::string &body = ((web_reply *)to)->body;
    if (body.size() + size > WEB_MAX_BODY) return 0;  // CURLE_WRITE_ERROR
    body.append(data, size);
    return size;
}
static size_t on_header(char *data, size_t, size_t size, void *to) {
    web_headers &headers = ((web_reply *)to)->headers;
    std::string line(data, size);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ')) line.pop_back();
    if (!line.compare(0, 5, "HTTP/")) headers.clear();  // the ones before were a "100 Continue"
    size_t colon = line.find(':');
    if (colon == std::string::npos) return size;
    if (headers.size() >= 200) return 0;
    std::string name = line.substr(0, colon), value = line.substr(colon + 1);
    for (char &c : name) c = (char)tolower((unsigned char)c);
    value.erase(0, std::min(value.find_first_not_of(" \t"), value.size()));
    headers.push_back({name, value});
    return size;
}
static std::string why(CURLcode code) {
    switch (code) {
    case CURLE_OPERATION_TIMEDOUT: return "took too long";
    case CURLE_COULDNT_CONNECT: return "can't connect";
    case CURLE_PEER_FAILED_VERIFICATION: return "the site's certificate isn't valid";
    case CURLE_WRITE_ERROR: return "the answer is too big (1 MB at most)";
    case CURLE_GOT_NOTHING:
    case CURLE_SEND_ERROR:
    case CURLE_RECV_ERROR: return "the connection broke";
    default: return std::string("request failed (") + curl_easy_strerror(code) + ")";
    }
}
void web_send(const web_request &request, const web_url &url, const std::string &address, int timeout_ms, web_reply *reply) {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    CURL *curl = curl_easy_init();
    if (!curl) {
        reply->err = "request failed (curl)";
        return;
    }
    std::string port = std::to_string(url.port), full = (url.tls ? "https://" : "http://") + url.host + ":" + port + url.path;
    std::string ip = address.find(':') == std::string::npos ? address : "[" + address + "]";
    curl_slist *pin = curl_slist_append(nullptr, (url.host + ":" + port + ":" + ip).c_str()), *headers = nullptr;
    headers = curl_slist_append(headers, "Expect:");  // no waiting for a "100 Continue"
    if (!request.body.empty()) headers = curl_slist_append(headers, "Content-Type:");  // not curl's own form type
    for (auto &[name, value] : request.headers) headers = curl_slist_append(headers, (name + (value.empty() ? ";" : ": " + value)).c_str());
    curl_easy_setopt(curl, CURLOPT_URL, full.c_str());
    curl_easy_setopt(curl, CURLOPT_PATH_AS_IS, 1L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS));
    curl_easy_setopt(curl, CURLOPT_RESOLVE, pin);
    curl_easy_setopt(curl, CURLOPT_PROXY, "");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, (long)timeout_ms);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "opentruck-server");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    if (request.method == "HEAD") curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    else if (request.method != "GET" || !request.body.empty()) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)request.body.size());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.data());
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, request.method.c_str());
    }
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, reply);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, reply);
    CURLcode code = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    reply->status = (int)status;
    if (code != CURLE_OK) {
        *reply = web_reply{};
        reply->err = why(code);
    }
    curl_slist_free_all(headers);
    curl_slist_free_all(pin);
    curl_easy_cleanup(curl);
}

#else
bool web_available() { return false; }
void web_send(const web_request &, const web_url &, const std::string &, int, web_reply *reply) {
    reply->err = "this server was built without libcurl";
}
#endif
