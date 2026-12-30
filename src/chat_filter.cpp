// Words the host doesn't want in chat (docs/04 "Chat"): <layouts>\_chat_filter.txt, one word or phrase per line.
//   word     stars over it, as a whole word         *word*   also inside other words (word* = at the start, *word = at the end)
//   !word    the message isn't sent at all
// Big and small letters are the same. For everything players write in chat, /msg too. Single thread.
#include "list_file.h"

struct letter {
    uint32_t cp;  // in lower case
    size_t at, len;
};
struct filter_entry {
    std::vector<uint32_t> word;
    bool open_start, open_end, refuse;
};
static list_file g_file = {"_chat_filter.txt"};
static std::vector<filter_entry> g_filter;

static uint32_t lower(uint32_t cp) {  // Latin, Greek and Cyrillic
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 0xc0 && cp <= 0xde && cp != 0xd7) || (cp >= 0x391 && cp <= 0x3a9) || (cp >= 0x410 && cp <= 0x42f)) return cp + 32;
    if (cp >= 0x400 && cp <= 0x40f) return cp + 80;
    if ((cp >= 0x139 && cp <= 0x148) || (cp >= 0x179 && cp <= 0x17e)) return cp + (cp & 1);
    if (cp == 0x178) return 0xff;
    if ((cp >= 0x100 && cp <= 0x177 && cp != 0x130 && cp != 0x138) || (cp >= 0x460 && cp <= 0x4bf)) return cp | 1;
    return cp;
}
static std::vector<letter> letters(const std::string &text) {
    std::vector<letter> out;
    for (size_t i = 0; i < text.size();) {
        uint8_t c = (uint8_t)text[i];
        size_t len = c < 0xc0 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        if (i + len > text.size()) len = text.size() - i;
        uint32_t cp = len == 1 ? c : c & (0xff >> (len + 1));
        for (size_t k = 1; k < len; k++) cp = cp << 6 | ((uint8_t)text[i + k] & 0x3f);
        out.push_back({lower(cp), i, len});
        i += len;
    }
    return out;
}
static bool in_word(uint32_t cp) {
    if (cp < 0x80) return isalnum((int)cp) != 0;
    return cp >= 0xc0 && !(cp >= 0x2000 && cp <= 0x2bff) && !(cp >= 0x3000 && cp <= 0x303f) && cp < 0x1f000;  // not punctuation, arrows, emoji
}

static void use() {
    g_filter.clear();
    for (auto &[line_no, line] : g_file.lines()) {
        std::string word = line;
        filter_entry entry = {{}, false, false, false};
        if (word.front() == '!') entry.refuse = true, word.erase(0, 1);
        while (!word.empty() && (word.front() == '*' || word.front() == ' ')) entry.open_start |= word.front() == '*', word.erase(0, 1);
        while (!word.empty() && (word.back() == '*' || word.back() == ' ')) entry.open_end |= word.back() == '*', word.pop_back();
        if (word.empty() || word.find('*') != std::string::npos) {
            log_line("chat filter: line %d ignored, it needs a word, and a * only at its start or end", line_no);
            continue;
        }
        for (auto &l : letters(word)) entry.word.push_back(l.cp);
        g_filter.push_back(entry);
    }
}
void chat_filter_load() {
    if (!g_file.load()) return;
    use();
    log_line("chat filter: %zu words from %s", g_filter.size(), g_file.path().c_str());
}
void chat_filter_tick() {
    if (!g_file.changed()) return;
    use();
    log_line("chat filter: the file changed, %zu words", g_filter.size());
}

bool chat_filter(const player_slot &sender, std::string *text) {
    std::vector<letter> all = letters(*text);
    std::vector<bool> hide(all.size());
    bool hit = false;
    for (auto &entry : g_filter)
        for (size_t at = 0, n = entry.word.size(); at + n <= all.size(); at++) {
            size_t same = 0;
            while (same < n && all[at + same].cp == entry.word[same]) same++;
            if (same < n || (!entry.open_start && at && in_word(all[at - 1].cp)) || (!entry.open_end && at + n < all.size() && in_word(all[at + n].cp))) continue;
            if (entry.refuse) {
                log_line("chat filter: not sent, [%u] %s: %s", sender.id, sender.name.c_str(), text->c_str());
                chat_system(sender, "That wasn't sent, it has a word this server doesn't allow.");
                return false;
            }
            for (size_t k = 0; k < n; k++) hide[at + k] = true;
            hit = true;
        }
    if (!hit) return true;
    log_line("chat filter: [%u] %s wrote: %s", sender.id, sender.name.c_str(), text->c_str());
    std::string out;
    for (size_t i = 0; i < all.size(); i++) {
        if (hide[i] && all[i].cp != ' ') out += '*';
        else out.append(*text, all[i].at, all[i].len);
    }
    *text = out;
    return true;
}
