// stuff that doesnt need the game, tests/core_test.cpp checks it
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <random>
#include <regex>
#include <string>
#include <utility>
#include <vector>

namespace genie {

struct Input {
    int frame;
    int button; // 1 jump, 2 left, 3 right
    bool p2;
    bool down;
    bool operator==(Input const&) const = default;
};

struct Macro {
    double tps = 240;
    bool legacy = false;
    uint64_t seed = 1;
    std::string level;
    int levelID = 0;
    std::vector<Input> inputs; // sorted by frame
    // where it flies: x and y of both players 60 times a second, for the editor. empty = nobody has played it yet
    std::vector<std::array<float, 4>> path;
    static constexpr float kNobody = -100000; // for player 2 while there is none

    int pathStep() const { return std::max(1, static_cast<int>(std::lround(tps / 60))); }
    // a replay goes over the same points again, so dying or leaving halfway doesnt lose the rest
    void trace(int frame, std::array<float, 4> const& at) {
        size_t const i = frame / pathStep();
        if (frame % pathStep() || i > path.size()) return;
        bool same = i < path.size();
        for (int k = 0; same && k < 4; k++) same = std::abs(path[i][k] - at[k]) < 1;
        if (!same) path.resize(i), path.push_back(at);
    }
    void sort() {
        std::stable_sort(inputs.begin(), inputs.end(), [](auto& a, auto& b) { return a.frame < b.frame; });
    }
    size_t indexAt(int frame) const {
        return std::lower_bound(inputs.begin(), inputs.end(), frame, [](auto& i, int f) { return i.frame < f; }) - inputs.begin();
    }
    // drops everything from `frame` on. player: -1 both, 0 only P1, 1 only P2
    void truncate(int frame, int player = -1) {
        std::erase_if(inputs, [&](auto& i) { return i.frame >= frame && (player < 0 || i.p2 == (player == 1)); });
    }
    bool heldBefore(int frame, int button, bool p2) const {
        bool down = false;
        for (auto& i : inputs) {
            if (i.frame >= frame) break;
            if (i.button == button && i.p2 == p2) down = i.down;
        }
        return down;
    }
};

inline constexpr double kMaxTps = 1000000;
// the games own rate. slower ones change its physics. gaps alone never go over the other one, more has to be named or needed
inline constexpr double kLeastTps = 240, kGapTps = 960;
// the last guess in levels for two: the game rounds speeds to .001 in every tick, which bends the gravity more and more above 10,000. at this one it is exact,
// and a bit higher (57,600) ships cannot take off any more
inline constexpr double kPairTps = 50880;
// the one to use when the gaps need `least`: over 10,000 only the exact one, misery gets stuck five times earlier at 31,413
inline double exactTps(double least) { return least > 10000 ? kPairTps : least; }
// the next one to try when nobody could measure it: 960, 1920, 3840...
inline double nextTps(double tps) { return tps < kGapTps ? kGapTps : std::min(tps * 2, kPairTps); }

// "verified on 360fps" -> 360, "[100,000 TPS]" and "100k tps" -> 100000. 0 = nothing found
inline double tpsFromText(std::string const& text) {
    static std::regex const re(R"((\d{1,3}(?:[,.]\d{3})+|\d+)\s*(k?)\s*(?:fps|tps|hz)\b)", std::regex::icase);
    double best = 0;
    for (std::sregex_iterator it(text.begin(), text.end(), re), end; it != end; ++it) {
        auto digits = (*it)[1].str();
        std::erase_if(digits, [](char c) { return c == ',' || c == '.'; });
        double v = digits.size() > 9 ? 0 : std::stod(digits) * ((*it)[2].length() ? 1000 : 1);
        if (v >= 60 && v <= kMaxTps) best = std::max(best, v);
    }
    return best;
}

struct Span { float lo, hi; };

// room for a wave (10 units) in the tightest gap of one column, -1 = none
inline float tightestClearance(std::vector<Span> spans) {
    std::sort(spans.begin(), spans.end(), [](auto& a, auto& b) { return a.lo < b.lo; });
    float best = -1, top = 0;
    for (size_t i = 0; i < spans.size(); i++) {
        if (i) {
            float room = spans[i].lo - top - 10.f;
            if (room >= .25f && (best < 0 || room < best)) best = room;
        }
        top = i ? std::max(top, spans[i].hi) : spans[i].hi;
    }
    return best;
}

// lowest tps where you move at most half of the tightest gap per tick.
// skips the tightest 3% (at least 2), or one random deco block decides everything
inline double tpsForClearances(std::vector<float> rooms, float speed) {
    if (rooms.size() < 3) return kLeastTps;
    auto nth = rooms.begin() + std::max<size_t>(2, rooms.size() * 3 / 100);
    std::nth_element(rooms.begin(), nth, rooms.end());
    return std::clamp(std::ceil(2.0 * speed / *nth), kLeastTps, kGapTps);
}

// random clicking after the cut. always starts with a flip, then either does nothing or keeps flipping, from every tick
// to like once a second, that covers every gamemode. holds and releases can be different lengths or a ship only goes up.
// some follow a straight line instead, thats the only way through long tight wave / ship parts
struct Schedule {
    static constexpr int kNever = 1 << 30;
    double mean = 0, skew = 1;      // skew: every other wait is longer, the ones between are shorter
    bool odd = false;
    int next = kNever;
    int steerUntil = 0;             // steering ends here and the random pattern takes over
    double slope = 0, lead = 0;     // line direction (height per tick), look-ahead in ticks
    double offset = 0;              // line height relative to where the player is now
    double originY = 0;
    int origin = -1;

