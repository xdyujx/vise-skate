// vise-skate 2026-12-09 garments: see garments.hpp. NOT run in game.

#include "garments.hpp"

#include "pose.hpp"
#include "skeleton.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace garments {
namespace {

struct Watch {
    std::string name;
    int index = -1, slot = -1, anc = -1;
    uint16_t id16 = 0;
};

struct LinkBones {  // a linked skeleton's bones (read once per skeleton)
    uintptr_t S = 0;
    uint32_t total = 0;
    std::vector<skel::Bone> bones;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    // ini
    bool link = true, pal_hook = true, diag = true;
    uint32_t scan_ms = 5000, scan_bytes = 0x800;
    std::vector<std::string> watch_names;
    std::atomic<int> apply{1}, post{0}, reapply{0};
    bool frag_hook = true, frag_tried = false;  // 2026-12-09 frag sync (bone watch run 2)
    std::atomic<int> frag_reapply{1};
    bool cap_hook = true, cap_tried = false;  // 2026-12-09 frame-dictionary capture hook (garments note result 8)
    std::atomic<int> cap_inject{0};  // 12:14 crash: off by default (measure only) until the director match is proven
    uint64_t next_cap_log = 0, r_cap_player = 0, r_cap_injected = 0;
    // 2026-12-09 simulated layers: the cloth job 0x048B0590 (garments note section 8; NOT run in game)
    bool sim_hook = true, sim_tried = false;
    std::atomic<int> sim_feed{1}, sim_freeze{0}, sim_weight0{0};
    uint64_t next_sim_log = 0, r_sim_player = 0, r_sim_injected = 0, r_sim_same = 0;
    uint64_t r_frag_player = 0, r_frag_restored = 0, r_frag_changed = 0;
    float r_frag_max = 0;
    // runtime
    bool pal_tried = false, riding = false;
    uintptr_t skel = 0;
    std::vector<Watch> watch;
    std::vector<LinkBones> lb;
    uint64_t next_log = 0, next_scan = 0, ride_ms = 0, next_frag_log = 0;
    // pointer scan (spread over ticks)
    struct Item {
        uintptr_t at = 0;
        uint32_t len = 0, depth = 0;
    };
    std::vector<Item> queue;
    uint32_t scan_found = 0, scan_checked = 0, scan_roots = 0;
    uint64_t scan_t0 = 0;
    std::vector<uintptr_t> seen;
    // ride totals
    uint64_t r_secs = 0;
    float r_worst_s = 0, r_worst_l = 0;
    uint64_t r_pal_checked = 0, r_pal_held = 0;
    // 2026-12-09 garments2: the player's render copy (set B) and the A/B probe
    std::atomic<int> clone{1};
    std::atomic<uint32_t> parts{9};  // the player's kit parts (probe cycle)
    uint64_t next_clone_log = 0, r_clone_matched = 0, r_clone_applied = 0;
    float r_clone_before = 0;
};

State& St() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = St();
    if (!s.host) return;
    char buf[2000];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] garm: ") + buf);
}

std::vector<std::string> split(const std::wstring& w) {
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i <= w.size(); ++i) {
        const wchar_t c = i < w.size() ? w[i] : L',';
        if (c == L',' || c == L';') {
            while (!cur.empty() && cur.back() == ' ') cur.pop_back();
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else if (c < 128 && (c != L' ' || !cur.empty())) {
            cur.push_back(static_cast<char>(c));
        }
    }
    return out;
}

