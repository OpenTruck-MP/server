// Which models players may place (docs/07 "Model list"): <layouts>\_prop_models.txt, one path per line, a * at the end for
// everything that starts like that. No file = any model, a file with none = nothing.
// Only for PROP_SET from players: plugins and layouts place what they like, and a prop that is already there can still be
// moved. Single thread.
#include "list_file.h"
#include "props_internal.h"

static list_file g_file = {"_prop_models.txt"};
static std::vector<std::string> g_models;

static std::string lower(std::string text) {
    for (char &c : text) c = (char)tolower((unsigned char)c);
    return text;
}
static void use() {
    g_models.clear();
    for (auto &[line_no, text] : g_file.lines()) {
        std::string line = lower(text);
        size_t star = line.find('*');
        if (line[0] == '/' && (star == std::string::npos || star == line.size() - 1)) g_models.push_back(line);
        else log_line("prop models: line %d ignored, it needs a path that starts with /, and a * only at the end", line_no);
    }
}

void prop_models_load() {
    if (!g_file.load()) return;
    use();
    log_line("prop models: players can place the %zu in %s", g_models.size(), g_file.path().c_str());
}
void prop_models_tick() {
    if (!g_file.changed()) return;
    use();
    log_line("prop models: the file changed, players can place %zu", g_models.size());
}
bool prop_model_ok(const std::string &path) {
    if (!g_file.found) return true;
    if (path.find("/..") != std::string::npos || path.find("/./") != std::string::npos || path.find("//") != std::string::npos)
        return false;  // another way to write a path that isn't listed
    std::string model = lower(path);
    for (const std::string &entry : g_models)
        if (entry.back() == '*' ? !model.compare(0, entry.size() - 1, entry, 0, entry.size() - 1) : model == entry) return true;
    return false;
}
