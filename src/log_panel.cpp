// vise-skate: in-game log panel (see log_panel.hpp). 2026-12-08.
#include "log_panel.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iterator>
#include <mutex>
#include <vector>

#pragma comment(lib, "gdi32.lib")

namespace log_panel {
namespace {

struct Cfg {
    const vise_host_api_v1* host = nullptr;
    std::atomic<bool> on{false};
    int lines = 14;
    float x = 0.99f, y = 0.97f, scale = 1.0f, width = 0.42f, opacity = 0.5f;  // x / y: right / bottom edge
    std::string filter = "[skate]";
    std::wstring path;
} g_cfg;

std::mutex g_log_mx;
std::vector<std::string> g_logs;

void queue_log(const char* fmt, ...) {
    char buf[384];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lk(g_log_mx);
    if (g_logs.size() < 20) g_logs.emplace_back(buf);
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

std::wstring widen(const std::string& s) {
    wchar_t buf[512] = {};
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, buf, static_cast<int>(std::size(buf)) - 1);
    return buf;
}

struct Rgb {
    float r, g, b;
};
constexpr Rgb kPanel{0.05f, 0.05f, 0.07f}, kText{0.92f, 0.92f, 0.92f}, kDim{0.65f, 0.65f, 0.70f},
              kWarn{1.0f, 0.78f, 0.18f}, kBad{1.0f, 0.45f, 0.35f};

struct Line {
    std::string text;
    int level = 0;  // 0 info, 1 warn, 2 error
};

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    g_cfg.host = host;
    g_cfg.on.store(ini_f(ini, L"log_panel", 0.0f, 0.0f, 1.0f) != 0.0f);
    g_cfg.lines = static_cast<int>(ini_f(ini, L"log_panel_lines", 14.0f, 3.0f, 40.0f));
    g_cfg.x = ini_f(ini, L"log_panel_x", 0.99f, 0.0f, 1.0f);
    g_cfg.y = ini_f(ini, L"log_panel_y", 0.97f, 0.0f, 1.0f);
    g_cfg.opacity = ini_f(ini, L"log_panel_opacity", 0.5f, 0.1f, 1.0f);
    g_cfg.scale = ini_f(ini, L"log_panel_scale", 1.0f, 0.3f, 4.0f);
    g_cfg.width = ini_f(ini, L"log_panel_width", 0.42f, 0.1f, 1.0f);
    wchar_t f[128] = {};
    if (GetPrivateProfileStringW(L"skate", L"log_panel_filter", L"[skate]", f, 128, ini.c_str()) >= 0) {
        char nf[256] = {};
        WideCharToMultiByte(CP_UTF8, 0, f, -1, nf, static_cast<int>(sizeof(nf)) - 1, nullptr, nullptr);
        g_cfg.filter = nf;
    }
    // ini: <bin>\plugins\vise-skate.ini -> log: <bin>\vise.log
    std::wstring dir = ini.substr(0, ini.find_last_of(L"\\/"));
    const size_t cut = dir.find_last_of(L"\\/");
    g_cfg.path = (cut == std::wstring::npos ? dir : dir.substr(0, cut)) + L"\\vise.log";
    queue_log("log panel: %s, %d lines, filter '%s', file %ls", g_cfg.on.load() ? "on" : "off", g_cfg.lines,
              g_cfg.filter.c_str(), g_cfg.path.c_str());
}

bool enabled() { return g_cfg.on.load(); }
void set_enabled(bool on) {
    g_cfg.on.store(on);
    queue_log("log panel %s (menu)", on ? "on" : "off");
}
void VISE_CALL menu_toggle(void*, int32_t on) { set_enabled(on != 0); }

void drain_log() {
    std::vector<std::string> v;
    {
        std::lock_guard<std::mutex> lk(g_log_mx);
        v.swap(g_logs);
    }
    if (!g_cfg.host) return;
    for (const auto& l : v) vise::Host(g_cfg.host).log(VISE_LOG_INFO, "[skate] " + l);
}

// ------------------------------------------------------------------------------------------------------------------
// overlay thread
// ------------------------------------------------------------------------------------------------------------------

struct Painter::Impl {
    // ---- file tail ----
    uint64_t offset = 0;
    bool opened_once = false;
    std::string partial;
    std::deque<Line> lines;
    uint64_t serial = 0, drawn_serial = ~0ull;
    ULONGLONG next_poll = 0;
    // ---- GDI ----
    HDC screen = nullptr, dc = nullptr, mdc = nullptr;
    HBITMAP bmp = nullptr, mbmp = nullptr;
    HGDIOBJ old = nullptr, mold = nullptr, fold = nullptr;
    uint8_t* px = nullptr;
    uint8_t* mpx = nullptr;
    int w = 0, h = 0;
    HFONT font_h = nullptr;
    int font_px = 0;
    bool inited = false, failed = false;
    int drawn_cw = 0, drawn_ch = 0;
    POINT pos{};
    SIZE size{};

