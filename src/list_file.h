// A list the host edits by hand in the layouts folder: one entry per line, # starts a comment. It's read again when it changes.
#pragma once
#include <ctype.h>
#include <stdio.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "server.h"

struct list_file {
    const char *name;     // "_prop_models.txt"
    // the rest is its own state
    bool found = false;   // there is a file, or was one: deleting it changes nothing
    std::string text;

    std::string path() const { return g_layout_dir + OT_SLASH + name; }
    bool load() {  // at the start; false = no file
        std::string now_text;
        if (!read(&now_text)) return false;
        text = now_text;
        return found = true;
    }
    bool changed() {  // every tick; true = there is new text
        uint64_t now = now_ms();
        if (now < next_ms) return false;
        next_ms = now + 2000;
        std::string now_text;
        if (!read(&now_text) || (found && now_text == text)) return false;
        if (!waiting || now_text != pending) {  // wait until it reads the same twice: an editor may be halfway through writing it
            waiting = true;
            pending = now_text;
            return false;
        }
        waiting = false;
        text = now_text;
        return found = true;
    }
    std::vector<std::pair<int, std::string>> lines() const {  // line number, entry without comment and outer spaces
        std::vector<std::pair<int, std::string>> out;
        int line_no = 0;
        for (size_t at = 0; at < text.size();) {
            size_t end = std::min(text.find('\n', at), text.size());
            std::string line = text.substr(at, end - at);
            at = end + 1;
            if (++line_no == 1 && !line.compare(0, 3, "\xEF\xBB\xBF")) line.erase(0, 3);  // Notepad's mark
            line.erase(std::min(line.find('#'), line.size()));
            while (!line.empty() && isspace((unsigned char)line.back())) line.pop_back();
            while (!line.empty() && isspace((unsigned char)line.front())) line.erase(0, 1);
            if (!line.empty()) out.push_back({line_no, line});
        }
        return out;
    }

    uint64_t next_ms = 0;
    bool waiting = false;
    std::string pending;

    bool read(std::string *out) const {
        FILE *in = fopen(path().c_str(), "rb");
        if (!in) return false;
        char buf[4096];
        for (size_t n; (n = fread(buf, 1, sizeof buf, in)) > 0;) out->append(buf, n);
        fclose(in);
        return true;
    }
};