// SEH-guarded 8-byte read for the scan prefilter (no VirtualQuery: the scan checks hundreds of qwords)
bool peek8(uintptr_t at, uintptr_t& v) noexcept {
    if (at < 0x10000 || at > 0x7FFFFFFFFFF0ull || (at & 7)) return false;
    __try {
        std::memcpy(&v, reinterpret_cast<const void*>(at), 8);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool plausible_heap(uintptr_t v) { return v >= 0x10000 && v < 0x7FFFFFFFFFF0ull && (v & 0xF) == 0; }

void resolve_watch(const skel::Pose& p) {
    State& s = St();
    s.watch.clear();
    s.lb.clear();
    s.skel = p.skel;
    std::vector<skel::Bone> bones;
    std::string why;
    if (!skel::read_bones(p, bones, why)) {
        logf(VISE_LOG_WARN, "player's bones unreadable: %s", why.c_str());
        return;
    }
    std::vector<int16_t> slots;
    std::string have, missing;
    for (const std::string& n : s.watch_names) {
        Watch w;
        w.name = n;
        float q[4], t[3];
        bool tgt = false;
        pose::garm_bone(n.c_str(), w.index, w.slot, w.anc, q, t, tgt);
        if (w.index >= 0 && static_cast<size_t>(w.index) < bones.size()) w.id16 = bones[size_t(w.index)].id16;
        if (w.index < 0 || w.slot < 0) {
            missing += (missing.empty() ? "" : ", ") + n;
            continue;
        }
        have += (have.empty() ? "" : ", ") + n + "<" + pose::bone_name(w.anc);
        if (slots.size() < 8) slots.push_back(static_cast<int16_t>(w.slot));
        s.watch.push_back(w);
    }
    skel::link_watch(slots.data(), static_cast<uint32_t>(slots.size()));
    // hair: list any bone whose name says so (Jason's 830-bone skeleton had none in the 2026-12-08 dump)
    std::string hair;
    for (const skel::Bone& b : bones) {
        std::string lo = b.name;
        for (char& c : lo) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lo.find("hair") != std::string::npos || lo.find("pony") != std::string::npos ||
            lo.find("braid") != std::string::npos)
            if (hair.size() < 200) hair += (hair.empty() ? "" : ", ") + std::string(b.name);
    }
    logf(VISE_LOG_INFO,
         "skeleton %p: %u bones in %u parts; watched (bone<nearest Skate-posed ancestor): %s%s%s; hair-named bones: %s",
         reinterpret_cast<void*>(p.skel), p.total, p.parts, have.c_str(), missing.empty() ? "" : "; not found: ",
         missing.c_str(), hair.empty() ? "none (hair is not bone-driven here: a GPU / sim drawable)" : hair.c_str());
}

// ---- pointer scan: skeleton objects of the player's entity reachable from the ped -----------------------------------

void scan_start(const skel::Pose& p) {
    State& s = St();
    s.queue.clear();
    s.seen.clear();
    s.scan_found = s.scan_checked = 0;
    s.scan_t0 = GetTickCount64();
    s.queue.push_back({p.ped, s.scan_bytes, 0});
    const uintptr_t fi = skel::frag_inst(p.ped);
    if (fi) {
        s.queue.push_back({fi, s.scan_bytes, 0});
        uintptr_t cache = 0;
        if (peek8(fi + 0x170, cache) && plausible_heap(cache)) {
            s.queue.push_back({cache, s.scan_bytes, 0});
            // [ghidra] 0x00079D80: cache+0x110 = the second ("damaged") skeleton when cache+0x51A & 2; the default getter
            // 0x04E258A0 falls back to cache+0x468 / +0x4A0 -> +0x100
            for (uintptr_t off : {uintptr_t(0x110), uintptr_t(0x100), uintptr_t(0x468), uintptr_t(0x4A0)}) {
                uintptr_t v = 0;
                if (peek8(cache + off, v) && plausible_heap(v)) s.queue.push_back({v, 0x400, 1});
            }
        }
    }
    s.scan_roots = static_cast<uint32_t>(s.queue.size());
}

void scan_step(const skel::Pose& p, uint32_t budget) {
    State& s = St();
    while (budget && !s.queue.empty()) {
        State::Item it = s.queue.back();
        s.queue.pop_back();
        for (uint32_t off = 0; off + 8 <= it.len && budget; off += 8, --budget) {
            uintptr_t v = 0;
            if (!peek8(it.at + off, v) || !plausible_heap(v) || v == p.skel) continue;
            ++s.scan_checked;
            uintptr_t e = 0;
            if (peek8(v + 8, e) && e == p.ent) {
                if (std::find(s.seen.begin(), s.seen.end(), v) == s.seen.end() &&
                    skel::skeleton_of_entity(v, p.ent, nullptr, nullptr)) {
                    s.seen.push_back(v);
                    ++s.scan_found;
                    skel::link_note_scan(v);
                }
            } else if (it.depth == 0 && s.queue.size() < 96) {
                s.queue.push_back({v, 0x200, 1});  // depth 2 (bounded)
            }
        }
    }
}

// ---- diag ------------------------------------------------------------------------------------------------------------

float dist_cm(const float a[3], const float b[3]) {
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz) * 100.0f;
}

LinkBones* link_bones(uintptr_t S) {
    State& s = St();
    for (LinkBones& l : s.lb)
        if (l.S == S) return &l;
    skel::Pose q;
    std::string why;
    LinkBones l;
    l.S = S;
    if (skel::pose_of(S, q, why)) {
        l.total = q.total;
        skel::read_bones(q, l.bones, why);
    }
    s.lb.push_back(std::move(l));
    return &s.lb.back();
}

