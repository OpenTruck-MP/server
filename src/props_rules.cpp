// Which models players may place (docs/07 "Model list"): <layouts>\_prop_models.txt, one path per line, a * at the end for
// everything that starts like that. No file = any model, a file with none = nothing.
// Read again when it changes. Only for PROP_SET from players: plugins and layouts place what they like, and a prop that is
// already there can still be moved. Single thread.
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>

#include "props_internal.h"

static bool g_listed = false;  // there is a file
static std::vector<std::string> g_models;
static std::string g_file_text;

static std::string models_path() { return g_layout_dir + OT_SLASH "_prop_models.txt"; }
static bool read_file(std::string *text) {
    FILE *in = fopen(models_path().c_str(), "rb");
    if (!in) return false;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof buf, in)) > 0;) text->append(buf, n);
    fclose(in);
    return true;
}
static std::string lower(std::string text) {
    for (char &c : text) c = (char)tolower((unsigned char)c);
    return text;
}
static void use(const std::string &text) {
    g_file_text = text;
    g_listed = true;
    g_models.clear();
    int line_no = 0;
    for (size_t at = 0; at < text.size();) {
        size_t end = std::min(text.find('\n', at), text.size());
        std::string line = lower(text.substr(at, end - at));
        at = end + 1;
        if (++line_no == 1 && !line.compare(0, 3, "\xEF\xBB\xBF")) line.erase(0, 3);  // Notepad's mark
        line.erase(std::min(line.find('#'), line.size()));
        while (!line.empty() && isspace((unsigned char)line.back())) line.pop_back();
        while (!line.empty() && isspace((unsigned char)line.front())) line.erase(0, 1);
        if (line.empty()) continue;
        size_t star = line.find('*');
        if (line[0] == '/' && (star == std::string::npos || star == line.size() - 1)) g_models.push_back(line);
        else log_line("prop models: line %d ignored, it needs a path that starts with /, and a * only at the end", line_no);
    }
}

void prop_models_load() {
    std::string text;
    if (!read_file(&text)) return;
    use(text);
    log_line("prop models: players can place the %zu in %s", g_models.size(), models_path().c_str());
}
void prop_models_tick() {
    static uint64_t s_next_ms;
    static std::string s_pending;
    uint64_t now = now_ms();
    if (now < s_next_ms) return;
    s_next_ms = now + 2000;
    std::string text;
    if (!read_file(&text) || (g_listed && text == g_file_text)) return;  // a deleted file changes nothing
    if (text != s_pending) {  // wait until it reads the same twice: an editor may be halfway through writing it
        s_pending = text;
        return;
    }
    use(text);
    log_line("prop models: the file changed, players can place %zu", g_models.size());
}
bool prop_model_ok(const std::string &path) {
    if (!g_listed) return true;
    if (path.find("/..") != std::string::npos || path.find("/./") != std::string::npos || path.find("//") != std::string::npos)
        return false;  // another way to write a path that isn't listed
    std::string model = lower(path);
    for (const std::string &entry : g_models)
        if (entry.back() == '*' ? !model.compare(0, entry.size() - 1, entry, 0, entry.size() - 1) : model == entry) return true;
    return false;
}