    void add_line(const std::string& raw) {
        if (raw.empty()) return;
        if (!g_cfg.filter.empty() && raw.find(g_cfg.filter) == std::string::npos) return;
        Line l;
        std::string s = raw;
        if (s.rfind("[WARN]", 0) == 0) l.level = 1;
        else if (s.rfind("[ERROR]", 0) == 0 || s.rfind("[FATAL]", 0) == 0) l.level = 2;
        // strip "[LEVEL] " and the filter tag for width
        if (!s.empty() && s[0] == '[') {
            const size_t e = s.find("] ");
            if (e != std::string::npos && e < 10) s = s.substr(e + 2);
        }
        if (g_cfg.filter == "[skate]" && s.rfind("[skate] ", 0) == 0) s = s.substr(8);
        if (s.size() > 260) s.resize(260);
        l.text = s;
        lines.push_back(std::move(l));
        while (static_cast<int>(lines.size()) > g_cfg.lines) lines.pop_front();
        ++serial;
    }

    void poll(ULONGLONG now) {
        if (now < next_poll) return;
        next_poll = now + 250;
        HANDLE f = CreateFileW(g_cfg.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        LARGE_INTEGER sz{};
        if (GetFileSizeEx(f, &sz)) {
            const uint64_t size_now = static_cast<uint64_t>(sz.QuadPart);
            if (!opened_once) {
                opened_once = true;
                offset = size_now > 32768 ? size_now - 32768 : 0;  // start with the recent tail
            }
            if (size_now < offset) {  // rewritten (new game start)
                offset = 0;
                partial.clear();
            }
            if (size_now > offset) {
                uint64_t want = std::min<uint64_t>(size_now - offset, 256 * 1024);
                std::vector<char> buf(static_cast<size_t>(want));
                LARGE_INTEGER mv{};
                mv.QuadPart = static_cast<LONGLONG>(offset);
                DWORD got = 0;
                if (SetFilePointerEx(f, mv, nullptr, FILE_BEGIN) &&
                    ReadFile(f, buf.data(), static_cast<DWORD>(want), &got, nullptr) && got) {
                    offset += got;
                    partial.append(buf.data(), got);
                    size_t start = 0;
                    for (;;) {
                        const size_t nl = partial.find('\n', start);
                        if (nl == std::string::npos) break;
                        std::string ln = partial.substr(start, nl - start);
                        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
                        add_line(ln);
                        start = nl + 1;
                    }
                    partial.erase(0, start);
                    if (partial.size() > 8192) partial.clear();
                }
            }
        }
        CloseHandle(f);
    }

    bool init() {
        if (inited) return !failed;
        inited = true;
        screen = GetDC(nullptr);
        dc = screen ? CreateCompatibleDC(screen) : nullptr;
        mdc = screen ? CreateCompatibleDC(screen) : nullptr;
        failed = !dc || !mdc;
        if (failed) queue_log("log panel: GDI DCs failed (error %lu)", GetLastError());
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
        if (font_h) DeleteObject(font_h), font_h = nullptr;
        if (dc) DeleteDC(dc), dc = nullptr;
        if (mdc) DeleteDC(mdc), mdc = nullptr;
        if (screen) ReleaseDC(nullptr, screen), screen = nullptr;
        inited = false;
        failed = false;
        drawn_serial = ~0ull;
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
    bool font(int fpx) {
        if (font_h && font_px == fpx) return true;
        HFONT f = CreateFontW(-fpx, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
        if (!f) return false;
        if (font_h) DeleteObject(font_h);
        font_h = f;
        font_px = fpx;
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
    void fill(int x0, int y0, int x1, int y1, Rgb c, float a) {
        for (int y = std::max(0, y0); y < std::min(h, y1); ++y)
            for (int x = std::max(0, x0); x < std::min(w, x1); ++x) over(x, y, c, a);
    }
    void text(float x, float y, int lh, const std::string& s, Rgb c) {
        const std::wstring t = widen(s);
        const int y0 = std::max(0, static_cast<int>(y)), y1 = std::min(h, static_cast<int>(y) + lh);
        if (y1 <= y0) return;
        std::memset(mpx + static_cast<size_t>(y0) * w * 4u, 0, static_cast<size_t>(y1 - y0) * w * 4u);
        TextOutW(mdc, static_cast<int>(std::lround(x)), static_cast<int>(y), t.c_str(), static_cast<int>(t.size()));
        GdiFlush();
        for (int yy = y0; yy < y1; ++yy)
            for (int xx = 0; xx < w; ++xx) {
                const uint8_t* m = mpx + (static_cast<size_t>(yy) * w + xx) * 4u;
                const uint8_t cov = std::max({m[0], m[1], m[2]});
                if (cov) over(xx, yy, c, cov / 255.0f);
            }
    }
    bool paint(int cw, int ch) {
        const float sc = std::clamp(g_cfg.scale * static_cast<float>(ch) / 1080.0f, 0.4f, 4.0f);
        const int fpx = std::max(8, static_cast<int>(std::lround(13 * sc)));
        if (!font(fpx)) return false;
        const int lh = static_cast<int>(fpx * 1.3f);
        const int pad = static_cast<int>(std::lround(8 * sc));
        const int pw = std::max(200, static_cast<int>(std::lround(g_cfg.width * cw)));
        const int rows = std::max(1, g_cfg.lines);
        const int ph = pad * 2 + lh * (rows + 1);
        if (!ensure(pw, ph)) return false;
        std::memset(px, 0, static_cast<size_t>(pw) * ph * 4u);
        std::memset(mpx, 0, static_cast<size_t>(pw) * ph * 4u);
        SetBkMode(mdc, TRANSPARENT);
        SetTextColor(mdc, RGB(255, 255, 255));
        const HGDIOBJ prev = SelectObject(mdc, font_h);
        if (!fold) fold = prev;
        fill(0, 0, pw, ph, kPanel, 0.85f);  // the whole window is then drawn at log_panel_opacity
        float y = static_cast<float>(pad);
        text(static_cast<float>(pad), y, lh, "Log  (" + (g_cfg.filter.empty() ? std::string("all") : g_cfg.filter) +
                                                 ")   Skate: debug > Log panel", kDim);
        y += lh;
        // clip each line to the panel width (no wrap: keep it one row)
        SIZE ch_sz{};
        GetTextExtentPoint32W(mdc, L"M", 1, &ch_sz);
        const size_t max_chars = ch_sz.cx > 0 ? static_cast<size_t>((pw - 2 * pad) / ch_sz.cx) : 200;
        const int skip = std::max(0, static_cast<int>(lines.size()) - rows);
        int i = 0;
        for (const Line& l : lines) {
            if (i++ < skip) continue;
            std::string s = l.text;
            if (s.size() > max_chars && max_chars > 3) s = s.substr(0, max_chars - 1) + "~";
            text(static_cast<float>(pad), y, lh, s, l.level == 2 ? kBad : l.level == 1 ? kWarn : kText);
            y += lh;
        }
        GdiFlush();
        size = {pw, ph};
        // anchored by its bottom-right corner (bottom-right of the game by default)
        pos.x = std::clamp<LONG>(static_cast<LONG>(std::lround(g_cfg.x * cw)) - pw, 0, std::max<LONG>(0, cw - pw));
        pos.y = std::clamp<LONG>(static_cast<LONG>(std::lround(g_cfg.y * ch)) - ph, 0, std::max<LONG>(0, ch - ph));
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
    Impl& m = *p_;
    m.poll(GetTickCount64());  // keep tailing even while hidden, so the panel opens with current lines
    if (!g_cfg.on.load() || cw < 64 || ch < 64) return false;
    if (!m.init()) return false;
    const bool dirty = m.serial != m.drawn_serial || cw != m.drawn_cw || ch != m.drawn_ch;
    if (dirty) {
        if (!m.paint(cw, ch)) {
            m.drawn_serial = ~0ull;
            return false;
        }
        m.drawn_serial = m.serial;
        m.drawn_cw = cw;
        m.drawn_ch = ch;
    }
    out.repainted = dirty;
    out.pos = m.pos;
    out.size = m.size;
    out.dc = m.dc;
    out.alpha = static_cast<BYTE>(std::lround(std::clamp(g_cfg.opacity, 0.1f, 1.0f) * 255.0f));
    return true;
}

}  // namespace log_panel