void diag_second(const skel::Pose& p) {
    State& s = St();
    skel::Entity ent{};
    if (!skel::read_entity(p, ent)) return;
    static skel::PlanInfo plans[16];
    const uint32_t np = skel::plan_list(plans, 16);
    std::string line;
    float worst_s = 0, worst_l = 0;
    for (const Watch& w : s.watch) {
        skel::Rec exp{}, now{};
        float ew[3] = {}, nw[3] = {};
        char b[400];
        const bool have_exp = skel::snap_object(w.slot, exp);
        if (have_exp) skel::to_world(ent, exp.t, ew);
        const bool have_now = skel::read_rec(p.object_at(w.slot), now);
        if (have_now) skel::to_world(ent, now.t, nw);
        int n = std::snprintf(b, sizeof(b), "%s%s: ", line.empty() ? "" : " | ", w.name.c_str());
        if (!have_exp) {
            n += std::snprintf(b + n, sizeof(b) - size_t(n), "not written by our pass");
        } else {
            const float dS = have_now ? dist_cm(ew, nw) : NAN;
            worst_s = std::max(worst_s, std::isfinite(dS) ? dS : 0.0f);
            n += std::snprintf(b + n, sizeof(b) - size_t(n), "exp (%.2f %.2f %.2f) S %.1f cm", ew[0], ew[1], ew[2], dS);
            for (uint32_t k = 0; k < np && n < 360; ++k) {
                if (!plans[k].linked) continue;
                LinkBones* lb = link_bones(plans[k].skel);
                float lw[3] = {};
                float d = NAN;
                skel::Pose q;
                std::string why;
                if (lb && w.id16 && skel::pose_of(plans[k].skel, q, why)) {
                    for (const skel::Bone& bb : lb->bones)
                        if (bb.id16 == w.id16 && bb.slot >= 0 && static_cast<uint32_t>(bb.slot) < q.slots) {
                            skel::Rec r{};
                            skel::Entity e2{};
                            if (skel::read_rec(q.object_at(bb.slot), r) && skel::read_entity(q, e2)) {
                                skel::to_world(e2, r.t, lw);
                                d = dist_cm(ew, lw);
                            }
                            break;
                        }
                }
                if (std::isfinite(d)) worst_l = std::max(worst_l, d);
                n += std::snprintf(b + n, sizeof(b) - size_t(n), ", L%p %.1f cm", reinterpret_cast<void*>(plans[k].skel), d);
            }
        }
        line += b;
    }
    s.r_worst_s = std::max(s.r_worst_s, worst_s);
    s.r_worst_l = std::max(s.r_worst_l, worst_l);
    logf(VISE_LOG_INFO, "bones (world; exp = our post-writer pass, S = the skeleton at tick time, L = linked): %s",
         line.empty() ? "none watched" : line.c_str());
    // candidates / plans / palette
    static skel::LinkCandInfo cands[16];
    const uint32_t nc = skel::link_candidates(cands, 16);
    std::string cl;
    for (uint32_t k = 0; k < nc && cl.size() < 600; ++k) {
        char b[200];
        std::snprintf(b, sizeof(b), "%s%p src %s%s%s%s writer %llu pal %llu shared %llu ret 0x%llX", cl.empty() ? "" : "; ",
                      reinterpret_cast<void*>(cands[k].skel), cands[k].src & 1 ? "W" : "", cands[k].src & 2 ? "P" : "",
                      cands[k].src & 4 ? "S" : "", cands[k].src & 8 ? "shared-part" : "",
                      static_cast<unsigned long long>(cands[k].writer), static_cast<unsigned long long>(cands[k].palette),
                      static_cast<unsigned long long>(cands[k].shared), static_cast<unsigned long long>(cands[k].ret));
        cl += b;
    }
    std::string pl;
    for (uint32_t k = 0; k < np && pl.size() < 600; ++k) {
        if (!plans[k].linked) continue;
        char b[220];
        std::snprintf(b, sizeof(b), "%s%p %u bones: copy obj %u local %u follow %u, applied %llu (writer %llu pal %llu post %llu)",
                      pl.empty() ? "" : "; ", reinterpret_cast<void*>(plans[k].skel), plans[k].total,
                      plans[k].mapped_object, plans[k].mapped_local, plans[k].follow,
                      static_cast<unsigned long long>(plans[k].applied), static_cast<unsigned long long>(plans[k].by_writer),
                      static_cast<unsigned long long>(plans[k].by_palette), static_cast<unsigned long long>(plans[k].by_post));
        pl += b;
    }
    skel::PalStats ps;
    skel::pal_stats(ps);
    s.r_pal_checked += ps.checked;
    s.r_pal_held += ps.held;
    const skel::LinkConfig lc = skel::link_config_now();
    logf(VISE_LOG_INFO,
         "linked candidates %u: %s | linked plans: %s | scan: %u roots, %u qwords, %u found | palette hook %s: player "
         "builds %llu, S held our pass (< 1 mm) at %llu of %llu checked, worst %.2f cm, linked %llu (written %llu), "
         "shared-part %llu, re-applied total %llu%s%s | apply %d post %d reapply %d ovr_rel %s",
         nc, cl.empty() ? "none" : cl.c_str(), pl.empty() ? "none" : pl.c_str(), s.scan_roots, s.scan_checked,
         s.scan_found, ps.installed ? "on" : "off", static_cast<unsigned long long>(ps.player),
         static_cast<unsigned long long>(ps.held), static_cast<unsigned long long>(ps.checked), ps.max_cm,
         static_cast<unsigned long long>(ps.linked), static_cast<unsigned long long>(ps.applied),
         static_cast<unsigned long long>(ps.shared), static_cast<unsigned long long>(skel::pal_reapplied()),
         ps.fault && *ps.fault ? ", fault: " : "", ps.fault ? ps.fault : "", lc.apply ? 1 : 0, lc.post ? 1 : 0,
         skel::pal_reapply_on() ? 1 : 0, pose::ovr_bind_on() ? "bind" : "game");
}

