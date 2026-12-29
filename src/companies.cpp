// Company table (docs/11 "Company table"): where every job point (company in a city) is on the map, which map DLC it
// needs and what cargo each company sends / accepts. Static data from tools/re/companies_table.py (server/data/
// companies.txt, copied next to the exe); read once at start. Feeds ot.jobs.companies / nearest / cargo.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <sstream>

#include "server.h"

std::vector<company_point> g_company_points;
std::map<std::string, company_cargo> g_company_cargo;

void companies_load(const std::string &path) {
    FILE *in = fopen(path.c_str(), "r");
    if (!in) {
        log_line("companies: no table at %s (ot.jobs.nearest has nothing to pick from)", path.c_str());
        return;
    }
    char line[8192];
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\r\n")] = 0;
        std::istringstream words(line);
        std::string kind;
        words >> kind;
        if (kind == "at") {
            company_point point;
            words >> point.company >> point.city >> point.x >> point.y >> point.z >> point.dlc;
            if (words.fail()) continue;
            std::getline(words >> std::ws, point.city_name);
            if (point.dlc == "-") point.dlc.clear();
            g_company_points.push_back(point);
        } else if (kind == "sends" || kind == "accepts") {
            std::string company, cargo;
            words >> company;
            auto &cargo_list = kind == "sends" ? g_company_cargo[company].sends : g_company_cargo[company].accepts;
            while (words >> cargo) cargo_list.push_back(cargo);
        }
    }
    fclose(in);
    size_t base = std::count_if(g_company_points.begin(), g_company_points.end(), [](auto &p) { return p.dlc.empty(); });
    log_line("companies: %zu job points (%zu base), %zu companies with cargo, from %s", g_company_points.size(), base,
             g_company_cargo.size(), path.c_str());
}

std::vector<std::pair<double, const company_point *>> companies_nearest(double x, double z, size_t count, bool base_only) {
    std::vector<std::pair<double, const company_point *>> found;
    for (auto &point : g_company_points) {
        if (base_only && !point.dlc.empty()) continue;
        double dx = point.x - x, dz = point.z - z;
        found.push_back({dx * dx + dz * dz, &point});
    }
    count = std::min(count, found.size());
    std::partial_sort(found.begin(), found.begin() + count, found.end(),
                      [](auto &a, auto &b) { return a.first < b.first; });
    found.resize(count);
    for (auto &entry : found) entry.first = sqrt(entry.first);
    return found;
}
