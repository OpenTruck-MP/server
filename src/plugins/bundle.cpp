// Client plugin bundles (docs/18 "Client plugins", Plugins-Plan.md phase 2): every running plugin that has a client entry
// (client/main.luau, init.luau, main.lua or init.lua) is packed into one blob (otp.h "bundle"): its client/ and shared/
// source files, minus the IDE stubs. Clients get the manifest (id, name, version, permissions, sha256, size) on join, on
// change and every 5 s, and pull the bytes they don't have cached with PLUGIN_GET. The server never runs client code.
#include <stdio.h>
#include <algorithm>

#include "plugin_host.h"
#include "toml.h"

using namespace plugin_host;

namespace {
struct bundle {
    std::string id, name, version;
    uint16_t perms = 0;
    uint8_t sha256[32] = {};
    std::vector<uint8_t> data;
};
std::vector<bundle> g_bundles;
std::vector<uint8_t> g_manifest;  // the PLUGIN_MANIFEST body
uint32_t g_serial;
bool g_ever;  // had client plugins since start: keep sending the (maybe empty) manifest so clients drop them

struct get_budget {
    uint64_t window_ms = 0;
    int chunks = 0;
};
std::map<uint16_t, get_budget> g_budget;
constexpr int CHUNKS_PER_100MS = 64;  // ~640 KB/s per player
constexpr size_t MAX_FILES = 256, MAX_PATH_LEN = 128;

bool is_source(const std::string &name) {
    auto ends = [&](const char *ext) {
        size_t n = strlen(ext);
        return name.size() > n && !_stricmp(name.c_str() + name.size() - n, ext);
    };
    return ends(".luau") || ends(".lua");
}
bool is_ide_stub(const std::string &name) {
    return !_stricmp(name.c_str(), "opentruck.luau") || !_stricmp(name.c_str(), "opentruck.d.luau");
}
// Files under <root>\<rel> (recursive), as "rel/sub/file.luau". False when a limit was hit (*err).
bool collect(const std::string &root, const std::string &rel, std::vector<std::string> *out, std::string *err) {
    WIN32_FIND_DATAA found;
    std::string dir = root + OT_SLASH + rel;
    std::replace(dir.begin(), dir.end(), '/', OT_SLASH_C);
    HANDLE find = FindFirstFileA((dir + OT_SLASH "*").c_str(), &found);
    if (find == INVALID_HANDLE_VALUE) return true;  // no such folder: nothing to add
    bool ok = true;
    do {
        std::string name = found.cFileName;
        if (name[0] == '.') continue;
        std::string path = rel + "/" + name;
        if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ok = collect(root, path, out, err);
        else if (is_ide_stub(name)) log_line("plugins: bundle skipped %s (IDE stub)", path.c_str());
        else if (is_source(name)) {
            if (path.size() > MAX_PATH_LEN) {
                *err = "path too long: " + path;
                ok = false;
            } else if (out->size() >= MAX_FILES) {
                *err = "more than " + std::to_string(MAX_FILES) + " files";
                ok = false;
            } else out->push_back(path);
        }
    } while (ok && FindNextFileA(find, &found));
    FindClose(find);
    return ok;
}
void put16(std::vector<uint8_t> &out, uint16_t v) { out.insert(out.end(), (uint8_t *)&v, (uint8_t *)&v + 2); }
void put32(std::vector<uint8_t> &out, uint32_t v) { out.insert(out.end(), (uint8_t *)&v, (uint8_t *)&v + 4); }

// Pack one plugin. False + *err for a broken client part; true with an empty bundle when it simply has none.
bool pack(const plugin &p, bundle *out, std::string *err) {
    bool has_entry = false;
    for (const char *entry : {"client" OT_SLASH "main.luau", "client" OT_SLASH "init.luau", "client" OT_SLASH "main.lua", "client" OT_SLASH "init.lua"})
        has_entry = has_entry || GetFileAttributesA((p.dir + OT_SLASH + entry).c_str()) != INVALID_FILE_ATTRIBUTES;
    if (!has_entry) return true;
    std::string text;
    std::map<std::string, toml_value> toml;
    if (!read_file(p.dir + OT_SLASH "plugin.toml", &text) || !toml_parse(text, &toml, err)) return false;
    out->id = p.id;
    out->name = p.name.substr(0, otp::MAX_PLUGIN_NAME);
    out->version = p.version.substr(0, otp::MAX_PLUGIN_VERSION);
    auto perms = toml.find("permissions");
    if (perms != toml.end()) {
        if (perms->second.kind != toml_value::LIST) {
            *err = "permissions must be a list of strings";
            return false;
        }
        for (auto &name : perms->second.list) {
            int bit = -1;
            for (int i = 0; i < otp::PLUGIN_PERM_COUNT; i++)
                if (name == otp::PLUGIN_PERM_NAMES[i]) bit = i;
            if (bit < 0) {
                *err = "unknown permission '" + name + "'";
                return false;
            }
            out->perms |= (uint16_t)(1u << bit);
        }
    }
    std::vector<std::string> files;
    if (!collect(p.dir, "client", &files, err) || !collect(p.dir, "shared", &files, err)) return false;
    std::sort(files.begin(), files.end());
    auto &data = out->data;
    data = {'O', 'T', 'P', 'B', otp::BUNDLE_VERSION};
    put16(data, (uint16_t)files.size());
    for (auto &file : files) {
        std::string path = p.dir + OT_SLASH + file, source;
        std::replace(path.begin(), path.end(), '/', OT_SLASH_C);
        if (!read_file(path, &source)) {
            *err = "cannot read " + file;
            return false;
        }
        put16(data, (uint16_t)file.size());
        data.insert(data.end(), file.begin(), file.end());
        put32(data, (uint32_t)source.size());
        data.insert(data.end(), source.begin(), source.end());
        if (data.size() > otp::MAX_BUNDLE) {
            *err = "client bundle over " + std::to_string(otp::MAX_BUNDLE >> 10) + " KB";
            return false;
        }
    }
    plat_sha256(data.data(), data.size(), out->sha256);
    return true;
}

void build_manifest() {
    g_manifest.clear();
    otp::manifest_head head = {++g_serial, (uint8_t)g_bundles.size()};
    g_manifest.insert(g_manifest.end(), (uint8_t *)&head, (uint8_t *)&head + sizeof head);
    for (auto &b : g_bundles) {
        otp::manifest_entry entry = {};
        memcpy(entry.sha256, b.sha256, 32);
        entry.size = (uint32_t)b.data.size();
        entry.perms = b.perms;
        entry.id_len = (uint8_t)b.id.size();
        entry.name_len = (uint8_t)b.name.size();
        entry.version_len = (uint8_t)b.version.size();
        g_manifest.insert(g_manifest.end(), (uint8_t *)&entry, (uint8_t *)&entry + sizeof entry);
        for (auto *s : {&b.id, &b.name, &b.version}) g_manifest.insert(g_manifest.end(), s->begin(), s->end());
    }
}
std::string hex8(const uint8_t *sha) {
    char out[17];
    for (int i = 0; i < 8; i++) snprintf(out + i * 2, 3, "%02x", sha[i]);
    return out;
}
}  // namespace