// 2026-12-09 garments2: render copy (set B, 0x035B6940) and the render-player gate, once a second while skating
const char* part_name(int part) {
    static char b[16];
    if (part < 0) return "off";
    if (part == 99) return "all";
    std::snprintf(b, sizeof(b), "%d", part);
    return b;
}

void clone_second(const skel::Pose& p) {
    State& s = St();
    skel::CloneStats c;
    skel::clone_stats(c);
    s.r_clone_matched += c.matched;
    s.r_clone_applied += c.applied;
    s.r_clone_before = std::max(s.r_clone_before, c.before_cm);
    skel::RenderGate g;
    const bool gr = skel::render_gate(p.ped, g);
    skel::ProbeStats pr;
    skel::probe_stats(pr);
    char chain[128] = "";
    size_t o = 0;
    for (uint32_t i = 0; i < c.nchain && o < sizeof(chain); ++i)
        o += static_cast<size_t>(std::snprintf(chain + o, sizeof(chain) - o, "%s0x%llX", i ? " < " : "",
                                               static_cast<unsigned long long>(c.chain[i])));
    char gate[200];
    if (!gr) std::snprintf(gate, sizeof(gate), "gate unavailable");
    else if (!g.code_ok) std::snprintf(gate, sizeof(gate), "gate code 0x0527F5C0 differs from the analysed build: not read");
    else if (!g.read_ok) std::snprintf(gate, sizeof(gate), "gate read failed");
    else
        std::snprintf(gate, sizeof(gate), "render player %p (%s), flag %u, ped+0x31 0x%02X (bit 0x10 %s) -> set B %s",
                      reinterpret_cast<void*>(g.render_player), g.render_player == p.ped ? "= player" : "not the player",
                      g.flag, g.ped31, (g.ped31 & 0x10) ? "set" : "clear",
                      g.render_player == p.ped && g.flag && (g.ped31 & 0x10) ? "USED for the player's draws"
                                                                             : "not used for the player");
    logf(VISE_LOG_INFO,
         "render copy: fix %s%s; player copies %llu (stack %llu, heap %llu), our pose copied in %llu, stale %llu, layout "
         "mismatch %llu; copy vs our pass before the copy: max %.1f cm (slot %d), after (readback) %.2f cm; callers %s | "
         "%s | probe: part %s, target %s, %+.0f cm, applied S %llu / copy %llu (%u slots)%s%s",
         c.on ? "on" : "off", c.off ? " (switched off after a fault)" : "", static_cast<unsigned long long>(c.matched),
         static_cast<unsigned long long>(c.stack), static_cast<unsigned long long>(c.heap),
         static_cast<unsigned long long>(c.applied), static_cast<unsigned long long>(c.stale),
         static_cast<unsigned long long>(c.layout), c.before_cm, c.before_slot, c.after_cm, c.nchain ? chain : "-", gate,
         part_name(skel::probe_part()), skel::probe_target() ? "render copy" : "S", skel::probe_cm(),
         static_cast<unsigned long long>(pr.s), static_cast<unsigned long long>(pr.copy), pr.slots,
         c.fault ? "; fault: " : "", c.fault ? c.fault : "");
}

