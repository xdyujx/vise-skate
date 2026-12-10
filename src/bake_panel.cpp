// vise-skate: bake progress panel. See bake_panel.hpp and PORT.md section 23.

#include "bake_panel.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <vector>

#pragma comment(lib, "gdi32.lib")

namespace bake_panel {
namespace {

constexpr ULONGLONG kStaleMs = 1500;  // no running() for this long while "running" -> hidden (tick stalled / loading)
constexpr ULONGLONG kFadeMs = 700;

struct Snap {
    bool running = false;
    int result_kind = 0;  // 0 none
    char what[112] = {};
    char detail[16] = {};
    char phase[48] = {};
    char result[128] = {};
    float progress = 0;
    uint64_t done = 0, total = 0;
    double elapsed = 0, eta = -1;
    ULONGLONG pub_ms = 0, result_ms = 0;
};

struct Shared {
    std::mutex mx;
    Snap snap;
    uint64_t serial = 0;
    std::mutex log_mx;
    std::vector<std::string> logs;
} g_sh;

struct Cfg {
    const vise_host_api_v1* host = nullptr;
    std::atomic<bool> on{true};
    float x = 0.985f, y = 0.04f, scale = 1.0f;
    ULONGLONG hold_ms = 4000;
} g_cfg;

void queue_log(const char* fmt, ...) {
    char buf[384];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lk(g_sh.log_mx);
    if (g_sh.logs.size() < 50) g_sh.logs.emplace_back(buf);
}

float ini_f(const std::wstring& ini, const wchar_t* key, float def, float lo, float hi) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", key, L"", buf, 64, ini.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double d = std::wcstod(buf, &end);
    if (end == buf || !std::isfinite(d)) return def;
    return std::clamp(static_cast<float>(d), lo, hi);
}

std::wstring widen(const char* s) {
    wchar_t buf[160] = {};
    MultiByteToWideChar(CP_UTF8, 0, s, -1, buf, static_cast<int>(std::size(buf)) - 1);
    return buf;
}

std::string fmt_secs(double s) {
    char b[32];
    if (s < 0 || !std::isfinite(s)) return "?";
    if (s < 60) std::snprintf(b, sizeof(b), "%.0f s", s);
    else std::snprintf(b, sizeof(b), "%d min %02d s", static_cast<int>(s) / 60, static_cast<int>(s) % 60);
    return b;
}

std::string fmt_count(uint64_t v) {
    char raw[32];
    std::snprintf(raw, sizeof(raw), "%llu", static_cast<unsigned long long>(v));
    std::string out;
    const int n = static_cast<int>(std::strlen(raw));
    for (int i = 0; i < n; ++i) {
        out.push_back(raw[i]);
        if ((n - i - 1) % 3 == 0 && i != n - 1) out.push_back(',');
    }
    return out;
}

struct Rgb {
    float r, g, b;
};
constexpr Rgb kPanel{0.06f, 0.06f, 0.08f}, kText{0.96f, 0.96f, 0.96f}, kDim{0.70f, 0.70f, 0.74f},
              kTrack{0.30f, 0.30f, 0.34f}, kBar{0.30f, 0.80f, 1.0f}, kGood{0.45f, 0.92f, 0.45f},
              kWarn{1.0f, 0.78f, 0.18f}, kBad{1.0f, 0.45f, 0.35f};

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    g_cfg.host = host;
    g_cfg.on.store(ini_f(ini, L"bake_panel", 1.0f, 0.0f, 1.0f) != 0.0f);
    g_cfg.x = ini_f(ini, L"bake_panel_x", 0.985f, 0.0f, 1.0f);
    g_cfg.y = ini_f(ini, L"bake_panel_y", 0.04f, 0.0f, 1.0f);
    g_cfg.scale = ini_f(ini, L"bake_panel_scale", 1.0f, 0.3f, 4.0f);
    g_cfg.hold_ms = static_cast<ULONGLONG>(ini_f(ini, L"bake_panel_hold_ms", 4000.0f, 500.0f, 60000.0f));
    if (host)
        vise::Host(host).log(VISE_LOG_INFO,
                             std::string("[skate] bake: panel ") + (g_cfg.on.load() ? "ON" : "off") +
                                 " (top-right; needs legend=overlay and a borderless / windowed game)");
}

bool enabled() { return g_cfg.on.load(); }