    void begin(std::mt19937& rng, int frame, double tps, bool flipNow = true) {
        mean = std::max(1.0, tps * std::pow(10.0, std::uniform_real_distribution<>(-std::log10(tps / 1.5), 0.0)(rng)));
        skew = std::pow(4.0, std::uniform_real_distribution<>(-1, 1)(rng));
        next = flipNow ? frame : frame + draw(rng);
        if (rng() % 3 == 0) mean = 0;
        origin = -1;
        steerUntil = 0;
        if (rng() % 3 == 0) {
            steerUntil = frame + 1 + static_cast<int>(tps * std::pow(10.0, std::uniform_real_distribution<>(-2.0, 0.3)(rng)));
            // units per second. most gaps are flat
            slope = rng() % 2 ? 0 : std::uniform_real_distribution<>(-1000, 1000)(rng) / tps;
            offset = rng() % 2 ? 0 : std::uniform_real_distribution<>(-90, 90)(rng);
            lead = rng() % 3 ? tps * std::uniform_real_distribution<>(0, .2)(rng) : 0;
        }
    }
    bool steering(int frame) const { return frame < steerUntil; }
    // go up right now? y = position, vy = height from the last tick
    bool wantUp(int frame, double y, double vy) {
        if (origin < 0) { origin = frame; originY = y; }
        return y + vy * lead < originY + offset + slope * (frame - origin);
    }
    bool flips(std::mt19937& rng, int frame) {
        if (frame < next) return false;
        next = mean > 0 ? frame + draw(rng) : kNever;
        return true;
    }
private:
    int draw(std::mt19937& rng) {
        odd = !odd;
        return 1 + static_cast<int>(std::min(1e6, std::exponential_distribution<>()(rng) * mean * (odd ? skew : 1 / skew)));
    }
};

// all these flips as one hold (or release) with the same total length. a wave ends up at the same height, ships almost.
// `flips` have to alternate and be an even amount
inline std::array<Input, 2> mergeHolds(std::vector<Input> const& flips) {
    int length = 0;
    for (size_t i = 0; i + 1 < flips.size(); i += 2) length += flips[i + 1].frame - flips[i].frame;
    std::array<Input, 2> merged{flips.front(), flips.back()};
    merged[0].frame += (flips.back().frame - flips.front().frame - length) / 2;
    merged[1].frame = merged[0].frame + length;
    return merged;
}

// when a try leaves the known path. random but mostly shortly before the death
inline int pickCut(std::mt19937& rng, int from, int death) {
    double const reach = std::max(1, death - from);
    return std::max(from, death - static_cast<int>(std::pow(reach, std::uniform_real_distribution<>(0, 1)(rng))));
}

// everything we reached so far, so one dead end doesnt kill the other ways.
// layer = a moment in the level, region = one kind of situation there (height, gravity, mode, speed), cell = one exact state.
// regions only get so many tries, when the furthest ones are used up it walks back, and anything new it finds gets followed
// all the way. regions of one kind also share a limit, because the empty space outside of the level has hundreds of them
// and the search would sit there for hours
template <class S>
struct Explorer {
    static constexpr size_t kCells = 6;     // per region
    static constexpr int kKept = 20;        // layers behind the furthest one that never lose states
    static constexpr int kTries = 6;
    static constexpr uint32_t kTraits[] = {1, 2, 0xfc, 0x700}; // bits of `kind`: size, gravity, gamemode, speed
    static constexpr int kShared = 6;       // regions' worth of tries that one kind gets per layer
    struct Cell { S state; uint32_t fine = 0; int tries = 0; };
    struct Region { uint64_t key = 0; uint32_t kind = 0; int tries = 0; std::vector<Cell> cells; };
    struct Layer { std::vector<Region> regions; std::vector<std::pair<uint32_t, int>> spent; }; // tries per kind
    using Ref = std::pair<int, int>;        // layer, region