void apply_config() {
    State& s = St();
    skel::LinkConfig c;
    c.on = s.link;
    c.apply = s.apply.load() != 0;
    c.post = s.post.load() != 0;
    const skel::LinkConfig now = skel::link_config_now();
    if (now.on != c.on || now.apply != c.apply || now.post != c.post) {
        skel::link_config(c);
        logf(VISE_LOG_INFO, "linked skeletons: detect %d, write %d, also from the player's pass %d", c.on ? 1 : 0,
             c.apply ? 1 : 0, c.post ? 1 : 0);
    }
    skel::frag_config(s.frag_hook, s.frag_reapply.load() != 0);
    if (skel::clone_on() != (s.clone.load() != 0)) {
        skel::clone_config(s.clone.load() != 0);
        logf(VISE_LOG_INFO, "render copy fix (garm_clone) %s", s.clone.load() ? "ON" : "off");
    }
    skel::cap_config(s.cap_hook && s.riding, s.cap_inject.load() != 0);
    skel::sim_config(s.sim_hook && s.riding, s.sim_feed.load() != 0, s.sim_freeze.load() != 0, s.sim_weight0.load() != 0);
    const bool re = s.reapply.load() != 0 && s.pal_hook;
    if (skel::pal_reapply_on() != re) {
        skel::pal_set_reapply(re);
        logf(VISE_LOG_INFO, "palette re-apply %s", re ? "ON" : "off");
    }
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini_path) {
    State& s = St();
    s.host = host;
    auto I = [&](const wchar_t* k, int d) { return static_cast<int>(GetPrivateProfileIntW(L"skate", k, d, ini_path.c_str())); };
    s.link = I(L"garm_link", 0) != 0;
    s.apply.store(I(L"garm_link_apply", 0) != 0 ? 1 : 0);
    s.post.store(I(L"garm_link_post", 0) != 0 ? 1 : 0);
    s.pal_hook = I(L"garm_pal_hook", 0) != 0;
    s.reapply.store(I(L"garm_pal_reapply", 0) != 0 ? 1 : 0);
    s.diag = I(L"garm_diag", 0) != 0;
    s.frag_hook = I(L"garm_frag_hook", 0) != 0;
    s.frag_reapply.store(I(L"garm_frag_reapply", 0) != 0 ? 1 : 0);
    s.cap_hook = I(L"garm_cap_hook", 0) != 0;
    s.cap_inject.store(I(L"garm_cap_inject", 0) != 0 ? 1 : 0);
    logf(VISE_LOG_INFO, "garm_cap_hook %d, garm_cap_inject %d (2026-12-09 frame-dictionary capture 0x0435EC20; NOT run in "
         "game)", s.cap_hook ? 1 : 0, s.cap_inject.load());
    s.sim_hook = I(L"garm_sim_hook", 1) != 0;
    s.sim_feed.store(I(L"garm_sim_feed", 1) != 0 ? 1 : 0);
    s.sim_freeze.store(I(L"garm_sim_freeze", 0) != 0 ? 1 : 0);
    s.sim_weight0.store(I(L"garm_sim_weight0", 0) != 0 ? 1 : 0);
    skel::sim_set_dump_every(I(L"garm_sim_dump", 0) != 0);  // 2026-12-09 lean: 3 dumps per map, then only with 1
    logf(VISE_LOG_INFO, "garm_sim_hook %d, garm_sim_feed %d, garm_sim_freeze %d, garm_sim_weight0 %d (2026-12-09 cloth job "
         "0x048B0590, garments note section 8; NOT run in game)", s.sim_hook ? 1 : 0, s.sim_feed.load(), s.sim_freeze.load(),
         s.sim_weight0.load());
    s.scan_ms = static_cast<uint32_t>(std::clamp(I(L"garm_scan_ms", 5000), 0, 60000));
    // 2026-12-09 garments2 (notes/2026-12-09-garments.md section 7)
    s.clone.store(I(L"garm_clone", 0) != 0 ? 1 : 0);
    {
        wchar_t cm[32] = {};
        GetPrivateProfileStringW(L"skate", L"garm_probe_cm", L"30", cm, 32, ini_path.c_str());
        const float v = static_cast<float>(_wtof(cm));
        skel::probe_config(std::clamp(I(L"garm_probe_part", -1), -1, 99), I(L"garm_probe_target", 0) != 0 ? 1 : 0,
                           std::isfinite(v) ? std::clamp(v, -200.0f, 200.0f) : 30.0f);
    }
    logf(VISE_LOG_INFO, "garments2: garm_clone %d, garm_probe_part %d, garm_probe_target %d (%s), garm_probe_cm %.0f "
         "(2026-12-09; NOT run in game)", s.clone.load(), skel::probe_part(), skel::probe_target(),
         skel::probe_target() ? "render copy" : "S", skel::probe_cm());
    wchar_t b[1024];
    GetPrivateProfileStringW(L"skate", L"garm_bones",
                             L"PH_Hat,PH_HAT_LOC,HatBandRoot,GM_U01_C_Spine3_CF,GM_U01_L_Delt_O,GM_U01_R_Delt_O,SKEL_Head",
                             b, 1024, ini_path.c_str());
    s.watch_names = split(b);
    logf(VISE_LOG_INFO,
         "init: garm_link %d, garm_link_apply %d, garm_link_post %d, garm_pal_hook %d, garm_pal_reapply %d, garm_diag %d, "
         "garm_scan_ms %u, garm_frag_hook %d, garm_frag_reapply %d (2026-12-09, PORT.md section 46; NOT run in game)",
         s.link ? 1 : 0, s.apply.load(), s.post.load(), s.pal_hook ? 1 : 0, s.reapply.load(), s.diag ? 1 : 0, s.scan_ms,
         s.frag_hook ? 1 : 0, s.frag_reapply.load());
}

