// vise-skate trick display, pure core (no natives, no Windows): trick names and the live trick feed.
// Used by trick_hud.cpp; checked by tests/trick_names_test.cpp.
//
// Names. Skate's scorer announces a scorable label ("ID_TRICK_FLIP_KICKFLIP", "ID_TRICK_FLIP_NOLLIE_KICKFLIP",
// "GRIND_FS_5_0") and latches the stance at the announce: switch (SV_SCORE_SWITCH = relative stance, the feet are in
// the non-natural stance) and fakie (SV_SCORE_FAKIE = the board rolls tail first). The pop end comes from the label
// itself: Skate picks the nollie animation (front foot pops the nose) or the ollie one (back foot pops the tail), and
// the label says which. SV_SCORE_NOLLIE (weight toward the travel end) is not used: it is sampled at the announce, after
// the pop, and reads false for nollies and true for every fakie trick (seen in vise.log).
//
// From those three facts the prefix follows the skateboarding convention (direction of travel vs pop end):
//   rolling nose first:  tail pop -> ""        nose pop -> "Nollie"       (+ "Switch" first when the feet are switch)
//   fakie, natural feet: tail pop -> "Fakie"   nose pop -> "Switch"       (the body is in switch stance; a 180 into
//                                                                           fakie then an ollie is a "Switch Ollie")
//   fakie, switch feet:  tail pop -> "Nollie"  nose pop -> ""             (the body is back in its natural stance; Skate's
//                                                                           own stance badge shows nothing here)
//   no pop (grabs, grinds, manuals, late flips): "Switch" (switch, nose first) / "Fakie" (fakie, natural feet) / "".
// Then the air spin in Skate's own order ("180 BS Powerslide", "Fakie 180", "180 Kickflip"): one name per trick,
// "Fakie FS 180 Kickflip", "Nollie BS 180 Heelflip"; a plain ollie with a spin is just the spin ("Switch FS 180").
// Skate's own label is used whenever it already is the right name ("Nollie Kickflip", "Nollie 360 Inward Heel").
//
// Feed. Skate's trickdisplay movie (trickdisplay.json, RefreshTrickName / UpdateTrickNames / CurrentTrickModified)
// shows the CURRENT trick big (slot state "0": scale 1.45, alpha 0.8) and moves the one before down, smaller and dimmer
// ("0-1": scale 1.0, alpha 0.7), the one before that dimmer still ("1-2": alpha 0.45); a fourth reuses the oldest slot.
// A modified trick (a spin, a conversion) rewrites the current name in place. Names are never joined into one string.
// The names stay up after the landing until the line ends (UpdateTrickScoring -> Clear -> outro).
#pragma once

