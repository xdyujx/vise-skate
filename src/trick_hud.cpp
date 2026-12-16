// vise-skate: Skate 3 trick display. See trick_hud.hpp and
// code/brain/world/skate/notes/2026-12-08-trick-display.md.

#include "trick_hud.hpp"

#include "trick_names_core.hpp"

#include <skatev_runtime.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")

namespace trick_hud {
namespace {

constexpr ULONGLONG kStaleMs = 400;  // no panel for this long -> hidden (tick stopped)
constexpr size_t kMaxQueuedLogs = 200;
constexpr uint32_t kMaxEventLines = 400;

// =================================================================================================================
// settings + logging
// =================================================================================================================

struct Settings {
    bool on = true;
    float x = 0.015f, y = 0.74f, scale = 1.0f;
    uint32_t hold_ms = 2500, fade_ms = 700;
    bool live = true, line = true, skate_font = true, apt_probe = false;
    bool spin_flip = false;  // tricks_spin_flip: FS / BS swapped in trick names (sv_get_air_spin)
};

const vise_host_api_v1* g_host = nullptr;
Settings g_set;
std::atomic<bool> g_on{false};

void tick_log(vise_log_level_t lvl, const char* fmt, ...) {
    if (!g_host) return;
    char buf[640];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(g_host).log(lvl, std::string("[skate] tricks: ") + buf);
}

// Loader / overlay thread lines: queued, written by tick().
std::mutex g_log_mx;
std::vector<std::string> g_logs;
size_t g_dropped = 0;

void queue_log(const char* fmt, ...) {
    char buf[640];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lk(g_log_mx);
    if (g_logs.size() >= kMaxQueuedLogs) {
        ++g_dropped;
        return;
    }
    g_logs.emplace_back(buf);
}

void drain_log() {
    std::vector<std::string> v;
    size_t dropped = 0;
    {
        std::lock_guard<std::mutex> lk(g_log_mx);
        v.swap(g_logs);
        dropped = g_dropped;
        g_dropped = 0;
    }
    for (const auto& l : v) tick_log(VISE_LOG_INFO, "%s", l.c_str());
    if (dropped) tick_log(VISE_LOG_WARN, "%zu queued lines dropped (queue full)", dropped);
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(std::max(n, 0)), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring widen(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(n, 0)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string ini_str(const std::wstring& ini, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[128] = {};
    GetPrivateProfileStringW(L"skate", key, def, buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    std::string out;
    for (const wchar_t* p = buf; *p; ++p) out.push_back(*p < 128 ? static_cast<char>(*p) : '?');
    while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
    return out;
}

float ini_f(const std::wstring& ini, const wchar_t* key, float def, float lo, float hi) {
    const std::string v = ini_str(ini, key, L"");
    if (v.empty()) return def;
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    if (end == v.c_str() || !std::isfinite(d)) return def;
    return std::clamp(static_cast<float>(d), lo, hi);
}

bool ini_b(const std::wstring& ini, const wchar_t* key, bool def) {
    const std::string v = ini_str(ini, key, L"");
    if (v.empty()) return def;
    return !(v == "0" || v == "off" || v == "false" || v == "no");
}

// =================================================================================================================
// minimal JSON reader (only the parts of trickdisplay.json we keep are materialised; the rest is skipped)
// =================================================================================================================

struct J {
    enum T : uint8_t { Null, Bool, Num, Str, Arr, Obj } t = Null;
    bool b = false;
    double d = 0;
    std::string s;
    std::vector<J> a;
    std::vector<std::pair<std::string, J>> o;
    const J* get(std::string_view k) const {
        for (const auto& kv : o)
            if (kv.first == k) return &kv.second;
        return nullptr;
    }
    double num(std::string_view k, double def = 0) const {
        const J* v = get(k);
        return v && v->t == Num ? v->d : def;
    }
    const std::string* str(std::string_view k) const {
        const J* v = get(k);
        return v && v->t == Str ? &v->s : nullptr;
    }
};

class Reader {
public:
    Reader(const char* b, const char* e) : p_(b), e_(e) {}
    bool ok() const { return ok_; }
    void ws() {
        while (p_ < e_ && (*p_ == ' ' || *p_ == '\n' || *p_ == '\r' || *p_ == '\t')) ++p_;
    }
    bool eat(char c) {
        ws();
        if (p_ < e_ && *p_ == c) return ++p_, true;
        return false;
    }
    bool peek(char c) {
        ws();
        return p_ < e_ && *p_ == c;
    }
    bool string(std::string* out) {
        ws();
        if (p_ >= e_ || *p_ != '"') return fail();
        ++p_;
        while (p_ < e_) {
            const char c = *p_++;
            if (c == '"') return true;
            if (c != '\\') {
                if (out) out->push_back(c);
                continue;
            }
            if (p_ >= e_) return fail();
            const char x = *p_++;
            switch (x) {
                case 'n': if (out) out->push_back('\n'); break;
                case 't': if (out) out->push_back('\t'); break;
                case 'r': if (out) out->push_back('\r'); break;
                case 'b': if (out) out->push_back('\b'); break;
                case 'f': if (out) out->push_back('\f'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!hex4(cp)) return fail();
                    if (cp >= 0xD800 && cp < 0xDC00 && e_ - p_ >= 6 && p_[0] == '\\' && p_[1] == 'u') {
                        p_ += 2;
                        uint32_t lo = 0;
                        if (!hex4(lo)) return fail();
                        if (lo >= 0xDC00 && lo < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    if (out) utf8(*out, cp);
                    break;
                }
                default: if (out) out->push_back(x); break;  // \" \\ \/
            }
        }
        return fail();
    }
    bool value(J& v, int depth) {
        if (depth > 64) return fail();
        ws();
        if (p_ >= e_) return fail();
        const char c = *p_;
        if (c == '{') {
            ++p_;
            v.t = J::Obj;
            if (eat('}')) return true;
            do {
                std::string k;
                if (!string(&k) || !eat(':')) return fail();
                v.o.emplace_back(std::move(k), J{});
                if (!value(v.o.back().second, depth + 1)) return false;
            } while (eat(','));
            return eat('}') || fail();
        }
        if (c == '[') {
            ++p_;
            v.t = J::Arr;
            if (eat(']')) return true;
            do {
                v.a.emplace_back();
                if (!value(v.a.back(), depth + 1)) return false;
            } while (eat(','));
            return eat(']') || fail();
        }
        if (c == '"') return v.t = J::Str, string(&v.s);
        if (lit("true")) return v.t = J::Bool, v.b = true, true;
        if (lit("false")) return v.t = J::Bool, v.b = false, true;
        if (lit("null")) return v.t = J::Null, true;
        char* end = nullptr;
        v.d = std::strtod(p_, &end);
        if (end == p_ || end > e_) return fail();
        p_ = end;
        v.t = J::Num;
        return true;
    }
    bool skip(int depth) {
        if (depth > 256) return fail();
        ws();
        if (p_ >= e_) return fail();
        const char c = *p_;
        if (c == '{') {
            ++p_;
            if (eat('}')) return true;
            do {
                if (!string(nullptr) || !eat(':') || !skip(depth + 1)) return fail();
            } while (eat(','));
            return eat('}') || fail();
        }
        if (c == '[') {
            ++p_;
            if (eat(']')) return true;
            do {
                if (!skip(depth + 1)) return fail();
            } while (eat(','));
            return eat(']') || fail();
        }
        if (c == '"') return string(nullptr);
        while (p_ < e_ && *p_ != ',' && *p_ != '}' && *p_ != ']' && *p_ != ' ' && *p_ != '\n' && *p_ != '\r' &&
               *p_ != '\t')
            ++p_;
        return true;
    }

private:
    bool fail() { return ok_ = false; }
    bool lit(const char* w) {
        const size_t n = std::strlen(w);
        if (static_cast<size_t>(e_ - p_) >= n && std::memcmp(p_, w, n) == 0) return p_ += n, true;
        return false;
    }
    bool hex4(uint32_t& out) {
        if (e_ - p_ < 4) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char h = *p_++;
            out <<= 4;
            if (h >= '0' && h <= '9') out |= static_cast<uint32_t>(h - '0');
            else if (h >= 'a' && h <= 'f') out |= static_cast<uint32_t>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') out |= static_cast<uint32_t>(h - 'A' + 10);
            else return false;
        }
        return true;
    }
    static void utf8(std::string& s, uint32_t cp) {
        if (cp < 0x80) s.push_back(static_cast<char>(cp));
        else if (cp < 0x800) {
            s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    const char* p_;
    const char* e_;
    bool ok_ = true;
};

uint32_t next_cp(std::string_view s, size_t& i) {
    const auto b = [&](size_t k) { return static_cast<uint8_t>(s[k]); };
    const uint8_t c = b(i);
    if (c < 0x80) return ++i, c;
    int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (!n || i + static_cast<size_t>(n) >= s.size()) {
        ++i;
        return '?';
    }
    uint32_t cp = c & (0x3F >> n);
    for (int k = 1; k <= n; ++k) cp = (cp << 6) | (b(i + static_cast<size_t>(k)) & 0x3F);
    i += static_cast<size_t>(n) + 1;
    return cp;
}

// =================================================================================================================
// assets (loader thread)
// =================================================================================================================

struct Glyph {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // atlas pixels, top-down
    float xo = 0, yo = 0, adv = 0;       // pen -> left, baseline -> top (up), advance
};
struct Font {
    int w = 0, h = 0;
    std::vector<uint8_t> alpha;  // atlas alpha (the atlases are white + alpha)
    std::unordered_map<uint32_t, Glyph> glyphs;
    const Glyph* find(uint32_t cp) const {
        auto it = glyphs.find(cp);
        return it == glyphs.end() ? nullptr : &it->second;
    }
};
struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;  // straight alpha
};
struct Assets {
    std::unordered_map<std::string, std::string> language;
    Font heavy, shadow;  // futuraheavy (foreground) / futurashadow
    Image x2, x3;        // the movie's multiplier badges
    bool fonts_ok = false;
};

std::mutex g_assets_mx;
std::shared_ptr<const Assets> g_assets;
std::thread g_loader;

std::shared_ptr<const Assets> assets() {
    std::lock_guard<std::mutex> lk(g_assets_mx);
    return g_assets;
}

bool read_file(const std::wstring& path, std::vector<char>& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && sz.QuadPart < (64ll << 20);
    if (ok) {
        out.resize(static_cast<size_t>(sz.QuadPart));
        DWORD got = 0;
        ok = ReadFile(f, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size();
    }
    CloseHandle(f);
    return ok;
}

std::wstring hud_path(const std::wstring& hud_dir, const std::string& rel) {
    std::wstring w = hud_dir + L"\\" + widen(rel);
    for (auto& c : w)
        if (c == L'/') c = L'\\';
    return w;
}

bool load_font(const J& fonts, const char* name, const std::wstring& hud_dir, Font& out, std::string& why) {
    const J* f = fonts.get(name);
    const J* def = f ? f->get("definition") : nullptr;
    const std::string* tex = f ? f->str("texture") : nullptr;
    if (!f || !def || !tex) return why = std::string("font '") + name + "' missing", false;
    const J* texs = def->get("textures");
    if (!texs || texs->t != J::Arr || texs->a.empty()) return why = std::string(name) + ": no texture size", false;
    out.w = static_cast<int>(texs->a[0].num("width"));
    out.h = static_cast<int>(texs->a[0].num("height"));
    std::vector<char> raw;
    if (out.w <= 0 || out.h <= 0 || !read_file(hud_path(hud_dir, *tex), raw) ||
        raw.size() != static_cast<size_t>(out.w) * static_cast<size_t>(out.h) * 4u)
        return why = std::string(name) + ": atlas " + *tex + " unreadable or wrong size", false;
    out.alpha.resize(static_cast<size_t>(out.w) * static_cast<size_t>(out.h));
    for (size_t i = 0; i < out.alpha.size(); ++i) out.alpha[i] = static_cast<uint8_t>(raw[i * 4 + 3]);
    std::unordered_map<int, Glyph> by_index;
    const J* glyphs = def->get("glyphs");
    const J* chars = def->get("characters");
    if (!glyphs || !chars || glyphs->t != J::Arr || chars->t != J::Arr) return why = std::string(name) + ": no glyphs", false;
    for (const J& g : glyphs->a) {
        const J* ab = g.get("atlas_bounds");
        if (!ab || ab->t != J::Arr || ab->a.size() != 4) continue;
        Glyph gl;
        gl.x0 = std::clamp(static_cast<int>(ab->a[0].d), 0, out.w);
        gl.y0 = std::clamp(static_cast<int>(ab->a[1].d), 0, out.h);
        gl.x1 = std::clamp(static_cast<int>(ab->a[2].d), 0, out.w);
        gl.y1 = std::clamp(static_cast<int>(ab->a[3].d), 0, out.h);
        gl.xo = static_cast<float>(g.num("x_offset"));
        gl.yo = static_cast<float>(g.num("y_offset"));
        gl.adv = static_cast<float>(g.num("x_advance"));
        by_index[static_cast<int>(g.num("glyph_index", -1))] = gl;
    }
    for (const J& c : chars->a) {
        auto it = by_index.find(static_cast<int>(c.num("glyph_index", -1)));
        if (it != by_index.end()) out.glyphs[static_cast<uint32_t>(c.num("codepoint"))] = it->second;
    }
    if (out.glyphs.size() < 60) return why = std::string(name) + ": too few mapped glyphs", false;
    return true;
}

bool load_badge(const J& shapes, const char* suffix, const std::wstring& hud_dir, Image& out) {
    for (const auto& kv : shapes.o) {
        if (kv.second.t != J::Arr) continue;
        for (const J& part : kv.second.a) {
            const J* t = part.get("texture");
            const std::string* rn = t ? t->str("resource_name") : nullptr;
            const std::string* rel = t ? t->str("rgba") : nullptr;
            if (!rn || !rel || rn->size() < std::strlen(suffix) ||
                rn->compare(rn->size() - std::strlen(suffix), std::string::npos, suffix) != 0)
                continue;
            out.w = static_cast<int>(t->num("width"));
            out.h = static_cast<int>(t->num("height"));
            std::vector<char> raw;
            if (out.w <= 0 || out.h <= 0 || !read_file(hud_path(hud_dir, *rel), raw) ||
                raw.size() != static_cast<size_t>(out.w) * static_cast<size_t>(out.h) * 4u)
                return out = {}, false;
            out.rgba.assign(raw.begin(), raw.end());
            return true;
        }
    }
    return false;
}

void load_assets(std::wstring data_root, bool want_fonts) {
    const ULONGLONG t0 = GetTickCount64();
    auto a = std::make_shared<Assets>();
    const std::wstring hud_dir = data_root + L"\\private\\hud";
    const std::wstring json_path = hud_dir + L"\\runtime\\trickdisplay.json";
    std::vector<char> text;
    if (data_root.empty() || !read_file(json_path, text)) {
        queue_log("assets: %s not readable: labels shown as prettified IDs, GDI font",
                  data_root.empty() ? "(no data_root)" : narrow(json_path).c_str());
        std::lock_guard<std::mutex> lk(g_assets_mx);
        g_assets = a;
        return;
    }
    Reader r(text.data(), text.data() + text.size());
    J language, fonts, shapes;
    bool top_ok = r.eat('{');
    if (top_ok && !r.peek('}')) {
        do {
            std::string key;
            if (!r.string(&key) || !r.eat(':')) {
                top_ok = false;
                break;
            }
            const bool keep = key == "language" || key == "fonts" || key == "shapes";
            J* dst = key == "language" ? &language : key == "fonts" ? &fonts : &shapes;
            if (!(keep ? r.value(*dst, 0) : r.skip(0))) {
                top_ok = false;
                break;
            }
        } while (r.eat(','));
    }
    if (!top_ok || !r.ok()) queue_log("assets: JSON parse stopped early in %s (kept what was read)", narrow(json_path).c_str());
    size_t trick_labels = 0;
    for (auto& kv : language.o) {
        if (kv.second.t != J::Str) continue;
        if (kv.first.rfind("ID_TRICK_", 0) == 0 || kv.first.rfind("GRIND_", 0) == 0) ++trick_labels;
        a->language.emplace(kv.first, std::move(kv.second.s));
    }
    std::string why;
    if (want_fonts && fonts.t == J::Obj) {
        a->fonts_ok = load_font(fonts, "Futura Std Medium", hud_dir, a->heavy, why) &&
                      load_font(fonts, "Futura Shadow", hud_dir, a->shadow, why);
        if (!a->fonts_ok) a->heavy = {}, a->shadow = {};
    } else if (want_fonts) {
        why = "no fonts block";
    } else {
        why = "tricks_font=gdi";
    }
    bool badges = false;
    if (shapes.t == J::Obj)
    {
        const bool b2 = load_badge(shapes, "\\71.Texture", hud_dir, a->x2);  // "x2" (see the trick-display note)
        const bool b3 = load_badge(shapes, "\\67.Texture", hud_dir, a->x3);  // "x3"
        badges = b2 && b3;
    }
    queue_log("assets: language %zu entries (%zu trick/grind labels), font %s%s%s, multiplier badges %s, %llu ms",
              a->language.size(), trick_labels,
              a->fonts_ok ? "Skate 3 futuraheavy + futurashadow (" : "GDI Segoe UI (",
              a->fonts_ok ? (std::to_string(a->heavy.glyphs.size()) + " glyphs)").c_str() : (why + ")").c_str(), "",
              badges ? "x2 x3" : "no", GetTickCount64() - t0);
    std::lock_guard<std::mutex> lk(g_assets_mx);
    g_assets = a;
}

// =================================================================================================================
// labels
// =================================================================================================================

std::string text_for(const Assets* a, const char* id, const char* def) {
    if (a)
        if (auto it = a->language.find(id); it != a->language.end() && !it->second.empty()) return it->second;
    return def;
}

std::string with_commas(float v) {
    long long n = std::isfinite(v) ? std::llround(v) : 0;
    const bool neg = n < 0;
    std::string d = std::to_string(neg ? -n : n), out;
    for (size_t i = 0; i < d.size(); ++i) {
        if (i && (d.size() - i) % 3 == 0) out.push_back(',');
        out.push_back(d[i]);
    }
    return neg ? "-" + out : out;
}

// =================================================================================================================
// published panel (tick -> overlay thread)
// =================================================================================================================

enum class Kind : uint8_t { Live, Landed, Bailed };
enum class Tag : uint8_t { None, Clean, Sketchy, Bailed };

struct Panel {
    bool visible = false;
    Kind kind = Kind::Live;
    std::string current;                // the trick happening now (Skate's slot "0"), or LOADING
    std::vector<std::string> previous;  // the tricks before it Skate keeps on screen, newest first (at most 2)
    std::string score;  // "1,234" (empty: none)
    int badge = 0;      // 2 / 3: the movie's multiplier badge
    std::string mult;   // "x2.5" when no badge fits (empty: none)
    Tag tag = Tag::None;
    std::string tag_text;
    std::string line;   // "LINE: 12,345" (empty: none)
    ULONGLONG fade_start = 0, fade_end = 0;  // 0: no fade
    bool same_content(const Panel& o) const {
        return visible == o.visible && kind == o.kind && current == o.current && previous == o.previous &&
               score == o.score && badge == o.badge && mult == o.mult && tag == o.tag && tag_text == o.tag_text &&
               line == o.line;
    }
};

struct Shared {
    std::mutex mx;
    Panel panel;
    uint64_t serial = 0;
    ULONGLONG pub_ms = 0;
};
Shared g_sh;
std::atomic<int> g_client_w{0}, g_client_h{0};  // painter -> tick (APT probe viewport)

// =================================================================================================================
// runtime calls (script thread), SEH-guarded
// =================================================================================================================

using Thunk = void (*)(void*);
bool seh_run(Thunk t, void* ctx) noexcept {
    __try {
        t(ctx);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class F>
bool guarded(F& f) noexcept {
    return seh_run([](void* p) { (*static_cast<F*>(p))(); }, &f);
}

struct Tick {
    HMODULE mod = nullptr;
    void* rt = nullptr;
    SvGetScoreStateFn get_score = nullptr;
    SvSetHudViewportFn set_viewport = nullptr;
    SvGetHudFrameFn get_frame = nullptr;
    SvGetAirSpinFn get_spin = nullptr;  // optional
    bool faulted = false;
    bool bind_logged = false;
    // the live trick feed (trick_names_core.hpp): names, stance, spins, the current trick and the two before it
    trick_names::Feed feed;
    const Assets* feed_assets = nullptr;  // the assets feed's language came from
    bool feed_lang_set = false;
    bool prev_active = false;
    ULONGLONG seq_start = 0;
    float live_score = 0, live_mult = 1;
    // result panel
    bool holding = false;  // landed / bailed panel up
    Panel result;
    ULONGLONG result_until = 0;
    // logging
    uint32_t event_lines = 0;
    std::unordered_set<std::string> unresolved_logged;
    bool was_visible = false;
    uint64_t sequences = 0, landed = 0, bailed = 0;
    // APT probe
    uint32_t vp_w = 0, vp_h = 0, vp_flags = 0;
    ULONGLONG probe_next = 0;
    uint32_t probe_lines = 0;
};
Tick g_t;

void fault(const char* what) {
    g_t.faulted = true;
    g_on.store(false);
    tick_log(VISE_LOG_WARN, "runtime call %s faulted: trick display switched off until restart", what);
}

// Skate 3's language table for the feed (the assets keep it alive); labels it lacks are logged once each.
trick_names::Lang make_lang(const std::shared_ptr<const Assets>& as) {
    trick_names::Lang l;
    l.spin_flip = g_set.spin_flip;
    if (as && !as->language.empty())
        l.find = [as](const std::string& id) -> const std::string* {
            auto it = as->language.find(id);
            return it == as->language.end() ? nullptr : &it->second;
        };
    l.missing = [](const std::string& id, const std::string& shown) {
        if (g_t.unresolved_logged.size() < 64 && g_t.unresolved_logged.insert(id).second)
            tick_log(VISE_LOG_INFO, "label '%s' not in the language table: shown as '%s'", id.c_str(), shown.c_str());
    };
    return l;
}

void name_fields(Panel& p) {
    p.current = g_t.feed.current();
    p.previous = g_t.feed.previous();
}

void mult_fields(Panel& p, float m, const Assets* a) {
    if (!std::isfinite(m) || m < 1.05f) return;
    const bool have = a && !a->x2.rgba.empty() && !a->x3.rgba.empty();
    if (have && std::fabs(m - 2.0f) < 0.05f) p.badge = 2;
    else if (have && std::fabs(m - 3.0f) < 0.05f) p.badge = 3;
    else {
        char b[24];
        std::snprintf(b, sizeof(b), std::fabs(m - std::round(m)) < 0.05f ? "x%.0f" : "x%.1f", m);
        p.mult = b;
    }
}

void publish(const Panel& p) {
    std::lock_guard<std::mutex> lk(g_sh.mx);
    if (!p.same_content(g_sh.panel)) ++g_sh.serial;
    g_sh.panel = p;
    g_sh.pub_ms = GetTickCount64();
}

void apt_probe(bool riding) {
    if (!g_set.apt_probe || !g_t.set_viewport || !g_t.get_frame || !g_t.rt) return;
    const uint32_t w = static_cast<uint32_t>(std::max(0, g_client_w.load()));
    const uint32_t h = static_cast<uint32_t>(std::max(0, g_client_h.load()));
    const uint32_t flags = riding && w && h ? 1u : 0u;
    if (w != g_t.vp_w || h != g_t.vp_h || flags != g_t.vp_flags) {
        SvHudViewport vp{};
        vp.size = sizeof(vp);
        vp.width = w ? w : 1920;
        vp.height = h ? h : 1080;
        vp.safe_zone = 1.0f;
        vp.max_aspect = 0.0f;
        vp.flags = flags;
        uint32_t ok = 0;
        auto f = [&] { ok = g_t.set_viewport(g_t.rt, &vp); };
        if (!guarded(f)) return fault("sv_set_hud_viewport");
        g_t.vp_w = w, g_t.vp_h = h, g_t.vp_flags = flags;
        tick_log(VISE_LOG_INFO, "apt probe: sv_set_hud_viewport(%u x %u, flags %u) -> %u", vp.width, vp.height, flags, ok);
    }
    const ULONGLONG now = GetTickCount64();
    if (!flags || now < g_t.probe_next || g_t.probe_lines >= 200) return;
    g_t.probe_next = now + 2000;
    SvHudFrame fr{};
    fr.size = sizeof(fr);
    uint32_t ok = 0;
    auto f = [&] { ok = g_t.get_frame(g_t.rt, &fr, nullptr, 0, nullptr, 0); };  // counts only
    if (!guarded(f)) return fault("sv_get_hud_frame");
    ++g_t.probe_lines;
    tick_log(VISE_LOG_INFO,
             "apt probe: frame visible %u serial %llu, %u draws / %u vertices, %u textures (gen %u), layout %u x %u, "
             "scale %.3f, region (%.0f, %.0f)-(%.0f, %.0f) -> %u",
             fr.visible, static_cast<unsigned long long>(fr.serial), fr.draw_count, fr.vertex_count, fr.texture_count,
             fr.texture_generation, fr.width, fr.height, fr.scale, fr.region[0], fr.region[1], fr.region[2],
             fr.region[3], ok);
}

}  // namespace

// =================================================================================================================
// public: init / bind / tick / shutdown
// =================================================================================================================

void init(const vise_host_api_v1* host, const std::wstring& ini, const std::wstring& data_root) {
    g_host = host;
    Settings s;
    s.on = ini_b(ini, L"tricks", true);
    s.x = ini_f(ini, L"tricks_x", 0.015f, 0.0f, 1.0f);
    s.y = ini_f(ini, L"tricks_y", 0.74f, 0.0f, 1.0f);
    s.scale = ini_f(ini, L"tricks_scale", 1.0f, 0.3f, 4.0f);
    s.hold_ms = static_cast<uint32_t>(ini_f(ini, L"tricks_hold_ms", 2500.0f, 200.0f, 20000.0f));
    s.fade_ms = static_cast<uint32_t>(ini_f(ini, L"tricks_fade_ms", 700.0f, 0.0f, 5000.0f));
    s.live = ini_b(ini, L"tricks_live", true);
    s.line = ini_b(ini, L"tricks_line", true);
    s.skate_font = ini_str(ini, L"tricks_font", L"skate") != "gdi";
    s.apt_probe = ini_b(ini, L"tricks_apt_probe", false);
    s.spin_flip = ini_b(ini, L"tricks_spin_flip", false);
    g_set = s;
    tick_log(VISE_LOG_INFO,
             "settings: tricks=%s, tricks_x=%.3f tricks_y=%.3f (bottom-left corner, client fractions), "
             "tricks_scale=%.2f, hold %u ms, fade %u ms, live %d, line %d, font %s, apt_probe %d, spin_flip %d",
             s.on ? "on" : "off", s.x, s.y, s.scale, s.hold_ms, s.fade_ms, s.live ? 1 : 0, s.line ? 1 : 0,
             s.skate_font ? "skate" : "gdi", s.apt_probe ? 1 : 0, s.spin_flip ? 1 : 0);
    if (!s.on) return;
    g_on.store(true);
    try {
        g_loader = std::thread(load_assets, data_root, s.skate_font);
    } catch (...) {
        tick_log(VISE_LOG_WARN, "asset loader thread failed to start: prettified IDs, GDI font");
        std::lock_guard<std::mutex> lk(g_assets_mx);
        g_assets = std::make_shared<Assets>();
    }
}

void bind(HMODULE mod, void* rt) {
    if (!rt || !mod) {
        if (g_t.rt) tick_log(VISE_LOG_INFO, "unbound from the runtime");
        g_t.rt = nullptr;
        g_t.get_score = nullptr;
        g_t.set_viewport = nullptr;
        g_t.get_frame = nullptr;
        g_t.get_spin = nullptr;
        return;
    }
    if (g_t.rt == rt && g_t.mod == mod) return;
    g_t.mod = mod;
    g_t.rt = rt;
    g_t.get_score = reinterpret_cast<SvGetScoreStateFn>(GetProcAddress(mod, "sv_get_score_state"));
    g_t.set_viewport = reinterpret_cast<SvSetHudViewportFn>(GetProcAddress(mod, "sv_set_hud_viewport"));
    g_t.get_frame = reinterpret_cast<SvGetHudFrameFn>(GetProcAddress(mod, "sv_get_hud_frame"));
    g_t.get_spin = reinterpret_cast<SvGetAirSpinFn>(GetProcAddress(mod, "sv_get_air_spin"));
    tick_log(VISE_LOG_INFO, "bound to runtime %p: sv_get_score_state %s, HUD exports %s, spins %s", rt,
             g_t.get_score ? "yes" : "MISSING (no trick display)",
             g_t.set_viewport && g_t.get_frame ? "yes" : "no", g_t.get_spin ? "yes" : "no (older runtime)");
}

bool enabled() { return g_on.load(); }

bool g_loading = false;  // loading hold (script thread only)
void set_loading(bool on) { g_loading = on; }

void tick(bool riding, bool paused) {
    drain_log();
    if (!g_on.load()) return;
    const ULONGLONG now = GetTickCount64();
    const std::shared_ptr<const Assets> as = assets();
    const Assets* a = as.get();
    if (!g_t.rt || !g_t.get_score) {
        publish(Panel{});
        return;
    }
    if (!riding) {
        if (g_t.prev_active || g_t.holding)
            tick_log(VISE_LOG_INFO, "not riding: panel cleared (%llu sequences, %llu landed, %llu bailed so far)",
                     static_cast<unsigned long long>(g_t.sequences), static_cast<unsigned long long>(g_t.landed),
                     static_cast<unsigned long long>(g_t.bailed));
        g_t.prev_active = false;
        g_t.holding = false;
        g_t.feed.reset();
        apt_probe(false);
        publish(Panel{});
        g_t.was_visible = false;
        return;
    }
    apt_probe(true);
    if (g_t.faulted) return;
    if (g_loading) {
        Panel p;
        p.visible = !paused;
        p.kind = Kind::Live;
        p.current = "LOADING";
        p.line = "Building the skate world here";
        publish(p);
        g_t.was_visible = p.visible;
        return;
    }
    SvScoreState st{};
    st.size = sizeof(st);
    uint32_t ok = 0;
    auto f = [&] { ok = g_t.get_score(g_t.rt, &st); };
    if (!guarded(f)) return fault("sv_get_score_state");
    if (!ok) {
        publish(Panel{});
        return;
    }
    st.trick_utf8[sizeof(st.trick_utf8) - 1] = '\0';
    const std::string name = st.trick_utf8;
    const bool active = st.sequence_active != 0;
    if (!g_t.feed_lang_set || g_t.feed_assets != a) {  // first tick, or the assets arrived
        g_t.feed_lang_set = true;
        g_t.feed_assets = a;
        g_t.feed.set_lang(make_lang(as));
    }
    // spins: the scorer's air spin and serials (optional export)
    SvAirSpin spin{};
    bool have_spin = false;
    if (g_t.get_spin) {
        auto sf = [&] { have_spin = g_t.get_spin(g_t.rt, &spin) != 0; };
        if (!guarded(sf)) {
            g_t.get_spin = nullptr;
            have_spin = false;
            tick_log(VISE_LOG_WARN, "sv_get_air_spin faulted: spins off until restart");
        }
    }
    trick_names::ScoreIn sc;
    sc.active = active;
    sc.name = name;
    sc.flags = st.flags;
    sc.sequence_score = st.sequence_score;
    trick_names::SpinIn sp;
    if (have_spin) {
        sp.have = true;
        sp.degrees = spin.degrees;
        sp.in_air = spin.in_air != 0;
        sp.air_serial = spin.air_serial;
        sp.last_degrees = spin.last_degrees;
        sp.announce_serial = spin.announce_serial;
        sp.announce_air = spin.announce_air;
    }
    const trick_names::Step step = g_t.feed.step(now, sc, sp);
    if (step.started) {  // a new sequence: the old result panel gives way (when live display is on)
        g_t.seq_start = now;
        ++g_t.sequences;
        if (g_set.live) g_t.holding = false;
    }
    for (const trick_names::Item& it : step.announced)
        if (g_t.event_lines < kMaxEventLines) {
            ++g_t.event_lines;
            tick_log(VISE_LOG_INFO, "trick: '%s' -> '%s' (stance%s%s%s)", it.id.c_str(), it.text.c_str(),
                     (it.flags & SV_SCORE_SWITCH) ? " switch" : "", (it.flags & SV_SCORE_FAKIE) ? " fakie" : "",
                     (it.flags & (SV_SCORE_SWITCH | SV_SCORE_FAKIE)) ? "" : " natural");
        }
    for (const trick_names::Item& it : step.renamed)
        if (g_t.event_lines < kMaxEventLines) {
            ++g_t.event_lines;
            tick_log(VISE_LOG_INFO, "trick converted: '%s' -> '%s'", it.id.c_str(), it.text.c_str());
        }
    if (step.air_ended && g_t.event_lines < kMaxEventLines) {
        ++g_t.event_lines;
        tick_log(VISE_LOG_INFO, "spin: %s %d -> '%s' (rotation %s from above; tricks_spin_flip=1 swaps FS / BS)",
                 (step.air_spin > 0) != g_set.spin_flip ? "FS" : "BS", std::abs(step.air_spin),
                 step.air_item.empty() ? "?" : step.air_item.c_str(),
                 spin.raw_sign > 0 ? "counterclockwise" : "clockwise");
    }
    if (active) {
        g_t.live_score = st.sequence_score;
        g_t.live_mult = st.multiplier;
    }
    if (step.closed) {  // the sequence closed: landed (banked score) or bailed (score 0)
        const bool banked = step.banked;
        Panel r;
        r.visible = true;
        r.kind = banked ? Kind::Landed : Kind::Bailed;
        name_fields(r);
        if (banked) {
            r.score = with_commas(st.sequence_score);
            mult_fields(r, g_t.live_mult, a);
            if (st.flags & SV_SCORE_CLEAN) r.tag = Tag::Clean, r.tag_text = text_for(a, "ID_SCORING_HUD_CLEAN", "CLEAN");
            else if (st.flags & SV_SCORE_SKETCHY)
                r.tag = Tag::Sketchy, r.tag_text = text_for(a, "ID_SCORING_HUD_SKETCHY", "SKETCHY");
            ++g_t.landed;
        } else {
            r.tag = Tag::Bailed;
            r.tag_text = text_for(a, "ID_TAG_BAIL", "Bail");
            ++g_t.bailed;
        }
        if (g_set.line && st.line_score > 0.0f)
            r.line = text_for(a, "ID_SCORING_HUD_LINE", "LINE:") + " " + with_commas(st.line_score);
        g_t.result_until = now + g_set.hold_ms;
        r.fade_start = g_t.result_until;
        r.fade_end = g_t.result_until + g_set.fade_ms;
        g_t.result = r;
        g_t.holding = !r.current.empty() || banked;
        if (g_t.event_lines < kMaxEventLines) {
            ++g_t.event_lines;
            std::string before;
            for (const std::string& n : r.previous) before += (before.empty() ? "" : ", ") + n;
            tick_log(VISE_LOG_INFO,
                     "%s: '%s' (before it: %s) %s pts (last live %s, x%.2f)%s%s, %zu tricks, %.1f s, line %s, flags 0x%X",
                     banked ? "landed" : "bailed", r.current.c_str(), before.empty() ? "none" : before.c_str(),
                     banked ? r.score.c_str() : "0", with_commas(g_t.live_score).c_str(), g_t.live_mult,
                     r.tag == Tag::Clean ? " clean" : "", r.tag == Tag::Sketchy ? " sketchy" : "",
                     g_t.feed.sequence_tricks(), static_cast<double>(now - g_t.seq_start) / 1000.0,
                     with_commas(st.line_score).c_str(), st.flags);
        }
    }
    g_t.prev_active = active;

    Panel p;
    if (active && g_set.live && !g_t.feed.empty()) {
        p.visible = true;
        p.kind = Kind::Live;
        name_fields(p);
        if (st.sequence_score > 0.0f) p.score = with_commas(st.sequence_score);
        mult_fields(p, st.multiplier, a);
    } else if (g_t.holding) {
        if (now >= g_t.result.fade_end) g_t.holding = false;
        else p = g_t.result;
    }
    if (paused) p.visible = false;
    publish(p);
    if (p.visible != g_t.was_visible) {
        g_t.was_visible = p.visible;
        if (g_t.event_lines < kMaxEventLines) {
            ++g_t.event_lines;
            tick_log(VISE_LOG_INFO, "panel %s%s", p.visible ? "shown" : "hidden", paused ? " (paused)" : "");
        }
    }
}

void shutdown() {
    if (g_loader.joinable()) g_loader.join();
    drain_log();
    publish(Panel{});
}

// =================================================================================================================
// Painter (overlay thread)
// =================================================================================================================

namespace {

struct Rgb {
    float r, g, b;
};
constexpr Rgb kWhite{0.97f, 0.97f, 0.97f}, kGrey{0.62f, 0.62f, 0.66f}, kScore{1.0f, 0.84f, 0.30f},
              kClean{0.45f, 0.92f, 0.45f}, kSketchy{1.0f, 0.62f, 0.22f}, kBail{1.0f, 0.36f, 0.30f},
              kLine{0.80f, 0.82f, 0.88f}, kShadow{0.0f, 0.0f, 0.0f};

struct Canvas {
    int w = 0, h = 0;
    uint8_t* px = nullptr;  // BGRA premultiplied, top-down
    void over(int x, int y, Rgb c, float a) {
        if (x < 0 || y < 0 || x >= w || y >= h || a <= 0.0f) return;
        a = std::min(a, 1.0f);
        uint8_t* p = px + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
        const float k = 1.0f - a;
        p[0] = static_cast<uint8_t>(std::clamp(c.b * a * 255.0f + p[0] * k, 0.0f, 255.0f));
        p[1] = static_cast<uint8_t>(std::clamp(c.g * a * 255.0f + p[1] * k, 0.0f, 255.0f));
        p[2] = static_cast<uint8_t>(std::clamp(c.r * a * 255.0f + p[2] * k, 0.0f, 255.0f));
        p[3] = static_cast<uint8_t>(std::clamp(a * 255.0f + p[3] * k, 0.0f, 255.0f));
    }
    void over_pm(int x, int y, float r, float g, float b, float a) {  // premultiplied source, 0..1
        if (x < 0 || y < 0 || x >= w || y >= h || a <= 0.0f) return;
        uint8_t* p = px + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
        const float k = 1.0f - std::min(a, 1.0f);
        p[0] = static_cast<uint8_t>(std::clamp(b * 255.0f + p[0] * k, 0.0f, 255.0f));
        p[1] = static_cast<uint8_t>(std::clamp(g * 255.0f + p[1] * k, 0.0f, 255.0f));
        p[2] = static_cast<uint8_t>(std::clamp(r * 255.0f + p[2] * k, 0.0f, 255.0f));
        p[3] = static_cast<uint8_t>(std::clamp(a * 255.0f + p[3] * k, 0.0f, 255.0f));
    }
};

// Bilinear alpha sample inside the glyph box (0 outside), atlas pixel centres at +0.5.
float sample_alpha(const Font& f, const Glyph& g, float u, float v) {
    const int x0 = static_cast<int>(std::floor(u)), y0 = static_cast<int>(std::floor(v));
    const float fx = u - x0, fy = v - y0;
    auto at = [&](int x, int y) -> float {
        if (x < g.x0 || y < g.y0 || x >= g.x1 || y >= g.y1) return 0.0f;
        return f.alpha[static_cast<size_t>(y) * static_cast<size_t>(f.w) + static_cast<size_t>(x)] / 255.0f;
    };
    const float a = at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx;
    const float b = at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx;
    return a * (1 - fy) + b * fy;
}

void draw_glyph(Canvas& cv, const Font& f, const Glyph& g, float pen_x, float base_y, float s, Rgb col, float alpha) {
    const float gw = static_cast<float>(g.x1 - g.x0) * s, gh = static_cast<float>(g.y1 - g.y0) * s;
    if (gw <= 0 || gh <= 0) return;
    const float dx = pen_x + g.xo * s, dy = base_y - g.yo * s;
    const int ix0 = std::max(0, static_cast<int>(std::floor(dx)) - 1), ix1 = std::min(cv.w - 1, static_cast<int>(dx + gw) + 1);
    const int iy0 = std::max(0, static_cast<int>(std::floor(dy)) - 1), iy1 = std::min(cv.h - 1, static_cast<int>(dy + gh) + 1);
    for (int y = iy0; y <= iy1; ++y)
        for (int x = ix0; x <= ix1; ++x) {
            const float u = g.x0 + (x + 0.5f - dx) / s - 0.5f, v = g.y0 + (y + 0.5f - dy) / s - 0.5f;
            const float c = sample_alpha(f, g, u, v);
            if (c > 0.003f) cv.over(x, y, col, c * alpha);
        }
}

void draw_image(Canvas& cv, const Image& im, float x, float y, float w, float h) {
    if (im.rgba.empty() || w <= 0 || h <= 0) return;
    const int ix0 = std::max(0, static_cast<int>(std::floor(x))), ix1 = std::min(cv.w - 1, static_cast<int>(x + w));
    const int iy0 = std::max(0, static_cast<int>(std::floor(y))), iy1 = std::min(cv.h - 1, static_cast<int>(y + h));
    const float sx = im.w / w, sy = im.h / h;
    for (int py = iy0; py <= iy1; ++py)
        for (int pxl = ix0; pxl <= ix1; ++pxl) {
            const float u = (pxl + 0.5f - x) * sx - 0.5f, v = (py + 0.5f - y) * sy - 0.5f;
            const int x0 = static_cast<int>(std::floor(u)), y0 = static_cast<int>(std::floor(v));
            const float fx = u - x0, fy = v - y0;
            float acc[4] = {0, 0, 0, 0};
            for (int k = 0; k < 4; ++k) {
                const int tx = std::clamp(x0 + (k & 1), 0, im.w - 1), ty = std::clamp(y0 + (k >> 1), 0, im.h - 1);
                const float wgt = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
                const uint8_t* t = im.rgba.data() + (static_cast<size_t>(ty) * static_cast<size_t>(im.w) + static_cast<size_t>(tx)) * 4u;
                const float al = t[3] / 255.0f;
                acc[0] += t[0] / 255.0f * al * wgt;
                acc[1] += t[1] / 255.0f * al * wgt;
                acc[2] += t[2] / 255.0f * al * wgt;
                acc[3] += al * wgt;
            }
            if (acc[3] > 0.003f) cv.over_pm(pxl, py, acc[0], acc[1], acc[2], acc[3]);
        }
}

struct Run {
    std::string text;
    Rgb col{};
    float gs = 1;    // glyph scale (native font px -> screen px)
    int badge = 0;   // 2 / 3: image instead of text
    float alpha = 1; // opacity (the earlier tricks recede, as in Skate's movie)
};
struct Row {
    std::vector<Run> runs;
    float gs = 1;
};

}  // namespace

struct Painter::Impl {
    HDC screen = nullptr, dc = nullptr, mask_dc = nullptr;
    HBITMAP bmp = nullptr, mask_bmp = nullptr;
    HGDIOBJ old = nullptr, mask_old = nullptr, font_old = nullptr;
    uint8_t* bits = nullptr;
    uint8_t* mask_bits = nullptr;
    int w = 0, h = 0;
    HFONT font = nullptr;
    int font_px = 0;
    // cache
    uint64_t drawn_serial = ~0ull;
    int drawn_ch = -1, drawn_cw = -1;
    const Assets* drawn_assets = nullptr;
    POINT pos{};
    SIZE size{};
    bool have = false;
    uint32_t logged = 0;
    bool failed_logged = false;

    bool init() {
        if (dc) return true;
        screen = GetDC(nullptr);
        if (!screen) return false;
        dc = CreateCompatibleDC(screen);
        mask_dc = CreateCompatibleDC(screen);
        return dc && mask_dc;
    }
    static HBITMAP dib(HDC d, int bw, int bh, uint8_t*& out) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = bw;
        bi.bmiHeader.biHeight = -bh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* p = nullptr;
        HBITMAP b = CreateDIBSection(d, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
        out = static_cast<uint8_t*>(p);
        return b;
    }
    void free_bitmaps() {
        if (dc && old) SelectObject(dc, old);
        if (mask_dc && mask_old) SelectObject(mask_dc, mask_old);
        old = mask_old = nullptr;
        if (bmp) DeleteObject(bmp);
        if (mask_bmp) DeleteObject(mask_bmp);
        bmp = mask_bmp = nullptr;
        bits = mask_bits = nullptr;
        w = h = 0;
    }
    bool ensure(int nw, int nh) {
        if (bmp && w == nw && h == nh) return true;
        free_bitmaps();
        bmp = dib(dc, nw, nh, bits);
        mask_bmp = dib(mask_dc, nw, nh, mask_bits);
        if (!bmp || !mask_bmp || !bits || !mask_bits) return free_bitmaps(), false;
        old = SelectObject(dc, bmp);
        mask_old = SelectObject(mask_dc, mask_bmp);
        w = nw;
        h = nh;
        return true;
    }
    bool ensure_font(int px) {
        if (font && font_px == px) return true;
        HFONT f = CreateFontW(-px, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        if (!f) return false;
        HGDIOBJ o = SelectObject(mask_dc, f);
        if (!font_old) font_old = o;
        if (font) DeleteObject(font);
        font = f;
        font_px = px;
        return true;
    }
    void release() {
        free_bitmaps();
        if (mask_dc && font_old) SelectObject(mask_dc, font_old);
        font_old = nullptr;
        if (font) DeleteObject(font), font = nullptr;
        if (dc) DeleteDC(dc), dc = nullptr;
        if (mask_dc) DeleteDC(mask_dc), mask_dc = nullptr;
        if (screen) ReleaseDC(nullptr, screen), screen = nullptr;
        have = false;
        drawn_serial = ~0ull;
    }

    // ---- text metrics: Skate font (native px * gs) or GDI fallback ----
    static int gdi_px(float gs) { return std::max(8, static_cast<int>(std::lround(36.0f * gs))); }
    float text_w(const Assets* a, const std::string& t, float gs) {
        if (a && a->fonts_ok) {
            float x = 0;
            for (size_t i = 0; i < t.size();) {
                const Glyph* g = a->heavy.find(next_cp(t, i));
                if (!g) g = a->heavy.find('?');
                if (g) x += g->adv * gs;
            }
            return x;
        }
        if (!ensure_font(gdi_px(gs))) return 0;
        const std::wstring wt = widen(t);
        SIZE sz{};
        GetTextExtentPoint32W(mask_dc, wt.c_str(), static_cast<int>(wt.size()), &sz);
        return static_cast<float>(sz.cx);
    }
    static float row_h(float gs) { return 44.0f * gs; }       // Ascent 37 + Descent 6 (+1)
    static float baseline(float gs) { return 36.0f * gs; }    // from the row top
    static float badge_w(float gs) { return 52.0f * gs; }
    float run_w(const Assets* a, const Run& r) { return r.badge ? badge_w(r.gs) : text_w(a, r.text, r.gs); }
    float row_w(const Assets* a, const Row& row) {
        float x = 0;
        for (size_t i = 0; i < row.runs.size(); ++i) x += (i ? 12.0f * row.gs : 0.0f) + run_w(a, row.runs[i]);
        return x;
    }

    std::vector<Row> layout(const Assets* a, const Panel& p, float k, float max_w) {
        std::vector<Row> rows;
        // Skate's trickdisplay movie: the current trick big (slot "0", scale 1.45), the one before it smaller and dimmer
        // ("0-1": scale 1.0, alpha 0.7), the one before that dimmer still ("1-2": alpha 0.45). Never one joined string.
        const float g_name = 0.80f * k, g_prev = g_name / 1.45f, g_score = 0.95f * k, g_small = 0.58f * k;
        const Rgb name_col = p.kind == Kind::Bailed ? kGrey : kWhite;
        // the current trick, wrapped at spaces: two rows at most, the second ends in "..." when the name goes on
        if (!p.current.empty()) {
            std::vector<std::string> words, lines;
            std::string word;
            for (size_t i = 0; i <= p.current.size(); ++i) {
                const char c = i < p.current.size() ? p.current[i] : ' ';
                if (c != ' ') word.push_back(c);
                else if (!word.empty()) words.push_back(std::move(word)), word.clear();
            }
            size_t second = words.size();  // index of the first word on the second row
            for (size_t i = 0; i < words.size(); ++i) {
                if (lines.empty()) {
                    lines.push_back(words[i]);
                    continue;
                }
                const std::string cand = lines.back() + " " + words[i];
                if (text_w(a, cand, g_name) > max_w) {
                    if (lines.size() == 1) second = i;
                    lines.push_back(words[i]);
                } else {
                    lines.back() = cand;
                }
            }
            if (lines.size() > 2) {
                size_t end = words.size();  // words [second, end) on the second row, then "..."
                std::string row;
                for (;;) {
                    row.clear();
                    for (size_t i = second; i < end; ++i) row += (row.empty() ? "" : " ") + words[i];
                    if (end <= second + 1 || text_w(a, row + "...", g_name) <= max_w) break;
                    --end;
                }
                lines.resize(2);
                lines[1] = row + "...";
            }
            for (const std::string& t : lines) {
                Row r;
                r.gs = g_name;
                r.runs.push_back({t, name_col, g_name, 0, 1.0f});
                rows.push_back(std::move(r));
            }
        }
        // the tricks before it, newest first (Skate's slots "0-1" and "1-2")
        for (size_t i = 0; i < p.previous.size() && i < trick_names::Feed::kShownPrevious; ++i) {
            Row r;
            r.gs = g_prev;
            r.runs.push_back({p.previous[i], name_col, g_prev, 0, i == 0 ? 0.70f : 0.45f});
            rows.push_back(std::move(r));
        }
        // score, multiplier, tag
        Row sr;
        sr.gs = g_score;
        if (!p.score.empty()) sr.runs.push_back({p.score, kScore, g_score, 0});
        if (p.badge) sr.runs.push_back({"", kWhite, g_score, p.badge});
        if (!p.mult.empty()) sr.runs.push_back({p.mult, kScore, g_score * 0.8f, 0});
        if (p.tag != Tag::None)
            sr.runs.push_back({p.tag_text,
                               p.tag == Tag::Clean ? kClean : p.tag == Tag::Sketchy ? kSketchy : kBail, g_small, 0});
        if (!sr.runs.empty()) rows.push_back(std::move(sr));
        if (!p.line.empty()) {
            Row lr;
            lr.gs = g_small;
            lr.runs.push_back({p.line, kLine, g_small, 0});
            rows.push_back(std::move(lr));
        }
        return rows;
    }

    void draw_text(Canvas& cv, const Assets* a, const Run& r, float x, float row_top, float row_gs) {
        // smaller runs share the row's baseline
        const float base = row_top + baseline(row_gs);
        if (a && a->fonts_ok) {
            float pen = x;
            for (size_t i = 0; i < r.text.size();) {
                const uint32_t cp = next_cp(r.text, i);
                const Glyph* g = a->heavy.find(cp);
                if (!g) g = a->heavy.find('?');
                if (!g) continue;
                if (const Glyph* sg = a->shadow.find(cp)) draw_glyph(cv, a->shadow, *sg, pen, base, r.gs, kShadow, 0.85f * r.alpha);
                draw_glyph(cv, a->heavy, *g, pen, base, r.gs, r.col, r.alpha);
                pen += g->adv * r.gs;
            }
            return;
        }
        // GDI fallback: white mask text, composited with a 2 px dark offset shadow, then the colour
        if (!ensure_font(gdi_px(r.gs))) return;
        TEXTMETRICW tm{};
        GetTextMetricsW(mask_dc, &tm);
        const std::wstring wt = widen(r.text);
        SIZE sz{};
        GetTextExtentPoint32W(mask_dc, wt.c_str(), static_cast<int>(wt.size()), &sz);
        const int tx = static_cast<int>(std::lround(x)), ty = static_cast<int>(std::lround(base - tm.tmAscent));
        const int x0 = std::max(0, tx), y0 = std::max(0, ty);
        const int x1 = std::min(cv.w, tx + static_cast<int>(sz.cx) + 1), y1 = std::min(cv.h, ty + static_cast<int>(sz.cy) + 1);
        for (int y = y0; y < y1; ++y)
            std::memset(mask_bits + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x0)) * 4u, 0,
                        static_cast<size_t>(std::max(0, x1 - x0)) * 4u);
        SetBkMode(mask_dc, TRANSPARENT);
        SetTextColor(mask_dc, RGB(255, 255, 255));
        TextOutW(mask_dc, tx, ty, wt.c_str(), static_cast<int>(wt.size()));
        GdiFlush();
        const int off = std::max(1, static_cast<int>(std::lround(2.0f * r.gs)));
        for (int pass = 0; pass < 2; ++pass)
            for (int y = y0; y < y1; ++y)
                for (int xx = x0; xx < x1; ++xx) {
                    const uint8_t* m = mask_bits + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(xx)) * 4u;
                    const uint8_t c = std::max({m[0], m[1], m[2]});
                    if (!c) continue;
                    if (pass == 0) cv.over(xx + off, y + off, kShadow, 0.8f * r.alpha * c / 255.0f);
                    else cv.over(xx, y, r.col, r.alpha * c / 255.0f);
                }
    }

    bool paint(const Assets* a, const Panel& p, int cw, int ch) {
        const float k = std::clamp(g_set.scale * static_cast<float>(ch) / 1080.0f, 0.3f, 4.0f);
        const float max_w = std::max(220.0f * k, 0.30f * static_cast<float>(cw));
        const std::vector<Row> rows = layout(a, p, k, max_w);
        if (rows.empty()) return false;
        const float pad = 8.0f * k;
        float tw = 0, th = 0;
        for (const Row& r : rows) tw = std::max(tw, row_w(a, r)), th += row_h(r.gs);
        const int nw = std::max(8, static_cast<int>(std::ceil(tw + pad * 2)));
        const int nh = std::max(8, static_cast<int>(std::ceil(th + pad * 2)));
        if (!ensure(nw, nh)) return false;
        std::memset(bits, 0, static_cast<size_t>(nw) * static_cast<size_t>(nh) * 4u);
        Canvas cv{nw, nh, bits};
        float y = pad;
        for (const Row& r : rows) {
            float x = pad;
            for (size_t i = 0; i < r.runs.size(); ++i) {
                const Run& run = r.runs[i];
                if (i) x += 12.0f * r.gs;
                if (run.badge && a) {
                    const float bw = badge_w(r.gs), bh = row_h(r.gs) * 1.25f;
                    draw_image(cv, run.badge == 2 ? a->x2 : a->x3, x - bw * 0.12f, y + row_h(r.gs) * 0.5f - bh * 0.5f,
                               bh, bh);
                } else {
                    draw_text(cv, a, run, x, y, r.gs);
                }
                x += run_w(a, run);
            }
            y += row_h(r.gs);
        }
        GdiFlush();
        size = {nw, nh};
        // bottom-left anchor, kept inside the client area
        pos.x = std::clamp<LONG>(static_cast<LONG>(std::lround(g_set.x * cw)), 0, std::max<LONG>(0, cw - nw));
        pos.y = std::clamp<LONG>(static_cast<LONG>(std::lround(g_set.y * ch)) - nh, 0, std::max<LONG>(0, ch - nh));
        return true;
    }
};

Painter::Painter() : p_(new Impl) {}
Painter::~Painter() {
    release();
    delete p_;
}
void Painter::release() {
    if (p_) p_->release();
}

bool Painter::frame(int cw, int ch, PaintOut& out) {
    out = PaintOut{};
    if (cw > 0 && ch > 0) g_client_w.store(cw), g_client_h.store(ch);
    if (!g_on.load() || cw < 64 || ch < 64) return false;
    Panel p;
    uint64_t serial = 0;
    ULONGLONG pub = 0;
    {
        std::lock_guard<std::mutex> lk(g_sh.mx);
        p = g_sh.panel;
        serial = g_sh.serial;
        pub = g_sh.pub_ms;
    }
    const ULONGLONG now = GetTickCount64();
    if (!p.visible || now - pub > kStaleMs) return false;
    float alpha = 1.0f;
    if (p.fade_end > p.fade_start && now >= p.fade_start) {
        if (now >= p.fade_end) return false;
        alpha = 1.0f - static_cast<float>(now - p.fade_start) / static_cast<float>(p.fade_end - p.fade_start);
    }
    const std::shared_ptr<const Assets> as = assets();
    Impl& m = *p_;
    if (!m.init()) {
        if (!m.failed_logged) m.failed_logged = true, queue_log("painter: GDI DCs failed (error %lu)", GetLastError());
        return false;
    }
    const bool dirty = !m.have || serial != m.drawn_serial || ch != m.drawn_ch || cw != m.drawn_cw || as.get() != m.drawn_assets;
    if (dirty) {
        if (!m.paint(as.get(), p, cw, ch)) {
            m.have = false;
            return false;
        }
        m.have = true;
        m.drawn_serial = serial;
        m.drawn_ch = ch;
        m.drawn_cw = cw;
        m.drawn_assets = as.get();
        if (m.logged < 5) {
            ++m.logged;
            queue_log("painter: %ld x %ld px at (%ld, %ld) in a %d x %d client, font %s", m.size.cx, m.size.cy, m.pos.x,
                      m.pos.y, cw, ch, as && as->fonts_ok ? "skate" : "gdi");
        }
    }
    out.visible = true;
    out.repainted = dirty;
    out.pos = m.pos;
    out.size = m.size;
    out.dc = m.dc;
    out.alpha = static_cast<BYTE>(std::clamp(alpha * 255.0f, 0.0f, 255.0f));
    return true;
}

}  // namespace trick_hud