void tick(bool skating) {
    State& s = St();
    if (!s.host) return;
    apply_config();
    if (!skating) {
        if (s.riding) on_stop();
        return;
    }
    skel::Pose p;
    if (!pose::player_pose(p)) return;
    if (s.frag_hook && !s.frag_tried) {  // 2026-12-09 frag sync: installed at the first ride
        s.frag_tried = true;
        std::string msg;
        const bool ok = skel::frag_hook_install(msg);
        logf(ok ? VISE_LOG_INFO : VISE_LOG_WARN, "frag sync hook: %s", msg.c_str());
    }
    skel::frag_set_player(s.frag_hook ? skel::frag_inst(p.ped) : 0);
    if (s.cap_hook && !s.cap_tried) {  // 2026-12-09 capture hook: installed at the first ride
        s.cap_tried = true;
        std::string msg;
        const bool ok = skel::cap_hook_install(msg);
        logf(ok ? VISE_LOG_INFO : VISE_LOG_WARN, "capture hook: %s", msg.c_str());
    }
    if (s.sim_hook && !s.sim_tried) {  // 2026-12-09 cloth job hook: installed at the first ride
        s.sim_tried = true;
        std::string msg;
        const bool ok = skel::sim_hook_install(msg);
        logf(ok ? VISE_LOG_INFO : VISE_LOG_WARN, "cloth job hook: %s", msg.c_str());
    }
    if (s.pal_hook && !s.pal_tried) {  // installed at the first ride (the image is resolved by then)
        s.pal_tried = true;
        std::string msg;
        const bool ok = skel::pal_hook_install(msg);
        logf(ok ? VISE_LOG_INFO : VISE_LOG_WARN, "palette hook: %s", msg.c_str());
    }
    const uint64_t now = GetTickCount64();
    if (!s.riding) {
        s.riding = true;
        s.ride_ms = now;
        s.next_log = now + 1000;
        s.next_scan = now;
        s.r_secs = 0;
        s.r_worst_s = s.r_worst_l = 0;
        s.r_pal_checked = s.r_pal_held = 0;
        s.r_frag_player = s.r_frag_restored = s.r_frag_changed = 0;
        s.r_frag_max = 0;
        s.next_frag_log = now + 1000;
        s.next_cap_log = now + 1000;
        s.r_cap_player = s.r_cap_injected = 0;
        s.next_sim_log = now + 1000;
        s.r_sim_player = s.r_sim_injected = s.r_sim_same = 0;
        skel::SimStats sr;
        skel::sim_stats(sr);
        s.next_clone_log = now + 1000;
        s.r_clone_matched = s.r_clone_applied = 0;
        s.r_clone_before = 0;
        skel::CloneStats cl;
        skel::clone_stats(cl);
        skel::ProbeStats pr;
        skel::probe_stats(pr);
        skel::CapStats cr;
        skel::cap_stats(cr);
        skel::FragStats fr;
        skel::frag_stats(fr);
        skel::PalStats reset;
        skel::pal_stats(reset);  // zero the per-second counters
    }
    // 2026-12-09 lean (garments result 16): the experiments' per-tick work only when one of them is on
    if (s.diag && p.skel != s.skel) resolve_watch(p);
    if (s.link || s.pal_hook || s.clone.load() != 0) skel::link_set_player(p);
    if (skel::probe_part() >= 0) skel::probe_map(p);  // garments2: slot -> part (rebuilt only for a new S)
    if (p.parts) s.parts.store(p.parts);
    if (s.link) {
        if (s.scan_ms && now >= s.next_scan) {
            s.next_scan = now + s.scan_ms;
            scan_start(p);
        }
        scan_step(p, 384);
        static std::vector<std::string> lines;
        lines.clear();
        skel::link_tick(p, lines);
        for (const std::string& l : lines) logf(VISE_LOG_INFO, "%s", l.c_str());
    }
    if (s.diag && now >= s.next_log) {
        s.next_log = now + 1000;
        ++s.r_secs;
        diag_second(p);
    }
    if (s.cap_hook && now >= s.next_cap_log) {
        s.next_cap_log = now + 1000;
        skel::CapStats cs;
        skel::cap_stats(cs);
        s.r_cap_player += cs.player, s.r_cap_injected += cs.injected;
        logf(VISE_LOG_INFO,
             "capture: hook %s%s, inject %s; captures %llu (all peds), player's director %p learned %llu / unmatched "
             "%llu (changes %llu); player captures %llu, injected %llu, stale %llu, busy %llu%s%s",
             cs.installed ? "on" : "off", cs.off ? " (switched off after a fault)" : "", s.cap_inject.load() ? "ON" : "off",
             static_cast<unsigned long long>(cs.calls), reinterpret_cast<void*>(cs.player_dir),
             static_cast<unsigned long long>(cs.learned), static_cast<unsigned long long>(cs.unmatched),
             static_cast<unsigned long long>(cs.dir_changes), static_cast<unsigned long long>(cs.player),
             static_cast<unsigned long long>(cs.injected), static_cast<unsigned long long>(cs.stale),
             static_cast<unsigned long long>(cs.busy), cs.fault ? "; fault: " : "", cs.fault ? cs.fault : "");
    }
    if (s.sim_hook && now >= s.next_sim_log) {  // 2026-12-09 simulated layers: one line every 5 s (lean)
        s.next_sim_log = now + 5000;
        skel::SimStats ss;
        skel::sim_stats(ss);
        s.r_sim_player += ss.player, s.r_sim_injected += ss.injected, s.r_sim_same += ss.same_src;
        logf(VISE_LOG_INFO,
             "cloth job: hook %s%s, feed %s, freeze %s, weight0 %s; jobs %llu (all peds), player's %llu (director %p), "
             "frame = writer src %llu; layout A %p: injected %llu (into the writer src %llu), table refused %llu (table %llu "
             "B, frame %llu B); layout B %p (%llu B, %llu tracks, bones mapped rot %llu / tr %llu, maps built %llu): "
             "map %s, injected %llu (%llu channels), refused %llu (channels: no room %llu, rotation value %llu, translation "
             "value %llu; job reason: none of our posed bones in B %llu; B bones %d..%d, our posed bones in B %.1f per job, "
             "B tracks not posed by us %llu, all-ones markers left %llu, unset entries %llu); skipped: layout unknown %llu, lag %llu; clipped %llu; stale %llu, busy %llu, frozen %llu; after the player's writer by "
             "%.0f..%.0f us; items %llu, weights zeroed %llu / read back 0 %llu, restored %llu; faults %llu (jobs skipped "
             "%llu), bad fields %llu%s%s%s%s%s",
             ss.installed ? "on" : "off", ss.off ? " (switched off after a fault)" : "", s.sim_feed.load() ? "ON" : "off",
             s.sim_freeze.load() ? "ON" : "off", s.sim_weight0.load() ? "ON" : "off",
             static_cast<unsigned long long>(ss.calls), static_cast<unsigned long long>(ss.player),
             reinterpret_cast<void*>(ss.player_dir), static_cast<unsigned long long>(ss.same_src),
             reinterpret_cast<void*>(ss.layout_a), static_cast<unsigned long long>(ss.injected),
             static_cast<unsigned long long>(ss.inj_src), static_cast<unsigned long long>(ss.sk_table),
             static_cast<unsigned long long>(ss.tab_bytes), static_cast<unsigned long long>(ss.frame_bytes),
             reinterpret_cast<void*>(ss.b_layout), static_cast<unsigned long long>(ss.b_bytes),
             static_cast<unsigned long long>(ss.b_tracks), static_cast<unsigned long long>(ss.b_mapped_r),
             static_cast<unsigned long long>(ss.b_mapped_t), static_cast<unsigned long long>(ss.maps_built),
             ss.b_src == 1 ? "engine table" : ss.b_src == 2 ? "track match" : "none",
             static_cast<unsigned long long>(ss.injected_b), static_cast<unsigned long long>(ss.b_channels),
             static_cast<unsigned long long>(ss.sk_map), static_cast<unsigned long long>(ss.b_room),
             static_cast<unsigned long long>(ss.b_val_q), static_cast<unsigned long long>(ss.b_val_t),
             static_cast<unsigned long long>(ss.b_no_overlap), ss.b_lo, ss.b_hi,
             ss.injected_b + ss.sk_map ? static_cast<double>(ss.b_cand) / static_cast<double>(ss.injected_b + ss.sk_map) : 0.0,
             static_cast<unsigned long long>(ss.b_no_pose), static_cast<unsigned long long>(ss.b_nan),
             static_cast<unsigned long long>(ss.b_unset), static_cast<unsigned long long>(ss.sk_layout),
             static_cast<unsigned long long>(ss.sk_lag), static_cast<unsigned long long>(ss.clipped),
             static_cast<unsigned long long>(ss.stale),
             static_cast<unsigned long long>(ss.busy), static_cast<unsigned long long>(ss.frozen), ss.dt_min_us,
             ss.dt_max_us, static_cast<unsigned long long>(ss.items), static_cast<unsigned long long>(ss.zeroed),
             static_cast<unsigned long long>(ss.zero_read), static_cast<unsigned long long>(ss.restored),
             static_cast<unsigned long long>(ss.faults), static_cast<unsigned long long>(ss.skipped),
             static_cast<unsigned long long>(ss.bad), ss.bad_field ? " (first: " : "", ss.bad_field ? ss.bad_field : "",
             ss.bad_field ? [&] {
                 static thread_local char v[40];
                 std::snprintf(v, sizeof(v), " = 0x%llX)", static_cast<unsigned long long>(ss.bad_value));
                 return static_cast<const char*>(v);
             }() : "",
             ss.fault ? "; last fault: " : "", ss.fault ? ss.fault : "");
    }
    if (s.sim_hook) {  // 2026-12-09 result 15: raw layout-B frame dump (rate-limited in the hook)
        static std::string dump;
        if (skel::sim_take_dump(dump)) logf(VISE_LOG_INFO, "cloth job dump: %s", dump.c_str());
    }
    if (s.clone.load() != 0 && now >= s.next_clone_log) {  // 2026-12-09 garments2: one line a second
        s.next_clone_log = now + 1000;
        clone_second(p);
    }
    if (s.frag_hook && now >= s.next_frag_log) {
        s.next_frag_log = now + 1000;
        skel::FragStats fs;
        skel::frag_stats(fs);
        s.r_frag_player += fs.player, s.r_frag_restored += fs.restored, s.r_frag_changed += fs.changed;
        s.r_frag_max = std::max(s.r_frag_max, fs.max_cm);
        logf(VISE_LOG_INFO,
             "frag sync: hook %s%s, fragment instance %p: player syncs %llu, moved S off our pass %llu (max %.1f cm), "
             "re-applied %llu, stale/skipped %llu, all calls %llu, reapply %s%s%s",
             fs.installed ? "on" : "off", fs.off ? " (switched off after a fault)" : "",
             reinterpret_cast<void*>(skel::frag_inst(p.ped)), static_cast<unsigned long long>(fs.player),
             static_cast<unsigned long long>(fs.changed), fs.max_cm, static_cast<unsigned long long>(fs.restored),
             static_cast<unsigned long long>(fs.stale), static_cast<unsigned long long>(fs.calls),
             skel::frag_reapply_on() ? "on" : "off", fs.fault && *fs.fault ? ", fault: " : "", fs.fault ? fs.fault : "");
    }
}