#include <skatev_runtime.h>

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace trick_names {

// ---------------------------------------------------------------------------------------------------------------------
// language
// ---------------------------------------------------------------------------------------------------------------------

inline std::string title_word(std::string w) {
    if (w == "BS" || w == "FS" || w == "360" || w == "180" || w == "540") return w;
    for (size_t i = 0; i < w.size(); ++i)
        w[i] = static_cast<char>(i == 0 ? std::toupper(static_cast<unsigned char>(w[i]))
                                        : std::tolower(static_cast<unsigned char>(w[i])));
    return w;
}

// A label ID as text when the language table lacks it (formatting only: SK8V's PrettyTrick plus title case).
inline std::string prettify(std::string s) {
    for (const char* pre : {"ID_TRICK_", "GRIND_"})
        if (s.rfind(pre, 0) == 0) s = s.substr(std::strlen(pre));
    for (const char* pre : {"FLIP_", "GRAB_", "GROUND_TRICK_", "OFFBOARD_", "SPECIAL_"})
        if (s.rfind(pre, 0) == 0) s = s.substr(std::strlen(pre));
    if (auto p = s.find("50_50"); p != std::string::npos) s.replace(p, 5, "50-50");
    std::string out, w;
    for (char c : s + "_") {
        if (c == '_') {
            if (!w.empty()) out += (out.empty() ? "" : " ") + title_word(w);
            w.clear();
        } else {
            w.push_back(c);
        }
    }
    return out.empty() ? s : out;
}

// Skate 3's English language table (trickdisplay.json "language") or nothing (no assets).
struct Lang {
    std::function<const std::string*(const std::string& id)> find;  // empty: no table
    std::function<void(const std::string& id, const std::string& shown)> missing;  // optional: a label not in the table
    bool spin_flip = false;  // tricks_spin_flip: FS and BS swapped

    bool table() const { return static_cast<bool>(find); }
    bool has(const std::string& id) const {
        const std::string* s = find ? find(id) : nullptr;
        return s && !s->empty();
    }
    std::string text(const std::string& id, const char* def) const {
        const std::string* s = find ? find(id) : nullptr;
        return s && !s->empty() ? *s : std::string(def);
    }
    std::string label(const std::string& id) const {
        if (const std::string* s = find ? find(id) : nullptr; s && !s->empty()) return *s;
        std::string p = prettify(id);
        if (missing && table()) missing(id, p);
        return p;
    }
};

// ---------------------------------------------------------------------------------------------------------------------
// pop end (from the scorable label)
// ---------------------------------------------------------------------------------------------------------------------

enum class Pop : uint8_t { None, Tail, Nose };

// The tail (ollie) version of a nose (nollie) label, "" when the label is no nollie: "ID_TRICK_FLIP_NOLLIE" ->
// "ID_TRICK_FLIP_OLLIE", "ID_TRICK_FLIP_NOLLIE_KICKFLIP" -> "ID_TRICK_FLIP_KICKFLIP", "ID_TRICK_FLIP_N_KICKFLIP_UNDERFLIP"
// -> "ID_TRICK_FLIP_KICKFLIP_UNDERFLIP", "ID_TRICK_DARKCATCH_N_360FLIP" -> "ID_TRICK_DARKCATCH_360FLIP".
inline std::string tail_counterpart(std::string_view id) {
    constexpr std::string_view flip = "ID_TRICK_FLIP_", dark = "ID_TRICK_DARKCATCH_";
    if (id == "ID_TRICK_FLIP_NOLLIE") return "ID_TRICK_FLIP_OLLIE";
    for (std::string_view fam : {flip, dark}) {
        if (id.substr(0, fam.size()) != fam) continue;
        const std::string_view rest = id.substr(fam.size());
        for (std::string_view n : {std::string_view("NOLLIE_"), std::string_view("N_")})
            if (rest.size() > n.size() && rest.substr(0, n.size()) == n)
                return std::string(fam) + std::string(rest.substr(n.size()));
    }
    return {};
}

// The nose (nollie) label candidates of a tail label, most likely first.
inline std::vector<std::string> nose_counterparts(std::string_view id) {
    constexpr std::string_view flip = "ID_TRICK_FLIP_", dark = "ID_TRICK_DARKCATCH_";
    if (id == "ID_TRICK_FLIP_OLLIE") return {"ID_TRICK_FLIP_NOLLIE"};
    std::vector<std::string> out;
    if (id.substr(0, flip.size()) == flip) {
        const std::string rest(id.substr(flip.size()));
        out.push_back(std::string(flip) + "NOLLIE_" + rest);
        out.push_back(std::string(flip) + "N_" + rest);
    } else if (id.substr(0, dark.size()) == dark) {
        out.push_back(std::string(dark) + "N_" + std::string(id.substr(dark.size())));
    }
    return out;
}

// Which end the trick popped off. A tail trick is one Skate has a nollie version of (in the language table; without
// the table: a flip label that is no late / dark / one-foot / class label).
inline Pop pop_of(const Lang& lang, const std::string& id) {
    if (!tail_counterpart(id).empty()) return Pop::Nose;
    if (lang.table()) {
        for (const std::string& n : nose_counterparts(id))
            if (lang.has(n)) return Pop::Tail;
        return Pop::None;
    }
    // Without the table: the flip labels the table has no nollie version of are no-pop, the rest pop off the tail.
    if (id == "ID_TRICK_FLIP_OLLIE") return Pop::Tail;
    if (id.rfind("ID_TRICK_FLIP_", 0) != 0 && id.rfind("ID_TRICK_DARKCATCH_", 0) != 0) return Pop::None;
    if (id == "ID_TRICK_FLIP_UNDERFLIP" || id == "ID_TRICK_FLIP_DARKCATCH") return Pop::None;
    for (const char* w : {"LATE", "DARK_SLIDE", "DARKTOLIGHT", "DSOUT", "ONEFOOT", "CLASS", "GRIND", "EXTRA", "BACKFOOT"})
        if (id.find(w) != std::string::npos) return Pop::None;
    return Pop::Tail;
}

// ---------------------------------------------------------------------------------------------------------------------
// prefix and name
// ---------------------------------------------------------------------------------------------------------------------

struct Prefix {
    bool switch_word = false, fakie_word = false, nollie_word = false;
    bool operator==(const Prefix&) const = default;
};

// flags: the scorer's stance at the announce (SV_SCORE_SWITCH / SV_SCORE_FAKIE). See the table at the top.
inline Prefix prefix_for(uint32_t flags, Pop pop) {
    const bool sw = (flags & SV_SCORE_SWITCH) != 0, fakie = (flags & SV_SCORE_FAKIE) != 0;
    Prefix p;
    if (!fakie) {
        p.switch_word = sw;
        p.nollie_word = pop == Pop::Nose;
    } else if (!sw) {
        if (pop == Pop::Nose) p.switch_word = true;
        else p.fakie_word = true;
    } else {
        p.nollie_word = pop == Pop::Tail;
    }
    return p;
}

inline bool starts_with_word(const std::string& s, const std::string& w) {
    return !w.empty() && s.size() >= w.size() && s.compare(0, w.size(), w) == 0 &&
           (s.size() == w.size() || s[w.size()] == ' ');
}

// "FS 180" / "BS 360" (Skate 3's ID_TRICK_AIR_FS_SPIN / _BS_SPIN), "" for no spin. deg: + frontside, - backside.
inline std::string spin_text(const Lang& lang, int deg) {
    if (deg == 0) return {};
    const bool fs = (deg > 0) != lang.spin_flip;
    return lang.text(fs ? "ID_TRICK_AIR_FS_SPIN" : "ID_TRICK_AIR_BS_SPIN", fs ? "FS" : "BS") + " " +
           std::to_string(std::abs(deg));
}

// The display name of one trick. id: the scorer's label ("" for a spin with no trick announced in its air).
inline std::string name(const Lang& lang, const std::string& id, uint32_t flags, int spin_deg) {
    const Pop pop = id.empty() ? Pop::None : pop_of(lang, id);
    const Prefix pre = prefix_for(flags, pop);
    const std::string tail_id = pop == Pop::Nose ? tail_counterpart(id) : id;
    const bool ollie = tail_id == "ID_TRICK_FLIP_OLLIE";
    const std::string stance = pre.switch_word ? lang.text("ID_TRICK_MODIFIER_SWITCH_STANCE", "Switch")
                               : pre.fakie_word ? lang.text("ID_TRICK_MODIFIER_FAKIE", "Fakie")
                                                : std::string();
    std::string out;
    auto add = [&](const std::string& w) {
        if (!w.empty()) out += (out.empty() ? "" : " ") + w;
    };
    if (pre.nollie_word && spin_deg == 0) {  // Skate's own nollie label: "Nollie Kickflip", "Nollie 360 Inward Heel"
        std::string nose_label;
        if (pop == Pop::Nose) nose_label = lang.label(id);
        else
            for (const std::string& n : nose_counterparts(tail_id))
                if (lang.has(n)) {
                    nose_label = lang.label(n);
                    break;
                }
        if (!nose_label.empty()) {
            add(stance);
            add(nose_label);
            return out;
        }
    }
    const std::string base = id.empty() ? std::string() : lang.label(tail_id);
    if (!starts_with_word(base, stance)) add(stance);  // "Fakie Manual" already says it
    if (pre.nollie_word) add(lang.text("ID_TRICK_FLIP_NOLLIE", "Nollie"));
    add(spin_text(lang, spin_deg));
    if (!(ollie && (spin_deg != 0 || pre.nollie_word))) add(base);  // "FS 180", "Nollie BS 180": the ollie is implied
    return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// live feed
// ---------------------------------------------------------------------------------------------------------------------

// The scorer this tick (sv_get_score_state).
struct ScoreIn {
    bool active = false;
    std::string name;  // trick_utf8
    uint32_t flags = 0;
    float sequence_score = 0;
};

// The scorer's air spin and serials this tick (sv_get_air_spin; have = false: older runtime).
struct SpinIn {
    bool have = false;
    int degrees = 0;  // the air in progress
    bool in_air = false;
    uint32_t air_serial = 0;
    int last_degrees = 0;  // the last finished air, counted at its end
    uint32_t announce_serial = 0;
    uint32_t announce_air = 0;  // 0: the latest announce was on the ground
};

struct Item {
    std::string id;    // scorer label ("" for a spin on its own)
    std::string text;  // display name
    uint32_t flags = 0;
    int spin = 0;       // degrees, + frontside, - backside
    uint64_t at = 0;    // ms, when announced
    uint32_t air = 0;   // the air serial it was announced in (0: on the ground)
    bool spin_only = false;
};

// What one step did (for the caller's log and panels).
struct Step {
    bool started = false;  // a sequence began this tick
    bool closed = false;   // a sequence ended this tick
    bool banked = false;   // ... with a score (landed), else bailed
    std::vector<Item> announced;  // tricks announced this tick
    std::vector<Item> renamed;    // tricks renamed in place this tick (scorer conversions)
    bool air_ended = false;       // an air ended this tick with a spin
    int air_spin = 0;
    std::string air_item;  // the trick that spin went on ("" none, "(spin only)")
};

class Feed {
public:
    static constexpr size_t kMaxItems = 8;      // kept for spin attribution (a few airs back)
    static constexpr size_t kShownPrevious = 2; // Skate's movie: the current trick + the two before it

    explicit Feed(Lang lang = {}) : lang_(std::move(lang)) {}

    // New language (the assets loaded): renames the items.
    void set_lang(Lang lang) {
        lang_ = std::move(lang);
        for (Item& it : items_) it.text = name(lang_, it.id, it.flags, it.spin);
    }

    // Not riding: forget everything (the next ride's first tick only records the serials).
    void reset() {
        items_.clear();
        prev_active_ = false;
        last_name_.clear();
        seq_tricks_ = 0;
        serials_ = false;
        air_done_ = true;
        air_item_ = -1;
        air_start_ = land_at_ = 0;
    }

    Step step(uint64_t now, const ScoreIn& sc, const SpinIn& sp) {
        Step out;
        const bool active = sc.active;
        if (active && !prev_active_) {  // a new sequence: the old names give way
            items_.clear();
            air_item_ = -1;
            seq_tricks_ = 0;
            out.started = true;
        }
        if (sp.have && !serials_) {  // first tick of a ride: earlier rides' serials are not new events
            serials_ = true;
            seen_air_ = sp.air_serial;
            seen_announce_ = sp.announce_serial;
            air_done_ = true;
        }
        auto push = [&](const std::string& id) {
            Item it;
            it.id = id;
            it.flags = sc.flags;
            it.at = now;
            it.air = sp.announce_air;
            it.text = name(lang_, it.id, it.flags, 0);
            out.announced.push_back(it);
            add(std::move(it));
            ++seq_tricks_;
        };
        // The scorer's announce serial says a trick was announced (a repeat of the same trick too). A new label with
        // no new announce is a conversion (scoring_runtime.rs: the converted carrier keeps its announced state): the
        // trick in progress is renamed in place, keeping its latched stance and its spin (Skate's CurrentTrickModified).
        bool announced = false;
        if (sp.have && sp.announce_serial != seen_announce_) {
            seen_announce_ = sp.announce_serial;
            announced = true;
            if (active && !sc.name.empty()) push(sc.name);
        }
        if (!announced && active && !sc.name.empty() && sc.name != last_name_)
            for (size_t i = items_.size(); i-- > 0;)
                if (!items_[i].spin_only) {
                    Item& it = items_[i];
                    if (it.id != sc.name) {
                        it.id = sc.name;
                        it.text = name(lang_, it.id, it.flags, it.spin);
                        out.renamed.push_back(it);
                    }
                    break;
                }
        if (sp.have) spins(now, active, sc, sp, out);
        if (!active && prev_active_) {
            out.closed = true;
            out.banked = sc.sequence_score > 0.0f && sc.sequence_score == sc.sequence_score;
        }
        prev_active_ = active;
        last_name_ = sc.name;
        return out;
    }

    const std::vector<Item>& items() const { return items_; }
    // Tricks in this sequence so far (items() keeps only the last kMaxItems).
    size_t sequence_tricks() const { return seq_tricks_; }
    bool empty() const { return items_.empty(); }
    // The trick happening now (the newest), "" when none.
    std::string current() const { return items_.empty() ? std::string() : items_.back().text; }
    // The tricks before it that Skate keeps on screen, newest first (at most kShownPrevious).
    std::vector<std::string> previous() const {
        std::vector<std::string> v;
        for (size_t i = items_.size(); i-- > 1 && v.size() < kShownPrevious;) v.push_back(items_[i - 1].text);
        return v;
    }

private:
    void add(Item it) {
        items_.push_back(std::move(it));
        if (items_.size() > kMaxItems) {
            items_.erase(items_.begin());
            if (air_item_ >= 0) --air_item_;
        }
    }
    void set_spin(int i, int deg) {
        Item& it = items_[static_cast<size_t>(i)];
        if (it.spin != deg) it.spin = deg, it.text = name(lang_, it.id, it.flags, it.spin);
    }
    void drop(int i) {
        if (items_[static_cast<size_t>(i)].spin_only && seq_tricks_) --seq_tricks_;
        items_.erase(items_.begin() + i);
        if (air_item_ == i) air_item_ = -1;
        else if (air_item_ > i) --air_item_;
    }
    static bool pop_trick(const std::string& id) {
        return id.rfind("ID_TRICK_FLIP_", 0) == 0 || id.find("OLLIE") != std::string::npos;
    }

    // Each air's spin goes on the pop trick announced on the ground within 300 ms before it, else on the first trick
    // announced in that air, else on its own ("FS 180"); once on a trick it stays there. Live while the air runs; the scorer's count at the
    // air's end (latched in the runtime, so a landing inside one frame batch is not lost) is final.
    void spins(uint64_t now, bool active, const ScoreIn& sc, const SpinIn& sp, Step& out) {
        if (sp.air_serial != seen_air_) {  // a new air began (perhaps already over)
            seen_air_ = sp.air_serial;
            air_start_ = now;
            air_item_ = -1;
            air_done_ = false;
        }
        if (air_done_) return;
        const int n = static_cast<int>(items_.size());
        if (air_item_ >= n) air_item_ = -1;
        if (air_item_ < 0)
            for (int i = static_cast<int>(items_.size()) - 1; i >= 0 && air_item_ < 0; --i) {
                const Item& it = items_[static_cast<size_t>(i)];
                if (it.air == 0 && !it.spin_only && it.at + 300 >= air_start_ && it.at >= land_at_ && pop_trick(it.id))
                    air_item_ = i;
            }
        int in_this = -1;
        for (int i = 0; i < n && in_this < 0; ++i)  // the first trick announced in this air
            if (items_[static_cast<size_t>(i)].air == seen_air_ && !items_[static_cast<size_t>(i)].spin_only) in_this = i;
        // A trick announced in this air takes the spin only from nobody or from a spin shown on its own: once the spin
        // is on a trick (the flip popped into it, say) it stays there, and a grab later in the air is named alone.
        if (in_this >= 0 && in_this != air_item_ &&
            (air_item_ < 0 || items_[static_cast<size_t>(air_item_)].spin_only)) {
            if (air_item_ >= 0) {
                const int old = air_item_;
                drop(old);
                if (in_this > old) --in_this;
            }
            air_item_ = in_this;
        }
        const int deg = sp.in_air ? sp.degrees : sp.last_degrees;
        if (air_item_ < 0 && deg != 0 && active) {  // nothing announced for this air: the spin on its own
            Item it;
            it.flags = sc.flags;
            it.at = now;
            it.air = seen_air_;
            it.spin_only = true;
            add(std::move(it));
            ++seq_tricks_;
            air_item_ = static_cast<int>(items_.size()) - 1;
        }
        if (air_item_ >= 0) set_spin(air_item_, deg);
        if (!sp.in_air) {  // the air is over: its count is final
            air_done_ = true;
            land_at_ = now;
            if (air_item_ >= 0 && items_[static_cast<size_t>(air_item_)].spin_only && deg == 0) drop(air_item_);
            if (deg != 0) {
                out.air_ended = true;
                out.air_spin = deg;
                if (air_item_ >= 0) {
                    const Item& it = items_[static_cast<size_t>(air_item_)];
                    out.air_item = it.spin_only ? "(spin only)" : it.text;
                }
            }
        }
    }

    Lang lang_;
    std::vector<Item> items_;
    bool prev_active_ = false;
    std::string last_name_;
    bool serials_ = false;
    uint32_t seen_air_ = 0, seen_announce_ = 0;
    bool air_done_ = true;
    uint64_t air_start_ = 0, land_at_ = 0;
    int air_item_ = -1;
    size_t seq_tricks_ = 0;
};

}  // namespace trick_names
