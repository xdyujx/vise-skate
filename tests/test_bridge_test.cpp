// 2026-12-10: standalone checks of test_bridge_core.hpp (pad names, `pad` / `native` arguments, pad merge, escaping).
// No VISE, no game. Build: cmake -DVISE_SKATE_TESTS=ON, target test_bridge_test.
#include "../src/test_bridge_core.hpp"

#include <cstdio>

static int g_fail = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                                \
        }                                                            \
    } while (0)

static mini_json::Value J(const char* s) {
    mini_json::Value v;
    std::string e;
    const std::string text(s);
    if (!mini_json::Parser(text).parse(v, e)) std::printf("bad test JSON: %s\n", e.c_str()), ++g_fail;
    return v;
}

int main() {
    using namespace testbridge;
    CHECK(button_mask("LB") == 0x0100 && button_mask("RB") == 0x0200 && button_mask("A") == 0x1000);
    CHECK(button_mask("DPAD_LEFT") == 0x0004 && button_mask("BACK") == 0x0020 && button_mask("START") == 0x0010);
    CHECK(button_mask("lb") == 0 && button_mask("LT") == 0);  // case-sensitive; triggers are not buttons

    PadOverride o;
    int ms = 0;
    std::string err;
    CHECK(parse_pad(J(R"({"cmd":"pad","buttons":["LB","B","RT"],"lt":0.5,"ly":1,"ms":300})"), o, ms, err));
    CHECK(o.buttons == (0x0100 | 0x2000) && o.rt == 255 && o.lt == 128 && o.ly == 32767 && o.lx == 0 && ms == 300);
    CHECK(parse_pad(J(R"({"rx":-2,"ms":999999})"), o, ms, err) && o.rx == -32767 && ms == 60000 && o.buttons == 0);
    CHECK(!parse_pad(J(R"({"buttons":["Z"]})"), o, ms, err) && err.find("Z") != std::string::npos);
    CHECK(!parse_pad(J(R"({"buttons":"A"})"), o, ms, err));

    SvPad p{};
    p.buttons = 0x1000;
    p.left_trigger = 200;
    p.left_x = 1000;
    p.right_y = -5;
    PadOverride m;
    m.buttons = 0x0100;
    m.lt = 100;
    m.rt = 255;
    m.ly = 20000;
    merge(p, m);
    CHECK(p.connected == 1 && p.buttons == 0x1100 && p.left_trigger == 200 && p.right_trigger == 255);
    CHECK(p.left_x == 1000 && p.left_y == 20000 && p.right_y == -5);

    uint64_t u = 0;
    CHECK(parse_u64(J(R"("0x3855BEAA4F89FCCE")"), u) && u == 0x3855BEAA4F89FCCEull);
    CHECK(parse_u64(J("338"), u) && u == 338 && !parse_u64(J(R"("0x12zz")"), u));

    std::vector<Arg> a;
    CHECK(parse_args(nullptr, a, err) && a.empty());
    const mini_json::Value args = J(R"({"args":[{"handle":"player_ped"},{"i32":-1},{"f32":1.5},{"bool":true},{"vec3":[1,2,3]},{"u64":"0xFFFFFFFFFFFFFFFF"},{"handle":["0x1","0x2"]}]})");
    CHECK(parse_args(args.get("args"), a, err) && a.size() == 7);
    if (a.size() == 7) {
        CHECK(a[0].kind == Arg::PlayerPed && a[1].kind == Arg::Cell && a[1].lo == 0xFFFFFFFFull);
        CHECK(a[2].lo == 0x3FC00000ull && a[3].lo == 1 && a[4].kind == Arg::Vec3 && a[4].v[2] == 3.0f);
        CHECK(a[5].lo == ~0ull && a[6].kind == Arg::Handle && a[6].lo == 1 && a[6].hi == 2);
        CHECK(cell_count(a) == 10);
    }
    CHECK(!parse_args(J(R"({"a":[{"str":"x"}]})").get("a"), a, err));
    CHECK(!parse_args(J(R"({"a":[{"i32":1,"f32":2}]})").get("a"), a, err));
    CHECK(refused(0xF6B90B9A3B4F8493ull) && !refused(0x3855BEAA4F89FCCEull));
    CHECK(refused(0x7CB2C44217AD78A0ull) && refused(0xCB938A84ADA7AA53ull) && refused(0x6938061DC7C7076Cull));
    CHECK(refused(0xC9BAE7E4AD0BA2FCull));  // VEHICLE::GET_CLOSEST_VEHICLE faulted in its native
    CHECK(!parse_args(J(R"({"a":[{"vec3":[1,"x",3]}]})").get("a"), a, err));
    CHECK(escape("a\"b\\c\n\x01") == "a\\\"b\\\\c\\n\\u0001");

    std::printf(g_fail ? "test_bridge_test: %d FAILED\n" : "test_bridge_test: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