void on_stop() {
    State& s = St();
    if (!s.riding) return;
    s.riding = false;
    logf(VISE_LOG_INFO,
         "ride summary: %llu s; worst watched bone S vs our pass %.1f cm, linked vs our pass %.1f cm; palette: S held "
         "our pass at %llu of %llu player builds checked",
         static_cast<unsigned long long>(s.r_secs), s.r_worst_s, s.r_worst_l,
         static_cast<unsigned long long>(s.r_pal_held), static_cast<unsigned long long>(s.r_pal_checked));
    logf(VISE_LOG_INFO, "ride summary: frag sync: player syncs %llu, moved S off our pass %llu (max %.1f cm), re-applied %llu",
         static_cast<unsigned long long>(s.r_frag_player), static_cast<unsigned long long>(s.r_frag_changed), s.r_frag_max,
         static_cast<unsigned long long>(s.r_frag_restored));
    logf(VISE_LOG_INFO, "ride summary: render copy: player copies %llu, our pose copied in %llu, largest copy vs our pass "
         "before the copy %.1f cm (fix %s)",
         static_cast<unsigned long long>(s.r_clone_matched), static_cast<unsigned long long>(s.r_clone_applied),
         s.r_clone_before, skel::clone_on() ? "on" : "off");
    logf(VISE_LOG_INFO, "ride summary: capture: player captures %llu, injected %llu",
         static_cast<unsigned long long>(s.r_cap_player), static_cast<unsigned long long>(s.r_cap_injected));
    logf(VISE_LOG_INFO, "ride summary: cloth job: player jobs %llu, frame = writer src %llu, injected %llu",
         static_cast<unsigned long long>(s.r_sim_player), static_cast<unsigned long long>(s.r_sim_same),
         static_cast<unsigned long long>(s.r_sim_injected));
    skel::cap_config(false, false);
    skel::sim_config(false, false, false, false);
    if (const uint32_t r = skel::sim_restore()) logf(VISE_LOG_INFO, "cloth job: weight0 undone on %u items", r);
    skel::frag_set_player(0);
    skel::link_forget();
}

