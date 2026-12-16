// Trick names: standalone checks of trick_names_core.hpp (trick display names and the live trick feed).
#include "../src/trick_names_core.hpp"

#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

static int g_fail = 0;
#define CHECK_EQ(a, b)                                                                                           \
    do {                                                                                                         \
        const auto va_ = (a);                                                                                    \
        const auto vb_ = (b);                                                                                    \
        if (!(va_ == vb_)) {                                                                                     \
            std::printf("FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);                                  \
            ++g_fail;                                                                                            \
        }                                                                                                        \
    } while (0)
#define CHECK_STR(a, b)                                                                                          \
    do {                                                                                                         \
        const std::string va_ = (a);                                                                             \
        const std::string vb_ = (b);                                                                             \
        if (va_ != vb_) {                                                                                        \
            std::printf("FAIL %s:%d: %s\n    got  '%s'\n    want '%s'\n", __FILE__, __LINE__, #a, va_.c_str(),  \
                        vb_.c_str());                                                                            \
            ++g_fail;                                                                                            \
        }                                                                                                        \
    } while (0)

using namespace trick_names;

// The entries of Skate 3's English language table (trickdisplay.json "language") these checks need, verbatim.
static const std::unordered_map<std::string, std::string>& table() {
    static const std::unordered_map<std::string, std::string> t{
        {"ID_TRICK_FLIP_OLLIE", "Ollie"},
        {"ID_TRICK_FLIP_NOLLIE", "Nollie"},
        {"ID_TRICK_FLIP_KICKFLIP", "Kickflip"},
        {"ID_TRICK_FLIP_NOLLIE_KICKFLIP", "Nollie Kickflip"},
        {"ID_TRICK_FLIP_HEELFLIP", "Heelflip"},
        {"ID_TRICK_FLIP_NOLLIE_HEELFLIP", "Nollie Heelflip"},
        {"ID_TRICK_FLIP_360_FLIP", "360 Flip"},
        {"ID_TRICK_FLIP_NOLLIE_360_FLIP", "Nollie 360 Flip"},
        {"ID_TRICK_FLIP_360_INWARD_HEELFLIP", "360 Inward Heelflip"},
        {"ID_TRICK_FLIP_NOLLIE_360_INWARD_HEELFLIP", "Nollie 360 Inward Heel"},
        {"ID_TRICK_FLIP_KICKFLIP_UNDERFLIP", "Kickflip Underflip"},
        {"ID_TRICK_FLIP_N_KICKFLIP_UNDERFLIP", "Nollie Kickflip Underflip"},
        {"ID_TRICK_FLIP_LATE_KICKFLIP", "Late Kickflip"},
        {"ID_TRICK_GRAB_STIFFY", "Stiffy"},
        {"ID_TRICK_GROUND_TRICK_MANUAL", "Manual"},
        {"ID_TRICK_GROUND_TRICK_FAKIE_MANUAL", "Fakie Manual"},
        {"GRIND_FS_5_0", "FS 5-0"},
        {"ID_TRICK_AIR_FS_SPIN", "FS"},
        {"ID_TRICK_AIR_BS_SPIN", "BS"},
        {"ID_TRICK_MODIFIER_FAKIE", "Fakie"},
        {"ID_TRICK_MODIFIER_SWITCH_STANCE", "Switch"},
    };
    return t;
}

static Lang skate_lang() {
    Lang l;
    l.find = [](const std::string& id) -> const std::string* {
        auto it = table().find(id);
        return it == table().end() ? nullptr : &it->second;
    };
    return l;
}

constexpr uint32_t kNatural = 0, kSwitch = SV_SCORE_SWITCH, kFakie = SV_SCORE_FAKIE,
                   kSwitchFakie = SV_SCORE_SWITCH | SV_SCORE_FAKIE;

// Drives a Feed the way Skate's scorer reports a ride: announces (serial + label + stance), airs (serial, spin).
struct Ride {
    Feed feed{skate_lang()};
    uint64_t now = 1000;
    ScoreIn sc;
    SpinIn sp;
    Ride() {
        sp.have = true;
        feed.step(now, sc, sp);  // first tick: records the serials
    }
    Step tick(uint64_t ms = 16) {
        now += ms;
        return feed.step(now, sc, sp);
    }
    Step announce(const char* id, uint32_t flags = kNatural) {
        sc.active = true;
        sc.name = id;
        sc.flags = flags;
        ++sp.announce_serial;
        sp.announce_air = sp.in_air ? sp.air_serial : 0;
        return tick();
    }
    // A scorer conversion: the label changes with no new announce (scoring_runtime.rs, Carrier::convert_to).
    Step convert(const char* id, uint32_t flags_now = kNatural) {
        sc.name = id;
        sc.flags = flags_now;
        return tick();
    }
    void take_off() {
        sc.active = true;
        ++sp.air_serial;
        sp.in_air = true;
        sp.degrees = 0;
        tick();
    }
    void spin(int deg) {
        sp.degrees = deg;
        tick();
    }
    void land() {
        sp.last_degrees = sp.degrees;
        sp.in_air = false;
        sp.degrees = 0;
        tick();
    }
    Step close(float score) {
        sc.active = false;
        sc.sequence_score = score;
        return tick();
    }
};

static std::string joined(const std::vector<std::string>& v) {
    std::string s;
    for (const std::string& x : v) s += (s.empty() ? "" : " | ") + x;
    return s;
}

// ---- live current trick (no growing chain) ---------------------------------------------------------------------

static void kickflip_shows_kickflip_as_the_current_trick() {
    Ride r;

    r.announce("ID_TRICK_FLIP_KICKFLIP");
    r.take_off();
    r.land();

    CHECK_STR(r.feed.current(), "Kickflip");
    CHECK_EQ(r.feed.previous().size(), size_t(0));
}

static void kickflip_then_manual_shows_manual_as_the_current_trick() {
    Ride r;
    r.announce("ID_TRICK_FLIP_KICKFLIP");
    r.take_off();
    r.land();

    r.announce("ID_TRICK_GROUND_TRICK_MANUAL");

    CHECK_STR(r.feed.current(), "Manual");
    CHECK_STR(joined(r.feed.previous()), "Kickflip");
}

static void kickflip_manual_then_180_shows_the_180_as_the_current_trick() {
    Ride r;
    r.announce("ID_TRICK_FLIP_KICKFLIP");
    r.take_off();
    r.land();
    r.announce("ID_TRICK_GROUND_TRICK_MANUAL");
    // a new air off the manual with a frontside half turn and no trick announced for it
    r.take_off();
    r.spin(180);
    r.land();
    // the 180 is the current trick; the earlier ones are separate, receding names, never one joined string
    CHECK_STR(r.feed.current(), "FS 180");
    CHECK_STR(joined(r.feed.previous()), "Manual | Kickflip");
    for (const Item& it : r.feed.items()) CHECK_EQ(it.text.find(" to "), std::string::npos);
}

static void a_long_line_keeps_only_the_current_trick_and_two_before_it() {
    Ride r;
    const char* line[] = {"ID_TRICK_FLIP_OLLIE", "GRIND_FS_5_0", "ID_TRICK_FLIP_KICKFLIP", "ID_TRICK_GROUND_TRICK_MANUAL",
                          "ID_TRICK_FLIP_HEELFLIP"};

    for (const char* id : line) r.announce(id);

    CHECK_STR(r.feed.current(), "Heelflip");
    CHECK_STR(joined(r.feed.previous()), "Manual | Kickflip");
}

static void a_new_sequence_starts_with_only_its_own_trick() {
    Ride r;
    r.announce("ID_TRICK_FLIP_KICKFLIP");
    r.announce("GRIND_FS_5_0");
    r.close(120.0f);

    const Step s = r.announce("ID_TRICK_FLIP_360_FLIP");

    CHECK_EQ(s.started, true);
    CHECK_STR(r.feed.current(), "360 Flip");
    CHECK_EQ(r.feed.previous().size(), size_t(0));
}

static void landing_keeps_the_names_up_for_the_result_panel() {
    Ride r;
    r.announce("ID_TRICK_FLIP_KICKFLIP");
    r.announce("GRIND_FS_5_0");

    const Step s = r.close(250.0f);

    CHECK_EQ(s.closed, true);
    CHECK_EQ(s.banked, true);
    CHECK_STR(r.feed.current(), "FS 5-0");
    CHECK_STR(joined(r.feed.previous()), "Kickflip");
}

// ---- one trick with a spin in the same air ----------------------------------------------------------------------

static void kickflip_popped_into_a_frontside_180_is_one_name() {
    Ride r;
    // the kickflip is announced on the ground at the pop, then the air spins half a turn
    r.announce("ID_TRICK_FLIP_KICKFLIP");
    r.take_off();
    r.spin(180);
    r.land();

    CHECK_STR(r.feed.current(), "FS 180 Kickflip");
    CHECK_EQ(r.feed.items().size(), size_t(1));
}

static void kickflip_announced_in_a_backside_180_air_is_one_name() {
    Ride r;
    r.take_off();

    r.announce("ID_TRICK_FLIP_KICKFLIP");
    r.spin(-180);
    r.land();

    CHECK_STR(r.feed.current(), "BS 180 Kickflip");
    CHECK_EQ(r.feed.items().size(), size_t(1));
}

static void the_spin_shows_live_while_the_air_runs() {
    Ride r;
    r.announce("ID_TRICK_FLIP_KICKFLIP");
    r.take_off();

    r.spin(180);

    CHECK_STR(r.feed.current(), "FS 180 Kickflip");
}

// ---- stance: switch / fakie / nollie ----------------------------------------------------------------------------

static void ollie_after_a_180_into_switch_is_a_switch_ollie() {
    // a FS 180 ollie lands rolling tail first (Skate: fakie, natural feet)
    Ride r;
    r.announce("ID_TRICK_FLIP_OLLIE");
    r.take_off();
    r.spin(180);
    r.land();
    r.close(10.0f);
    // the ollie flick now pops the nose, the trailing end (Skate announces its nollie animation)
    r.announce("ID_TRICK_FLIP_NOLLIE", kFakie);

    CHECK_STR(r.feed.current(), "Switch Ollie");
}

static void ollie_in_switch_stance_is_a_switch_ollie() {
    const Lang l = skate_lang();

    const std::string n = name(l, "ID_TRICK_FLIP_OLLIE", kSwitch, 0);

    CHECK_STR(n, "Switch Ollie");
}

static void nollie_and_fakie_named_in_the_natural_stance() {
    const Lang l = skate_lang();
    // rolling nose first
    CHECK_STR(name(l, "ID_TRICK_FLIP_OLLIE", kNatural, 0), "Ollie");
    CHECK_STR(name(l, "ID_TRICK_FLIP_NOLLIE", kNatural, 0), "Nollie");
    CHECK_STR(name(l, "ID_TRICK_FLIP_NOLLIE_KICKFLIP", kNatural, 0), "Nollie Kickflip");
    CHECK_STR(name(l, "ID_TRICK_FLIP_NOLLIE_360_INWARD_HEELFLIP", kNatural, 0), "Nollie 360 Inward Heel");
    // rolling tail first (fakie): the tail is the leading end
    CHECK_STR(name(l, "ID_TRICK_FLIP_OLLIE", kFakie, 0), "Fakie Ollie");
    CHECK_STR(name(l, "ID_TRICK_FLIP_360_FLIP", kFakie, 0), "Fakie 360 Flip");
    // ... and a nose pop there is a switch trick, never "Fakie Nollie"
    CHECK_STR(name(l, "ID_TRICK_FLIP_NOLLIE_KICKFLIP", kFakie, 0), "Switch Kickflip");
    CHECK_STR(name(l, "ID_TRICK_FLIP_N_KICKFLIP_UNDERFLIP", kFakie, 0), "Switch Kickflip Underflip");
}

static void nollie_and_fakie_named_in_the_switch_stance() {
    const Lang l = skate_lang();
    // switch feet rolling nose first
    CHECK_STR(name(l, "ID_TRICK_FLIP_HEELFLIP", kSwitch, 0), "Switch Heelflip");
    CHECK_STR(name(l, "ID_TRICK_FLIP_NOLLIE_HEELFLIP", kSwitch, 0), "Switch Nollie Heelflip");
    // switch feet rolling tail first: the body is back in its natural stance
    CHECK_STR(name(l, "ID_TRICK_FLIP_KICKFLIP", kSwitchFakie, 0), "Nollie Kickflip");
    CHECK_STR(name(l, "ID_TRICK_FLIP_OLLIE", kSwitchFakie, 0), "Nollie");
    CHECK_STR(name(l, "ID_TRICK_FLIP_NOLLIE_KICKFLIP", kSwitchFakie, 0), "Kickflip");
}

static void stance_and_spin_together() {
    const Lang l = skate_lang();

    CHECK_STR(name(l, "ID_TRICK_FLIP_OLLIE", kSwitch, 180), "Switch FS 180");
    CHECK_STR(name(l, "ID_TRICK_FLIP_NOLLIE", kFakie, 180), "Switch FS 180");
    CHECK_STR(name(l, "ID_TRICK_FLIP_KICKFLIP", kFakie, 180), "Fakie FS 180 Kickflip");
    CHECK_STR(name(l, "ID_TRICK_FLIP_NOLLIE", kNatural, -180), "Nollie BS 180");
    CHECK_STR(name(l, "ID_TRICK_FLIP_NOLLIE_HEELFLIP", kNatural, -180), "Nollie BS 180 Heelflip");
    CHECK_STR(name(l, "ID_TRICK_FLIP_OLLIE", kNatural, -360), "BS 360");
    CHECK_STR(name(l, "", kSwitch, 180), "Switch FS 180");
}

static void tricks_without_a_pop_take_the_stance_only() {
    const Lang l = skate_lang();

    CHECK_STR(name(l, "GRIND_FS_5_0", kSwitch, 0), "Switch FS 5-0");
    CHECK_STR(name(l, "GRIND_FS_5_0", kFakie, 0), "Fakie FS 5-0");
    CHECK_STR(name(l, "ID_TRICK_GROUND_TRICK_MANUAL", kFakie, 0), "Fakie Manual");
    CHECK_STR(name(l, "ID_TRICK_GROUND_TRICK_FAKIE_MANUAL", kFakie, 0), "Fakie Manual");
    CHECK_STR(name(l, "ID_TRICK_FLIP_LATE_KICKFLIP", kNatural, 0), "Late Kickflip");
    CHECK_STR(name(l, "ID_TRICK_GRAB_STIFFY", kSwitchFakie, -180), "BS 180 Stiffy");
}

static void the_pop_end_comes_from_the_label() {
    const Lang l = skate_lang();

    CHECK_EQ(pop_of(l, "ID_TRICK_FLIP_KICKFLIP") == Pop::Tail, true);
    CHECK_EQ(pop_of(l, "ID_TRICK_FLIP_OLLIE") == Pop::Tail, true);
    CHECK_EQ(pop_of(l, "ID_TRICK_FLIP_NOLLIE") == Pop::Nose, true);
    CHECK_EQ(pop_of(l, "ID_TRICK_FLIP_N_KICKFLIP_UNDERFLIP") == Pop::Nose, true);
    CHECK_EQ(pop_of(l, "ID_TRICK_FLIP_LATE_KICKFLIP") == Pop::None, true);
    CHECK_EQ(pop_of(l, "GRIND_FS_5_0") == Pop::None, true);
}

static void without_the_language_table_names_still_follow_the_stance_rules() {
    const Lang none;

    CHECK_STR(name(none, "ID_TRICK_FLIP_NOLLIE_KICKFLIP", kFakie, 0), "Switch Kickflip");
    CHECK_STR(name(none, "ID_TRICK_FLIP_KICKFLIP", kFakie, 0), "Fakie Kickflip");
    CHECK_STR(name(none, "ID_TRICK_FLIP_NOLLIE", kNatural, 0), "Nollie");
    CHECK_STR(name(none, "ID_TRICK_FLIP_LATE_KICKFLIP", kFakie, 0), "Fakie Late Kickflip");
}

static void fs_bs_swap_follows_tricks_spin_flip() {
    Lang l = skate_lang();
    l.spin_flip = true;

    const std::string n = name(l, "ID_TRICK_FLIP_KICKFLIP", kNatural, 180);

    CHECK_STR(n, "BS 180 Kickflip");
}

// ---- conversions, grabs, prefix rules and the sequence count ----------------------------------------------------

static void a_conversion_renames_the_current_trick_in_place() {
    Ride r;
    r.announce("GRIND_FS_5_0");
    r.announce("ID_TRICK_FLIP_KICKFLIP");
    // the label changes with no new announce serial
    const Step s = r.convert("ID_TRICK_FLIP_HEELFLIP");

    CHECK_STR(r.feed.current(), "Heelflip");
    CHECK_STR(joined(r.feed.previous()), "FS 5-0");
    CHECK_EQ(s.renamed.size(), size_t(1));
    CHECK_EQ(s.announced.size(), size_t(0));
}

static void a_conversion_keeps_the_latched_stance_and_the_spin() {
    // a fakie kickflip popped into a frontside half turn
    Ride r;
    r.announce("ID_TRICK_FLIP_KICKFLIP", kFakie);
    r.take_off();
    r.spin(180);
    // converted mid-air while the scorer's current stance reads natural
    r.convert("ID_TRICK_FLIP_HEELFLIP", kNatural);

    CHECK_STR(r.feed.current(), "Fakie FS 180 Heelflip");
    CHECK_EQ(r.feed.items().size(), size_t(1));
}

static void the_spin_stays_on_the_flip_when_a_grab_follows_in_the_same_air() {
    Ride r;
    r.announce("ID_TRICK_FLIP_KICKFLIP");
    r.take_off();
    r.spin(180);
    // a grab announced later in the same air, then the landing
    r.announce("ID_TRICK_GRAB_STIFFY");
    r.land();

    CHECK_STR(r.feed.current(), "Stiffy");
    CHECK_STR(joined(r.feed.previous()), "FS 180 Kickflip");
}

static void prefix_table_matches_the_documented_rules() {
    struct Row {
        uint32_t flags;
        Pop pop;
        Prefix want;
    };
    const Row rows[] = {
        {kNatural, Pop::Tail, {false, false, false}},     {kNatural, Pop::Nose, {false, false, true}},
        {kNatural, Pop::None, {false, false, false}},     {kSwitch, Pop::Tail, {true, false, false}},
        {kSwitch, Pop::Nose, {true, false, true}},        {kSwitch, Pop::None, {true, false, false}},
        {kFakie, Pop::Tail, {false, true, false}},        {kFakie, Pop::Nose, {true, false, false}},
        {kFakie, Pop::None, {false, true, false}},        {kSwitchFakie, Pop::Tail, {false, false, true}},
        {kSwitchFakie, Pop::Nose, {false, false, false}}, {kSwitchFakie, Pop::None, {false, false, false}},
    };
    for (const Row& row : rows) {
        const Prefix got = prefix_for(row.flags, row.pop);

        CHECK_EQ(got == row.want, true);
    }
}

static void the_fallback_pop_rule_agrees_with_the_table() {
    const Lang with = skate_lang(), without;
    const char* ids[] = {"ID_TRICK_FLIP_OLLIE",          "ID_TRICK_FLIP_KICKFLIP",       "ID_TRICK_FLIP_NOLLIE_KICKFLIP",
                         "ID_TRICK_FLIP_LATE_KICKFLIP",  "ID_TRICK_FLIP_BACKFOOT_KICKFLIP", "ID_TRICK_FLIP_UNDERFLIP",
                         "ID_TRICK_FLIP_DARKCATCH",      "ID_TRICK_FLIP_KICKFLIP_UNDERFLIP", "GRIND_FS_5_0"};
    for (const char* id : ids) {
        const Pop a = pop_of(with, id), b = pop_of(without, id);

        if (a != b) std::printf("  pop mismatch for %s\n", id);
        CHECK_EQ(a == b, true);
    }
}

static void the_sequence_count_includes_tricks_past_the_kept_items() {
    Ride r;

    for (int i = 0; i < 10; ++i) r.announce(i % 2 ? "ID_TRICK_FLIP_KICKFLIP" : "GRIND_FS_5_0");

    CHECK_EQ(r.feed.sequence_tricks(), size_t(10));
    CHECK_EQ(r.feed.items().size(), Feed::kMaxItems);
}

int main() {
    kickflip_shows_kickflip_as_the_current_trick();
    kickflip_then_manual_shows_manual_as_the_current_trick();
    kickflip_manual_then_180_shows_the_180_as_the_current_trick();
    a_long_line_keeps_only_the_current_trick_and_two_before_it();
    a_new_sequence_starts_with_only_its_own_trick();
    landing_keeps_the_names_up_for_the_result_panel();
    kickflip_popped_into_a_frontside_180_is_one_name();
    kickflip_announced_in_a_backside_180_air_is_one_name();
    the_spin_shows_live_while_the_air_runs();
    ollie_after_a_180_into_switch_is_a_switch_ollie();
    ollie_in_switch_stance_is_a_switch_ollie();
    nollie_and_fakie_named_in_the_natural_stance();
    nollie_and_fakie_named_in_the_switch_stance();
    stance_and_spin_together();
    tricks_without_a_pop_take_the_stance_only();
    the_pop_end_comes_from_the_label();
    without_the_language_table_names_still_follow_the_stance_rules();
    fs_bs_swap_follows_tricks_spin_flip();
    a_conversion_renames_the_current_trick_in_place();
    a_conversion_keeps_the_latched_stance_and_the_spin();
    the_spin_stays_on_the_flip_when_a_grab_follows_in_the_same_air();
    prefix_table_matches_the_documented_rules();
    the_fallback_pop_rule_agrees_with_the_table();
    the_sequence_count_includes_tricks_past_the_kept_items();
    if (g_fail) {
        std::printf("trick_names_test: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("trick_names_test: all checks passed\n");
    return 0;
}