void running(const char* what, const char* detail, const char* phase, float progress, uint64_t done, uint64_t total,
             double elapsed_s, double eta_s) {
    std::lock_guard<std::mutex> lk(g_sh.mx);
    Snap& s = g_sh.snap;
    s.running = true;
    s.result_kind = 0;
    std::snprintf(s.what, sizeof(s.what), "%s", what ? what : "");
    std::snprintf(s.detail, sizeof(s.detail), "%s", detail ? detail : "");
    std::snprintf(s.phase, sizeof(s.phase), "%s", phase ? phase : "");
    s.progress = std::clamp(progress, 0.0f, 1.0f);
    s.done = done;
    s.total = total;
    s.elapsed = elapsed_s;
    s.eta = eta_s;
    s.pub_ms = GetTickCount64();
    ++g_sh.serial;
}

void result(int kind, const char* text, const char* what, const char* detail) {
    std::lock_guard<std::mutex> lk(g_sh.mx);
    Snap& s = g_sh.snap;
    if (what) {
        std::snprintf(s.what, sizeof(s.what), "%s", what);
        std::snprintf(s.detail, sizeof(s.detail), "%s", detail ? detail : "");
    }
    s.running = false;
    s.result_kind = kind;
    std::snprintf(s.result, sizeof(s.result), "%s", text ? text : "");
    s.progress = kind == 1 ? 1.0f : s.progress;
    s.result_ms = s.pub_ms = GetTickCount64();
    ++g_sh.serial;
}

void drain_log() {
    std::vector<std::string> v;
    {
        std::lock_guard<std::mutex> lk(g_sh.log_mx);
        v.swap(g_sh.logs);
    }
    if (!g_cfg.host) return;
    for (const auto& l : v) vise::Host(g_cfg.host).log(VISE_LOG_INFO, "[skate] bake: panel: " + l);
}

// ------------------------------------------------------------------------------------------------------------------
// overlay thread
// ------------------------------------------------------------------------------------------------------------------

struct Painter::Impl {
    HDC screen = nullptr, dc = nullptr, mdc = nullptr;
    HBITMAP bmp = nullptr, mbmp = nullptr;
    HGDIOBJ old = nullptr, mold = nullptr, fold = nullptr;
    uint8_t* px = nullptr;
    uint8_t* mpx = nullptr;
    int w = 0, h = 0;
    HFONT fonts[3] = {};
    int font_px[3] = {};
    bool inited = false, failed = false;
    uint64_t drawn_serial = ~0ull;
    int drawn_cw = 0, drawn_ch = 0;
    ULONGLONG drawn_sec = 0;
    POINT pos{};
    SIZE size{};
    int logged = 0;