void shutdown() {
    skel::cap_hook_uninstall();
    skel::sim_hook_uninstall();
    skel::frag_hook_uninstall();
    skel::pal_hook_uninstall();
}

void VISE_CALL menu_link_apply_toggle(void*, int32_t on) { St().apply.store(on ? 1 : 0); }
void VISE_CALL menu_link_post_toggle(void*, int32_t on) { St().post.store(on ? 1 : 0); }
void VISE_CALL menu_pal_reapply_toggle(void*, int32_t on) { St().reapply.store(on ? 1 : 0); }
void VISE_CALL menu_ovr_bind_toggle(void*, int32_t on) { pose::set_ovr_bind(on != 0); }
void VISE_CALL menu_frag_reapply_toggle(void*, int32_t on) { St().frag_reapply.store(on ? 1 : 0); }
bool frag_reapply_on() { return St().frag_reapply.load() != 0; }
void VISE_CALL menu_cap_inject_toggle(void*, int32_t on) { St().cap_inject.store(on ? 1 : 0); }
bool cap_inject_on() { return St().cap_inject.load() != 0; }
bool link_apply_on() { return St().apply.load() != 0; }
bool link_post_on() { return St().post.load() != 0; }
bool pal_reapply_on() { return St().reapply.load() != 0; }
bool ovr_bind_on() { return pose::ovr_bind_on(); }
// 2026-12-09 garments2
void VISE_CALL menu_clone_toggle(void*, int32_t on) { St().clone.store(on ? 1 : 0); }
bool clone_fix_on() { return St().clone.load() != 0; }
int probe_cycle() {  // off -> 0 .. parts-1 -> all -> off
    const int cur = skel::probe_part();
    const int parts = static_cast<int>(St().parts.load());
    const int next = cur < 0 ? 0 : cur == 99 ? -1 : cur + 1 >= parts ? 99 : cur + 1;
    skel::probe_config(next, skel::probe_target(), skel::probe_cm());
    logf(VISE_LOG_INFO, "probe: part %s, target %s, %+.0f cm", part_name(next), skel::probe_target() ? "render copy" : "S",
         skel::probe_cm());
    return next;
}
int probe_part() { return skel::probe_part(); }
bool probe_target_copy() { return skel::probe_target() != 0; }
void probe_target_toggle() {
    skel::probe_config(skel::probe_part(), skel::probe_target() ? 0 : 1, skel::probe_cm());
    logf(VISE_LOG_INFO, "probe: target %s", skel::probe_target() ? "render copy" : "S");
}

}  // namespace garments
