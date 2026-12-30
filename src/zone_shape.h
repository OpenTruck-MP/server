// Where a zone is: a circle, or an area with corners. Any height. Used by the host's zones (host_zones.cpp) and the plugins'
// (plugins/api_zones.cpp).
#pragma once
#include <math.h>
#include <algorithm>
#include <vector>

struct map_spot {
    double x, z;
};
constexpr double ZONE_EXIT_MARGIN = 2;  // metres past the edge before someone is out, so parking on it doesn't flicker

inline double line_distance(const map_spot &a, const map_spot &b, const map_spot &p) {  // from p to the line a-b
    double ex = b.x - a.x, ez = b.z - a.z, len2 = ex * ex + ez * ez;
    double t = len2 > 0 ? std::clamp(((p.x - a.x) * ex + (p.z - a.z) * ez) / len2, 0.0, 1.0) : 0;
    return hypot(p.x - (a.x + ex * t), p.z - (a.z + ez * t));
}

inline bool lines_cross(const map_spot &a, const map_spot &b, const map_spot &c, const map_spot &d) {  // a-b and c-d
    auto side = [](const map_spot &p, const map_spot &q, const map_spot &s) { return (q.x - p.x) * (s.z - p.z) - (q.z - p.z) * (s.x - p.x) > 0; };
    return side(a, b, c) != side(a, b, d) && side(c, d, a) != side(c, d, b);
}

struct zone_shape {
    double x = 0, z = 0, r = 0;     // the circle. With corners: one that goes around all of them
    std::vector<map_spot> corners;  // empty = it's a circle

    // false = that isn't an area (all in one line)
    bool set_corners(std::vector<map_spot> list) {
        if (list.size() < 3) return false;
        double x0 = list[0].x, x1 = x0, z0 = list[0].z, z1 = z0, area = 0;
        for (size_t i = 0; i < list.size(); i++) {
            const map_spot &a = list[i], &b = list[(i + 1) % list.size()];
            area += (a.x - list[0].x) * (b.z - list[0].z) - (b.x - list[0].x) * (a.z - list[0].z);
            x0 = std::min(x0, a.x), x1 = std::max(x1, a.x), z0 = std::min(z0, a.z), z1 = std::max(z1, a.z);
        }
        if (!(fabs(area) / 2 >= 1)) return false;
        x = (x0 + x1) / 2, z = (z0 + z1) / 2, r = 0;
        for (const map_spot &c : list) r = std::max(r, hypot(c.x - x, c.z - z));
        corners = std::move(list);
        return true;
    }
    bool holds(const map_spot &p, double margin = 0) const {
        double middle = hypot(p.x - x, p.z - z);
        if (corners.empty() || middle > r + margin) return middle <= r + margin;
        bool in = false;
        for (size_t i = 0, j = corners.size() - 1; i < corners.size(); j = i++) {
            const map_spot &a = corners[i], &b = corners[j];
            if ((a.z > p.z) != (b.z > p.z) && p.x < (b.x - a.x) * (p.z - a.z) / (b.z - a.z) + a.x) in = !in;
            if (margin > 0 && line_distance(a, b, p) <= margin) return true;
        }
        return in;
    }
    // Did a drive from a to b go through it? Both ends are outside
    bool crossed(const map_spot &a, const map_spot &b) const {
        if (line_distance(a, b, {x, z}) > r) return false;
        if (corners.empty()) return true;
        for (size_t i = 0, j = corners.size() - 1; i < corners.size(); j = i++)
            if (lines_cross(a, b, corners[i], corners[j])) return true;
        return false;
    }
    bool tangled() const {  // its own lines cross: the corners aren't in order
        size_t n = corners.size();
        for (size_t i = 0; i < n; i++)
            for (size_t j = i + 2; j < n; j++)
                if ((j + 1) % n != i && lines_cross(corners[i], corners[i + 1], corners[j], corners[(j + 1) % n])) return true;
        return false;
    }
};
