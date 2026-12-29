// plugin.toml reader, see toml.h.
#include "toml.h"

#include <ctype.h>
#include <stdlib.h>

namespace {
struct cursor {
    const std::string &s;
    size_t at;
    void skip_space() {
        while (at < s.size() && (s[at] == ' ' || s[at] == '\t')) at++;
    }
    bool end_of_line() {  // only spaces and an optional comment left
        skip_space();
        return at >= s.size() || s[at] == '#';
    }
};

bool read_string(cursor &c, std::string *out, std::string *err) {
    char quote = c.s[c.at++];  // " or '
    out->clear();
    while (c.at < c.s.size() && c.s[c.at] != quote) {
        char ch = c.s[c.at++];
        if (ch == '\\' && quote == '"' && c.at < c.s.size()) {
            char esc = c.s[c.at++];
            ch = esc == 'n' ? '\n' : esc == 't' ? '\t' : esc;
            if (esc != 'n' && esc != 't' && esc != '"' && esc != '\\') {
                *err = std::string("unknown escape \\") + esc;
                return false;
            }
        }
        out->push_back(ch);
    }
    if (c.at >= c.s.size()) {
        *err = "unterminated string";
        return false;
    }
    c.at++;
    return true;
}

bool read_value(cursor &c, toml_value *out, std::string *err) {
    c.skip_space();
    if (c.at >= c.s.size()) {
        *err = "missing value";
        return false;
    }
    char first = c.s[c.at];
    if (first == '"' || first == '\'') {
        out->kind = toml_value::STRING;
        return read_string(c, &out->text, err);
    }
    if (first == '[') {
        out->kind = toml_value::LIST;
        c.at++;
        for (;;) {
            c.skip_space();
            if (c.at < c.s.size() && c.s[c.at] == ']') {
                c.at++;
                return true;
            }
            if (c.at >= c.s.size() || (c.s[c.at] != '"' && c.s[c.at] != '\'')) {
                *err = "arrays hold strings only, on one line";
                return false;
            }
            std::string item;
            if (!read_string(c, &item, err)) return false;
            out->list.push_back(item);
            c.skip_space();
            if (c.at < c.s.size() && c.s[c.at] == ',') c.at++;
        }
    }
    size_t start = c.at;
    while (c.at < c.s.size() && !isspace((unsigned char)c.s[c.at]) && c.s[c.at] != '#') c.at++;
    std::string word = c.s.substr(start, c.at - start);
    if (word == "true" || word == "false") {
        out->kind = toml_value::BOOL;
        out->flag = word == "true";
        return true;
    }
    char *end = nullptr;
    out->number = strtod(word.c_str(), &end);
    if (word.empty() || *end) {
        *err = "bad value '" + word + "' (strings need quotes)";
        return false;
    }
    out->kind = toml_value::NUMBER;
    return true;
}
}  // namespace

bool toml_parse(const std::string &text, std::map<std::string, toml_value> *out, std::string *err) {
    size_t line_start = 0;
    for (int line_no = 1; line_start <= text.size(); line_no++) {
        size_t line_end = text.find('\n', line_start);
        if (line_end == std::string::npos) line_end = text.size();
        std::string line = text.substr(line_start, line_end - line_start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        line_start = line_end + 1;
        cursor c{line, 0};
        if (line_no == 1 && line.compare(0, 3, "\xEF\xBB\xBF") == 0) c.at = 3;  // UTF-8 BOM
        if (c.end_of_line()) continue;
        std::string why;
        size_t key_start = c.at;
        while (c.at < line.size() && (isalnum((unsigned char)line[c.at]) || line[c.at] == '_' || line[c.at] == '-')) c.at++;
        std::string key = line.substr(key_start, c.at - key_start);
        c.skip_space();
        toml_value value;
        if (key.empty() || c.at >= line.size() || line[c.at] != '=') why = line[key_start] == '[' ? "tables are not supported" : "expected key = value";
        else if (c.at++, !read_value(c, &value, &why)) {
        } else if (!c.end_of_line()) why = "junk after the value";
        else if (out->count(key)) why = "duplicate key '" + key + "'";
        if (!why.empty()) {
            *err = "line " + std::to_string(line_no) + ": " + why;
            return false;
        }
        (*out)[key] = value;
    }
    return true;
}
