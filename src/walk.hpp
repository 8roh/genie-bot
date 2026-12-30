// Platformer levels: nobody knows which way it goes or how long somebody takes, so there is nothing to record and simulate like in solve.hpp.
// This explores the real game instead: remember a state of every place it gets to, go back to a good one, run and jump around from there.
// Everything a level can do (keys, doors, lifts, teleports) just happens, there is nothing to know about it
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <queue>
#include <random>
#include <unordered_map>
#include <utility>
#include <vector>

namespace genie::walk {

// How far it still is from everywhere, around the walls. In squares, diagonals count too
struct Flow {
    static constexpr float kSquare = 30;
    static constexpr float kNone = 1e9f;
    float x0 = 0, y0 = 0;
    int w = 0, h = 0;
    std::vector<uint8_t> cost; // to get into that square, 0 = wall
    std::vector<float> away;
    std::vector<std::pair<int, int>> links; // teleports: to that square, from that one

    void link(float fromX, float fromY, float toX, float toY) {
        if (int const from = at(fromX, fromY), to = at(toX, toY); from >= 0 && to >= 0) links.emplace_back(to, from);
    }
    void size(float left, float bottom, float right, float top) {
        x0 = (std::floor(left / kSquare) - 5) * kSquare, y0 = (std::floor(bottom / kSquare) - 3) * kSquare; // on the editor's grid
        w = std::clamp(static_cast<int>((right - x0) / kSquare) + 6, 1, 20000);
        h = std::clamp(static_cast<int>((top - y0) / kSquare) + 12, 1, 4000);
        if (static_cast<int64_t>(w) * h > 8'000'000) h = 8'000'000 / w; // shortcut: nothing above that knows the way. until a level is that big
        cost.assign(static_cast<size_t>(w) * h, 1);
    }
    int at(float x, float y) const {
        int const c = static_cast<int>(std::floor((x - x0) / kSquare)), r = static_cast<int>(std::floor((y - y0) / kSquare));
        return c < 0 || r < 0 || c >= w || r >= h ? -1 : r * w + c;
    }
    // the squares whose middle is in there
    void fill(float left, float bottom, float right, float top, uint8_t price) {
        auto first = [](float v, float from) { return static_cast<int>(std::ceil((v - from) / kSquare - .5f)); };
        for (int r = std::max(0, first(bottom, y0)); r < h && y0 + (r + .5f) * kSquare < top; r++)
            for (int c = std::max(0, first(left, x0)); c < w && x0 + (c + .5f) * kSquare < right; c++)
                if (auto& now = cost[static_cast<size_t>(r) * w + c]; now) now = price ? std::max(now, price) : 0;
    }
    void solve(std::vector<std::pair<float, float>> const& goals) {
        away.assign(cost.size(), kNone);
        std::sort(links.begin(), links.end());
        using At = std::pair<float, int>;
        std::priority_queue<At, std::vector<At>, std::greater<>> open;
        for (auto [x, y] : goals) if (int const i = at(x, y); i >= 0) away[i] = 0, open.emplace(0.f, i);
        while (!open.empty()) {
            auto const [d, i] = open.top();
            open.pop();
            if (d > away[i]) continue;
            int const c = i % w, r = i / w;
            for (auto l = std::lower_bound(links.begin(), links.end(), std::pair{i, 0}); l != links.end() && l->first == i; ++l)
                if (d + 1 < away[l->second]) away[l->second] = d + 1, open.emplace(d + 1, l->second);
            for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
                if ((!dx && !dy) || c + dx < 0 || r + dy < 0 || c + dx >= w || r + dy >= h) continue;
                int const to = i + dy * w + dx;
                if (!cost[to] || (dx && dy && (!cost[i + dx] || !cost[i + dy * w]))) continue; // not through corners
                float const next = d + cost[to] * (dx && dy ? 1.414f : 1);
                if (next < away[to]) away[to] = next, open.emplace(next, to);
            }
        }
    }
    float from(float x, float y) const { // the player can be half in a wall square, so look around it too
        float best = kNone;
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++)
            if (int const i = away.empty() ? -1 : at(x + dx * kSquare, y + dy * kSquare); i >= 0) best = std::min(best, away[i] + (dx || dy ? 1.5f : 0));
        return best;
    }
    // -1 left, 1 right, 0 = up or down
    int way(float x, float y) const {
        float const left = from(x - 2 * kSquare, y), right = from(x + 2 * kSquare, y);
        return left + .5f < right ? -1 : right + .5f < left ? 1 : 0;
    }
};

template <class S>
struct Walker {
    struct Cell { S state; uint64_t key = 0, area = 0, world = 0; float away = 0; int frame = 0, tries = 0; float wish = Flow::kNone; /* the way to the next key or button nobody touched yet */ int due = 0; /* tick when the level is done with what somebody set off, like a slow door */ };
    std::vector<Cell> cells;
    std::unordered_map<uint64_t, uint32_t> known; // key -> cell
    std::unordered_map<uint64_t, int> crowd;      // how many cells one place has
    static constexpr int kCrowd = 4;
    std::unordered_map<uint64_t, int> worlds;     // tries that every state of the level got (which keys, which doors)
    std::unordered_map<uint64_t, int> seen;       // how often it was in every area
    size_t max = 6000;
    float best = Flow::kNone;                     // the closest it got
    int tries = 0, progress = 0;                  // try that last got closer
    int current = -1;                             // cell the running try started from
    bool wishing = false;                         // the running try looks for a key
    float nearest = Flow::kNone;                  // the closest it got to one, and since when
    int nearer = 0;
    bool holding = false;                         // the running try waits for such a door
    size_t holds = 0;                             // cells with one