    bool init() {
        if (inited) return !failed;
        inited = true;
        screen = GetDC(nullptr);
        dc = screen ? CreateCompatibleDC(screen) : nullptr;
        mdc = screen ? CreateCompatibleDC(screen) : nullptr;
        failed = !dc || !mdc;
        if (failed) queue_log("painter: GDI DCs failed (error %lu)", GetLastError());
        return !failed;
    }
    void free_bmp() {
        if (dc && old) SelectObject(dc, old);
        if (mdc && mold) SelectObject(mdc, mold);
        old = mold = nullptr;
        if (bmp) DeleteObject(bmp);
        if (mbmp) DeleteObject(mbmp);
        bmp = mbmp = nullptr;
        px = mpx = nullptr;
        w = h = 0;
    }
    void release() {
        free_bmp();
        if (mdc && fold) SelectObject(mdc, fold);
        fold = nullptr;
        for (HFONT& f : fonts)
            if (f) DeleteObject(f), f = nullptr;
        if (dc) DeleteDC(dc), dc = nullptr;
        if (mdc) DeleteDC(mdc), mdc = nullptr;
        if (screen) ReleaseDC(nullptr, screen), screen = nullptr;
        inited = false;
        failed = false;
    }
    static HBITMAP dib(HDC d, int bw, int bh, uint8_t*& bits) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = bw;
        bi.bmiHeader.biHeight = -bh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* p = nullptr;
        HBITMAP b = CreateDIBSection(d, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
        bits = static_cast<uint8_t*>(p);
        return b;
    }
    bool ensure(int nw, int nh) {
        if (bmp && w == nw && h == nh) return true;
        free_bmp();
        bmp = dib(dc, nw, nh, px);
        mbmp = dib(mdc, nw, nh, mpx);
        if (!bmp || !mbmp || !px || !mpx) return free_bmp(), false;
        old = SelectObject(dc, bmp);
        mold = SelectObject(mdc, mbmp);
        w = nw;
        h = nh;
        return true;
    }
    bool font(int i, int fpx, bool bold) {
        if (fonts[i] && font_px[i] == fpx) return true;
        HFONT f = CreateFontW(-fpx, 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        if (!f) return false;
        if (fonts[i]) DeleteObject(fonts[i]);
        fonts[i] = f;
        font_px[i] = fpx;
        return true;
    }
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
    void rrect(float x0, float y0, float x1, float y1, float rad, Rgb c, float alpha) {
        if (x1 <= x0 || y1 <= y0) return;
        rad = std::min({rad, (x1 - x0) * 0.5f, (y1 - y0) * 0.5f});
        const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
        const float hx = (x1 - x0) * 0.5f - rad, hy = (y1 - y0) * 0.5f - rad;
        const int ix0 = std::max(0, static_cast<int>(std::floor(x0)) - 1), ix1 = std::min(w - 1, static_cast<int>(x1) + 1);
        const int iy0 = std::max(0, static_cast<int>(std::floor(y0)) - 1), iy1 = std::min(h - 1, static_cast<int>(y1) + 1);
        for (int y = iy0; y <= iy1; ++y)
            for (int x = ix0; x <= ix1; ++x) {
                const float qx = std::fabs(x + 0.5f - cx) - hx, qy = std::fabs(y + 0.5f - cy) - hy;
                const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
                const float d = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - rad;
                const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                if (cov > 0.0f) over(x, y, c, cov * alpha);
            }
    }
    // One text line in colour c: drawn white into the mask rows [y, y + lh), composited, mask rows cleared.
    void text(int fi, float x, float y, int lh, const std::string& s, Rgb c, bool right_align = false, float right = 0) {
        SelectObject(mdc, fonts[fi]);
        const std::wstring t = widen(s.c_str());
        int tx = static_cast<int>(std::lround(x));
        if (right_align) {
            SIZE sz{};
            GetTextExtentPoint32W(mdc, t.c_str(), static_cast<int>(t.size()), &sz);
            tx = static_cast<int>(std::lround(right)) - sz.cx;
        }
        const int y0 = std::max(0, static_cast<int>(y)), y1 = std::min(h, static_cast<int>(y) + lh);
        if (y1 <= y0) return;
        std::memset(mpx + static_cast<size_t>(y0) * w * 4u, 0, static_cast<size_t>(y1 - y0) * w * 4u);
        TextOutW(mdc, tx, static_cast<int>(y), t.c_str(), static_cast<int>(t.size()));
        GdiFlush();
        for (int yy = y0; yy < y1; ++yy)
            for (int xx = 0; xx < w; ++xx) {
                const uint8_t* m = mpx + (static_cast<size_t>(yy) * w + xx) * 4u;
                const uint8_t cov = std::max({m[0], m[1], m[2]});
                if (cov) over(xx, yy, c, cov / 255.0f);
            }
    }
    bool paint(const Snap& s, int cw, int ch, ULONGLONG now) {
        const float sc = std::clamp(g_cfg.scale * static_cast<float>(ch) / 1080.0f, 0.4f, 4.0f);
        const int pw = static_cast<int>(std::lround(380 * sc));
        const float pad = 10 * sc;
        const int f0 = std::max(9, static_cast<int>(std::lround(16 * sc))), f1 = std::max(8, static_cast<int>(std::lround(14 * sc))),
                  f2 = std::max(8, static_cast<int>(std::lround(12 * sc)));
        if (!font(0, f0, true) || !font(1, f1, false) || !font(2, f2, false)) return false;
        const int l0 = static_cast<int>(f0 * 1.35f), l1 = static_cast<int>(f1 * 1.35f), l2 = static_cast<int>(f2 * 1.35f);
        const bool res = !s.running && s.result_kind != 0;
        const int bar_h = static_cast<int>(std::lround(12 * sc));
        int ph = static_cast<int>(pad * 2) + l0;
        if (res) ph += l0;
        else ph += bar_h + static_cast<int>(6 * sc) + l1 * 2 + l2;
        if (!ensure(pw, ph)) return false;
        std::memset(px, 0, static_cast<size_t>(pw) * ph * 4u);
        std::memset(mpx, 0, static_cast<size_t>(pw) * ph * 4u);
        SetBkMode(mdc, TRANSPARENT);
        SetTextColor(mdc, RGB(255, 255, 255));
        if (!fold) fold = SelectObject(mdc, fonts[0]);
        rrect(0.5f, 0.5f, pw - 0.5f, ph - 0.5f, 8 * sc, kPanel, 0.80f);
        float y = pad;
        std::string title = std::string(res ? "Bake: " : "Baking: ") + s.what;
        if (s.detail[0]) title += std::string(" (") + s.detail + ")";
        text(0, pad, y, l0, title, kText);
        y += l0;
        if (res) {
            const Rgb c = s.result_kind == 1 ? kGood : s.result_kind == 2 ? kWarn : kBad;
            text(0, pad, y, l0, s.result, c);
        } else {
            y += 2 * sc;
            const float bx0 = pad, bx1 = pw - pad - 48 * sc;
            rrect(bx0, y, bx1, y + bar_h, 3 * sc, kTrack, 0.95f);
            if (s.progress > 0.0f) rrect(bx0, y, bx0 + (bx1 - bx0) * s.progress, y + bar_h, 3 * sc, kBar, 1.0f);
            char pc[16];
            std::snprintf(pc, sizeof(pc), "%.0f %%", s.progress * 100.0f);
            text(1, 0, y + bar_h * 0.5f - l1 * 0.5f, l1, pc, kText, true, pw - pad);
            y += bar_h + 4 * sc;
            std::string ln = std::string("Phase: ") + s.phase;
            if (s.total) ln += "   " + fmt_count(s.done) + " / " + fmt_count(s.total) + " probes";
            text(1, pad, y, l1, ln, kText);
            y += l1;
            text(1, pad, y, l1, "Elapsed " + fmt_secs(s.elapsed) + "   ETA " + (s.eta < 0 ? std::string("?") : fmt_secs(s.eta)),
                 kText);
            y += l1;
            text(2, pad, y, l2, "Cancel: Skate: bake > Cancel bake. Stand still.", kDim);
        }
        GdiFlush();
        size = {pw, ph};
        pos.x = static_cast<LONG>(std::lround(g_cfg.x * cw)) - pw;
        pos.y = static_cast<LONG>(std::lround(g_cfg.y * ch));
        pos.x = std::clamp<LONG>(pos.x, 0, std::max<LONG>(0, cw - pw));
        pos.y = std::clamp<LONG>(pos.y, 0, std::max<LONG>(0, ch - ph));
        (void)now;
        return true;
    }
};

Painter::Painter() : p_(new Impl) {}
Painter::~Painter() {
    p_->release();
    delete p_;
}
void Painter::release() { p_->release(); }

bool Painter::frame(int cw, int ch, PaintOut& out) {
    out = PaintOut{};
    if (!g_cfg.on.load() || cw < 64 || ch < 64) return false;
    Snap s;
    uint64_t serial = 0;
    {
        std::lock_guard<std::mutex> lk(g_sh.mx);
        s = g_sh.snap;
        serial = g_sh.serial;
    }
    const ULONGLONG now = GetTickCount64();
    float alpha = 1.0f;
    if (s.running) {
        if (now - s.pub_ms > kStaleMs) return false;
    } else if (s.result_kind) {
        const ULONGLONG age = now - s.result_ms;
        if (age >= g_cfg.hold_ms + kFadeMs) return false;
        if (age > g_cfg.hold_ms) alpha = 1.0f - static_cast<float>(age - g_cfg.hold_ms) / static_cast<float>(kFadeMs);
    } else {
        return false;
    }
    Impl& m = *p_;
    if (!m.init()) return false;
    const bool dirty = serial != m.drawn_serial || cw != m.drawn_cw || ch != m.drawn_ch;
    if (dirty) {
        if (!m.paint(s, cw, ch, now)) {
            m.drawn_serial = ~0ull;
            return false;
        }
        m.drawn_serial = serial;
        m.drawn_cw = cw;
        m.drawn_ch = ch;
        if (m.logged < 3) {
            ++m.logged;
            queue_log("%ld x %ld px at (%ld, %ld) in a %d x %d client", m.size.cx, m.size.cy, m.pos.x, m.pos.y, cw, ch);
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

}  // namespace bake_panel
