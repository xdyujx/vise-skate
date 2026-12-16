// PlayStation pads over raw HID (see ps_pad.hpp).
#include "ps_pad.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

#include <cwctype>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace pspad {

int model_of(uint16_t vendor, uint16_t product) {
    if (vendor != kVendorSony) return 0;
    switch (product) {
        case 0x05C4:  // DualShock 4 (CUH-ZCT1)
        case 0x09CC:  // DualShock 4 (CUH-ZCT2)
        case 0x0BA0:  // DualShock 4 USB wireless adaptor
            return 1;
        case 0x0CE6:  // DualSense
        case 0x0DF2:  // DualSense Edge
            return 2;
        default:
            return 0;
    }
}

namespace {

constexpr uint16_t kUp = 0x0001, kDown = 0x0002, kLeft = 0x0004, kRight = 0x0008, kStart = 0x0010, kBack = 0x0020,
                   kL3 = 0x0040, kR3 = 0x0080, kLB = 0x0100, kRB = 0x0200, kA = 0x1000, kB = 0x2000, kX = 0x4000,
                   kY = 0x8000;

int16_t stick(uint8_t v, bool invert) {
    int s = (static_cast<int>(v) - 128) * 256;  // 0..255, centre 128
    if (v == 255) s = 32767;
    if (invert) s = -s;                        // HID Y is positive down; XInput positive up
    return static_cast<int16_t>(std::clamp(s, -32768, 32767));
}

// b0: d-pad hat (low nibble) + face buttons; b1: shoulders, triggers (digital), share / options, sticks.
void buttons(uint8_t b0, uint8_t b1, State& s) {
    static const uint16_t kHat[9] = {kUp,   kUp | kRight,  kRight, kDown | kRight, kDown,
                                     kDown | kLeft, kLeft, kUp | kLeft, 0};
    uint16_t m = kHat[std::min<uint8_t>(b0 & 0x0F, 8)];
    if (b0 & 0x10) m |= kX;  // square
    if (b0 & 0x20) m |= kA;  // cross
    if (b0 & 0x40) m |= kB;  // circle
    if (b0 & 0x80) m |= kY;  // triangle
    if (b1 & 0x01) m |= kLB;
    if (b1 & 0x02) m |= kRB;
    if (b1 & 0x10) m |= kBack;   // share / create
    if (b1 & 0x20) m |= kStart;  // options
    if (b1 & 0x40) m |= kL3;
    if (b1 & 0x80) m |= kR3;
    s.buttons = m;
}

// Sticks at s, buttons at b, triggers at t (offsets into the report).
bool fill(const uint8_t* r, size_t n, size_t sticks, size_t btn, size_t trig, State& out) {
    if (n <= std::max({sticks + 3, btn + 1, trig + 1})) return false;
    State s;
    s.left_x = stick(r[sticks], false);
    s.left_y = stick(r[sticks + 1], true);
    s.right_x = stick(r[sticks + 2], false);
    s.right_y = stick(r[sticks + 3], true);
    buttons(r[btn], r[btn + 1], s);
    s.left_trigger = r[trig];
    s.right_trigger = r[trig + 1];
    out = s;
    return true;
}

}  // namespace

bool parse_report(int model, const uint8_t* r, size_t n, State& out) {
    if (!r || n < 10 || model == 0) return false;
    const uint8_t id = r[0];
    if (model == 2) {
        // DualSense USB 0x01 (64 bytes): sticks 1-4, triggers 5-6, buttons 8-9.
        if (id == 0x01 && n >= 64) return fill(r, n, 1, 8, 5, out);
        // Bluetooth extended 0x31: one more header byte.
        if (id == 0x31 && n >= 12) return fill(r, n, 2, 9, 6, out);
        // Bluetooth simple 0x01 (the mode it starts in): the DualShock 4 layout.
        if (id == 0x01) return fill(r, n, 1, 5, 8, out);
        return false;
    }
    // DualShock 4: USB and Bluetooth simple 0x01 share a layout; Bluetooth 0x11 has two more header bytes.
    if (id == 0x01) return fill(r, n, 1, 5, 8, out);
    if (id == 0x11 && n >= 12) return fill(r, n, 3, 7, 10, out);
    return false;
}

// -----------------------------------------------------------------------------------------------------------------
// HID enumeration and the reader thread. hid.dll / setupapi.dll are loaded at run time (no import-lib change).
// -----------------------------------------------------------------------------------------------------------------

