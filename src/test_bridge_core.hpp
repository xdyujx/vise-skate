// vise-skate test bridge, pure part (2026-12-10): pad names -> XInput masks, the `pad` and `native` command
// arguments, the pad override merge, JSON string escaping. No VISE, no Windows, no natives: tests/test_bridge_test.cpp.
// The pipe server and the tick side are test_bridge.cpp; the commands needing plugin state are in plugin_entry.cpp.
#pragma once

#include "mini_json.hpp"

#include <skatev_runtime.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace testbridge {

// XInput button bits (SvPad.buttons); BACK / START also as VIEW / MENU.
inline uint16_t button_mask(const std::string& n) {
    static const struct { const char* name; uint16_t bit; } kButtons[] = {
        {"DPAD_UP", 0x0001}, {"DPAD_DOWN", 0x0002}, {"DPAD_LEFT", 0x0004}, {"DPAD_RIGHT", 0x0008},
        {"START", 0x0010},   {"MENU", 0x0010},      {"BACK", 0x0020},      {"VIEW", 0x0020},
        {"L3", 0x0040},      {"R3", 0x0080},        {"LB", 0x0100},        {"RB", 0x0200},
        {"A", 0x1000},       {"B", 0x2000},         {"X", 0x4000},         {"Y", 0x8000},
    };
    for (const auto& b : kButtons)
        if (n == b.name) return b.bit;
    return 0;
}

struct PadOverride {
    uint16_t buttons = 0;
    uint8_t lt = 0, rt = 0;
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;  // 0 = the real stick
};

inline int16_t stick(double v) { return static_cast<int16_t>(std::lround(std::clamp(v, -1.0, 1.0) * 32767.0)); }
inline uint8_t trigger(double v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0)); }

// {"buttons":["LB","B"], "lt":0..1, "rt":0..1, "lx"/"ly"/"rx"/"ry":-1..1 (y up), "ms":100}. "LT" / "RT" in buttons
// = full trigger. ms is clamped to 1..60000.
inline bool parse_pad(const mini_json::Value& c, PadOverride& o, int& ms, std::string& err) {
    o = {};
    if (const mini_json::Value* b = c.get("buttons")) {
        if (b->kind != mini_json::Value::Array) return err = "buttons must be an array of names", false;
        for (const auto& v : b->arr) {
            if (v.kind != mini_json::Value::String) return err = "buttons must be names", false;
            if (v.str == "LT") o.lt = 255;
            else if (v.str == "RT") o.rt = 255;
            else if (const uint16_t m = button_mask(v.str)) o.buttons = static_cast<uint16_t>(o.buttons | m);
            else return err = "unknown button '" + v.str + "'", false;
        }
    }
    if (c.get("lt")) o.lt = trigger(c.num_or("lt", 0));
    if (c.get("rt")) o.rt = trigger(c.num_or("rt", 0));
    o.lx = stick(c.num_or("lx", 0));
    o.ly = stick(c.num_or("ly", 0));
    o.rx = stick(c.num_or("rx", 0));
    o.ry = stick(c.num_or("ry", 0));
    ms = static_cast<int>(std::clamp(c.num_or("ms", 100), 1.0, 60000.0));
    return true;
}

// The real pad plus the override: buttons OR-ed, triggers the larger, a non-zero override stick replaces the real one.
inline void merge(SvPad& p, const PadOverride& o) {
    p.connected = 1;
    p.buttons = static_cast<uint16_t>(p.buttons | o.buttons);
    p.left_trigger = std::max(p.left_trigger, o.lt);
    p.right_trigger = std::max(p.right_trigger, o.rt);
    if (o.lx) p.left_x = o.lx;
    if (o.ly) p.left_y = o.ly;
    if (o.rx) p.right_x = o.rx;
    if (o.ry) p.right_y = o.ry;
}

// 64-bit values: JSON numbers lose bits past 2^53, so hashes come as strings ("0x..." hex or decimal).
inline bool parse_u64(const mini_json::Value& v, uint64_t& out) {
    if (v.kind == mini_json::Value::Number) {
        if (!std::isfinite(v.num) || std::fabs(v.num) > 9007199254740992.0) return false;
        out = v.num < 0 ? static_cast<uint64_t>(static_cast<int64_t>(v.num)) : static_cast<uint64_t>(v.num);
        return true;
    }
    if (v.kind != mini_json::Value::String || v.str.empty()) return false;
    char* end = nullptr;
    out = std::strtoull(v.str.c_str(), &end, 0);
    return end && *end == '\0';
}

// One `native` argument: {"i32":n} {"u32":n} {"u64":"0x.."} {"f32":x} {"bool":b} {"vec3":[x,y,z]}
// {"handle":"player_ped"} {"handle":["0xlo","0xhi"]}.
struct Arg {
    enum Kind { Cell, PlayerPed, Handle, Vec3 } kind = Cell;
    uint64_t lo = 0, hi = 0;
    float v[3] = {};
};