    std::vector<Layer> layers;
    std::vector<Ref> recent;                // latest new regions
    int window = 0, limit = kTries;         // how far back the walk goes, tries per region
    int firstWindow = 20;
    int sweeps = 0;                         // how often it went all the way back to the start since the last progress
    size_t cells = 0;
    size_t max = 2500;                      // states in memory
    int runUp = 0;                          // when set, a part of the picks are up to this many layers back
    int lookback = 0;                       // layers between the furthest region and the last pick

    // where to put a state, null = we know this spot well enough. isNew = never been anywhere like this
    S* reach(std::mt19937& rng, int layer, uint32_t kind, uint64_t key, uint32_t fine, bool& isNew) {
        isNew = false;
        if (layer >= static_cast<int>(layers.size())) {
            layers.resize(layer + 1);
            window = firstWindow;
            limit = kTries;
            sweeps = 0;
        }
        if (cells >= max) thin(rng);
        auto& regions = layers[layer].regions;
        auto r = std::find_if(regions.begin(), regions.end(), [&](auto& x) { return x.key == key && x.kind == kind; });
        if (r == regions.end()) {
            isNew = true;
            if (recent.size() >= 24) recent.erase(recent.begin());
            recent.emplace_back(layer, static_cast<int>(regions.size()));
            r = regions.insert(regions.end(), {key, kind});
        }
        auto& cells = r->cells;
        if (!isNew && cells.empty()) return nullptr; // used up and dropped
        auto c = std::find_if(cells.begin(), cells.end(), [&](auto& x) { return x.fine == fine; });
        if (c == cells.end() && cells.size() < kCells) {
            c = cells.insert(c, {{}, fine});
            this->cells++;
        }
        else {
            if (c == cells.end()) c = std::max_element(cells.begin(), cells.end(), [](auto& x, auto& y) { return x.tries < y.tries; });
            if (c->tries == 0 || rng() % 2) return nullptr;
            *c = {{}, fine, c->tries}; // the old one had its chance, maybe a slightly different one gets through
        }
        return &c->state;
    }

    // drops states further back, spares first, then the ones tried the most. still remembers them so it doesnt start over
    void thin(std::mt19937& rng) {
        std::vector<std::pair<double, Region*>> old;
        for (int l = 1; l < static_cast<int>(layers.size()) - kKept; l++)
            for (auto& r : layers[l].regions) {
                if (r.cells.empty()) continue;
                std::swap(r.cells[0], *std::min_element(r.cells.begin(), r.cells.end(), [](auto& x, auto& y) { return x.tries < y.tries; }));
                cells -= r.cells.size() - 1;
                r.cells.resize(1);
                old.emplace_back(r.tries + std::uniform_real_distribution<>(0, 1)(rng), &r);
            }
        std::sort(old.begin(), old.end(), [](auto& x, auto& y) { return x.first > y.first; });
        for (auto& [tries, r] : old) {
            if (cells < max * 3 / 4) break;
            r->cells.clear();
            cells--;
        }
    }