namespace {

struct HidAttr {
    ULONG Size;
    USHORT VendorID, ProductID, VersionNumber;
};
struct DetailHead {  // SP_DEVICE_INTERFACE_DETAIL_DATA_W: its cbSize is sizeof this (8 on x64), not the path length
    DWORD cbSize;
    WCHAR DevicePath[1];
};
struct DevIfaceData {
    DWORD cbSize;
    GUID InterfaceClassGuid;
    DWORD Flags;
    ULONG_PTR Reserved;
};
using HidGetGuidFn = void(WINAPI*)(GUID*);
using HidGetAttrFn = BOOLEAN(WINAPI*)(HANDLE, HidAttr*);
using GetClassDevsFn = void*(WINAPI*)(const GUID*, PCWSTR, HWND, DWORD);
using EnumIfacesFn = BOOL(WINAPI*)(void*, void*, const GUID*, DWORD, DevIfaceData*);
using GetIfaceDetailFn = BOOL(WINAPI*)(void*, DevIfaceData*, void*, DWORD, DWORD*, void*);
using DestroyListFn = BOOL(WINAPI*)(void*);

struct Api {
    bool ok = false;
    HidGetGuidFn guid = nullptr;
    HidGetAttrFn attr = nullptr;
    GetClassDevsFn devs = nullptr;
    EnumIfacesFn ifaces = nullptr;
    GetIfaceDetailFn detail = nullptr;
    DestroyListFn destroy = nullptr;
    bool load() {
        HMODULE h = LoadLibraryW(L"hid.dll");
        HMODULE s = LoadLibraryW(L"setupapi.dll");
        if (!h || !s) return false;
        guid = reinterpret_cast<HidGetGuidFn>(GetProcAddress(h, "HidD_GetHidGuid"));
        attr = reinterpret_cast<HidGetAttrFn>(GetProcAddress(h, "HidD_GetAttributes"));
        devs = reinterpret_cast<GetClassDevsFn>(GetProcAddress(s, "SetupDiGetClassDevsW"));
        ifaces = reinterpret_cast<EnumIfacesFn>(GetProcAddress(s, "SetupDiEnumDeviceInterfaces"));
        detail = reinterpret_cast<GetIfaceDetailFn>(GetProcAddress(s, "SetupDiGetDeviceInterfaceDetailW"));
        destroy = reinterpret_cast<DestroyListFn>(GetProcAddress(s, "SetupDiDestroyDeviceInfoList"));
        ok = guid && attr && devs && ifaces && detail && destroy;
        return ok;
    }
};

struct Found {
    HANDLE h = INVALID_HANDLE_VALUE;
    int model = 0;
    bool bluetooth = false;
};

// Visits every present HID interface path; stops when visit returns true.
template <class Visit>
void each_hid(const Api& api, Visit visit) {
    GUID g{};
    api.guid(&g);
    constexpr DWORD kPresent = 0x2, kInterface = 0x10;  // DIGCF_PRESENT | DIGCF_DEVICEINTERFACE
    void* list = api.devs(&g, nullptr, nullptr, kPresent | kInterface);
    if (!list || list == INVALID_HANDLE_VALUE) return;
    for (DWORD i = 0;; ++i) {
        DevIfaceData d{};
        d.cbSize = sizeof(d);
        if (!api.ifaces(list, nullptr, &g, i, &d)) break;
        DWORD need = 0;
        api.detail(list, &d, nullptr, 0, &need, nullptr);
        if (need < sizeof(DetailHead) || need > 4096) continue;
        std::vector<uint8_t> buf(need + sizeof(wchar_t));
        reinterpret_cast<DetailHead*>(buf.data())->cbSize = sizeof(DetailHead);
        if (!api.detail(list, &d, buf.data(), need, nullptr, nullptr)) continue;
        if (visit(reinterpret_cast<DetailHead*>(buf.data())->DevicePath)) break;
    }
    api.destroy(list);
}

// Vendor / product of a HID path (opened with no access rights, so nothing is read); false when unavailable.
bool attrs(const Api& api, const wchar_t* path, HidAttr& a) {
    HANDLE q = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (q == INVALID_HANDLE_VALUE) return false;
    a = HidAttr{};
    a.Size = sizeof(a);
    const bool ok = api.attr(q, &a) != 0;
    CloseHandle(q);
    return ok;
}

Found find_pad(const Api& api) {
    Found f;
    each_hid(api, [&](const wchar_t* path) {
        HidAttr a;
        const int model = attrs(api, path, a) ? model_of(a.VendorID, a.ProductID) : 0;
        if (!model) return false;
        HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;  // held exclusively by someone else
        std::wstring p(path);
        std::transform(p.begin(), p.end(), p.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        f.h = h;
        f.model = model;
        // Bluetooth HID paths carry the BTHENUM / {00001124-...} service; USB ones carry vid_ / usb.
        f.bluetooth = p.find(L"00001124") != std::wstring::npos || p.find(L"bthenum") != std::wstring::npos ||
                      p.find(L"bthledevice") != std::wstring::npos;
        return true;
    });
    return f;
}

struct Reader {
    std::atomic<bool> wanted{true};
    std::mutex mx;
    State state;
    bool have = false;
    std::string name;
    std::thread th;
    HANDLE stop_ev = nullptr;
    std::atomic<bool> running{false};
};
Reader g_r;

void run() {
    Api api;
    if (!api.load()) return;
    std::vector<uint8_t> buf(128);
    while (WaitForSingleObject(g_r.stop_ev, 0) != WAIT_OBJECT_0) {
        if (!g_r.wanted.load()) {  // another source has a pad: no HID scans
            if (WaitForSingleObject(g_r.stop_ev, 2000) == WAIT_OBJECT_0) break;
            continue;
        }
        Found f = find_pad(api);
        if (f.h == INVALID_HANDLE_VALUE) {
            if (WaitForSingleObject(g_r.stop_ev, 2000) == WAIT_OBJECT_0) break;
            continue;
        }
        {
            std::lock_guard<std::mutex> lk(g_r.mx);
            g_r.name = std::string(f.model == 2 ? "DualSense" : "DualShock 4") + (f.bluetooth ? " (Bluetooth)" : " (USB)");
        }
        HANDLE io_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool alive = io_ev != nullptr;
        ULONGLONG last_good = GetTickCount64();
        while (alive) {
            OVERLAPPED ov{};
            ov.hEvent = io_ev;
            ResetEvent(io_ev);
            DWORD got = 0;
            if (!ReadFile(f.h, buf.data(), static_cast<DWORD>(buf.size()), nullptr, &ov) &&
                GetLastError() != ERROR_IO_PENDING) {
                alive = false;
                break;
            }
            HANDLE waits[2] = {g_r.stop_ev, io_ev};
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 1000);
            if (w != WAIT_OBJECT_0 + 1) {
                CancelIoEx(f.h, &ov);
                GetOverlappedResult(f.h, &ov, &got, TRUE);
                if (w == WAIT_OBJECT_0) alive = false;                  // stopping
                else if (GetTickCount64() - last_good > 3000) alive = false;  // silent pad: rescan
                continue;
            }
            if (!GetOverlappedResult(f.h, &ov, &got, FALSE)) {
                alive = false;  // unplugged / disconnected
                break;
            }
            State s;
            if (parse_report(f.model, buf.data(), got, s)) {
                last_good = GetTickCount64();
                std::lock_guard<std::mutex> lk(g_r.mx);
                g_r.state = s;
                g_r.have = true;
            }
        }
        if (io_ev) CloseHandle(io_ev);
        CloseHandle(f.h);
        {
            std::lock_guard<std::mutex> lk(g_r.mx);
            g_r.have = false;
            g_r.name.clear();
            g_r.state = State{};
        }
        if (WaitForSingleObject(g_r.stop_ev, 1000) == WAIT_OBJECT_0) break;
    }
}

}  // namespace

