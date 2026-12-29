// The plugin.toml subset we read (Plugins-Plan.md "Package layout"): top-level `key = value` lines, where a value is a
// "string" (\" \\ \n \t escapes), a number, true/false, or a one-line ["string", ...] array. # comments. Tables ([x]) and
// anything else are errors, so a typo is never silently ignored.
#pragma once
#include <map>
#include <string>
#include <vector>

struct toml_value {
    enum kind_t { STRING, NUMBER, BOOL, LIST } kind = STRING;
    std::string text;
    double number = 0;
    bool flag = false;
    std::vector<std::string> list;
};
// false + *err ("line N: ...") on a syntax error.
bool toml_parse(const std::string &text, std::map<std::string, toml_value> *out, std::string *err);
