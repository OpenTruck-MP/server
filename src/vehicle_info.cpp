// What a player drives and hauls, read from the parts list their client sends (ACCESSORIES, docs/04): the truck model, the
// trailer type and the cargo. For the admin page and plugins (p.truck, p.trailer, p.cargo). Single thread.
#include <ctype.h>
#include <string.h>

#include "server.h"

// "/def/vehicle/truck/peterbilt.389/data.sii" after "/def/vehicle/truck/" -> "peterbilt.389", "" when it's something else
static std::string folder_after(const std::string &path, const char *start) {
    size_t from = strlen(start), end = path.find('/', from);
    return path.compare(0, from, start) || end == std::string::npos ? "" : path.substr(from, end - from);
}
static bool ends_with(const std::string &text, const char *end) {
    size_t len = strlen(end);
    return text.size() >= len && !text.compare(text.size() - len, len, end);
}

// Called with every checked part, does nothing until the set is complete.
void vehicle_info_update(player_slot &player, int kind) {
    std::string folder, cargo;
    bool sure = false;
    for (auto &packet : player.accessories[kind].parts) {
        if (packet.empty()) return;
        const uint8_t *at = packet.data() + otp::HEADER_SIZE, *end = packet.data() + packet.size();
        for (at += sizeof(otp::acc_head); at < end; at += 1 + at[0]) {
            std::string entry((const char *)at + 1, at[0]), path = entry.substr(0, entry.find(';'));
            size_t load = entry.find(";k=cargo.");
            if (load != std::string::npos) cargo = entry.substr(load + 9, entry.find(';', load + 1) - load - 9);
            std::string found = kind ? folder_after(path, "/def/vehicle/trailer_owned/") : folder_after(path, "/def/vehicle/truck/");
            if (kind && found.empty()) found = folder_after(path, "/def/vehicle/trailer/");
            // a mod can put another truck's parts on this one, data.sii is always its own
            if (found.empty() || sure || (!folder.empty() && !ends_with(path, "/data.sii"))) continue;
            folder = found;
            sure = ends_with(path, "/data.sii");
        }
    }
    if (!kind) {
        player.truck_model = folder;
        return;
    }
    // the game's own: owned ones are scs.box, the ones that come with a job scs_box
    if (!folder.compare(0, 4, "scs.") || !folder.compare(0, 4, "scs_")) folder.erase(0, 4);
    player.trailer_type = folder;
    player.cargo = cargo;
}

// "westernstar.57x" -> "Western Star 57X". Made from the id, so trucks from mods get a name too.
std::string truck_name(const std::string &model) {
    static const std::map<std::string, std::string> KNOWN = {
        {"intnational", "International"}, {"westernstar", "Western Star"}, {"mercedes", "Mercedes-Benz"},
        {"lonestar", "LoneStar"},         {"9900i", "9900i"},
    };
    std::string name;
    for (size_t at = 0; at < model.size();) {
        size_t end = model.find_first_of("._", at);
        if (end == std::string::npos) end = model.size();
        std::string word = model.substr(at, end - at);
        at = end + 1;
        if (word.empty()) continue;
        if (!name.empty()) name += ' ';
        if (auto known = KNOWN.find(word); known != KNOWN.end()) {
            name += known->second;
            continue;
        }
        size_t letters = 0;
        while (letters < word.size() && isalpha((unsigned char)word[letters])) letters++;
        size_t digits = word.size() - letters;
        if (letters > 3) {  // a word, maybe with a year: cascadia2019
            word[0] = (char)toupper((unsigned char)word[0]);
            if (digits) word.insert(letters, " ");
        } else {  // t680, 57x, man, vnl2018
            for (char &c : word) c = (char)toupper((unsigned char)c);
            if (letters && digits == 4) word.insert(letters, " ");
        }
        name += word;
    }
    return name;
}
