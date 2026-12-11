#include "teleports.hpp"

#include <Windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace teleports {
namespace {
struct Spot {
    std::string name;
    float p[3], h;
    bool user;
};
struct G {
    std::mutex mu;  // the menu builds rows on the tick; add / remove also run there, but keep it safe
    std::vector<Spot> spots;
    std::wstring user_path;
    int next_user = 1;
} g;

void load(const std::wstring& path, bool user) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return;
    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\r' || line[0] == '\n') continue;
        char* bar = std::strchr(line, '|');
        if (!bar) continue;
        *bar = 0;
        Spot s{line, {}, 0, user};
        char* p = bar + 1;
        float v[4];
        int n = 0;
        for (; n < 4; ++n) {
            char* end = nullptr;
            v[n] = std::strtof(p, &end);
            if (end == p) break;
            p = *end == '|' ? end + 1 : end;
        }
        if (n < 3) continue;
        s.p[0] = v[0], s.p[1] = v[1], s.p[2] = v[2], s.h = n > 3 ? v[3] : 0.0f;
        g.spots.push_back(s);
        if (user) ++g.next_user;
    }
    std::fclose(f);
}

void save() {  // the user's spots only; write to .tmp then replace (no half-written file)
    const std::wstring tmp = g.user_path + L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) return;
    std::fputs("# vise-skate saved teleports (pad card > Teleport: X saves, B deletes). name|x|y|z|heading_deg\n", f);
    for (const Spot& s : g.spots)
        if (s.user) std::fprintf(f, "%s|%.2f|%.2f|%.2f|%.1f\n", s.name.c_str(), s.p[0], s.p[1], s.p[2], s.h);
    std::fclose(f);
    MoveFileExW(tmp.c_str(), g.user_path.c_str(), MOVEFILE_REPLACE_EXISTING);
}
}  // namespace

void init(const std::wstring& skate_dir) {
    std::lock_guard<std::mutex> lk(g.mu);
    g.spots.clear();
    g.next_user = 1;
    g.user_path = skate_dir + L"\\teleports_user.txt";
    load(skate_dir + L"\\teleports.txt", false);
    load(g.user_path, true);
}
int count() {
    std::lock_guard<std::mutex> lk(g.mu);
    return static_cast<int>(g.spots.size());
}
const char* name(int i) {  // shortcut: pointer into the vector, valid until the next add / remove (the menu rebuilds)
    std::lock_guard<std::mutex> lk(g.mu);
    return i >= 0 && i < static_cast<int>(g.spots.size()) ? g.spots[i].name.c_str() : "";
}
bool user(int i) {
    std::lock_guard<std::mutex> lk(g.mu);
    return i >= 0 && i < static_cast<int>(g.spots.size()) && g.spots[i].user;
}
bool get(int i, float pos[3], float& heading_deg) {
    std::lock_guard<std::mutex> lk(g.mu);
    if (i < 0 || i >= static_cast<int>(g.spots.size())) return false;
    for (int k = 0; k < 3; ++k) pos[k] = g.spots[i].p[k];
    heading_deg = g.spots[i].h;
    return true;
}
int add(float x, float y, float z, float heading_deg) {
    std::lock_guard<std::mutex> lk(g.mu);
    char nm[32];
    std::snprintf(nm, sizeof(nm), "Saved %d", g.next_user++);
    g.spots.push_back({nm, {x, y, z}, heading_deg, true});
    save();
    return static_cast<int>(g.spots.size()) - 1;
}
bool remove(int i) {
    std::lock_guard<std::mutex> lk(g.mu);
    if (i < 0 || i >= static_cast<int>(g.spots.size()) || !g.spots[i].user) return false;
    g.spots.erase(g.spots.begin() + i);
    save();
    return true;
}
}  // namespace teleports
