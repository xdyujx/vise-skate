// PlayStation pad report parsing (src/ps_pad.cpp): DualSense and DualShock 4, USB and Bluetooth.
#include "../src/ps_pad.hpp"

#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static int g_fail = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);     \
            ++g_fail;                                                    \
        }                                                                \
    } while (0)

using pspad::State;

// A report with the given layout offsets; the stick / trigger / button values are the same in every test.
static std::vector<uint8_t> report(uint8_t id, size_t n, size_t sticks, size_t btn, size_t trig) {
    std::vector<uint8_t> r(n, 0);
    r[0] = id;
    r[sticks] = 255;      // LX full right
    r[sticks + 1] = 0;    // LY full up (HID: up is 0)
    r[sticks + 2] = 128;  // RX centre
    r[sticks + 3] = 255;  // RY full down
    r[btn] = 0x20 | 0x02;  // cross + hat east
    r[btn + 1] = 0x01 | 0x20 | 0x80;  // L1 + options + R3
    r[trig] = 200;
    r[trig + 1] = 7;
    return r;
}

static void expect(const State& s) {
    CHECK(s.left_x == 32767);
    CHECK(s.left_y == 32767);  // up is positive in XInput
    CHECK(s.right_x == 0);
    CHECK(s.right_y == -32767);
    CHECK(s.left_trigger == 200);
    CHECK(s.right_trigger == 7);
    const uint16_t want = 0x1000 /*A*/ | 0x0008 /*right*/ | 0x0100 /*LB*/ | 0x0010 /*start*/ | 0x0080 /*R3*/;
    if (s.buttons != want) std::printf("buttons 0x%04X want 0x%04X\n", s.buttons, want);
    CHECK(s.buttons == want);
}

// --live: start the real reader for a few seconds and print what it finds (a manual hardware check).
static int live(int seconds) {
    pspad::start();
    for (int i = 0; i < seconds * 4; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        State s;
        if (pspad::latest(s))
            std::printf("%s: buttons 0x%04X L(%d,%d) R(%d,%d) LT %u RT %u\n", pspad::name().c_str(), s.buttons, s.left_x,
                        s.left_y, s.right_x, s.right_y, s.left_trigger, s.right_trigger);
    }
    const std::string n = pspad::name();
    pspad::stop();
    std::printf("live: %s\n", n.empty() ? "no PlayStation pad open" : n.c_str());
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--list") == 0) return std::printf("%s\n", pspad::list_hid().c_str()), 0;
    if (argc > 1 && std::strcmp(argv[1], "--live") == 0) return live(argc > 2 ? std::atoi(argv[2]) : 3);
    CHECK(pspad::model_of(0x054C, 0x0CE6) == 2);
    CHECK(pspad::model_of(0x054C, 0x0DF2) == 2);
    CHECK(pspad::model_of(0x054C, 0x09CC) == 1);
    CHECK(pspad::model_of(0x045E, 0x0CE6) == 0);
    CHECK(pspad::model_of(0x054C, 0x1234) == 0);

    State s;
    {  // DualSense USB 0x01, 64 bytes
        auto r = report(0x01, 64, 1, 8, 5);
        CHECK(pspad::parse_report(2, r.data(), r.size(), s));
        expect(s);
    }
    {  // DualSense Bluetooth extended 0x31, 78 bytes
        auto r = report(0x31, 78, 2, 9, 6);
        CHECK(pspad::parse_report(2, r.data(), r.size(), s));
        expect(s);
    }
    {  // DualSense Bluetooth simple 0x01, 10 bytes
        auto r = report(0x01, 10, 1, 5, 8);
        CHECK(pspad::parse_report(2, r.data(), r.size(), s));
        expect(s);
    }
    {  // DualShock 4 USB 0x01, 64 bytes
        auto r = report(0x01, 64, 1, 5, 8);
        CHECK(pspad::parse_report(1, r.data(), r.size(), s));
        expect(s);
    }
    {  // DualShock 4 Bluetooth 0x11, 78 bytes
        auto r = report(0x11, 78, 3, 7, 10);
        CHECK(pspad::parse_report(1, r.data(), r.size(), s));
        expect(s);
    }
    {  // hat: none (8) and north-west (7); square / circle / triangle; share
        auto r = report(0x01, 64, 1, 8, 5);
        r[8] = 0x08 | 0x10 | 0x40 | 0x80;
        r[9] = 0x10;
        CHECK(pspad::parse_report(2, r.data(), r.size(), s));
        CHECK(s.buttons == (0x4000 | 0x2000 | 0x8000 | 0x0020));
        r[8] = 0x07;
        r[9] = 0;
        CHECK(pspad::parse_report(2, r.data(), r.size(), s));
        CHECK(s.buttons == (0x0001 | 0x0004));
        r[8] = 0x0F;  // out-of-range hat: no d-pad
        CHECK(pspad::parse_report(2, r.data(), r.size(), s));
        CHECK(s.buttons == 0);
    }
    {  // centred sticks read 0; other reports and short ones are ignored
        auto r = report(0x01, 64, 1, 8, 5);
        r[1] = r[2] = r[3] = r[4] = 128;
        CHECK(pspad::parse_report(2, r.data(), r.size(), s));
        CHECK(s.left_x == 0 && s.left_y == 0 && s.right_x == 0 && s.right_y == 0);
        r[0] = 0x05;
        CHECK(!pspad::parse_report(2, r.data(), r.size(), s));
        CHECK(!pspad::parse_report(2, r.data(), 4, s));
        CHECK(!pspad::parse_report(0, r.data(), r.size(), s));
        CHECK(!pspad::parse_report(2, nullptr, 64, s));
    }
    // button words in hints
    CHECK(pspad::ps_rename("A open   B close") == "Cross open   Circle close");
    CHECK(pspad::ps_rename("A: show  X: skate  B: walk  Y: fall") == "Cross: show  Square: skate  Circle: walk  Triangle: fall");
    CHECK(pspad::ps_rename("hold LB, B back") == "hold L1, Circle back");
    CHECK(pspad::ps_rename("Abby x2 AB") == "Abby x2 AB");
    CHECK(pspad::ps_rename("") == "");
    std::printf(g_fail ? "ps_pad_test: %d failure(s)\n" : "ps_pad_test: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
