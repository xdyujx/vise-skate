#pragma once

// Read-only Sony HID input for Skate when Vodka owns the DualSense natively.
// Never sends output reports, changes SDL hints, or creates a virtual controller.
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <skatev_runtime.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

class DualSenseHid {
public:
    DualSenseHid() = default;
    DualSenseHid(const DualSenseHid&) = delete;
    DualSenseHid& operator=(const DualSenseHid&) = delete;
    ~DualSenseHid() { close(); }

    static bool decode_report(const uint8_t* report, size_t length, bool bluetooth, SvPad& out) {
        return parse(report, length, bluetooth, out);
    }

    SvPad read() {
        const auto now = GetTickCount64();
        if (device_ == INVALID_HANDLE_VALUE && now >= next_scan_) scan(now);
        // A DualSense can produce many reports per rendered frame. Never simulate from
        // the oldest queued sample: drain ready reports and keep the newest one.
        // All I/O is overlapped and polled without waiting on the game thread.
        for (int i = 0; i < 64 && device_ != INVALID_HANDLE_VALUE; ++i) {
            if (pending_) {
                DWORD got = 0;
                if (GetOverlappedResult(device_, &read_, &got, FALSE)) {
                    pending_ = false;
                    if (got && parse(input_.data(), std::min<size_t>(got, report_len_), bluetooth_, state_))
                        last_report_ = now;
                    else if (!got) close();
                } else if (GetLastError() != ERROR_IO_INCOMPLETE) {
                    close();
                } else {
                    break;
                }
            }
            if (device_ != INVALID_HANDLE_VALUE && !pending_ && !start_read(now)) break;
        }
        if (now - last_report_ > 500) return SvPad{};
        state_.connected = 1;
        return state_;
    }

private:
    static constexpr uint16_t up = 0x0001, down = 0x0002, left = 0x0004, right = 0x0008;
    static constexpr uint16_t start = 0x0010, back = 0x0020, ls = 0x0040, rs = 0x0080;
    static constexpr uint16_t lb = 0x0100, rb = 0x0200;
    static constexpr uint16_t a = 0x1000, b = 0x2000, x = 0x4000, y = 0x8000;
    HANDLE device_ = INVALID_HANDLE_VALUE;
    HANDLE event_ = nullptr;
    OVERLAPPED read_{};
    std::array<uint8_t, 256> input_{};
    size_t report_len_ = 0;
    bool pending_ = false, bluetooth_ = false;
    uint64_t next_scan_ = 0, last_report_ = 0;
    SvPad state_{};

    static int16_t stick(uint8_t v, bool invert = false) {
        // Match Vodka's Native reader: 128 is exactly zero, each end reaches full travel.
        const int value = (int(v) - 128) * 32767 / (v < 128 ? 128 : 127);
        return static_cast<int16_t>(invert ? -value : value);
    }

    static bool parse(const uint8_t* r, size_t n, bool bluetooth, SvPad& out) {
        if (!r || !n) return false;
        size_t sticks = 0, triggers = 0, buttons = 0;
        if (r[0] == 0x31 && bluetooth) sticks = 2, triggers = 6, buttons = 9;
        else if (r[0] == 0x01 && bluetooth) sticks = 1, triggers = 8, buttons = 5;
        else if (r[0] == 0x01) sticks = 1, triggers = 5, buttons = 8;
        else return false;
        if (n < std::max({sticks + 4, triggers + 2, buttons + 3})) return false;
        const uint8_t hat = r[buttons] & 15, faces = r[buttons], middle = r[buttons + 1];
        uint16_t bits = 0;
        if (hat == 0 || hat == 1 || hat == 7) bits |= up;
        if (hat >= 1 && hat <= 3) bits |= right;
        if (hat >= 3 && hat <= 5) bits |= down;
        if (hat >= 5 && hat <= 7) bits |= left;
        if (faces & 0x10) bits |= x;  // Square
        if (faces & 0x20) bits |= a;  // Cross
        if (faces & 0x40) bits |= b;  // Circle
        if (faces & 0x80) bits |= y;  // Triangle
        if (middle & 0x01) bits |= lb;
        if (middle & 0x02) bits |= rb;
        if (middle & 0x10) bits |= back;
        if (middle & 0x20) bits |= start;
        if (middle & 0x40) bits |= ls;
        if (middle & 0x80) bits |= rs;
        if (r[buttons + 2] & 0x02) bits |= back;  // Touchpad click
        out.buttons = bits;
        out.left_x = stick(r[sticks]);
        out.left_y = stick(r[sticks + 1], true);
        out.right_x = stick(r[sticks + 2]);
        out.right_y = stick(r[sticks + 3], true);
        out.left_trigger = r[triggers];
        out.right_trigger = r[triggers + 1];
        return true;
    }