inline bool parse_args(const mini_json::Value* a, std::vector<Arg>& out, std::string& err) {
    out.clear();
    if (!a) return true;
    if (a->kind != mini_json::Value::Array) return err = "args must be an array", false;
    for (const auto& v : a->arr) {
        if (v.kind != mini_json::Value::Object || v.obj.size() != 1) return err = "each arg is {type: value}", false;
        const std::string& t = v.obj[0].first;
        const mini_json::Value& x = v.obj[0].second;
        Arg g;
        if (t == "i32" || t == "u32" || t == "u64") {
            if (!parse_u64(x, g.lo)) return err = "bad " + t + " value", false;
            if (t != "u64") g.lo &= 0xFFFFFFFFull;  // a 32-bit cell: upper half zero, as NativeCall::push_i32
        } else if (t == "f32") {
            if (x.kind != mini_json::Value::Number) return err = "f32 needs a number", false;
            const float f = static_cast<float>(x.num);
            uint32_t u;
            std::memcpy(&u, &f, 4);
            g.lo = u;
        } else if (t == "bool") {
            if (x.kind != mini_json::Value::Bool) return err = "bool needs true / false", false;
            g.lo = x.b ? 1 : 0;
        } else if (t == "vec3") {
            if (x.kind != mini_json::Value::Array || x.arr.size() != 3) return err = "vec3 needs [x, y, z]", false;
            g.kind = Arg::Vec3;
            for (int i = 0; i < 3; ++i) {
                const mini_json::Value& e = x.arr[static_cast<size_t>(i)];
                if (e.kind != mini_json::Value::Number) return err = "vec3 needs numbers", false;
                g.v[i] = static_cast<float>(e.num);
            }
        } else if (t == "handle") {
            if (x.kind == mini_json::Value::String && x.str == "player_ped") {
                g.kind = Arg::PlayerPed;
            } else if (x.kind == mini_json::Value::Array && x.arr.size() == 2 && parse_u64(x.arr[0], g.lo) &&
                       parse_u64(x.arr[1], g.hi)) {
                g.kind = Arg::Handle;
            } else {
                return err = "handle is \"player_ped\" or [lo, hi]", false;
            }
        } else {
            return err = "unknown arg type '" + t + "'", false;
        }
        out.push_back(g);
    }
    return true;
}

// Cells the arguments take (handles and vec3 take 2).
inline size_t cell_count(const std::vector<Arg>& a) {
    size_t n = 0;
    for (const auto& g : a) n += g.kind == Arg::Cell ? 1 : 2;
    return n;
}

// Natives the bridge refuses: their last argument is a script callback (CLAUDE.md rule 6, crashed the game), they
// are async (task-token pattern, rule 5; a bare call would leave an unpinned task), or a bare call faults inside the
// game's own code.
// The list: rule 6's two natives, GIVE_WEAPON_TO_PED (async in 1.0.2.1), every *_ASYNC name in VISE's
// profiles/natives.1.0.2.1.json (31; includes PERSCHAR force spawn, CLAUDE.md rule 7) and GET_CLOSEST_VEHICLE.
// shortcut: name-based, so an async native without _ASYNC in its DB name (TASK_* with a token cell) is not caught;
// a real fix needs the program's task-type table.
inline bool refused(uint64_t hash) {
    static const uint64_t kRefused[] = {
        0x7CB2C44217AD78A0ull,  // MISC::_FETCH_OUTFIT_COLLECTION_KITS_ASYNC (rule 6)
        0xCB938A84ADA7AA53ull,  // ADD_INVENTORY_ITEM_TO_PED (rule 6, name unverified)
        0xF6B90B9A3B4F8493ull,  // GIVE_WEAPON_TO_PED / VI_GIVE_ITEM_TO_PED_ASYNC
        0xBE0CD35CB9D2103Dull, 0xEC0416C84F509BFFull, 0x42687BA33EC86A16ull, 0xEEE1A7927BDBDDFDull,
        0x28C06A9D385C0DAEull, 0xA490361132B4E30Aull, 0xC362C39E29C959CEull, 0xDA34BB10F77B476Cull,
        0xDD0A6164C4CC9BD9ull, 0x38DF8677F06E106Cull, 0x5E25DF8A99A4AFA9ull, 0xF6BF758C39719D5Aull,
        0x8028290CFD9E5C58ull, 0x6938061DC7C7076Cull, 0xA0A1CFBB9A79C349ull, 0x9F27CDC3B3F9CCBFull,
        0xC1D326E309B1F532ull, 0xDE519674CF96B70Dull, 0xBAE974AEF471004Cull, 0x8BA8C1C246006184ull,
        0x0DD97259FFBCB442ull, 0x8D3BF9249A7145EEull, 0x7C6958A17E7DE0FAull, 0xBD5AB7AE2F0DABE6ull,
        0x6321D48241F15CF0ull, 0x60C8B2411C930723ull, 0xD726B338CE1546BFull, 0xE964952958DEF7B3ull,
        0xD4FDD90280068F62ull, 0x369B62E9F091CA37ull,
        0xC9BAE7E4AD0BA2FCull,  // VEHICLE::GET_CLOSEST_VEHICLE: a bare call can fault inside the native (null read)
    };
    return std::find(std::begin(kRefused), std::end(kRefused), hash) != std::end(kRefused);
}

inline std::string escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 2);
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == '"' || c == '\\') o += '\\', o += ch;
        else if (c == '\n') o += "\\n";
        else if (c < 0x20) {
            char b[8];
            std::snprintf(b, sizeof(b), "\\u%04x", c);
            o += b;
        } else o += ch;
    }
    return o;
}

}  // namespace testbridge