    int& spent(int layer, uint32_t kind) {
        auto& v = layers[layer].spent;
        for (auto& [k, n] : v) if (k == kind) return n;
        return v.emplace_back(kind, 0).second;
    }

    // last place where something about the player was different, like mini. everything after could be dead because of a missed portal
    Ref otherWay(std::mt19937& rng) {
        int const last = static_cast<int>(layers.size()) - 1;
        uint32_t const trait = kTraits[rng() % std::size(kTraits)];
        std::vector<uint32_t> now;
        for (int l = std::max(0, last - 2); l <= last; l++) for (auto& r : layers[l].regions) now.push_back(r.kind & trait);
        auto other = [&](Region const& r) { return !r.cells.empty() && std::find(now.begin(), now.end(), r.kind & trait) == now.end(); };
        for (int l = last; l > 0; l--) {
            if (std::none_of(layers[l].regions.begin(), layers[l].regions.end(), other)) continue;
            l = std::max(1, l - static_cast<int>(rng() % (std::min(runUp, 40) + 1)));
            std::vector<int> found;
            for (size_t i = 0; i < layers[l].regions.size(); i++) if (!layers[l].regions[i].cells.empty()) found.push_back(static_cast<int>(i));
            if (found.empty()) break;
            return {l, found[rng() % found.size()]};
        }
        return {-1, 0};
    }

    S const& pick(std::mt19937& rng) {
        int const last = static_cast<int>(layers.size()) - 1;
        Ref at{-1, 0};
        if (runUp >= 10 && rng() % 3 == 0) at = otherWay(rng);
        else if (rng() % 2) {
            if (rng() % 2 && !recent.empty()) at = recent[rng() % recent.size()];
            else { // right before the furthest point, frame perfects need a lot of tries
                int const back = runUp && rng() % 3 ? static_cast<int>(rng() % (std::min(runUp, last) + 1))
                    : static_cast<int>(std::pow(std::min(window, last) + 1., std::uniform_real_distribution<>(0, 1)(rng))) - 1;
                at.first = last - back;
                if (layers[at.first].regions.empty()) at.first = -1;
                else {
                    auto& regions = layers[at.first].regions;
                    at.second = static_cast<int>(rng() % regions.size());
                    for (int i = 0; i < 2; i++) // least tried out of a few, or crowded places get everything
                        if (int const other = static_cast<int>(rng() % regions.size()); !regions[other].cells.empty() && regions[other].tries < regions[at.second].tries) at.second = other;
                }
            }
            if (at.first >= 0 && layers[at.first].regions[at.second].cells.empty()) at.first = -1;
        }
        while (at.first < 0) {
            for (int l = last; l >= std::max(0, last - window) && at.first < 0; l--) {
                int best = limit - 1;
                auto& regions = layers[l].regions;
                for (size_t i = 0; i < regions.size(); i++) // the newest of the least tried ones
                    if (regions[i].tries <= best && !regions[i].cells.empty() && spent(l, regions[i].kind) < limit * kShared) {
                        best = regions[i].tries;
                        at = {l, static_cast<int>(i)};
                    }
            }
            if (at.first >= 0) break;
            if (window < last) window *= 2;
            else { limit *= 2; sweeps++; }
        }
        lookback = last - at.first;
        auto& region = layers[at.first].regions[at.second];
        region.tries++;
        spent(at.first, region.kind)++;
        auto c = std::min_element(region.cells.begin(), region.cells.end(), [](auto& x, auto& y) { return x.tries < y.tries; });
        c->tries++;
        return c->state;
    }
};

} // namespace genie
