#include "dualsense_hid.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--selftest") == 0) {
        std::array<uint8_t, 78> bluetooth{};
        bluetooth[0] = 0x31;
        bluetooth[2] = bluetooth[3] = bluetooth[4] = bluetooth[5] = 128;
        bluetooth[6] = 255;  // L2
        bluetooth[9] = 0x86; // Triangle + D-pad left
        bluetooth[10] = 0x01; // L1
        SvPad pad{};
        if (!DualSenseHid::decode_report(bluetooth.data(), bluetooth.size(), true, pad) ||
            pad.buttons != (0x8000 | 0x0100 | 0x0004) || pad.left_x || pad.left_y ||
            pad.left_trigger != 255 || pad.right_trigger) return 2;
        std::array<uint8_t, 64> usb{};
        usb[0] = 0x01;
        usb[1] = usb[2] = usb[3] = usb[4] = 128;
        usb[8] = 0x28; // Cross + D-pad centred
        if (!DualSenseHid::decode_report(usb.data(), usb.size(), false, pad) ||
            pad.buttons != 0x1000 || DualSenseHid::decode_report(nullptr, 0, false, pad)) return 3;
        std::puts("USB and Bluetooth DualSense input maps: PASS");
        return 0;
    }
    DualSenseHid hid;
    for (int i = 0; i < 100; ++i) {
        const SvPad pad = hid.read();
        if (pad.connected) {
            std::printf("DualSense HID connected; buttons=0x%04x left=(%d,%d) triggers=(%u,%u)\n",
                        pad.buttons, pad.left_x, pad.left_y, pad.left_trigger, pad.right_trigger);
            return 0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::puts("No DualSense HID reports within one second");
    return 1;
}