    void close() {
        if (device_ != INVALID_HANDLE_VALUE) {
            if (pending_) {
                CancelIoEx(device_, &read_);
                DWORD got = 0;
                GetOverlappedResult(device_, &read_, &got, TRUE);  // buffer must outlive cancelled I/O
            }
            CloseHandle(device_);
            device_ = INVALID_HANDLE_VALUE;
        }
        if (event_) CloseHandle(event_), event_ = nullptr;
        pending_ = false;
        last_report_ = 0;
        state_ = SvPad{};
    }

    // Returns true only if a report completed immediately and another can be
    // consumed this tick. Pending reads are checked on the next iteration/tick.
    bool start_read(uint64_t now) {
        ResetEvent(event_);
        read_ = {};
        read_.hEvent = event_;
        DWORD got = 0;
        if (ReadFile(device_, input_.data(), static_cast<DWORD>(report_len_), &got, &read_)) {
            if (got && parse(input_.data(), std::min<size_t>(got, report_len_), bluetooth_, state_))
                last_report_ = now;
            else if (!got) close();
            return got != 0;
        } else if (GetLastError() == ERROR_IO_PENDING) {
            pending_ = true;
        } else {
            close();
        }
        return false;
    }

    void scan(uint64_t now) {
        next_scan_ = now + 1000;
        GUID guid{};
        HidD_GetHidGuid(&guid);
        HDEVINFO devices = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (devices == INVALID_HANDLE_VALUE) return;
        for (DWORD i = 0; device_ == INVALID_HANDLE_VALUE; ++i) {
            SP_DEVICE_INTERFACE_DATA iface{sizeof(SP_DEVICE_INTERFACE_DATA)};
            if (!SetupDiEnumDeviceInterfaces(devices, nullptr, &guid, i, &iface)) break;
            DWORD bytes = 0;
            SetupDiGetDeviceInterfaceDetailW(devices, &iface, nullptr, 0, &bytes, nullptr);
            if (bytes < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
            std::vector<uint8_t> storage(bytes);
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (!SetupDiGetDeviceInterfaceDetailW(devices, &iface, detail, bytes, nullptr, nullptr)) continue;
            // The Bluetooth HID driver requires a read/write handle even though
            // this reader never sends an output report.
            HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_OVERLAPPED, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
            HIDD_ATTRIBUTES attr{sizeof(HIDD_ATTRIBUTES)};
            PHIDP_PREPARSED_DATA data = nullptr;
            HIDP_CAPS caps{};
            const bool sony = HidD_GetAttributes(h, &attr) && attr.VendorID == 0x054c &&
                              (attr.ProductID == 0x0ce6 || attr.ProductID == 0x0df2);
            const bool valid = sony && HidD_GetPreparsedData(h, &data) &&
                               HidP_GetCaps(data, &caps) == HIDP_STATUS_SUCCESS &&
                               caps.UsagePage == 1 && (caps.Usage == 4 || caps.Usage == 5) &&
                               caps.InputReportByteLength > 12 &&
                               caps.InputReportByteLength <= input_.size();
            if (data) HidD_FreePreparsedData(data);
            if (!valid) { CloseHandle(h); continue; }
            HANDLE e = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!e) { CloseHandle(h); continue; }
            device_ = h;
            event_ = e;
            report_len_ = caps.InputReportByteLength;
            // Bluetooth's long input report is 0x31; its initial 0x01 is short.
            bluetooth_ = report_len_ > 64;
        }
        SetupDiDestroyDeviceInfoList(devices);
    }
};