void plugin_host::bundles_rebuild(const std::vector<plugin *> &running) {
    std::vector<bundle> next;
    for (plugin *p : running) {
        bundle b;
        std::string err;
        if (!pack(*p, &b, &err)) {
            log_line("plugins: %s client part not offered: %s", p->id.c_str(), err.c_str());
            continue;
        }
        if (b.data.empty()) continue;
        if (next.size() >= (size_t)otp::MAX_CLIENT_PLUGINS) {
            log_line("plugins: %s client part not offered: more than %d client plugins", p->id.c_str(), otp::MAX_CLIENT_PLUGINS);
            continue;
        }
        next.push_back(std::move(b));
    }
    bool same = next.size() == g_bundles.size();
    for (size_t i = 0; same && i < next.size(); i++)
        same = !memcmp(next[i].sha256, g_bundles[i].sha256, 32) && next[i].perms == g_bundles[i].perms &&
               next[i].name == g_bundles[i].name && next[i].version == g_bundles[i].version;
    if (same && !g_manifest.empty()) return;
    g_bundles = std::move(next);
    g_ever = g_ever || !g_bundles.empty();
    build_manifest();
    for (auto &b : g_bundles) {
        std::string perms;
        for (int i = 0; i < otp::PLUGIN_PERM_COUNT; i++)
            if (b.perms & (1u << i)) perms += std::string(perms.empty() ? "" : ",") + otp::PLUGIN_PERM_NAMES[i];
        log_line("plugins: client bundle %s %s: %zu bytes, sha256 %s..., permissions [%s]", b.id.c_str(), b.version.c_str(),
                 b.data.size(), hex8(b.sha256).c_str(), perms.c_str());
    }
    if (g_ever)
        for (auto &player : g_players)
            if (player.used) send_client_plugins(player.addr);
}

bool client_plugins_on() { return !g_bundles.empty(); }
void send_client_plugins(const sockaddr_in &to) {
    if (g_ever && !g_manifest.empty()) send_msg(to, otp::PLUGIN_MANIFEST, 0, g_manifest.data(), (int)g_manifest.size());
}

void on_plugin_get(player_slot &sender, const uint8_t *body, int body_len) {
    otp::plugin_get_body get;
    if (body_len < (int)sizeof get) return;
    memcpy(&get, body, sizeof get);
    const bundle *b = nullptr;
    for (auto &item : g_bundles)
        if (!memcmp(item.sha256, get.sha256, 32)) b = &item;
    if (!b || get.offset % otp::PLUGIN_CHUNK_DATA || get.offset >= b->data.size()) return;  // gone (rebuilt) or bogus
    get_budget &budget = g_budget[sender.id];
    uint64_t now = now_ms();
    if (now - budget.window_ms >= 100) budget = {now, 0};
    int count = std::min<int>(std::max<int>(get.count, 1), otp::MAX_GET_CHUNKS);
    count = std::min(count, CHUNKS_PER_100MS - budget.chunks);
    uint8_t out[otp::MAX_PACKET];
    for (int i = 0; i < count; i++) {
        uint32_t offset = get.offset + (uint32_t)i * otp::PLUGIN_CHUNK_DATA;
        if (offset >= b->data.size()) break;
        otp::plugin_chunk_head head = {};
        memcpy(head.sha256, b->sha256, 32);
        head.offset = offset;
        head.total = (uint32_t)b->data.size();
        head.len = (uint16_t)std::min<size_t>(otp::PLUGIN_CHUNK_DATA, b->data.size() - offset);
        memcpy(out, &head, sizeof head);
        memcpy(out + sizeof head, b->data.data() + offset, head.len);
        send_msg(sender.addr, otp::PLUGIN_CHUNK, 0, out, (int)sizeof head + head.len);
        budget.chunks++;
    }
}

void bundles_player_left(uint16_t id) { g_budget.erase(id); }

void plugin_host::bundles_log() {
    if (g_bundles.empty()) return;
    log_line("plugins: %zu client bundle(s), manifest serial %u", g_bundles.size(), g_serial);
    for (auto &b : g_bundles) log_line("  client %s %s: %zu bytes, sha256 %s...", b.id.c_str(), b.version.c_str(), b.data.size(), hex8(b.sha256).c_str());
}