void start() {
    if (g_r.running.exchange(true)) return;
    g_r.stop_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_r.stop_ev) {
        g_r.running = false;
        return;
    }
    try {
        g_r.th = std::thread(run);
    } catch (...) {
        CloseHandle(g_r.stop_ev);
        g_r.stop_ev = nullptr;
        g_r.running = false;
    }
}

void set_wanted(bool wanted) { g_r.wanted.store(wanted); }

void stop() {
    if (!g_r.running.exchange(false)) return;
    SetEvent(g_r.stop_ev);
    if (g_r.th.joinable()) g_r.th.join();
    CloseHandle(g_r.stop_ev);
    g_r.stop_ev = nullptr;
}

bool latest(State& out) {
    std::lock_guard<std::mutex> lk(g_r.mx);
    if (!g_r.have) return false;
    out = g_r.state;
    return true;
}

std::string name() {
    std::lock_guard<std::mutex> lk(g_r.mx);
    return g_r.name;
}

namespace {
std::atomic<bool> g_ps_names{false};
}
void set_ps_names(bool on) { g_ps_names.store(on, std::memory_order_relaxed); }
bool ps_names() { return g_ps_names.load(std::memory_order_relaxed); }

std::string ps_rename(const std::string& s) {
    static const char* const kMap[][2] = {{"A", "Cross"}, {"B", "Circle"}, {"X", "Square"}, {"Y", "Triangle"},
                                          {"LB", "L1"},   {"RB", "R1"},     {"LT", "L2"},     {"RT", "R2"},
                                          {"LS", "L3"},   {"RS", "R3"}};
    auto word = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    std::string out;
    out.reserve(s.size() + 16);
    size_t i = 0;
    while (i < s.size()) {
        if (!word(s[i])) {
            out += s[i++];
            continue;
        }
        size_t j = i;
        while (j < s.size() && word(s[j])) ++j;
        const std::string tok = s.substr(i, j - i);
        const char* rep = nullptr;
        for (const auto& m : kMap)
            if (tok == m[0]) rep = m[1];
        out += rep ? rep : tok;
        i = j;
    }
    return out;
}

std::string list_hid() {
    Api api;
    if (!api.load()) return "hid.dll / setupapi.dll unavailable";
    std::string out;
    int n = 0;
    each_hid(api, [&](const wchar_t* path) {
        HidAttr a;
        char b[48];
        if (attrs(api, path, a)) std::snprintf(b, sizeof(b), "%04x:%04x%s ", a.VendorID, a.ProductID, model_of(a.VendorID, a.ProductID) ? "*" : "");
        else std::snprintf(b, sizeof(b), "?:? ");
        out += b;
        ++n;
        return false;
    });
    return std::to_string(n) + " HID interfaces: " + out;
}

}  // namespace pspad
