// standalone checks of impulse_core.hpp (sum of the runtime's impulses per entity).
#include "../src/impulse_core.hpp"

#include <cmath>
#include <cstdio>

static int g_fail = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                                \
        }                                                            \
    } while (0)

static SvDynamicImpulse rec(uint32_t tag, float px, float jx) {
    SvDynamicImpulse r{};
    r.size = sizeof(SvDynamicImpulse);
    r.tag = tag;
    r.point = {px, 0, 0};
    r.impulse = {jx, 0, 0};
    return r;
}

int main() {
    {
        std::vector<SvDynamicImpulse> in{rec(5, 0, 300), rec(5, 1, 40)};
        for (SvDynamicImpulse& r : in) r.body_flags = SV_BODY_NO_REPLY;

        const impulse::Apply a = impulse::plan(in, 5);

        CHECK(!a.any && a.jx == 0.0f);  // a mission entity's or mover's records are never applied
    }
    {
        std::vector<SvDynamicImpulse> in{rec(7, 0, 2), rec(7, 1, 6), rec(9, 50, 100)};

        const impulse::Apply a = impulse::plan(in, 7);

        CHECK(a.any);
        CHECK(std::fabs(a.jx - 8.0f) < 1e-5f && a.jy == 0 && a.jz == 0);
        CHECK(std::fabs(a.px - 0.75f) < 1e-5f);
    }
    {
        std::vector<SvDynamicImpulse> in{rec(3, 2, 5000)};

        const impulse::Apply a = impulse::plan(in, 3);

        CHECK(a.any && a.jx == 5000.0f);  // no clamp
    }
    {
        std::vector<SvDynamicImpulse> in{rec(3, 2, 5)};

        const bool another_tag = impulse::plan(in, 4).any;
        const bool no_records = impulse::plan({}, 3).any;

        CHECK(!another_tag);
        CHECK(!no_records);
    }
    {
        std::vector<SvDynamicImpulse> in{rec(3, 2, 5), rec(3, 4, -5)};  // opposite: sums to zero, point = the plain mean

        const impulse::Apply a = impulse::plan(in, 3);

        CHECK(a.any && a.jx == 0.0f && std::fabs(a.px - 3.0f) < 1e-5f);
    }
    {  // held verdict (impulse::verdict): GTA did not move a prop the impulse should have moved
        using impulse::Observed;
        using impulse::Verdict;
        impulse::Apply a{};
        a.any = true;
        a.jx = 600;  // 200 kg: 3 m/s horizontal
        const Observed nothing_seen;  // a real fixture: nothing moves under a large push
        Observed still;
        still.add(0.0f, 0.0f, 0.0f);
        Observed tip;  // a cone tipping in place: no travel, but it turns
        tip.add(0.0f, 2.0f, 0.0f);
        Observed slid;  // it slid: speed seen right after the push
        slid.add(2.5f, 0.0f, 0.02f);
        impulse::Apply slow = a;
        slow.jx = 120;  // 0.6 m/s: friction can stop that inside the sample window, no verdict
        impulse::Apply vert{};
        vert.any = true;
        vert.jz = 5000;  // landing on a crate: into the support, no verdict

        const Verdict fixture = impulse::verdict(a, 200.0f, nothing_seen);
        const Verdict stood_still = impulse::verdict(a, 200.0f, still);
        const Verdict tipped = impulse::verdict(a, 200.0f, tip);
        const Verdict slid_away = impulse::verdict(a, 200.0f, slid);
        const Verdict too_slow = impulse::verdict(slow, 200.0f, Observed{});
        const Verdict into_support = impulse::verdict(vert, 100.0f, Observed{});
        const Verdict no_mass = impulse::verdict(a, 0.0f, Observed{});
        const Verdict no_push = impulse::verdict(impulse::Apply{}, 200.0f, Observed{});

        CHECK(fixture == Verdict::Held);
        CHECK(stood_still == Verdict::Held);
        CHECK(tipped == Verdict::Moved);
        CHECK(slid_away == Verdict::Moved);
        CHECK(too_slow == Verdict::NoVerdict);
        CHECK(into_support == Verdict::NoVerdict);
        CHECK(no_mass == Verdict::NoVerdict);
        CHECK(no_push == Verdict::NoVerdict);
    }
    {  // held_after: the sticky "GTA holds this prop" flag across pushes; GTA uproots a prop past its own threshold
        using impulse::Verdict;
        CHECK(impulse::held_after(false, Verdict::Held));    // a 100 N s push left the bin standing: held
        CHECK(!impulse::held_after(true, Verdict::Moved));   // a later 110 N s push uprooted it: free again
        CHECK(impulse::held_after(true, Verdict::NoVerdict));  // a push too small to judge keeps what was known
        CHECK(!impulse::held_after(false, Verdict::NoVerdict));
        CHECK(!impulse::held_after(false, Verdict::Moved));
        CHECK(impulse::held_after(true, Verdict::Held));
    }
    {  // held_after_scan: a held prop is not judged by pushes; the regular scan frees it once GTA has moved it
        CHECK(impulse::held_after_scan(true, 0.0f));
        CHECK(impulse::held_after_scan(true, impulse::kMeasureTolM));  // within the tolerance: not a move
        CHECK(!impulse::held_after_scan(true, impulse::kMeasureTolM + 0.01f));  // a car shoved it: free again
        CHECK(impulse::held_after_scan(true, NAN));  // no reading: keeps what was known
        CHECK(!impulse::held_after_scan(false, 0.0f));
        CHECK(!impulse::held_after_scan(false, 3.0f));
    }
    {  // follow_radius_m: 1.5 m plus twice the travel over one follow interval, speed capped at 20 m/s
        CHECK(std::fabs(impulse::follow_radius_m(0.0f, 100) - 1.5f) < 1e-6f);
        CHECK(std::fabs(impulse::follow_radius_m(5.0f, 100) - 2.5f) < 1e-6f);
        CHECK(std::fabs(impulse::follow_radius_m(50.0f, 100) - 5.5f) < 1e-6f);
    }
    {  // names_tracked_prop: which handle (or scanned object of the same model) is still the tracked prop
        CHECK(impulse::names_tracked_prop(0.3f, 1.5f, false, INFINITY));
        CHECK(impulse::names_tracked_prop(1.5f, 1.5f, false, INFINITY));
        // the stale handle now answers for the same-model neighbour 2 m away: not this prop
        CHECK(!impulse::names_tracked_prop(2.0f, 1.5f, false, INFINITY));
        // another track was refreshed with this handle this tick: it is that prop, however close
        CHECK(!impulse::names_tracked_prop(0.0f, 1.5f, true, INFINITY));
        CHECK(!impulse::names_tracked_prop(NAN, 1.5f, false, INFINITY));  // no pose: unproven
        // within the radius, but another track of the model stands nearer to it: that track's prop (as a focused scan,
        // which takes the nearest, would decide)
        CHECK(!impulse::names_tracked_prop(1.0f, 1.5f, false, 0.4f));
        CHECK(impulse::names_tracked_prop(0.4f, 1.5f, false, 1.0f));
        CHECK(impulse::names_tracked_prop(0.5f, 1.5f, false, 0.5f));  // a tie stays with the track asking
    }
    {  // travels_unfollowed: a prop that may have moved metres since it was last seen, with no focused scan after it
        CHECK(impulse::travels_unfollowed(true, true, false, false));    // followed after a push, handle gone stale
        CHECK(!impulse::travels_unfollowed(true, false, false, false));  // followed, handle fresh: seen where it is
        CHECK(impulse::travels_unfollowed(false, false, true, true));    // held, pushed since its scan: may be uprooted
        CHECK(!impulse::travels_unfollowed(false, false, true, false));  // held, not pushed since: where it was
        CHECK(!impulse::travels_unfollowed(false, true, false, true));   // neither followed nor held
    }
    std::printf(g_fail ? "impulse_core_test: FAILED\n" : "impulse_core_test: ok\n");
    return g_fail ? 1 : 0;
}
