// JSON text helpers for the admin HTTP files (http.cpp, api.cpp, activity.cpp).
#pragma once
#include <math.h>
#include <stdio.h>
#include <string>

static inline std::string json_str(const std::string &text) {
    std::string out = "\"";
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += (char)c;
        } else if (c < 0x20 || c == 0x7f) {
            char escape[8];
            snprintf(escape, sizeof escape, "\\u%04x", c);
            out += escape;
        } else {
            out += (char)c;
        }
    }
    return out + "\"";
}
static inline std::string json_num(double value) {
    if (!isfinite(value)) return "0";
    char text[40];
    snprintf(text, sizeof text, "%.3f", value);
    return text;
}
static inline std::string json_int(long long value) { return std::to_string(value); }
static inline const char *json_bool(bool value) { return value ? "true" : "false"; }