    // where nothing gets closer anymore it looks at things more closely: also when it is there, and how fast exactly
    int detail() const { return std::min<int>(4, (tries - progress) / (300 + 4 * cells.size())); }

    // where to put the state, null = nothing new. somebody who gets there sooner is better
    S* reach(uint64_t key, uint64_t place, uint64_t area /* without what is different in the level */, uint64_t world, float away, int frame, float wish = Flow::kNone, int due = 0) {
        if (away < best - .25f) best = away, progress = tries;
        if (wish < nearest - .25f) nearest = wish, nearer = tries;
        worlds.emplace(world, 0);
        seen[area]++, seen[area ^ world * 31]++;
        if (auto it = this->known.find(key); it != this->known.end()) {
            auto& c = cells[it->second];
            if (frame >= c.frame * .97) return nullptr;
            holds += (due > frame) - (c.due > c.frame);
            c.frame = frame, c.away = away, c.wish = wish, c.due = due, c.tries /= 2;
            return &c.state;
        }
        auto const known = crowd[place]++;
        if (known >= kCrowd * (1 + 2 * detail())) return nullptr;
        if (cells.size() >= max) thin();
        this->known.emplace(key, static_cast<uint32_t>(cells.size()));
        cells.push_back({{}, key, area, world, away, frame, 0, wish, due});
        holds += due > frame;
        return &cells.back().state;
    }

    // forgets the states that were tried the most, but still knows them. never the start
    void thin() {
        std::vector<int> all;
        for (size_t i = 1; i < cells.size(); i++) all.push_back(cells[i].tries);
        if (all.empty()) return;
        std::nth_element(all.begin(), all.begin() + all.size() * 3 / 4, all.end());
        int const most = std::max(1, all[all.size() * 3 / 4]);
        std::vector<Cell> keep;
        for (size_t i = 0; i < cells.size(); i++) if (!i || cells[i].tries < most || cells[i].away < best + 2 || cells[i].wish < nearest + 2) keep.push_back(std::move(cells[i]));
        if (keep.size() > cells.size() * 9 / 10) keep.resize(cells.size() * 9 / 10);
        cells = std::move(keep);
        known.clear();
        for (size_t i = 0; i < cells.size(); i++) known.emplace(cells[i].key, static_cast<uint32_t>(i));
        current = -1;
    }

    Cell& pick(std::mt19937& rng) {
        tries++;
        size_t const look = std::max<size_t>(24, cells.size() / 10);
        // half of the time straight to the goal while that works, then to the keys, and always some that look where it was the least
        bool const stuck = tries - progress >= 300;
        wishing = nearest < Flow::kNone && rng() % 5 < (stuck ? tries - nearer < 1500 ? 3u : 1u : 1u);
        holding = !wishing && holds && rng() % 5 < (stuck ? 3u : 1u);
        bool const closer = !wishing && !holding && rng() % 5 < (stuck ? 1u : 3u);
        // what got a new key matters as much as everything before it, although the door is far away
        bool const anywhere = !wishing && !closer && rng() % 2; // where nobody was yet, no matter how the level is there
        uint64_t world = cells[rng() % cells.size()].world;
        if (rng() % 2) for (int n = 0; n < 8; n++) if (auto const other = cells[rng() % cells.size()].world; worlds[other] < worlds[world]) world = other;
        worlds[world]++;
        double least = 1e18;
        current = 0;
        for (size_t n = 0; n < look; n++) {
            auto const i = static_cast<int>(rng() % cells.size());
            auto& c = cells[i];
            double const score = (c.world == world || holding || anywhere ? 0 : 1e7) + (holding ? (c.due > c.frame ? (c.due - c.frame) / 24. : 1e6) + 1.5 * c.tries : wishing ? std::min(c.wish, 1e6f) + 1.5 * c.tries : closer ? std::min(c.away, 1e6f) + 1.5 * c.tries : 4 * std::log2(1. + seen[anywhere ? c.area : c.area ^ c.world * 31]) + c.tries);
            if (score < least) least = score, current = i;
        }
        cells[current].tries++;
        return cells[current];
    }
};

// what one player does next: which way to run and when to jump, both change at random times
struct Legs {
    int dir = 0;       // -1 left, 1 right
    bool jump = false;
    int dirUntil = 0, jumpUntil = 0;
    int waited = 0;    // until then it stood still for something that moves

    static int during(std::mt19937& rng, double least, double most, double unit) { // short ones as often as long ones
        return std::max(1, static_cast<int>(unit * least * std::pow(most / least, std::uniform_real_distribution<>(0, 1)(rng))));
    }
    // `way` = where the goal is, `unit` = ticks in 1/240 s
    void next(std::mt19937& rng, int frame, int way, bool flies, bool moves, double unit) {
        if (moves && frame >= dirUntil && frame >= jumpUntil && rng() % 4 == 0) {
            dir = 0, jump = false;
            waited = dirUntil = jumpUntil = frame + during(rng, 60, 1200, unit);
            return;
        }
        if (frame >= dirUntil) {
            int const r = rng() % 100;
            dir = r < 60 ? (way ? way : rng() % 2 ? 1 : -1) : r < 75 ? 0 : r < 90 ? (way ? -way : dir) : rng() % 2 ? 1 : -1;
            dirUntil = frame + during(rng, dir ? 8 : 3, dir ? 240 : 90, unit);
        }
        if (frame >= jumpUntil) {
            jump = !jump && rng() % 4;
            jumpUntil = frame + (flies ? during(rng, 3, 50, unit) : jump ? during(rng, 3, 90, unit) : during(rng, 2, 120, unit));
        }
    }
};

} // namespace genie::walk
