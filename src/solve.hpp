// the solver. beam search on every core: each tick every state tries with and without the button, same ones get merged,
// and when everything is dead it goes back and looks closer
#pragma once
#include "sim.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <queue>
#include <set>
#include <thread>
#include <bit>
#include <unordered_map>
#include <unordered_set>

namespace genie::sim {

inline uint64_t mix(uint64_t h, uint64_t v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull; return h ^ h >> 29; }

// what decides later if you fit through the tight stuff
inline uint64_t owes(Player const& p) { return static_cast<uint64_t>(static_cast<int64_t>(p.owed * 4)) & 0xff; }

// same key on the same tick = same future. `fine` is pickier, `only` = just that player
inline uint64_t keyOf(World const& w, State const& s, float fine, int only = -1) {
    auto cell = [](double v) { return static_cast<uint64_t>(static_cast<int64_t>(std::floor(v))); };
    uint64_t h = (only < 0 ? s.hold : s.hold & 1 << only) | s.dual << 2 | static_cast<uint64_t>(only == 1 ? s.frame2 : s.frame) << 3 ^ static_cast<uint64_t>(only == 1 ? s.place2 : s.place) << 24 ^ static_cast<uint64_t>(s.events) << 32;
    h = mix(h, s.world | (only == 1 ? 0 : cell(s.lag * 2 * fine)) << 8 | static_cast<uint64_t>(only < 0 ? s.aimed : s.aimed & 1 << only) << 56);
    for (int i = 0; i < 1 + s.dual; i++) {
        if (only >= 0 && only != i) continue;
        auto& p = s.p[i];
        float const wave = p.mode == Wave ? 4.f : 1.f; // always goes the same way, so its always off by the same amount
        h = mix(h, cell(p.y * fine * wave) << 32 ^ (cell(p.vy * 4 * fine) & 0xffffffff));
        h = mix(h, p.mode | p.mini << 3 | p.down << 4 | p.left << 5 | p.ground << 6 | p.boosted << 7 | p.held << 8 | p.fresh << 9 | p.dashing << 10 | p.onSlope << 11 | p.gravityOff << 12 | p.released << 13
            | owes(p) << 56 | static_cast<uint64_t>(p.speed * 10) << 14 | cell((p.x - w.frames[std::min<int>(s.frame, w.ticks() - 1)].x) * 5) << 20 | (p.mode == Robot ? cell(std::min(p.hold, 1.5) * 8) << 40 : 0) | (p.dashing ? cell(p.dashY * 20) << 48 : 0));
    }
    for (size_t g = 0; g < w.gates.size(); g++) if (w.gates[g].must) h = mix(h, only == 0 ? s.clicks[0][g] : only == 1 ? s.clicks[1][g] : s.clicks[0][g] + s.clicks[1][g]);
    for (auto& gate : w.gates) if (gate.timer) if (float const at = s.since[gate.timer - 1]; at > 0) h = mix(h, gate.timer | cell(std::min(s.time - at, 20.) * 60) << 8); // how far what it moves is
    uint64_t used = 0;
    for (size_t i = 0; i < s.used.size(); i++) if (s.used[i] && s.usedTo[i] + 20 > s.p[std::max(0, only)].x && (only < 0 || (s.used[i] >> 30 & 1) == static_cast<uint32_t>(only))) used += mix(7, s.used[i]);
    if (!w.ends.empty()) for (uint32_t i = 0; i < 1u + s.dual; i++) if (only < 0 || only == static_cast<int>(i)) for (uint32_t k = 0; k < s.been[i].bits.size(); k++) if (s.been[i].bits[k]) used += mix(i << 8 | k, s.been[i].bits[k]);
    return mix(h, used);
}

// Sideways parts use the same x again for something else, so for the guides each part gets a strip of its own: this much further right, by frame.
// empty = the level never turns, x is enough
struct Strips {
    std::vector<float> by;
    float end = 0;
    float at(int frame) const { return by.empty() ? 0 : by[std::clamp(frame, 0, static_cast<int>(by.size()) - 1)]; }
};
inline Strips stripsOf(World const& w) {
    Strips out;
    out.end = w.end;
    if (!w.turns) return out;
    out.by.resize(w.frames.size());
    out.end = 0;
    for (size_t from = 0, to; from < w.frames.size(); from = to) {
        float low = 1e9f, high = -1e9f;
        for (to = from; to < w.frames.size() && w.frames[to].sideways == w.frames[from].sideways && w.frames[to].left == w.frames[from].left; to++)
            for (auto seen : {&w.frames, &w.second}) if (to < seen->size()) low = std::min(low, (*seen)[to].x), high = std::max(high, (*seen)[to].x);
        for (size_t t = from; t < to; t++) out.by[t] = out.end + 100 - low;
        out.end += high - low + 200;
    }
    return out;
}
// from where to where an object reaches between two x, nothing = it is not there. saws and turned spikes are smaller than the box around them
inline std::optional<std::pair<float, float>> spanOf(World const& w, Object const& o, Rect const& r, float x0, float x1) {
    if (r.x1 <= x0 || r.x0 >= x1) return {};
    if (o.radius > 0) {
        float const off = std::max({0.f, x0 - o.x, o.x - x1});
        if (off >= o.radius) return {};
        float const high = std::sqrt(o.radius * o.radius - off * off);
        return std::pair{o.y - high, o.y + high};
    }
    if (!o.is(Turned) || o.turned < 0) return std::pair{r.y0, r.y1};
    auto& b = w.boxes[o.turned];
    float low = 1e9f, high = -1e9f;
    for (int i = 0; i < 4; i++) {
        float const ax = b.x[i], ay = b.y[i], bx = b.x[(i + 1) % 4], by = b.y[(i + 1) % 4];
        if (std::max(ax, bx) < x0 || std::min(ax, bx) > x1) continue;
        for (float x : {std::clamp(ax, x0, x1), std::clamp(bx, x0, x1)}) {
            float const y = std::abs(bx - ax) < 1e-4f ? 0 : ay + (by - ay) * (x - ax) / (bx - ax);
            if (std::abs(bx - ax) < 1e-4f) low = std::min({low, ay, by}), high = std::max({high, ay, by});
            else low = std::min(low, y), high = std::max(high, y);
        }
    }
    if (low > high) return {};
    return std::pair{low, high};
}

class Solver {
public:
    enum Result { Running, Solved, Failed };
    using Path = std::vector<std::array<float, 6>>; // x, y and speed up of both players before every tick
    struct Options { int threads = 4, width = 384, most = 24576; int patience = 120 /* seconds without getting further, for `any` */; uint64_t seed = 1; bool any = false /* route is fine for two players when the one with all the portals does not work out */, few = false /* clicks, as long as nothing is in the way: finds rare ways less often */, aside = false /* looks for other lanes when one ends in a wall, see aside(). takes time away from the wider search */, many = false /* clicks in one tick, as often as there are orbs instead of twice */; float unit = 1 /* ticks per 1/240 s */; int until = 1 << 30 /* frame that is behind enough */; void (*onThread)() = nullptr; /* called on each */ void (*log)(int, int) = nullptr; std::vector<uint8_t> rest; /* the buttons of a finished plan from the start state on, maybe most of it still works */ Path guide; /* an earlier way that got far, some always stay close to it */ std::vector<uint8_t> old; /* like `rest`, but by tick and for glide() */ std::array<std::vector<float>, 2> aims; /* what steered() said about it */ bool shorten = true; /* a solved one, see shortened() */ };

    Solver(std::shared_ptr<World const> world, State const& start, Options options) : w(std::move(world)), o(options) {
        first = start, calm = o.few;
        if (w->sub > 1) strips = stripsOf(*w), gaps = findGaps(*w, strips), tunnels = findTunnels(*w, strips), hulls = findHulls();
        for (int g = 0; g < static_cast<int>(w->gates.size()); g++) {
            ahead[g] = w->ahead(g);
            for (int t = w->ticks(); t-- > 0 && !gateAt[g];) for (uint32_t i = w->frames[t].at + w->frames[t].others, e = i + w->frames[t].solids + w->frames[t].hazards; i < e; i++)
                if (auto& at = w->objects[w->nearby[i]]; at.gate == g + 1 && std::abs(at.x - w->frames[t].x) < 30) gateAt[g] = t;
            if (!gateAt[g]) gateAt[g] = 1 << 30; // comes after the end of the recording
        }
        master = std::thread([this] { run(); });
    }
    ~Solver() { stop(); }
    void stop() { // and keeps the furthest route
        stopping = true;
        if (master.joinable()) master.join();
    }
    Result result() const { return state.load(); }
    float reached() const { return furthest.load(); }   // x
    int lasted() const { return survived.load(); }      // ticks
    State nearest() const { std::lock_guard lock(nearestM); return front0; } // the one that is the furthest right now, also while it runs
    long long ticks() const { return simulated.load(); }
    int backs() const { return returns.load(); }
    int width() const { return widthNow.load(); }
    bool sealed(int gate) const { return !w->gates[gate].must && closedAt[gate] > 0 && closedAt[gate] + 3 >= survived / kTicks; } // it got no further than there
    std::vector<uint8_t> const& route() const { return found; } // buttons by frame, see State::hold, only when it is not running any more
    // by player and frame: the height it was steered to, -1 = nowhere. a bit off the way the buttons are worth nothing, but these still are
    std::array<std::vector<float>, 2> const& steered() const { return aims; }
    bool gliding() const { return busy.load(); } // see glide(), says nothing about how far it is
    std::vector<uint8_t> inputs() const { // and by tick
        if (!glided.empty()) return glided;
        if (w->sub == 1) return found;
        std::vector<uint8_t> out;
        out.reserve(found.size() * w->sub);
        State s = first;
        s.dead = s.done = false;
        for (auto way : found) drive(s, way, -1, &out);
        return out;
    }
    // One frame. At more than 1000 tps that is many ticks, too many to try something in each of them. But nearly all of it is easy, what needs such
    // a rate are gaps that are barely bigger than the player. So there is a second kind of move: steer to the middle of one, with the full rate.
    struct Driven { bool shared = false; int sealed = 0, ticks = 0; };
    Driven drive(State& s, uint8_t way, int only, std::vector<uint8_t>* out = nullptr) const {
        Driven d;
        bool const both = w->two && s.dual;
        float goal[2]{};
        bool tunnel[2]{};
        s.aimed = 0;
        for (int k = 0; k < 1 + both; k++) if (way >> k & kAim) {
            auto const all = goals(s, k, true);
            size_t const which = (way >> k & 1) | (way >> k & 4) / 2 | (way >> k & 16) / 4;
            goal[k] = which < all.n ? all.y[which] : s.p[k].y, tunnel[k] = which == all.tunnel;
        }
        for (int t = 0; t < w->sub && !s.dead && !s.done; t++) {
            uint8_t hold = 0;
            for (int k = 0; k < 2; k++) if (!(way >> k & kAim)) hold |= way & (t ? 1 : 1 | Sim::kAgain | Sim::kTwice) << k;
            for (int k = 0; k < 1 + both; k++) if (tunnel[k]) { // it is somewhere else in every tick, and where it will be after this one counts
                auto& p = s.p[k];
                if (float const y = along(p, .5f, static_cast<float>(p.speed * speedOf(p.speed).x * w->dtOf(w->frames[0])), stripOf(s, k)); y >= 0) goal[k] = y;
            }
            for (int k = 0; k < 1 + both; k++) if (way >> k & kAim && (only < 0 || only == k)) hold = steer(s, k, goal[k], hold, both ? k : only, d.ticks); // alone, what kills the other one says nothing
            Sim sim(*w, s);
            hold = sim.allowed(hold);
            sim.tick(hold, only);
            d.ticks++, d.shared |= sim.shared;
            if (s.dead) d.sealed = sim.sealed;
            if (out) out->push_back(hold);
        }
        for (int k = 0; k < 1 + both; k++) if (way >> k & kAim && std::abs(s.p[k].y - goal[k]) < .15f) s.aimed |= 1 << k;
        return d;
    }
    Driven advance(State& s, uint8_t way, int only) const {
        if (w->sub > 1) return drive(s, way, only);
        Sim sim(*w, s);
        sim.tick(way, only);
        return {sim.shared, sim.sealed, 1};
    }
    struct Goals { std::array<float, 8> y; size_t n = 0, tunnel = 8; /* that one is not a height but the way through a tunnel, see along() */ };
    // The same way with fewer clicks. The search presses at random where it makes no difference, a cube in the air for example or a wave in a wide lane, and
    // most of that is on the player who has nothing to do. Tries it without some of them, and with several short holds as a long one: a wave ends
    // at the same height then. It has to be back on its way after that, or `end` = the way gets to the end, still get there, through the same portals.
    std::vector<uint8_t> shortened(std::vector<uint8_t> way, bool end, double seconds) const {
        auto const until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        auto late = [&] { return std::chrono::steady_clock::now() > until; };
        auto start = [&] { State s = first; s.dead = s.done = false; return s; };
        auto alike = [](State a, State const& b) { // the same but for rounding
            a.lag = b.lag;
            for (int j : {0, 1}) {
                auto &p = a.p[j];
                auto const& q = b.p[j];
                if (std::abs(p.x - q.x) > .001f || std::abs(p.y - q.y) > .002f || std::abs(p.vy - q.vy) > .002) return false;
                p.x = q.x, p.y = q.y, p.lastX = q.lastX, p.lastY = q.lastY, p.vy = q.vy, p.angle = q.angle, p.spin = q.spin, p.drawnX = q.drawnX, p.drawnY = q.drawnY;
            }
            return a == b;
        };
        size_t const same = static_cast<size_t>(w->sub) * 8; // ticks until it has to be the same again
        auto const before = way;
        State s = start();
        for (size_t t = 0; t < way.size() && !s.dead && !s.done && !late(); t++) {
            for (int k = 0; k < 1 + w->two; k++) {
                auto const mine = static_cast<uint8_t>(0b01010101 << k), down = static_cast<uint8_t>(1 << k);
                uint8_t const held = (t ? way[t - 1] : s.hold) & down;
                for (int size : {32, 8, 4, 2, 1}) for (bool join : {false, true}) for (bool more = true; more && (way[t] & mine) != held && !(join && size < 2) && !late();) {
                    size_t to = t, other = 0; // the button is like before again from there on, and how long it was not
                    for (int n = 0; to < way.size() && n < size; n++) {
                        while (to < way.size() && (way[to] & mine) == held) to++;
                        bool const twice = to < way.size() && (way[to] & down) == held; // already in the same tick
                        if (to < way.size()) other += !twice, to++;
                        if (!twice) while (to < way.size() && (way[to] & down) != held) to++, other++;
                    }
                    size_t const from = t + (to - t - other) / 2;
                    if (join && !other) break;
                    auto at = [&](size_t i) { return i < to ? static_cast<uint8_t>((way[i] & ~mine) | (join && i >= from && i < from + other ? held ^ down : held)) : way[i]; };
                    State now = s, then = s;
                    more = false;
                    for (size_t i = t; i < way.size(); i++) {
                        State const was = now;
                        Sim(*w, now).tick(at(i)), Sim(*w, then).tick(way[i]);
                        if (now.dead || now.dual != then.dual || blocked(was, now, -1)) break;
                        bool lost = false; // flew past a portal
                        for (int j = 0; j < 1 + now.dual; j++) lost |= now.p[j].mode != then.p[j].mode || now.p[j].mini != then.p[j].mini || now.p[j].speed != then.p[j].speed;
                        if (lost) break;
                        if (i + 1 >= to && alike(now, then)) { more = true; break; }
                        if (then.done || i + 1 == way.size()) { more = end && (now.done || !then.done); break; }
                        if ((!end && i > to + same) || (i % 1024 == 0 && late())) break;
                    }
                    if (!more) break;
                    std::vector<uint8_t> fresh;
                    for (size_t i = t; i < to; i++) fresh.push_back(at(i));
                    more = !std::equal(fresh.begin(), fresh.end(), way.begin() + t); // a single hold in the middle already
                    std::copy(fresh.begin(), fresh.end(), way.begin() + t);
                    if (join) break;
                }
            }
            Sim(*w, s).tick(way[t]);
        }
        // the rounding adds up
        State now = start(), then = now;
        for (size_t t = 0; t < way.size() && !now.done; t++) {
            State const was = now;
            Sim(*w, now).tick(way[t]), Sim(*w, then).tick(before[t]);
            if (now.dead != then.dead || blocked(was, now, -1)) return before;
        }
        return now.done == then.done ? way : before;
    }
    // the middle of the gaps ahead: the four nearest, and the four tightest a bit further on, those have to be aimed at early
    float stripOf(State const& s, int k) const { return strips.at(k && !w->second.empty() ? s.frame2 : s.frame); }
    Goals goals(State const& s, int k, bool tunnels = false) const {
        auto& p = s.p[k];
        float const strip = stripOf(s, k);
        int const frame = k && !w->second.empty() ? s.frame2 : s.frame;
        Goals g;
        if (!p.flies() && p.mode != Cube) return g;
        int const dir = p.left ? -1 : 1, at = static_cast<int>((p.x + strip - dir * (p.side() * .5f + 1)) / kColumn); // the one that its back is still in
        for (auto [first, last] : {std::pair{0, 8}, {9, 40}}) {
            std::array<float, 4> worse;
            size_t const from = g.n;
            for (int i = first; i <= last; i++) if (int const c = at + i * dir; c >= 0 && c < static_cast<int>(gaps.size())) for (auto& gap : gaps[c]) {
                float const y = gap.middle(p) + gap.moves * std::max(0, frame - gap.frame), away = std::abs(y - p.y), room = gap.room(p), by = first ? room : away;
                if (room <= 0 || !gap.steered(p) || away > 12 + i * kColumn * 2.2f || std::any_of(g.y.begin(), g.y.begin() + g.n, [&](float o) { return std::abs(o - y) < .004f; })) continue;
                size_t k = g.n < from + 4 ? g.n++ - from : worse[3] > by ? 3 : 4;
                if (k > 3) continue;
                for (; k > 0 && worse[k - 1] > by; k--) worse[k] = worse[k - 1], g.y[from + k] = g.y[from + k - 1];
                worse[k] = by, g.y[from + k] = y;
            }
        }
        if (float const y = tunnels ? along(p, .5f, 0, strip) : -1; y >= 0) g.n = std::min<size_t>(8, g.n + 1), g.tunnel = g.n - 1, g.y[g.tunnel] = y;
        return g;
    }
    // as many as there are orbs and a jump after them. when it is held already, the first press needs one too
    int canAgain(State const& s, int i) const {
        int const n = Sim::canAgain(s.p[i]);
        return std::min(7, n + (s.p[i].rings[0] && s.hold >> (w->two ? i : 0) & 1));
    }
    static constexpr float kClick = .003f; // units that it has to bring somebody closer. without that they press up to seven times in every tick for nothing
    // `hold` with the buttons that bring player `k` closer to that height
    uint8_t steer(State const& s, int k, float y, uint8_t hold, int only, int& ticks) const {
        auto& p = s.p[k];
        int const again = canAgain(s, k);
        if (p.mode == Wave && !again) return hold | ((y > p.y) != p.down) << k;
        uint8_t best = hold;
        float least = 1e9f;
        // an orb that turns the gravity around throws a ship down first and only up with the next click, so one tick says it is no use: the best of three
        if (again && (p.mode == Ship || p.mode == Swing)) for (int clicks = 0; clicks < 8; clicks++) {
            State x = s;
            uint8_t first = hold;
            bool turned = false;
            for (int t = 0; t < 3 && !x.dead; t++) {
                int const way = !(clicks >> t & 1) ? 0 : x.hold >> k & 1 ? 1 | Sim::kAgain : 1;
                Sim sim(*w, x);
                auto const now = sim.allowed(static_cast<uint8_t>((t ? hold & ~(0b01010101 << k) : hold) | way << k));
                if (!t) first = now;
                bool const was = x.p[k].down;
                sim.tick(now, only);
                ticks++, turned |= x.p[k].down != was;
            }
            if (clicks == 1 && !turned) { best = hold, least = 1e9f; break; } // not one of those
            if (float const off = std::abs(x.p[k].y - y) + std::popcount(static_cast<unsigned>(clicks)) * kClick; !x.dead && off < least) least = off, best = first;
        }
        if (least < 1e9f) return best;
        for (int n : {0, 1, again}) for (int down : {0, 1}) if (n <= again) { // all of them: takes every orb and then jumps
            int const way = down | (n & 1) * Sim::kAgain | (n >> 1 & 1) * Sim::kTwice | (n >> 2) * Sim::kFour;
            State x = s;
            Sim sim(*w, x);
            auto const now = static_cast<uint8_t>(hold | way << k);
            sim.tick(sim.allowed(now), only);
            ticks++;
            if (x.dead) continue;
            auto& q = x.p[k];
            float const ahead = p.mode == Wave || p.mode == Cube || (p.mode == Ufo && again) ? 0 : 3 / w->dtOf(w->frames[0]); // the others cant stop at once
            float const off = std::abs(q.y + (q.y - p.y) * ahead - y) + (q.dashing && std::abs(q.dashY) > .05 ? 5.f : 0.f) + (2 * n + (down && !(s.hold >> k & 1))) * kClick; // letting go is free, or it could not click again
            if (off < least) least = off, best = now;
        }
        return best;
    }
    struct Gap {
        float lo, hi;
        bool deadly[2]; // a spike counts with all of the hitbox, a block only with the core
        float moves = 0; // up, per frame since that one
        int frame = 0;
        float side(Player const& p, int i) const {
            if (p.mode == Wave) return deadly[i] ? p.side() * .5f : 1.5f;
            if (!deadly[i] && (p.mode == Cube ? (i == 0) == p.down /* its head */ : hi - lo < p.side())) return 4.5f;
            return p.side() * .5f;
        }
        // a cube only needs it where it cant even stand upright, or barely fits between spikes: pads and orbs throw it up and down, hundreds of times a second
        bool steered(Player const& p) const { return p.flies() || (p.mode == Cube && (deadly[0] || deadly[1] ? room(p) < 2 : hi - lo < p.side())); }
        float middle(Player const& p) const { return (lo + side(p, 0) + hi - side(p, 1)) * .5f; }
        float room(Player const& p) const { return hi - side(p, 1) - lo - side(p, 0); }
    };
    static constexpr float kColumn = 8;
    using Gaps = std::vector<std::vector<Gap>>; // by column, up to 45 units high
    static bool opens(World const& w, uint32_t i) { auto const gate = w.objects[w.nearby[i]].gate; return gate && w.gates[gate - 1].lane; }
    // how far something goes until somebody has come `ahead` units closer
    static float laterBy(World const& w, Frame const& f, float now, float last, float ahead) {
        float const step = 5.77f * .9f * f.dt * w.per(); // shortcut: at normal speed, the frame right there corrects it
        return ahead <= 0 || step <= 0 ? 0 : (now - last) * w.per() * ahead / step;
    }
    static Gaps findGaps(World const& w, Strips const& strips) {
        Gaps all(static_cast<size_t>(std::clamp(strips.end / kColumn, 0.f, 1e6f)) + 2);
        std::vector<uint8_t> seen(all.size()); // 1 = from further away, 2 = by somebody who was there
        struct Span { float y0, y1, moves; bool deadly; };
        std::vector<Span> spans;
        for (auto frames : {&w.frames, &w.second}) for (auto& f : *frames) for (int ahead : {0, 3}) { // how it is when someone gets there, or a bit before
            float const strip = strips.at(static_cast<int>(&f - frames->data()));
            int const c = static_cast<int>((f.x + strip) / kColumn) + ahead;
            if (c < 0 || c >= static_cast<int>(all.size()) || seen[c] == 2 || (seen[c] && ahead)) continue;
            float const x0 = c * kColumn - strip, x1 = x0 + kColumn;
            bool moves = false;
            spans.clear();
            for (uint32_t i = f.at + f.others, solids = i + f.solids, e = solids + f.hazards; i < e; i++) {
                auto& o = w.objects[w.nearby[i]];
                float const dx = laterBy(w, f, o.x, o.lastX, ahead * kColumn), dy = laterBy(w, f, o.y, o.lastY, ahead * kColumn);
                if (opens(w, i)) continue;
                auto const span = spanOf(w, o, w.rects[i], x0 - dx, x1 - dx);
                if (!span) continue;
                moves |= o.x != o.lastX || o.y != o.lastY;
                spans.push_back({span->first + dy, span->second + dy, (o.y - o.lastY) * w.per(), i >= solids});
            }
            if (seen[c] && !moves) { seen[c] = 2; continue; } // still the same
            seen[c] = ahead ? 1 : 2;
            all[c].clear();
            std::sort(spans.begin(), spans.end(), [](auto& a, auto& b) { return a.y0 < b.y0; });
            int const when = static_cast<int>(&f - frames->data());
            for (size_t i = 1, top = 0; i < spans.size(); i++) {
                auto &under = spans[top], &over = spans[i];
                if (float const room = over.y0 - under.y1; room > .5f && room < 45) all[c].push_back({under.y1, over.y0, {under.deadly, over.deadly}, (under.moves + over.moves) / 2, when});
                if (over.y1 > under.y1) top = i;
            }
        }
        return all;
    }
    Strips strips;
    Gaps gaps;
    // Between slopes the free height changes faster than the player is high, so no gap of a whole column shows it: how it is at every single unit.
    struct Tunnel {
        float lo, hi, slant[2]; // 1 / cos of a slopes angle, 0 = a block or spike
        float pulls[2]; // from so far away: in front of a rising ceiling or a falling floor a wave gets snapped to it, and dies
        float side(Player const& p, int i) const { return slant[i] > 0 ? p.side() * .5f * slant[i] + (p.mode == Wave ? pulls[i] : 0) : p.mode == Wave ? 1.5f : p.side() * .5f; }
        float room(Player const& p) const { return hi - side(p, 1) - lo - side(p, 0); }
        float at(Player const& p, float part) const { return lo + side(p, 0) + room(p) * part; }
    };
    using Tunnels = std::vector<std::vector<Tunnel>>; // by unit
    static Tunnels findTunnels(World const& w, Strips const& strips) {
        struct Span {
            float y0, y1, top, bottom; // the last two = slant
            bool rises = false;
            // where the middle of a small wave can not be: next to the end of a block a slope is often a bit further away but still what counts
            float from() const { return y0 - (bottom > 0 ? 3 * bottom : 1.5f); }
            float to() const { return y1 + (top > 0 ? 3 * top : 1.5f); }
        };
        Tunnels all;
        if (std::none_of(w.objects.begin(), w.objects.end(), [](auto& o) { return o.type == Slope; })) return all;
        all.resize(static_cast<size_t>(std::clamp(strips.end, 0.f, 1e6f)) + 2);
        std::vector<uint8_t> seen(all.size()); // see findGaps()
        std::vector<Span> spans;
        for (auto frames : {&w.frames, &w.second}) for (auto& f : *frames) for (int ahead = 0; ahead < 8; ahead++) {
            float const strip = strips.at(static_cast<int>(&f - frames->data()));
            int const c = static_cast<int>(f.x + strip) + ahead;
            if (c < 0 || c >= static_cast<int>(all.size()) || seen[c] == 2 || (seen[c] && ahead)) continue;
            float const x = static_cast<float>(c) - strip, away = std::max(0.f, x - f.x);
            spans.clear();
            bool any = false, moves = false;
            for (uint32_t i = f.at, solids = i + f.others, e = solids + f.solids + f.hazards; i < e; i++) {
                auto& r = w.rects[i];
                auto& o = w.objects[w.nearby[i]];
                float const dx = laterBy(w, f, o.x, o.lastX, away), dy = laterBy(w, f, o.y, o.lastY, away), there = x - dx; // it comes to us
                if (i >= solids) {
                    if (r.x0 - 2 < there && there < r.x1 + 2 && !opens(w, i)) if (auto const span = spanOf(w, o, r, there - 2, there + 2)) spans.push_back({span->first + dy, span->second + dy, 0, 0}), moves |= dx || dy;
                    continue;
                }
                if (o.type != Slope || o.box.x0 > there || o.box.x1 < there) continue;
                float const y = static_cast<float>(slopeAt(o, there)) + dy, slant = std::hypot(o.box.x1 - o.box.x0, o.box.y1 - o.box.y0) / (o.box.x1 - o.box.x0);
                any = true, moves |= o.x != o.lastX || o.y != o.lastY;
                spans.push_back(o.top() ? Span{y, o.box.y1 + dy, 0, slant, o.is(Uphill)} : Span{o.box.y0 + dy, y, slant, 0, o.is(Uphill)});
            }
            if (seen[c] && !moves) { seen[c] = 2; continue; }
            seen[c] = ahead ? 1 : 2;
            all[c].clear();
            if (!any) continue;
            std::sort(spans.begin(), spans.end(), [](auto& a, auto& b) { return a.from() < b.from(); });
            for (size_t i = 1, top = 0; i < spans.size(); i++) {
                float const room = spans[i].y0 - spans[top].y1;
                if (room > .5f && room < 45 && spans[i].bottom + spans[top].top > 0) all[c].push_back({spans[top].y1, spans[i].y0, {spans[top].top, spans[i].bottom}, {spans[top].rises ? 0.f : 1.f, spans[i].rises ? 1.f : 0.f}});
                if (spans[i].to() > spans[top].to()) top = i;
            }
        }
        return all;
    }
    Tunnels tunnels;
    // The height to be at to go through the tunnel that the player is in, or into the next one it can reach. `part` of the room is below it. < 0 = there is none
    float along(Player const& p, float part, float ahead, float strip) const {
        if (tunnels.empty() || !p.flies() || p.left) return -1;
        float const x = p.x + ahead + strip;
        for (int c = static_cast<int>(x), i = 0; i < 60 && c + i + 1 < static_cast<int>(tunnels.size()); i++) {
            Tunnel const* found = nullptr;
            float closest = 3 + i * 2.2f;
            for (auto& t : tunnels[c + i]) if (float const away = std::max({0.f, t.lo - p.y, p.y - t.hi}); t.room(p) > 0 && away < closest) closest = away, found = &t;
            if (!found) continue;
            float const y = found->at(p, part);
            if (i) return y;
            for (auto& t : tunnels[c + 1]) if (t.room(p) > 0 && std::abs(t.at(p, part) - y) < 4) return y + (t.at(p, part) - y) * (x - c);
            return y;
        }
        return -1;
    }
    // Two slopes only touch at the tip of a zigzag, so a wave fits out there and then flies over everything. Thats alive, but not the way the level wants.
    // so this is how high the walls around the ways through go, by column. `lo` > `hi` = there is none
    // shortcut: takes nobody into account who gets into a corridor from the outside after more than 128 units above it, until a level wants that
    struct Hull { float lo = 1e9f, hi = -1e9f; };
    std::vector<Hull> findHulls() const {
        std::vector<Hull> all(gaps.size());
        std::vector<bool> seen(all.size());
        for (auto frames : {&w->frames, &w->second}) for (auto& f : *frames) for (int ahead : {0, 3}) {
            float const strip = strips.at(static_cast<int>(&f - frames->data()));
            int const c = static_cast<int>((f.x + strip) / kColumn) + ahead;
            if (c < 0 || c >= static_cast<int>(all.size()) || seen[c]) continue;
            seen[c] = true;
            float const x0 = c * kColumn - strip, x1 = x0 + kColumn;
            bool any = !gaps[c].empty();
            for (size_t i = static_cast<size_t>(x0 + strip); i < std::min(static_cast<size_t>(x1 + strip), tunnels.size()); i++) any |= !tunnels[i].empty();
            if (!any) continue;
            for (uint32_t i = f.at, solids = i + f.others, e = solids + f.solids + f.hazards; i < e; i++) if (auto& o = w->objects[w->nearby[i]]; i >= solids || o.type == Slope) if (auto& r = i >= solids ? w->rects[i] : o.box /* its rect is bigger */; r.x1 > x0 && r.x0 < x1)
                all[c].lo = std::min(all[c].lo, r.y0), all[c].hi = std::max(all[c].hi, r.y1);
        }
        return all;
    }
    std::vector<Hull> hulls;
    static constexpr int kOut = 16; // columns, so long somebody can be out there
    bool outside(Player const& p, float strip = 0) const {
        int const c = static_cast<int>((p.x + strip) / kColumn);
        if ((p.mode != Wave && !p.dashing) || c < kOut || c >= static_cast<int>(hulls.size())) return false; // the others are often meant to fly in the open
        bool over = true, under = true;
        for (int i = c - kOut; i <= c; i++) over &= hulls[i].lo < hulls[i].hi && p.y > hulls[i].hi, under &= hulls[i].lo < hulls[i].hi && p.y < hulls[i].lo;
        return over || under;
    }

private:
    static constexpr int kTicks = 16, kBits = 8; // for each of them
    static constexpr uint8_t kAim = 64; // (<< player) flies to a gap ahead instead. which one is in the other bits, see drive()
    using Bits = unsigned __int128;
    // in 2 player levels they mostly dont care about each other, so solve them alone (`split`)
    // and any p1 goes with any p2 that has the same State::events
    struct Live { State s; uint32_t from = 0, from2 = 0 /* that of the second player */; Bits bits = 0; uint64_t key = 0; int clicks = 0; };
    struct Part { std::vector<uint32_t> from, from2, events, cell, lane /* see label() */; std::array<std::vector<float>, 2> high /* of both players, see kind() */; std::vector<Bits> bits; std::vector<Live> full; }; // `full` only now and then
    struct Step { bool split = false; Part part[2]; };
    static constexpr size_t kGroups = 16;
    static constexpr Bits kFirst = [] { Bits b = 0; for (int i = 0; i < kTicks * kBits; i += 2) b |= Bits(1) << i; return b; }(); // its bits in Live::bits

    std::shared_ptr<World const> w;
    Options o;
    State first;
    std::atomic<Result> state{Running};
    std::atomic<bool> stopping{false};
    std::atomic<float> furthest{0};
    std::atomic<int> survived{0};
    std::atomic<long long> simulated{0};
    std::vector<uint8_t> closed = std::vector<uint8_t>(1 << 22); // see cell()
    std::atomic<int> returns{0}, widthNow{0};
    std::atomic<bool> busy{false};
    std::vector<uint8_t> glided; // buttons by tick
    std::array<std::vector<float>, 2> aims, ways /* those of the best try */;
    std::array<std::atomic<int>, kGates> closedAt{}; // the last step in which someone met this gate too early
    std::array<std::vector<uint8_t>, kGates> ahead;  // see World::ahead
    std::array<int, kGates> gateAt{};                // the last tick next to it
    std::array<std::array<int, 2>, kGates> most{};   // orbs of it that the best of each player has, when they are solved alone
    // which gates can this one still open, a bit each. finding out at a closed one that it takes 60 orbs means starting over,
    // so some of those who got them all stay around, just in case
    uint32_t opens(State const& s, int only) const {
        uint32_t out = 0;
        for (size_t g = 0; g < w->gates.size(); g++) if (int const t = only == 1 ? s.frame2 : s.frame; t <= gateAt[g]) {
            auto& gate = w->gates[g];
            int const clicks = only < 0 ? s.clicks[0][g] + s.clicks[1][g] : s.clicks[only][g] + most[g][1 - only];
            if (clicks + ahead[g][std::min<size_t>(t, ahead[g].size() - 1)] * gate.each() >= gate.need) out |= 1u << g;
        }
        return out;
    }
    int stepNow = 0;
    bool calm = false; // few clicks first
    mutable std::mutex nearestM;
    State front0;
    std::vector<uint8_t> found;
    std::thread master;

    // workers
    std::vector<Live> front[2];
    struct Local { std::vector<Live> now[2], next; std::vector<uint32_t> table; long long ticks = 0; int done = -1; };
    bool split = false;
    std::atomic<bool> together{false}; // something here needs both players, do the step again with both
    std::vector<Local> locals;
    std::mutex m;
    std::condition_variable go, ready;
    int round = 0, left = 0, length = kTicks;
    float fine = 1;
    std::array<size_t, 2> cap{}; // per player, when they are solved alone
    uint64_t salt = 0;

    bool blocked(State const& was, State const& s, int only) const {
        auto& p = s.p[0];
        if (only <= 0 && s.frame == w->beat.frame && !s.part) {
            float const off = (p.x - w->frames[s.frame].x) / static_cast<float>(p.speed * speedOf(p.speed).x * w->dtOf(w->frames[s.frame])) - w->beat.part;
            if (!(w->beat.good >> (static_cast<int>(std::lround(off * 8)) & 7) & 1)) return true;
        }
        for (auto& shut : w->shuts) if (only < 0 || only == shut.player)
            if (int const t = shut.player && !w->second.empty() ? s.frame2 : s.frame; t >= shut.frame && t < shut.frame + shut.frames && shut.player <= s.dual && std::abs(s.p[shut.player].y - shut.y) < 30) return true;
        if (float const h = p.wide * .5f; only <= 0) for (auto& spot : w->spots)
            if (float const x = (spot.x0 + spot.x1) * .5f; was.p[0].x < x && p.x >= x && p.x < x + 60 /* further is a teleport or a turn */ && !(w->turns && w->frames[std::clamp(s.frame, 0, w->ticks() - 1)].sideways) && std::none_of(w->spots.begin(), w->spots.end(), [&](auto& o) { // one of those above each other is enough
                return std::abs((o.x0 + o.x1) * .5f - x) < 15 && o.touches({p.x - h, p.y - h, p.x + h, p.y + h}); })) return true;
        for (auto& mine : w->mines) if (only < 0 || only == mine.player)
            if (auto& p = s.p[mine.player]; std::abs(mine.frame - (mine.player && !w->second.empty() ? s.frame2 : s.frame)) < 3 && std::abs(mine.x - p.x) < 5 && std::abs(mine.y - p.y) < 2 && std::abs(mine.vy - p.vy) < 1.5) return true;
        return false;
    }
    // outside of the level where nothing can kill it. it would live there forever
    bool lost(State const& s, int only) const {
        if (w->turns && !w->frames.empty() && w->frames[std::clamp(s.frame, 0, w->ticks() - 1)].sideways) return false; // `heights` only knows the normal way around
        // 2p levels: flying over everything means it wont be there when both have to do something
        if (w->two && s.freeCamera) for (int i = 0; i < 2; i++) if (only < 0 ? i <= s.dual : i == only)
            if (auto& p = s.p[i]; p.y > 600 && p.x < w->end * .97f && w->empty(p.x, 400, p.y - 200, p.y + 200)) return true;
        auto& p = s.p[0];
        if (p.flies() || (p.mode == Ball && !s.freeCamera /* the borders catch it */) || s.dual) return false;
        if (p.ground) return p.x > 1000 && p.x < w->end * .97f && w->empty(p.x, 450 * p.speed, p.down ? p.y - 300 : p.y - 100, p.down ? p.y + 100 : p.y + 300);
        return w->empty(p.x, 400, p.y - 500, p.y + 500);
    }

    void work(int me) {
        auto& l = locals[me];
        l.done = -1;
        l.ticks = 0;
        if (!split) return work(l, l.now[0], -1);
        for (int i : {0, 1}) work(l, l.now[i], i);
    }
    void work(Local& l, std::vector<Live>& now, int only) {
        for (int t = 0; t < length && !stopping && !together; t++) {
            l.next.clear();
            size_t ways = 0;
            auto can = [&](State const& s, int i) { return s.dual || !i ? std::min(!o.many ? 1 : w->sub > 1 ? 3 : 7, canAgain(s, i)) : 0; };
            for (auto& a : now) ways += 2 * (1 + std::max(can(a.s, 0), can(a.s, 1))) * (w->two && a.s.dual ? 2 * (1 + can(a.s, 1)) : 1);
            if (w->sub > 1) ways = now.size() * (w->two ? 128 : 16);
            size_t const slots = std::bit_ceil(ways * 2 + 16);
            l.table.assign(slots, 0);
            for (auto& a : now) {
                bool const both = w->two && a.s.dual;
                int const again[2] = {both ? can(a.s, 0) : std::max(can(a.s, 0), can(a.s, 1)), both ? can(a.s, 1) : 0};
                size_t const aims[2] = {w->sub > 1 ? goals(a.s, 0, true).n : 0, w->sub > 1 && both ? goals(a.s, 1, true).n : 0};
                for (int all = 0; all < (w->sub > 1 || again[0] > 3 || again[1] > 3 ? 256 : again[1] > 1 ? 64 : again[0] > 1 ? 32 : again[1] ? 16 : again[0] ? 8 : both ? 4 : 2); all++) {
                    auto const way = static_cast<uint8_t>(all);
                    if ((!both && way & 0b10101010) || (only == 0 && way & 0b10101010) || (only == 1 && way & 0b01010101)) continue;
                    bool can = true;
                    for (int k : {0, 1}) can = can && (w->sub > 1 && way >> k & kAim ? static_cast<size_t>((way >> k & 1) | (way >> k & 4) / 2 | (way >> k & 16) / 4) < aims[k] : Sim::extra(way, k) <= std::min(3, again[k]) || Sim::extra(way, k) == again[k]); // one or two, or all of them and a jump
                    if (!can) continue;
                    auto& b = l.next.emplace_back(a);
                    b.s.dead = false;
                    uint8_t const hold = way, asks = w->sub > 1 && way & kAim * 3 ? static_cast<uint8_t>(way >> 6 | (way & kAim ? 0 : way & 0b010101) | (way & kAim * 2 ? 0 : way & 0b101010)) : way;
                    if (Sim(*w, b.s).allowed(asks) != asks) { l.next.pop_back(); continue; } // it does nothing, the same as another way
                    auto const did = advance(b.s, hold, only);
                    l.ticks += did.ticks;
                    if (only >= 0 && (did.shared || b.s.done)) { together = true; return; }
                    if (b.s.dead && did.sealed) closedAt[did.sealed - 1] = stepNow;
                    if (b.s.dead || blocked(a.s, b.s, only) || (t == length - 1 && lost(b.s, only))) { l.next.pop_back(); continue; }
                    b.bits |= static_cast<Bits>(hold) << kBits * t;
                    b.clicks += ((hold ^ a.s.hold) & (only < 0 ? 3 : 1 << only)) != 0, b.clicks += w->sub > 1 && hold & kAim * 3 ? 2 : 2 * std::max(Sim::extra(hold, 0), Sim::extra(hold, 1));
                    b.key = mix(keyOf(*w, b.s, fine, only), opens(b.s, only));
                    size_t at = b.key & (slots - 1);
                    while (l.table[at] && l.next[l.table[at] - 1].key != b.key) at = (at + 1) & (slots - 1);
                    if (l.table[at]) {
                        auto& same = l.next[l.table[at] - 1];
                        if (b.clicks < same.clicks) same = b;
                        l.next.pop_back();
                        continue;
                    }
                    l.table[at] = static_cast<uint32_t>(l.next.size());
                    if (b.s.done && l.done < 0) l.done = t;
                }
            }
            if (size_t const most = cap[std::max(0, only)]; l.next.size() > most) thin(l.next, most, only);
            std::swap(now, l.next);
            if (now.empty() || l.done >= 0) break;
        }
    }

    // keep the same amount from every separate lane, even the tiny ones, and some of every kind
    // roughly where someone is right now
    uint32_t cell(State const& s, int only) const {
        uint64_t h = mix(static_cast<uint64_t>(only == 1 ? s.frame2 : s.frame), only + 1);
        for (int i = 0; i < 2; i++) if (only < 0 ? i <= s.dual : i == only) {
            auto& p = s.p[i];
            h = mix(h, static_cast<uint64_t>(static_cast<int64_t>(std::floor(p.y / 6))) << 32 ^ (static_cast<uint64_t>(static_cast<int64_t>(std::floor(p.vy / 2))) & 0xff) << 24 ^ (static_cast<uint64_t>(std::llround(p.x)) & 0xff) << 8 ^ p.mode ^ p.down << 3 ^ p.mini << 4 ^ p.dashing << 5);
        }
        return static_cast<uint32_t>(h & (closed.size() - 1));
    }
    // Does someone make it to the end with the buttons of the old plan? Takes a few ms, searching all of it again takes ages.
    // `lasts` = or how long the best one lives with them
    int resumed(size_t stepsDone, std::pair<int, size_t>& lasts) {
        lasts = {-1, 0};
        size_t const at = stepsDone * length;
        if (at >= o.rest.size()) return -1;
        std::vector<std::pair<float, int>> nearest;
        for (size_t k = 0; k < front[0].size(); k++) {
            auto& s = front[0][k].s;
            float off = 0;
            if (static_cast<size_t>(s.frame) < o.guide.size()) for (int i = 0; i <= s.dual; i++) {
                auto const* g = &o.guide[s.frame][3 * i];
                off += std::abs(s.p[i].x - g[0]) + std::abs(s.p[i].y - g[1]) + 2 * std::abs(static_cast<float>(s.p[i].vy) - g[2]);
            }
            nearest.push_back({off, static_cast<int>(k)});
        }
        size_t const tries = std::min<size_t>(nearest.size(), 6);
        std::partial_sort(nearest.begin(), nearest.begin() + tries, nearest.end());
        for (size_t i = 0; i < tries && !stopping; i++) {
            State s = front[0][nearest[i].second].s;
            size_t t = at;
            for (bool ok = true; ok && t < o.rest.size() && !s.dead && !s.done; t++) {
                State const was = s;
                advance(s, o.rest[t], -1);
                ok = !blocked(was, s, -1);
                if (!ok) s.dead = true;
            }
            simulated += (t - at) * w->sub;
            // that plan may end in the middle of the level, if the recording did back then
            if (!s.dead && (s.done || s.frame >= std::min(o.until, w->ticks() - 1))) return nearest[i].second;
            if (t - at > lasts.second) lasts = {nearest[i].second, t - at};
        }
        return -1;
    }
    bool guided(State const& s, int only) const {
        for (int i = 0; i < 2; i++) if (only < 0 ? i <= s.dual : i == only) {
            size_t const t = only == 1 ? s.frame2 : s.frame;
            if (t >= o.guide.size()) return false;
            auto& p = s.p[i];
            auto const* g = &o.guide[t][3 * i];
            if (std::abs(p.x - g[0]) > 10 || std::abs(p.y - g[1]) > 15 || std::abs(p.vy - g[2]) > 4) return false;
        }
        return true;
    }
    void thin(std::vector<Live>& all, size_t to, int only) const {
        auto counts = [&](State const& s, int i) { return only < 0 ? i <= s.dual : i == only; };
        struct Order { uint32_t rank, dice, at, way, twin; };
        static thread_local std::vector<Order> order;
        static thread_local std::vector<std::pair<uint64_t, uint32_t>> sorts;
        // lanes = heights with states, split where theres a gap
        static constexpr int kRows = 1024;
        static thread_local std::array<uint16_t, kRows> rows[2];
        auto row = [](Player const& p) { return std::clamp(static_cast<int>(p.y / 7), 0, kRows - 1); };
        for (auto& r : rows) r.fill(0);
        for (auto& x : all) for (int i = 0; i < 2; i++) if (counts(x.s, i)) rows[i][row(x.s.p[i])] = 1;
        for (auto& r : rows) {
            uint16_t label = 1;
            for (int i = 0, gap = 0; i < kRows; i++) {
                if (!r[i]) { gap++; continue; }
                if (gap > 1) label++;
                gap = 0;
                r[i] = label;
            }
        }
        order.resize(all.size());
        size_t const slots = std::bit_ceil(all.size() * 5 + 16);
        sorts.assign(slots, {0, 0});
        auto next = [&](uint64_t kind) {
            size_t at = kind & (slots - 1);
            while (sorts[at].first && sorts[at].first != kind) at = (at + 1) & (slots - 1);
            sorts[at].first = kind;
            return sorts[at].second++;
        };
        for (uint32_t i = 0; i < all.size(); i++) order[i] = {0, static_cast<uint32_t>(mix(salt, all[i].key) >> 32), i, 0, 0};
        std::sort(order.begin(), order.end(), [&](auto& a, auto& b) { return all[a.at].clicks != all[b.at].clicks ? all[a.at].clicks < all[b.at].clicks : a.dice < b.dice; });
        // most are only different in holding or not, which can still change. keep one of each or the rare ones die out by luck
        for (auto& x : order) {
            auto& s = all[x.at].s;
            uint64_t same = only < 0 ? 5 : mix(5, s.events);
            for (int i = 0; i < 2; i++) if (counts(s, i)) {
                auto& p = s.p[i];
                same = mix(same, static_cast<uint64_t>(std::llround(p.y * 4)) << 32 ^ (static_cast<uint64_t>(std::llround(p.vy * 4)) & 0xffff) << 16 ^ (static_cast<uint64_t>(std::llround(p.x * 5)) & 0xfff) << 4 ^ p.mode ^ p.down << 3);
            }
            x.twin = next(same);
        }
        // fewer clicks look nicer, but in hard parts random just finds more
        if (calm) for (auto& x : order) x.dice = static_cast<uint32_t>(std::min(all[x.at].clicks, 4095)) << 20 | x.dice >> 12;
        std::sort(order.begin(), order.end(), [&](auto& a, auto& b) { return a.twin != b.twin ? a.twin < b.twin : a.dice < b.dice; });
        for (auto& x : order) {
            auto& s = all[x.at].s;
            uint64_t kind = 1, way = mix(only < 0 ? 2 : mix(2, s.events), opens(s, only)); // those that go together with some of the other player's
            for (int i = 0; i < 2; i++) if (counts(s, i)) {
                auto& p = s.p[i];
                uint64_t const what = p.mode | p.down << 3 | p.mini << 4 | static_cast<uint64_t>(p.speed * 10) << 8;
                int64_t const ahead = std::llround(p.x - w->frames[std::min<int>(i ? s.frame2 : s.frame, w->ticks() - 1)].x); // landing moves it a tiny bit, and that can decide a jump way later
                way = mix(way, what | static_cast<uint64_t>(rows[i][row(p)]) << 16 | static_cast<uint64_t>(ahead) << 32);
                kind = mix(kind, static_cast<uint64_t>(static_cast<int64_t>(std::floor(p.y / 12))) << 20 ^ (static_cast<uint64_t>(static_cast<int64_t>(std::floor(p.vy / 3))) & 0xff) << 8 ^ what << 40 ^ p.ground ^ owes(p) << 56);
            }
            for (int i = 0; i < 2; i++) if (counts(s, i) && s.aimed >> i & 1) way = mix(way, std::llround(s.p[i].y * 2) << 2 | i); // at the height of a gap: like a lane of its own
            x.way = static_cast<uint32_t>(way >> 32);
            x.rank = next(kind) + 8 * x.twin;
        }
        std::sort(order.begin(), order.end(), [](auto& a, auto& b) { return a.rank != b.rank ? a.rank < b.rank : a.dice < b.dice; });
        for (auto& x : order) x.rank = guided(all[x.at].s, only) ? next(4) / 4 : next(mix(3, x.way)); // as much as four ways
        std::nth_element(order.begin(), order.begin() + to, order.end(), [](auto& a, auto& b) { return a.rank != b.rank ? a.rank < b.rank : a.dice < b.dice; });
        order.resize(to);
        std::sort(order.begin(), order.end(), [](auto& a, auto& b) { return a.at < b.at; });
        for (size_t i = 0; i < to; i++) if (order[i].at != i) all[i] = all[order[i].at];
        all.resize(to);
    }

    // == Levels for two with gaps that take more than 1000 TPS
    // The beam picks a gap to aim at in every frame, swings between two of them and hits what is in the middle. This keeps the one it aims at until
    // it chooses another one, deepest first: the first player alone, and then the second one next to it, because a speed portal counts for both.
    struct Way { std::unique_ptr<State> s; float goal; int from, frame; uint8_t way; float x = 0, y = 0; int kind = 0; /* gamemode, size and gravity */ float off = -1; /* how far the first player is away, -1 = that one is another gamemode */ bool tried = false; /* just what `old` does */ }; // goal < 0: holds the buttons in `way`, or those of `old` (way 1 = since the start)
    static constexpr float kHold = -1, kOld = -2, kSame = -3, kAlong = -4; // same = goes to the first player and then does the same, along = see along(), -5 and -6 closer to the floor or the ceiling
    // At a high rate standing only counts as that in every few ticks. A spider that pressed before jumps later in the next one, and can end somewhere else than when it presses right after it
    static constexpr uint8_t kLanded = 2;
    struct Plan { std::vector<uint8_t> ticks; std::vector<float> aims; /* by frame, see steered() */ };
    struct Flown { Plan plan; int frames = 0; float x = 0; bool solved = false; std::vector<int> missed; /* in `doors` */ };
    // `step` frames of player `k`, `other` = all buttons of the other one. false = dead
    bool fly(State& s, int k, int only, Way const& how, int frame, int step, std::vector<uint8_t> const& other, Plan const& old, Plan* out, bool* tight = nullptr) const {
        uint8_t const mine = static_cast<uint8_t>(0b01010101 << k);
        int ticks = 0;
        for (int t = 0; t < step * w->sub && !s.dead && !arrived(s); t++) {
            size_t const now = static_cast<size_t>(frame) + t / w->sub, at = static_cast<size_t>(frame) * w->sub + t;
            bool const again = how.goal == kOld, same = how.goal == kSame;
            auto const& theirs = same ? aims[0] : old.aims;
            float goal = !again && !same ? how.goal : now < theirs.size() ? theirs[now] : kHold;
            if (same && goal < 0 && (s.p[0].down != s.p[1].down || std::abs(s.p[0].y - s.p[1].y) > 1)) goal = s.p[0].y;
            float const aim = goal;
            if (goal <= kAlong) if (goal = along(s.p[k], goal == kAlong ? .5f : goal == kAlong - 1 ? .2f : .8f, 0, stripOf(s, k)); goal < 0) goal = s.p[k].y;
            uint8_t hold = at < other.size() ? other[at] & ~mine : 0;
            if (goal >= 0) hold = steer(s, k, goal, hold, k, ticks); // alone, thats twice as fast
            else if (again) hold |= at < old.ticks.size() ? old.ticks[at] & mine : 0;
            else if (same) hold |= hold << 1;
            else if (how.way == kLanded) hold |= (t && (s.p[k].ground || s.hold >> k & 1)) << k;
            else hold |= (t ? how.way & 1 : how.way) << k;
            Sim sim(*w, s);
            if (tight) sim.graze = .03f; // the game rounds a bit differently, and that is all it takes to touch it there
            hold = sim.allowed(hold);
            sim.tick(hold, only);
            if (tight) *tight |= sim.grazed;
            if (!out) continue;
            out->ticks.push_back(hold & mine);
            if (t % w->sub == 0) out->aims.push_back(aim);
        }
        return !s.dead;
    }
    bool arrived(State const& s) const { return s.done || s.frame >= std::min(o.until, w->ticks() - 1); }
    // Gamemode portals. One that both of them fly past means someone is in the wrong lane, see glide()
    struct Door { float x0, x1, y; Mode mode; };
    std::vector<Door> doors; // from left to right
    // What turns the gravity, by x
    static std::vector<Rect> findFlips(World const& w) {
        std::vector<Rect> out;
        for (auto& o : w.objects) if (o.type == GravityUp || o.type == GravityDown || o.type == GravityToggle || o.type == GravityPad) out.push_back(o.box);
        std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.x0 < b.x0; });
        return out;
    }
    std::vector<Rect> flips;
    std::array<std::vector<int>, 2> must; // those that this player has to take
    int met = -1; // what meets() said about the last way of the second player
    int shared = 0; // up to this frame the second player's way is known and flown when the first one is solved
    int onlyAt(int k, int frame) const { return k || frame < shared ? -1 : 0; }
    // The first frame where the second one changes the way of the first one, a speed portal counts for both. -1 = never
    int meets(std::vector<uint8_t> const& one, std::vector<uint8_t> const& two) const {
        State both = first, solo = first;
        both.dead = both.done = solo.dead = solo.done = false;
        for (size_t t = 0; t < std::min(one.size(), two.size()) && !solo.dead && !stopping; t++) {
            Sim(*w, both).tick(one[t] | two[t]);
            Sim(*w, solo).tick(one[t] | two[t], onlyAt(0, static_cast<int>(t / w->sub)));
            if (std::abs(both.p[0].y - solo.p[0].y) > .005f || std::abs(both.p[0].x - solo.p[0].x) > .005f) return static_cast<int>(t / w->sub);
        }
        return -1;
    }
    static std::vector<Door> findDoors(World const& w) {
        static std::map<int, Mode> const modes{{CubePortal, Cube}, {ShipPortal, Ship}, {BallPortal, Ball}, {UfoPortal, Ufo}, {WavePortal, Wave}, {RobotPortal, Robot}, {SpiderPortal, Spider}, {SwingPortal, Swing}};
        std::vector<Door> all;
        std::unordered_set<uint32_t> seen;
        for (auto& at : w.objects) if (auto const mode = modes.find(at.type); mode != modes.end() && seen.insert(at.id).second) all.push_back({at.box.x0, at.box.x1, (at.box.y0 + at.box.y1) * .5f, mode->second});
        std::sort(all.begin(), all.end(), [](auto& a, auto& b) { return a.x0 < b.x0; });
        return all;
    }
    bool missed(Door const& d, Player const& was, Player const& p) const { return was.x < d.x1 + 15 && p.x >= d.x1 + 15 && p.mode != d.mode; } // 15 = half a player
    // the one that this player has to take around there, -1 = none
    int doorAt(int k, float x) const {
        for (int d : must[k]) if (doors[d].x1 + 15 > x && doors[d].x0 - 60 < x) return d;
        return -1;
    }
    bool misses(int k, State const& was, State const& s) const { return std::any_of(must[k].begin(), must[k].end(), [&](int d) { return missed(doors[d], was.p[k], s.p[k]); }); }
    // Where the second player appears is up to how the first one goes through the dual portal. Some of those spots are deadly whatever it does
    bool picky = false; // = look at that
    bool stillborn(State const& s) const {
        for (int press : {0, 1, 20, 40, 60, 80}) { // holds from that frame on, 0 = never
            State x = s;
            for (int t = 0; t < 120 * w->sub && !x.dead && !arrived(x); t++) Sim(*w, x).tick(press && t >= (press - 1) * w->sub ? 2 : 0, 1);
            if (!x.dead) return false;
        }
        return true;
    }
    // the last frame in which it appeared
    int born(std::vector<uint8_t> const& one, std::vector<uint8_t> const& two) const {
        State s = first;
        s.dead = s.done = false;
        int at = -1;
        for (size_t t = 0; t < std::min(one.size(), two.size()) && !s.dead && !stopping; t++) {
            bool const was = s.dual;
            Sim(*w, s).tick(one[t] | two[t]);
            if (s.dual && !was) at = static_cast<int>(t / w->sub);
        }
        return at;
    }
    bool allowed(int k, State const& was, State const& s) const {
        return !blocked(was, s, k ? -1 : 0) && !misses(k, was, s) && !outside(s.p[k], stripOf(s, k)) && !(picky && !k && !was.dual && s.dual && stillborn(s));
    }
    Flown glide(int k, std::vector<uint8_t> const& other, Plan const& old, bool patient, int step, int until, std::atomic<bool>& enough) {
        using Clock = std::chrono::steady_clock;
        std::vector<Way> all;
        auto shallow = [&](int a, int b) { return all[a].frame != all[b].frame ? all[a].frame < all[b].frame : a < b; };
        std::priority_queue<int, std::vector<int>, decltype(shallow)> open(shallow);
        std::map<int, std::vector<int>> later; // by frame: those it did not get to in the last dive
        std::minstd_rand random(step);
        float const grain = step < 3 ? 8 : 1; // two ways are the same closer than half a unit / this. a jump under a ceiling can miss it by less, but more of them takes longer
        std::unordered_set<uint64_t> seen;
        std::unordered_map<uint64_t, int> crowd; // how often it went on from there, by lane, and by gamemode in a longer part
        auto lane = [](Way const& a) { return static_cast<uint64_t>(a.frame / 32) << 32 | static_cast<uint32_t>(std::floor(a.y / 15)) << 8 | a.kind; };
        auto form = [](Way const& a) { return static_cast<uint64_t>(a.frame / 128) << 32 | 1ull << 63 | a.kind; };
        auto count = [&](uint64_t key) { auto const c = crowd.find(key); return c == crowd.end() ? 0 : c->second; };
        int best = 0, deepest = 0, back = 32, join = -1; // deepest = in this dive, join = tries to get to the first player from there
        // The furthest one of each gamemode, size and gravity, and the gaps around the wall that stopped it. The wrong gravity can end in a wall
        // seconds later, so the other one gets its turns too
        struct Front { int at = 0; Goals behind; };
        static constexpr int kRecent = 2400; // 5 seconds
        std::map<int, Front> fronts;
        int front = 0; // whose turn it is
        bool any = true; // also from the ones with another gravity and so on: that can come from a pad right there
        auto grew = Clock::now(), dived = grew;
        auto s0 = std::make_unique<State>(first);
        s0->dead = s0->done = false;
        all.push_back({std::move(s0), kHold, -1, 0, 0});
        open.push(0);
        auto add = [&](Way next) {
            int const at = static_cast<int>(all.size());
            auto& p = next.s->p[k];
            next.x = p.x, next.y = p.y, next.kind = p.mode | p.down << 3 | p.mini << 4;
            if (auto& other = next.s->p[0]; k && other.mode == p.mode && other.mini == p.mini) next.off = std::abs(other.y - p.y);
            if (next.frame > deepest) deepest = next.frame, dived = Clock::now();
            if (next.frame > all[best].frame) {
                best = front = at, back = 32, grew = Clock::now();
                if (float const x0 = first.p[0].x, x = x0 + (k * (w->end - x0) + p.x - x0) / 2; x > furthest) furthest = x; // each player is one half
            }
            auto const behind = goals(*next.s, k);
            all.push_back(std::move(next));
            if (auto const [it, isNew] = fronts.try_emplace(all[at].kind, at, behind); isNew || all[at].frame > all[it->second.at].frame) {
                if (front == it->second.at) front = at;
                it->second = {at, behind};
                if (all[at].frame > all[best].frame - kRecent) grew = Clock::now();
            }
            open.push(at);
        };
        // Straight to a gap behind the wall, from somewhere in the last second, without looking left and right. That is rare on its own: there are
        // too many ways to stay in the wrong lane up to the wall. Those that die on the way are still new places to go on from
        auto dive = [&] {
            for (int tries = 0; tries < 8 && !stopping && !enough; tries++) {
                int wall = all[front].frame, begin = wall - 8 - static_cast<int>(random() % (64 << random() % 4));
                Rect const* flip = nullptr; // or to something that turns the gravity in the last seconds, that opens other ways
                if (random() % 4 == 0) {
                    int at = best;
                    while (at > 0 && all[at].frame > all[best].frame - kRecent) at = all[at].from;
                    auto const less = [](Rect const& r, float x) { return r.x0 < x; };
                    auto const lo = std::lower_bound(flips.begin(), flips.end(), all[at].x, less), hi = std::lower_bound(lo, flips.end(), all[best].x, less);
                    if (lo != hi) {
                        flip = &lo[random() % (hi - lo)], wall = all[best].frame;
                        float const x = flip->x0 - 20 - static_cast<float>(random() % 150);
                        for (at = best; at > 0 && all[at].x > x;) at = all[at].from;
                        begin = all[at].frame;
                    }
                }
                auto from = later.upper_bound(begin);
                if (from == later.begin()) return;
                int i = (--from)->second[random() % from->second.size()];
                if (!any && !flip && all[i].kind != all[front].kind) continue;
                auto const& behind = fronts[all[front].kind].behind;
                int const door = doorAt(k, all[front].x);
                size_t const way = random() % 7; // or all the way up or down, or to any height: around a block there is not always a gap
                float const half = all[i].s->p[k].wide * .5f - 2;
                float const goal = random() % 3 == 0 && along(all[i].s->p[k], .5f, 0, stripOf(*all[i].s, k)) >= 0 ? kAlong - static_cast<float>(random() % 3) : flip ? std::clamp(all[i].y, flip->y0 - half, flip->y1 + half) : door >= 0 ? doors[door].y : way < std::min<size_t>(4, behind.n) ? behind.y[way] : way == 5 ? 0 : way == 6 ? 1e4f : std::max(0.f, all[i].y + static_cast<float>(random() % 201) - 100);
                for (deepest = all[i].frame, dived = Clock::now(); !stopping && !enough;) {
                    Way to{std::make_unique<State>(*all[i].s), goal, i, all[i].frame + step, 0};
                    bool const lives = fly(*to.s, k, onlyAt(k, all[i].frame), to, all[i].frame, step, other, old, nullptr) && allowed(k, *all[i].s, *to.s);
                    simulated += step * w->sub;
                    if (!lives) break;
                    add(std::move(to));
                    i = static_cast<int>(all.size()) - 1;
                    if (arrived(*all[i].s) || all[i].frame >= until) break;
                }
                if (all[i].frame > wall) return;
                for (; !open.empty(); open.pop()) later[all[open.top()].frame].push_back(open.top());
            }
        };
        bool solved = false;
        while ((!open.empty() || !later.empty()) && !stopping && !enough && all.size() < 400000) {
            if (Clock::now() - grew > std::chrono::seconds(patient ? std::clamp(all[best].frame / 160, 6, 90) : 6)) break; // early in a level its mostly the TPS, and flying it again with more is quicker
            // Everything close to a wall can take ages when the mistake was further back, so it goes on from some earlier point, each time from further back
            if (open.empty() || Clock::now() - dived > std::chrono::milliseconds(join < 0 ? 700 : 150)) {
                for (; !open.empty(); open.pop()) later[all[open.top()].frame].push_back(open.top());
                front = best;
                if (random() % 3 < (step % 2 ? 1 : 2)) { // some threads mostly look at the others: the way on can need the gravity turned long before
                    std::vector<int> others;
                    for (auto& [kind, it] : fronts) if (it.at != best && all[it.at].frame > all[best].frame - kRecent) others.push_back(it.at);
                    if (!others.empty()) front = others[random() % others.size()];
                }
                any = front == best || random() % 2;
                if (random() % 2) dive();
            }
            if (open.empty()) {
                auto fits = [&](Way const& to) { return any || to.kind == all[front].kind; };
                auto from = later.upper_bound(all[front].frame - back / 2 - static_cast<int>(random() % (back / 2)));
                if (from != later.begin()) --from;
                size_t pick = random() % from->second.size();
                join = -1;
                if (k && random() % 2) { // where that is the closest in the last 5 seconds, another spot every time
                    float least = 1e9f;
                    for (auto it = later.lower_bound(all[front].frame - kRecent); it != later.end() && it->first < all[front].frame; ++it)
                        for (size_t n = 0; n < it->second.size(); n++) if (auto const& to = all[it->second[n]]; to.off >= 0 && fits(to)) if (float const way = to.off + 30 * count(~lane(to)); way < least) least = way, from = it, pick = n, join = it->second[n];
                    if (join >= 0) crowd[~lane(all[join])]++;
                }
                if (join < 0 && random() % 4) { // mostly the lane it has been in the least. there are thousands of almost the same ones in the others
                    auto least = std::pair{1 << 30, 0};
                    for (auto it = later.lower_bound(all[front].frame - back); it != later.end() && it->first <= all[front].frame - back / 2; ++it)
                        for (size_t n = 0; n < it->second.size(); n++) if (auto const& to = all[it->second[n]]; fits(to) && std::pair{count(form(to)), count(lane(to))} < least) least = {count(form(to)), count(lane(to))}, from = it, pick = n;
                }
                auto& those = from->second;
                std::swap(those[pick], those.back());
                open.push(those.back());
                deepest = from->first, dived = Clock::now(), back = back > all[best].frame ? 32 : back * 2;
                those.pop_back();
                if (those.empty()) later.erase(from);
            }
            int const i = open.top();
            open.pop();
            if (bool const same = !i || (all[i].goal == kOld && all[i].way); same && !all[i].tried && static_cast<size_t>(all[i].frame) * w->sub < old.ticks.size()) {
                // the way it had is still good where nothing is different, so first right to the end of that, and what else there is on it later
                all[i].tried = true;
                Way next{std::make_unique<State>(*all[i].s), kOld, i, all[i].frame + step, 1};
                bool tight = false;
                bool const lives = fly(*next.s, k, onlyAt(k, all[i].frame), next, all[i].frame, step, other, old, nullptr, &tight) && allowed(k, *all[i].s, *next.s)
                    && !(tight && std::any_of(w->mines.begin(), w->mines.end(), [&](auto& mine) { return mine.player == k && std::abs(mine.frame - next.s->frame) < 48; })); // it died there, so that was too close
                simulated += step * w->sub;
                if (!lives) { open.push(i); continue; }
                later[all[i].frame].push_back(i);
                add(std::move(next));
                continue;
            }
            auto const s = std::move(all[i].s);
            crowd[lane(all[i])]++, crowd[form(all[i])]++;
            if ((solved = arrived(*s) || all[i].frame >= until)) { best = i; break; }
            auto const& me = s->p[k];
            std::vector<std::pair<float, uint8_t>> ways; // the last one is tried first
            for (uint8_t way : {4, 5, 1, 0}) if (way < 4 || Sim::canAgain(me)) ways.push_back({kHold, way});
            if (me.mode == Spider) ways.push_back({kHold, kLanded});
            auto gs = goals(*s, k);
            std::sort(gs.y.begin(), gs.y.begin() + gs.n, [&](float a, float b) { return std::abs(a - me.y) > std::abs(b - me.y); });
            for (size_t g = 0; g < gs.n; g++) if (gs.y[g] >= 0) ways.push_back({gs.y[g], 0}); // below 0 has a meaning
            ways.push_back({all[i].goal >= 0 ? all[i].goal : me.y, 0}); // or stays there: aiming at the next gap already can push it against this one
            if (along(me, .5f, 0, stripOf(*s, k)) >= 0) for (float way : {2.f, 1.f, 0.f}) ways.push_back({kAlong - way, 0});
            if (i == join || all[i].goal == kSame) ways.push_back({kSame, 0});
            else if (static_cast<size_t>(all[i].frame) * w->sub < old.ticks.size() && !all[i].tried) ways.push_back({kOld, 0});
            std::array<std::vector<Way>, 2> next; // those with room, and those that almost touch something: only when there is nothing else
            for (auto [goal, way] : ways) {
                Way to{std::make_unique<State>(*s), goal, i, all[i].frame + step, way};
                bool tight = false;
                bool const lives = fly(*to.s, k, onlyAt(k, all[i].frame), to, all[i].frame, step, other, old, nullptr, &tight);
                simulated += step * w->sub;
                if (lives && allowed(k, *s, *to.s)) next[tight && goal != kSame].push_back(std::move(to));
            }
            std::array<size_t, 2> kept{};
            for (int t : {0, 1}) for (auto& to : next[t]) {
                auto& p = to.s->p[k];
                uint64_t key = mix(mix(static_cast<uint64_t>(to.frame) << 8, p.mode | p.down << 3 | p.ground << 4 | p.held << 5 | p.mini << 6), std::llround(std::floor(p.y * 2 * grain)));
                key = mix(mix(key, p.mode == Wave ? 0 : std::llround(std::floor(p.vy * grain))), std::llround(to.goal >= 0 ? to.goal * 4 : to.goal));
                if (seen.insert(key).second) std::swap(next[t][kept[t]++], to);
            }
            for (int t : {1, 0}) for (size_t n = 0; n < kept[t]; n++) add(std::move(next[t][n]));
        }
        Flown out;
        out.solved = solved, out.frames = all[best].frame;
        std::vector<int> chain;
        for (int i = best; i > 0; i = all[i].from) chain.push_back(i);
        State s = first;
        s.dead = s.done = false;
        for (auto i = chain.rbegin(); i != chain.rend(); ++i) {
            auto const was = s.p[k];
            fly(s, k, onlyAt(k, all[all[*i].from].frame), all[*i], all[all[*i].from].frame, step, other, old, &out.plan);
            for (size_t d = 0; d < doors.size(); d++) if (missed(doors[d], was, s.p[k])) out.missed.push_back(static_cast<int>(d));
        }
        out.x = s.p[k].x;
        if (solved) enough = true;
        return out;
    }
    // goes on from there with the beam, as if that player was alone. glide() checks if that is true
    Plan beamed(int k, std::vector<uint8_t> const& other, Plan plan, int back) {
        auto solo = std::make_shared<World>(*w);
        auto& ticks = plan.ticks;
        ticks.resize(ticks.size() - std::min(ticks.size(), static_cast<size_t>(back * w->sub)));
        plan.aims.resize(std::min(plan.aims.size(), ticks.size() / w->sub));
        State s = first;
        s.dead = s.done = false;
        for (size_t t = 0; t < ticks.size(); t++) Sim(*w, s).tick(ticks[t] | (t < other.size() ? other[t] : 0), onlyAt(k, static_cast<int>(t / w->sub)));
        if (k) {
            s.p[0] = s.p[1], s.hold >>= 1;
            for (size_t t = 0; t < solo->frames.size(); t++) solo->frames[t].locked = solo->seenBy(1)[std::min(t, solo->seenBy(1).size() - 1)].locked >> 1;
        }
        s.dual = solo->two = false;
        for (auto& gate : solo->gates) if (gate.lane) gate.need = 0;
        Options alone;
        alone.threads = o.threads, alone.width = o.width, alone.unit = o.unit, alone.many = true, alone.until = o.until, alone.onThread = o.onThread;
        Solver beam(solo, s, alone);
        auto grew = std::chrono::steady_clock::now();
        for (int last = 0; beam.result() == Running && !stopping && std::chrono::steady_clock::now() - grew < std::chrono::seconds(3);) {
            if (beam.lasted() > last) last = beam.lasted(), grew = std::chrono::steady_clock::now();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        beam.stop();
        for (auto hold : beam.inputs()) ticks.push_back(static_cast<uint8_t>(hold << k));
        return plan;
    }
    // one player all the way, `until` = or as far as the other one got
    Flown alone(int k, std::vector<uint8_t> const& clicks, Plan old, int until) {
        Flown way;
        for (bool patient = false, helped = false;;) {
            // how long it waits before it chooses again: none is the best everywhere
            std::array<int, 4> const steps{4, 2, 3, 1};
            std::array<Flown, 4> found;
            std::atomic<bool> enough = false;
            std::vector<std::thread> crew;
            for (size_t i = 0; i < steps.size() && i < static_cast<size_t>(o.threads); i++) crew.emplace_back([&, i] {
                if (o.onThread) o.onThread();
                found[i] = glide(k, clicks, old, patient, steps[i], until, enough);
            });
            for (auto& t : crew) t.join();
            auto& next = *std::max_element(found.begin(), found.end(), [](auto& a, auto& b) { return a.solved != b.solved ? b.solved : a.frames < b.frames; });
            bool const further = next.frames > way.frames;
            if (further || next.solved) way = std::move(next);
            if (way.solved || stopping || (patient && !further)) return way;
            if (k && further && (met = meets(clicks, way.plan.ticks)) >= shared) return way;
            if (int const at = k && !picky ? born(clicks, way.plan.ticks) : -1; at >= 0 && way.frames - at < 240) return way; // where it appeared is up to the first one
            if (doorAt(k, way.x) >= 0) return way; // most of those can not be reached at all
            // shortcut: a portal that player 2 needs, but player 1 gets stuck right behind it, is not worth a longer look. until a level has something hard there
            if (!k && !must[0].empty() && way.x < doors[must[0].back()].x1 + 600) return way;
            patient = true;
            for (int back : {50, 400, 1500}) if (patient && (further || !helped)) { // it is better at cubes. but alone it can also get past things that are not possible with the other one
                old = beamed(k, clicks, way.plan, back);
                patient = old.ticks.size() < way.plan.ticks.size() + 100 * w->sub;
            }
            helped = true;
            if (patient) old = way.plan;
        }
    }
    // Both, and the second one takes the portals that the first one flew past. Where it can not get to one the first one tries that,
    // and when that is no use either they leave it out. With Options::any they leave all of them out after two minutes without getting further.
    bool glide() {
        int const all = 1 << 30;
        doors = findDoors(*w), flips = findFlips(*w);
        State s = first; // what it already has stays like that
        s.dead = s.done = false;
        for (size_t t = 0; t < o.old.size() && !s.dead && !arrived(s); t++) Sim(*w, s).tick(o.old[t]);
        float const from = o.old.empty() ? -1e9f : std::max(s.p[0].x, s.p[1].x);
        std::set<int> skip;
        Plan old{o.old, o.aims[1]};
        Flown one = alone(0, {}, {o.old, o.aims[0]}, all), two;
        Flown const alike = one;
        bool solved = false, free = false, taken = false; // taken = it had to take one of them
        auto grew = std::chrono::steady_clock::now();
        int reach = -1; // of the attempts since the last start
        // from the start again without those portals
        auto release = [&] {
            if (!o.any || free || !taken || solved || stopping) return false;
            free = true, picky = false, shared = 0;
            must[0].clear();
            one = alike, old = {o.old, o.aims[1]};
            return true;
        };
        for (int best = -1; !stopping;) {
            if (std::chrono::steady_clock::now() - grew > std::chrono::seconds(o.patience)) release();
            must[1].clear();
            if (!free) for (int d : one.missed) if (doors[d].x0 > from && !skip.contains(d)) must[1].push_back(d);
            taken |= !must[1].empty();
            aims[0] = one.plan.aims;
            two = alone(1, one.plan.ticks, old, one.solved ? all : one.frames);
            if (two.frames > best || two.solved) {
                best = two.frames, solved = two.solved && one.solved;
                auto clicks = one.plan.ticks;
                clicks.resize(std::min(clicks.size(), two.plan.ticks.size()));
                for (size_t t = 0; t < clicks.size(); t++) clicks[t] |= two.plan.ticks[t];
                ways = {one.plan.aims, two.plan.aims};
                glided = std::move(clicks);
                furthest = two.x, survived = static_cast<int>(glided.size() / w->sub);
            }
            if (two.solved) break;
            if (two.frames > reach) reach = two.frames, grew = std::chrono::steady_clock::now();
            if (met >= shared) { // so the first one needs another way from there on
                int const before = std::exchange(shared, met + 2);
                Plan same = one.plan;
                same.ticks.resize(std::min(same.ticks.size(), static_cast<size_t>(met) * w->sub)), same.aims.resize(std::min(same.aims.size(), static_cast<size_t>(met)));
                if (Flown other = alone(0, two.plan.ticks, same, all); other.solved || other.frames > two.frames) {
                    one = std::move(other), old = two.plan;
                    continue;
                }
                shared = before;
            }
            if (int const at = picky ? -1 : born(one.plan.ticks, two.plan.ticks); at >= 0 && two.frames - at < 240) {
                picky = true;
                Plan same = one.plan; // up to half a second before that
                size_t const until = static_cast<size_t>(std::max(0, at - 240));
                same.ticks.resize(std::min(same.ticks.size(), until * w->sub)), same.aims.resize(std::min(same.aims.size(), until));
                if (Flown other = alone(0, {}, same, all); other.solved || other.frames > two.frames) {
                    one = std::move(other), old = two.plan;
                    continue;
                }
                picky = false;
            }
            int last = -1, at = doorAt(1, two.x); // the last one it took, and the one it can not get to
            for (int d : must[1]) if (doors[d].x1 + 15 <= two.x) last = d;
            old = two.plan;
            if (at >= 0) {
                must[0].push_back(at);
                Flown other = alone(0, {}, one.plan, all);
                if (other.solved || other.frames > one.frames) one = std::move(other); else skip.insert(at), must[0].pop_back();
            }
            else if (last >= 0) { // maybe that was the wrong idea, so once more from before it
                skip.insert(last);
                State x = first;
                x.dead = x.done = false;
                size_t t = 0;
                for (; t < old.ticks.size() && x.p[1].x < doors[last].x0 - 100; t++) Sim(*w, x).tick(old.ticks[t] | (t < one.plan.ticks.size() ? one.plan.ticks[t] : 0));
                old.ticks.resize(t / w->sub * w->sub), old.aims.resize(std::min(old.aims.size(), t / w->sub));
            }
            else if (!release()) break;
        }
        aims = std::move(ways);
        return solved;
    }

    void run() {
        auto const began = std::chrono::steady_clock::now();
        locals.resize(o.threads);
        std::vector<std::thread> crew;
        if (o.onThread) o.onThread();
        for (int i = 1; i < o.threads; i++) crew.emplace_back([this, i] {
            if (o.onThread) o.onThread();
            for (int seen = 0;;) {
                {
                    std::unique_lock lock(m);
                    go.wait(lock, [&] { return round != seen; });
                    seen = round;
                }
                if (length < 0) return;
                work(i);
                std::lock_guard lock(m);
                if (!--left) ready.notify_one();
            }
        });
        busy = w->sub > 1 && w->two && first.dual;
        auto how = busy && glide() ? Solved : Failed;
        busy = false;
        if (how != Solved && !stopping) {
            int const alone = survived;
            float const x = furthest;
            how = search();
            if (how == Solved || survived >= alone) glided.clear(), aims = {};
            else survived = alone, furthest = x;
        }
        {
            std::lock_guard lock(m);
            length = -1;
            round++;
        }
        go.notify_all();
        for (auto& t : crew) t.join();
        if (auto way = inputs(); !way.empty()) { // a tenth of the time it took to find
            double const took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
            way = shortened(std::move(way), how == Solved && o.shorten, how == Solved ? std::clamp(took * .1, 2., 30.) : .3);
            (w->sub == 1 ? found : glided) = std::move(way);
        }
        state = how;
    }

    // this lane ended in a wall so nobody gets to be there. sometimes the jump depends on where inside of a tick you are,
    // and that got decided ages ago, then its the shift that nobody gets to have
    struct Gate { size_t at; std::array<std::vector<float>, 2> lanes; bool shift = false; }; // heights (or shifts) per player, sorted. empty = can be anywhere
    // a whole lane that is known to end in a wall, from step `at` up to there: where it is in each step, from and to by player
    using Ranges = std::array<std::vector<std::pair<float, float>>, 2>;
    struct Dead {
        size_t at = 0;
        std::vector<Ranges> steps;
        void add(Dead const& o) {
            if (o.at < at) steps.insert(steps.begin(), at - o.at, {}), at = o.at;
            if (at + steps.size() < o.at + o.steps.size()) steps.resize(o.at + o.steps.size() - at);
            for (size_t k = 0; k < o.steps.size(); k++) for (int i : {0, 1}) steps[k + o.at - at][i].insert(steps[k + o.at - at][i].end(), o.steps[k][i].begin(), o.steps[k][i].end());
        }
    };
    static constexpr float apart = 60; // how far a way has to be from those to be another one
    static float lane(sim::Player const& p) { return p.down ? p.y + 1e5f : p.y; } // upside down is another one
    static float kind(sim::Player const& p) { return p.y + 1e4f * static_cast<float>(p.mode); }
    float shifted(State const& s, int i) const { return s.p[i].x - w->seenBy(i)[std::min<int>(i && !w->second.empty() ? s.frame2 : s.frame, w->ticks() - 1)].x; }
    bool inside(Gate const& g, State const& s, int only) const {
        for (int i = 0; i < 2; i++) {
            if (g.lanes[i].empty()) continue;
            if (i > s.dual || (only >= 0 && only != i)) return false;
            float const now = g.shift ? shifted(s, i) : lane(s.p[i]), wide = g.shift ? .03f : apart;
            auto it = std::lower_bound(g.lanes[i].begin(), g.lanes[i].end(), now - wide);
            if (it == g.lanes[i].end() || *it > now + wide) return false;
        }
        return true;
    }
    // last step (at least `behind` before the end) where some were in a different lane than everyone who made it to the end.
    // `who` hit the wall, 2 = could be either. everything that led there gets closed
    std::optional<Gate> detour(std::vector<Step> const& steps, size_t behind, int who, bool shift) {
        std::vector<uint32_t> line[2], trail[2];
        for (int i : {0, 1}) {
            line[i].resize(steps.back().part[steps.back().split ? i : 0].bits.size());
            for (uint32_t k = 0; k < line[i].size(); k++) line[i][k] = k;
        }
        for (size_t at = steps.size() - 1; at > 0; at--) {
            auto& step = steps[at];
            auto& one = step.part[0];
            for (int i : {0, 1}) for (auto k : line[i]) trail[i].push_back(step.part[step.split ? i : 0].cell[k]);
            auto close = [&](Gate const& g) { for (int i : {0, 1}) if (!shift && !g.lanes[i].empty()) for (auto c : trail[i]) closed[c] = 1; };
            if (!one.full.empty() && at + behind < steps.size()) {
                if (w->two && one.full[0].s.dual) for (int i : {0, 1}) { // each has lanes of its own
                    if (who != 2 && who != i) continue;
                    auto& full = step.part[step.split ? i : 0].full;
                    Gate g{at, {}, shift};
                    for (auto k : line[i]) g.lanes[i].push_back(shift ? shifted(full[k].s, i) : lane(full[k].s.p[i]));
                    std::sort(g.lanes[i].begin(), g.lanes[i].end());
                    if (std::any_of(full.begin(), full.end(), [&](Live const& x) { return !inside(g, x.s, step.split ? i : -1); })) return close(g), g;
                }
                else {
                    Gate g{at, {}, shift};
                    for (auto k : line[0]) for (int i = 0; i < 1 + one.full[k].s.dual; i++) g.lanes[i].push_back(shift ? shifted(one.full[k].s, i) : lane(one.full[k].s.p[i]));
                    for (auto& l : g.lanes) std::sort(l.begin(), l.end());
                    if (std::any_of(one.full.begin(), one.full.end(), [&](Live const& x) { return !inside(g, x.s, -1); })) return close(g), g;
                }
            }
            for (int i : {0, 1}) {
                auto& from = step.split ? step.part[i].from : i ? one.from2 : one.from;
                for (auto& k : line[i]) k = from[k];
                std::sort(line[i].begin(), line[i].end());
                line[i].erase(std::unique(line[i].begin(), line[i].end()), line[i].end());
            }
        }
        return {};
    }

    bool inside(Dead const& dead, size_t step, State const& s, int only) const {
        if (step < dead.at || step >= dead.at + dead.steps.size()) return false;
        for (int i = 0; i < 2; i++) {
            auto& in = dead.steps[step - dead.at][i];
            if (in.empty()) continue;
            if (i > s.dual || (only >= 0 && only != i)) return false;
            float const y = kind(s.p[i]);
            if (std::none_of(in.begin(), in.end(), [&](auto& r) { return y > r.first - 7 && y < r.second + 7; })) return false;
        }
        return true;
    }
    static std::array<std::vector<float>, 2> heights(std::vector<Live> const& all) {
        std::array<std::vector<float>, 2> out;
        for (int i : {0, 1}) for (auto& x : all) out[i].push_back(kind(x.s.p[i]));
        return out;
    }
    // which lane everyone is in: same gamemode and no gap between their heights
    std::vector<uint32_t> label(std::vector<Live> const& all, int only) const {
        std::vector<uint32_t> out(all.size(), 1);
        std::vector<std::pair<float, uint32_t>> order;
        for (int i = 0; i < 2; i++) if (only < 0 || only == i) {
            order.clear();
            for (uint32_t k = 0; k < all.size(); k++) if (only == i || i <= all[k].s.dual) order.push_back({kind(all[k].s.p[i]), k});
            std::sort(order.begin(), order.end());
            uint32_t n = 1;
            for (size_t k = 0; k < order.size(); k++) {
                if (k && order[k].first - order[k - 1].first > 14) n++;
                out[order[k].second] = out[order[k].second] * 256 + n;
            }
        }
        return out;
    }
    // An easy lane can end in a wall long after the hard one next to it died out. Goes back to the last step before `before`
    // where someone was in another lane than all of those who end here, and leaves only them there.
    // `who` hit the wall, only matters where they are solved alone
    std::optional<Dead> aside(std::vector<Step>& steps, size_t before, int who) const {
        Dead dead;
        std::vector<char> doomed(steps.back().part[steps.back().split ? who : 0].lane.size(), 1), next;
        for (size_t at = steps.size(); at-- > 1;) {
            bool const alone = steps[at].split;
            auto& one = steps[at].part[alone ? who : 0];
            std::vector<uint32_t> others;
            if (at + 1 < steps.size()) {
                auto const& after = steps[at + 1].part[steps[at + 1].split ? who : 0];
                std::vector<uint32_t> bad;
                for (size_t k = 0; k < doomed.size(); k++) if (doomed[k]) bad.push_back(one.lane[who == 1 && !steps[at + 1].split ? after.from2[k] : after.from[k]]);
                std::sort(bad.begin(), bad.end());
                bad.erase(std::unique(bad.begin(), bad.end()), bad.end());
                next.assign(one.lane.size(), 0);
                for (uint32_t k = 0; k < next.size(); k++) if (!(next[k] = std::binary_search(bad.begin(), bad.end(), one.lane[k]))) others.push_back(k);
                doomed.swap(next);
            }
            Ranges here;
            for (int i = 0; i < 2; i++) if (!alone || i == who) {
                std::vector<float> ys;
                for (size_t k = 0; k < doomed.size(); k++) if (doomed[k] && k < one.high[i].size()) ys.push_back(one.high[i][k]);
                std::sort(ys.begin(), ys.end());
                for (float y : ys) if (here[i].empty() || y - here[i].back().second > 14) here[i].push_back({y, y}); else here[i].back().second = y;
            }
            dead.steps.push_back(std::move(here));
            if (at >= before || others.empty()) continue;
            auto const all = replay(steps, at, alone ? who : 0);
            if (all.empty()) return {};
            if (alone && (steps[at].part[1 - who].full = replay(steps, at, 1 - who)).empty()) return {};
            dead.at = at;
            std::reverse(dead.steps.begin(), dead.steps.end());
            Part left;
            for (auto k : others) {
                left.from.push_back(one.from[k]), left.from2.push_back(one.from2[k]), left.events.push_back(one.events[k]), left.cell.push_back(one.cell[k]), left.lane.push_back(one.lane[k]), left.bits.push_back(one.bits[k]), left.full.push_back(all[k]);
                for (int i : {0, 1}) if (k < one.high[i].size()) left.high[i].push_back(one.high[i][k]);
            }
            one = std::move(left);
            steps.resize(at + 1);
            return dead;
        }
        return {};
    }
    // everyone (of that player, where they are solved alone) at that step again, only a few steps still have them
    std::vector<Live> replay(std::vector<Step> const& steps, size_t at, int who) const {
        size_t from = at;
        for (; from > 0 && steps[from].part[who].full.empty(); from--) if (steps[from].split != steps[from - 1].split) return {};
        auto all = steps[from].part[who].full;
        while (from++ < at) {
            auto& part = steps[from].part[who];
            std::vector<Live> now(part.bits.size());
            for (size_t k = 0; k < now.size(); k++) {
                auto& x = now[k] = all[part.from[k]];
                for (int t = 0; t < kTicks; t++) {
                    auto const hold = buttons(part.bits[k], t);
                    x.clicks += ((hold ^ x.s.hold) & 3) != 0;
                    advance(x.s, hold, steps[from].split ? who : -1);
                }
                x.from = part.from[k], x.from2 = part.from2[k], x.bits = part.bits[k];
            }
            all.swap(now);
        }
        return all;
    }

    // someone for player one `k` of the last step
    static uint32_t mate(Step const& step, uint32_t k) {
        auto const& events = step.part[1].events;
        return step.split ? static_cast<uint32_t>(std::find(events.begin(), events.end(), step.part[0].events[k]) - events.begin()) : k;
    }

    // any p1 with any p2 that fits
    std::vector<Live> pairs(std::vector<Live> const& a, std::vector<Live> const& b, size_t n) const {
        std::unordered_map<uint32_t, std::array<std::vector<uint32_t>, 2>> groups;
        for (uint32_t k = 0; k < a.size(); k++) groups[a[k].s.events][0].push_back(k);
        for (uint32_t k = 0; k < b.size(); k++) groups[b[k].s.events][1].push_back(k);
        std::vector<Live> out;
        n = std::max(n, a.size() + b.size());
        out.reserve(n);
        for (size_t k = 0; k < n; k++) {
            uint32_t i = static_cast<uint32_t>(k < a.size() ? k : mix(salt, k) % a.size()), j;
            if (k >= a.size() && k < a.size() + b.size()) {
                j = static_cast<uint32_t>(k - a.size());
                auto const& to = groups[b[j].s.events][0];
                if (to.empty()) continue;
                i = to[mix(salt, k) % to.size()];
            }
            else {
                auto const& to = groups[a[i].s.events][1];
                if (to.empty()) continue;
                j = to[mix(salt + 1, k) % to.size()];
            }
            auto const &one = a[i].s, &two = b[j].s;
            auto& x = out.emplace_back(a[i]);
            x.from = a[i].from, x.from2 = b[j].from, x.bits = 0, x.clicks += b[j].clicks;
            x.s.p[1] = two.p[1], x.s.been[1] = two.been[1], x.s.frame2 = two.frame2, x.s.clicks[1] = two.clicks[1];
            x.s.hold = (one.hold & 1) | (two.hold & 2), x.s.aimed = (one.aimed & 1) | (two.aimed & 2);
            // each one knows where it has been
            x.s.used.fill(0), x.s.kept.fill(0);
            size_t used = 0, kept = 0;
            for (uint32_t who : {0u, 1u}) {
                auto const& s = who ? two : one;
                for (size_t u = 0; u < s.used.size() && used < s.used.size(); u++)
                    if (s.used[u] && (s.used[u] >> 30 & 1) == who && s.usedTo[u] + 100 > s.p[who].x) x.s.used[used] = s.used[u], x.s.usedTo[used++] = s.usedTo[u];
                for (auto id : s.kept) if (id && (id >> 30 & 1) == who && kept < s.kept.size()) x.s.kept[kept++] = id;
            }
            x.s.usedAt = static_cast<uint8_t>(used % x.s.used.size());
        }
        return out;
    }

    Result search() {
        std::vector<Step> steps;
        std::vector<Gate> gates;
        std::vector<int> walls; // how often it ended about there
        size_t behind = 4;
        int fails = 0, idle = 0, sweeps = 0, wall = 0, bestStep = 0, bestAt = 0, stuck = 2; // stuck: which player is, 2 = both or no idea
        int asideFor = 0, turns = 0; // the wall that aside() is for, and how often it was used there
        size_t asideAt = 1 << 30;
        std::optional<Dead> dead; // while it tries another lane. it got to `tried` there and failed `misses` times since
        int tried = 0, misses = 0, slips = 0;
        length = kTicks;
        int const second = std::max(1, static_cast<int>(240 * o.unit) / length);
        front[0].assign(1, {first});
        front[0][0].s.dead = front[0][0].s.done = false;
        steps.push_back({false, {{{0}, {0}, {0}, {0}, {0}, heights(front[0]), {0}, front[0]}, {}}});
        while (!stopping) {
            if (!o.rest.empty() && !steps.back().split && (steps.size() < 8 || steps.size() % 12 == 0)) {
                std::pair<int, size_t> lasts;
                if (int const k = resumed(steps.size() - 1, lasts); k >= 0) {
                    found = trace(steps, k, mate(steps.back(), k), 0, 0);
                    found.insert(found.end(), o.rest.begin() + found.size(), o.rest.end());
                    return Solved;
                }
                // most of it still works: takes that and looks for a way from there on, a bit before it ends
                if (int const n = static_cast<int>(lasts.second) / length - second; n > 2 * second && static_cast<int>(steps.size()) + n > bestStep) ride(steps, lasts.first, n);
            }
            // switches between looking wider and turning off earlier
            bool const wide = fails % 2;
            // behind the wall all of them come from the few that made it, looking wide there only takes time
            int const width = steps.size() > static_cast<size_t>(wall) + 2 ? o.width : std::min<long long>(o.most, static_cast<long long>(o.width) << std::min(12, wide ? (fails + 1) / 2 + 1 : fails / 4));
            auto widthOf = [&](int i) { return !split || stuck == 2 || stuck == i ? width : std::min(width, o.width); };
            widthNow = width;
            fine = static_cast<float>(1 << std::min(3, wide ? fails / 4 : fails / 8));
            salt = mix(o.seed + 97 * sweeps, steps.size() * 64 + fails);
            // solve them alone from here?
            auto const& now = front[0][0].s;
            bool const wasSplit = steps.back().split;
            split = wasSplit || (w->two && now.dual && std::all_of(front[0].begin(), front[0].end(), [&](Live const& x) { return x.s.dual; }));
            if (split && !wasSplit) {
                for (uint32_t k = 0; k < front[0].size(); k++) front[0][k].from = k;
                // only a few ways got here, or theres not enough of each
                // and those should be as different as possible, lanes and shifts, see Gate
                std::unordered_map<uint32_t, uint64_t> sorts;
                for (auto& x : front[0]) {
                    uint64_t sort = static_cast<uint64_t>(std::llround(shifted(x.s, 0) * 20));
                    for (auto& p : x.s.p) sort = mix(sort, static_cast<uint64_t>(std::llround(lane(p) / apart)));
                    sorts.emplace(x.s.events, sort);
                }
                std::vector<std::pair<uint64_t, uint32_t>> groups;
                for (auto [events, sort] : sorts) groups.push_back({sort, events});
                std::sort(groups.begin(), groups.end(), [&](auto& a, auto& b) { return mix(salt, a.second) < mix(salt, b.second); });
                std::unordered_map<uint64_t, uint64_t> with;
                for (auto& g : groups) g.first = with[g.first]++;
                std::stable_sort(groups.begin(), groups.end(), [](auto& a, auto& b) { return a.first < b.first; });
                if (groups.size() > kGroups) std::erase_if(front[0], [&](Live const& x) { return std::none_of(groups.begin(), groups.begin() + kGroups, [&](auto& g) { return g.second == x.s.events; }); });
                front[1] = front[0];
            }
            else if (split) for (auto& f : front) for (uint32_t k = 0; k < f.size(); k++) f[k].from = k;
            else for (uint32_t k = 0; k < front[0].size(); k++) front[0][k].from = front[0][k].from2 = k;
            together = false;
            stepNow = static_cast<int>(steps.size());
            step({widthOf(0), widthOf(1)});
            if (together) {
                split = false;
                together = false;
                front[0] = pairs(front[0], front[1], width);
                step({width, width});
            }
            std::vector<Live> after[2];
            Live const* done = nullptr;
            int doneAt = 0;
            for (auto& l : locals) {
                simulated += l.ticks;
                if (l.done >= 0) for (auto& x : l.now[0]) if (x.s.done && !done) done = &x, doneAt = l.done;
            }
            if (done) {
                found = trace(steps, done->from, done->from2, done->bits, doneAt + 1);
                return Solved;
            }
            for (int i = 0; i < 1 + split; i++) {
                std::unordered_map<uint64_t, size_t> seen;
                for (auto& l : locals) for (auto& x : l.now[i]) {
                    auto [it, isNew] = seen.emplace(x.key, after[i].size());
                    if (isNew) after[i].push_back(x);
                    else if (x.clicks < after[i][it->second].clicks) after[i][it->second] = x;
                }
            }
            for (size_t g = 0; g < w->gates.size(); g++) for (int i : {0, 1}) {
                most[g][i] = 0;
                if (split) for (auto& x : after[i]) most[g][i] = std::max<int>(most[g][i], x.s.clicks[i][g]);
            }
            int missed = -1; // the gate that nobody can open any more
            for (size_t g = 0; g < w->gates.size(); g++) if (w->gates[g].must && !after[0].empty() && !after[split].empty()) { // those that missed too many orbs to open it
                auto& gate = w->gates[g];
                for (int i = 0; i < 1 + split; i++) std::erase_if(after[i], [&](Live const& x) {
                    int const t = i ? x.s.frame2 : x.s.frame, clicks = split ? x.s.clicks[i][g] + most[g][1 - i] : x.s.clicks[0][g] + x.s.clicks[1][g];
                    return clicks + ahead[g][std::min<size_t>(t, ahead[g].size() - 1)] * gate.each() < gate.need;
                });
                if (after[0].empty() || after[split].empty()) missed = static_cast<int>(g);
            }
            for (int i = 0; i < 1 + split; i++) {
                if (!gates.empty()) std::erase_if(after[i], [&](Live const& x) { return closed[cell(x.s, split ? i : -1)]; });
                if (dead) std::erase_if(after[i], [&](Live const& x) { return inside(*dead, steps.size(), x.s, split ? i : -1); });
                for (auto& g : gates) if (g.at == steps.size()) std::erase_if(after[i], [&](Live const& x) { return inside(g, x.s, split ? i : -1); });
            }
            int who = !split || after[0].empty() == after[1].empty() ? 2 : after[1].empty(); // was stopped
            auto match = [&] { // without those that lost the other player
                std::unordered_map<uint32_t, int> has;
                for (int i : {0, 1}) for (auto& x : after[i]) has[x.s.events] |= 1 << i;
                for (auto& all : after) std::erase_if(all, [&](Live const& x) { return has[x.s.events] != 3; });
            };
            if (split) match();
            if (after[0].empty()) { // nobody survived
                returns++;
                int at = static_cast<int>(steps.size());
                if (at > wall + second / 4) wall = at, fails = 0;
                fails++, calm = false, stuck = who;
                if (++idle > 300) return Failed;
                if (at > bestAt) idle = 0, bestAt = at, behind = 4, found = trace(steps, 0, mate(steps.back(), 0), 0, 0);
                if (static_cast<int>(walls.size()) <= at / 8) walls.resize(at / 8 + 1);
                if (at > asideFor + second / 4) asideFor = at, asideAt = std::max(0, at - second), turns = 0; // the ones that split up just now are for the wider search
                auto elsewhere = [&](Dead way) { // everyone else at that step goes on
                    dead = std::move(way);
                    if (o.log) o.log(static_cast<int>(dead->at), -at);
                    wall = tried = static_cast<int>(dead->at), fails = misses = 0;
                    for (int i : {0, 1}) front[i] = steps.back().part[i].full;
                };
                int const which = who == 2 ? turns % 2 : who;
                if (dead && at > static_cast<int>(dead->at + dead->steps.size())) dead.reset(); // that was the way
                else if (dead && at + 2 > static_cast<int>(dead->at + dead->steps.size())) { // some got back into the closed one where nobody was before
                    auto more = ++slips < 8 ? aside(steps, asideAt, which) : std::nullopt;
                    if (more) {
                        more->add(*dead);
                        elsewhere(std::move(*more));
                        continue;
                    }
                    dead.reset();
                }
                else if (dead) {
                    if (at > tried + second / 4) tried = at, misses = 0;
                    if (++misses > 4 + 2 * turns) { // not that one either, or it is even harder. the first one again, with more
                        dead.reset();
                        if (o.log) o.log(at, asideFor);
                        fails = 2 * turns;
                    }
                }
                else if (o.aside && fails == 1 + 2 * std::min(turns, 4) && at + second / 4 > asideFor) if (auto way = aside(steps, asideAt, which)) {
                    if (turns++ % 2) asideAt = way->at - std::min<size_t>(way->at - 1, second / 4);
                    slips = 0;
                    elsewhere(std::move(*way));
                    continue;
                }
                if (!dead && fails > (++walls[at / 8] > 14 ? 4 : 12)) { // we know this wall already, stop wasting time and take another lane
                    if (missed >= 0) { // cant reach the last orb i guess, so the ones before have to be enough
                        auto& left = ahead[missed];
                        auto& gate = w->gates[missed];
                        size_t const now = std::min<size_t>(first.frame + (at + 1) * length, left.size());
                        auto can = [&](State const& s) { return s.clicks[0][missed] + s.clicks[1][missed] + left[std::min<size_t>(s.frame, left.size() - 1)] * gate.each() >= gate.need; };
                        if (left[first.frame] > 0 && first.clicks[0][missed] + first.clicks[1][missed] + (left[first.frame] - 1) * gate.each() >= gate.need) {
                            for (size_t t = 0; t < now; t++) if (left[t]) left[t]--;
                            int back = at - 1;
                            while (back > 0 && (steps[back].part[0].full.empty() || (!steps[back].split && std::none_of(steps[back].part[0].full.begin(), steps[back].part[0].full.end(), [&](Live const& x) { return can(x.s); })))) back--;
                            steps.resize(back + 1);
                            for (int i : {0, 1}) front[i] = steps[back].part[i].full;
                            wall = back, fails = 0;
                            if (o.log) o.log(back, at);
                            continue;
                        }
                    }
                    std::optional<Gate> gate;
                    if (!gates.empty() && mix(salt, 2) % 3 == 0) gate = detour(steps, behind, who, true);
                    if (!gate) gate = detour(steps, behind, who, false);
                    if (!gate && !gates.empty()) { // all over again, it goes differently every time
                        if (o.log) o.log(0, at);
                        sweeps++, fails = wall = 0, behind = 4;
                        std::erase_if(gates, [&](Gate const& g) { return g.shift || mix(salt, g.at) % 2; }); // maybe one of them was right
                        closed.assign(closed.size(), 0);
                        steps.resize(1);
                        for (int i : {0, 1}) front[i] = steps[0].part[i].full;
                        continue;
                    }
                    if (gate) {
                        behind = std::min(behind + 4 + mix(salt, 1) % behind, steps.size() - gate->at / 2); // closer and closer to the start
                        if (!gate->shift) std::erase_if(gates, [&](Gate const& g) { return g.at >= gate->at; }); // the same way with another shift is fine
                        wall = at = static_cast<int>(gate->at);
                        if (o.log) o.log(at, static_cast<int>(steps.size()));
                        gates.push_back(std::move(*gate));
                        fails = 1;
                    }
                }
                if (fails > 24) return Failed;
                int back = at - (2 + (1 << std::min(fails % 2 && !dead ? fails / 4 + 1 : fails / 2 + 2, 14))); // getting into another lane has to start early
                while (back > 0 && (back >= at || steps[back].part[0].full.empty())) back--;
                if (back < 0) back = 0;
                steps.resize(back + 1);
                for (int i : {0, 1}) front[i] = steps[back].part[i].full;
                continue;
            }
            Step made{split, {}};
            int const at = static_cast<int>(steps.size());
            for (int i = 0; i < 1 + split; i++) if (static_cast<int>(after[i].size()) > widthOf(i)) thin(after[i], widthOf(i), split ? i : -1);
            if (split) match();
            for (int i = 0; i < 1 + split; i++) {
                front[i] = std::move(after[i]);
                auto& part = made.part[i];
                for (auto& x : front[i]) part.from.push_back(x.from), part.from2.push_back(x.from2), part.events.push_back(x.s.events), part.cell.push_back(cell(x.s, split ? i : -1)), part.bits.push_back(x.bits);
                if (o.aside) part.lane = label(front[i], split ? i : -1), part.high = heights(front[i]);
                if (at % 4 == 0) part.full = front[i];
            }
            steps.push_back(std::move(made));
            // old ones get thinned out, they eat a lot of ram
            if (int const old = at - 8 * second; old > 0 && old % 32 != 0) for (auto& part : steps[old].part) part.full = {};
            if (at > bestStep) {
                bestStep = at;
                furthest = front[0][0].s.p[0].x;
                { std::lock_guard lock(nearestM); front0 = front[0][0].s; }
                survived = at * length;
                if (front[0][0].s.frame >= std::min(o.until, w->ticks() - 1)) {
                    int const best = static_cast<int>(std::min_element(front[0].begin(), front[0].end(), [](auto& a, auto& b) { return a.clicks < b.clicks; }) - front[0].begin());
                    found = trace(steps, best, mate(steps.back(), best), 0, 0);
                    return Solved;
                }
            }
            if (at > wall + second) fails = 0;
            calm = o.few && !fails;
        }
        if (static_cast<int>(steps.size()) > bestAt) found = trace(steps, 0, mate(steps.back(), 0), 0, 0);
        return Failed;
    }

    // `n` steps with the buttons of the old plan
    void ride(std::vector<Step>& steps, uint32_t k, int n) {
        Live x = front[0][k];
        for (x.from = x.from2 = k; n-- > 0; x.from = x.from2 = 0) {
            size_t const at = (steps.size() - 1) * length;
            x.bits = 0;
            for (int t = 0; t < length; t++) {
                uint8_t const hold = o.rest[at + t];
                x.bits |= static_cast<Bits>(hold) << kBits * t;
                advance(x.s, hold, -1);
            }
            Step made;
            made.part[0] = {{x.from}, {x.from2}, {x.s.events}, {cell(x.s, -1)}, {1}, heights({x}), {x.bits}, {}};
            if (steps.size() % 4 == 0) made.part[0].full = {x};
            steps.push_back(std::move(made));
        }
        front[0] = {x};
    }

    // one step for everyone in `front`, on all threads
    void step(std::array<int, 2> width) {
        for (int i = 0; i < o.threads; i++) for (int k : {0, 1}) {
            auto& now = locals[i].now[k];
            now.clear();
            if (k > split) continue;
            for (size_t j = i; j < front[k].size(); j += o.threads) now.push_back(front[k][j]), now.back().bits = 0;
        }
        for (int i : {0, 1}) cap[i] = std::max(16, width[i] * 2 / o.threads);
        {
            std::lock_guard lock(m);
            left = o.threads - 1;
            round++;
        }
        go.notify_all();
        work(0);
        std::unique_lock lock(m);
        ready.wait(lock, [&] { return !left; });
    }

    static uint8_t buttons(Bits b, int t) { return static_cast<uint8_t>(b >> kBits * t & ((1 << kBits) - 1)); }
    // inputs up to the last step (first / second = where to take p1 and p2 from), then `n` ticks of `bits`
    std::vector<uint8_t> trace(std::vector<Step> const& steps, uint32_t from, uint32_t from2, Bits bits, int n) const {
        std::vector<uint8_t> out;
        auto add = [&](Bits b, int count) { for (int t = count; t-- > 0;) out.push_back(buttons(b, t)); };
        add(bits, n);
        if (!w->two) from2 = from;
        for (size_t i = steps.size() - 1; i > 0; i--) {
            auto& one = steps[i].part[0];
            auto& two = steps[i].part[steps[i].split];
            add((one.bits[from] & kFirst) | (two.bits[from2] & ~kFirst), kTicks);
            from = one.from[from], from2 = steps[i].split ? two.from[from2] : two.from2[from2];
        }
        std::reverse(out.begin(), out.end());
        return out;
    }
};

// The recording from frame `from` to `until` with `ratio` times as many frames of `sub` ticks, which are where they would be if all of it ran at that rate.
// shortcut: nothing for teleports to unrecorded places and no other recordings, add `places` when one of those levels gets a wrong rate
inline World resampled(World const& w, int from, int until, double ratio, int sub = 1) {
    World r;
    r.sub = sub;
    r.objects.emplace_back(), r.boxes = w.boxes, r.more = w.more, r.heights = w.heights, r.gates = w.gates, r.slides = w.slides, r.spots = w.spots, r.ends = w.ends;
    r.sectionX = w.sectionX, r.sectionY = w.sectionY, r.ceiling = w.ceiling, r.end = w.end, r.turns = w.turns;
    r.fixGravity = w.fixGravity, r.circles = w.circles, r.noSqueeze = w.noSqueeze, r.unlinked = w.unlinked, r.legacyRobot = w.legacyRobot, r.exact = w.exact, r.steps = w.steps;
    r.impulseFix = w.impulseFix, r.two = w.two, r.turnSync = w.turnSync;
    std::unordered_map<uint64_t, uint32_t> have; // by where it was in `w` and if it moves: only in the first part of a tick
    auto copy = [&](std::vector<Frame> const& in, std::vector<Frame>& to) {
        auto list = [&](uint32_t at, int n, bool moves) {
            auto const start = static_cast<uint32_t>(r.nearby.size());
            for (uint32_t i = at; i < at + n; i++) {
                auto const [it, isNew] = have.emplace(static_cast<uint64_t>(w.nearby[i]) << 1 | moves, static_cast<uint32_t>(r.objects.size()));
                if (isNew) {
                    auto& o = r.objects.emplace_back(w.objects[w.nearby[i]]);
                    float const part = moves ? static_cast<float>(w.sub) / sub : 0; // of what it moved in that tick
                    if (part != 1) o.lastX = o.x - (o.x - o.lastX) * part, o.lastY = o.y - (o.y - o.lastY) * part, o.lastAngle = o.angle - (o.angle - o.lastAngle) * part;
                }
                r.nearby.push_back(it->second), r.rects.push_back(w.rects[i]), r.ids.push_back(w.ids[i]);
            }
            return start;
        };
        int const last = std::min(until, static_cast<int>(in.size()) - 1);
        double at = from;
        for (auto n = static_cast<int64_t>(from * ratio) + 1; at < last; n++) {
            double const next = n / ratio;
            if (next - at < 1e-6) continue;
            int const i = static_cast<int>(at + 1e-6);
            auto const& a = in[i];
            auto const& b = in[std::min<size_t>(i + 1, in.size() - 1)];
            auto const into = static_cast<float>(at - i);
            bool const fresh = to.empty() || at - i < next - at; // no part of this tick was there yet
            Frame f = a;
            f.x += (b.x - a.x) * into, f.y += (b.y - a.y) * into;
            f.dt *= static_cast<float>((next - at) * w.sub / sub);
            f.chase = std::min(1.f, f.chase * static_cast<float>((next - at) * w.sub / sub));
            if (!fresh) f.jump[0] = f.jump[1] = 0;
            f.at = list(a.at, a.others + a.solids + a.hazards, fresh);
            f.followAt = list(a.followAt, a.follow, fresh);
            to.push_back(f);
            at = next;
        }
    };
    copy(w.frames, r.frames);
    if (!w.second.empty()) copy(w.second, r.second);
    return r;
}

// how many simulated ticks it took to find a way from `s` to frame `until` of the recording with clicks at `rate`, 0 = there is none
// `tps` is that of its frames, so of the recording / World::sub
inline double fits(World const& w, State s, int until, double tps, double rate, Solver::Options o, double budget, std::atomic<bool> const& stop, std::vector<std::array<float, 3>>* path = nullptr /* x, y and button of the first player */) {
    int const sub = subOf(rate);
    auto const part = std::make_shared<World>(resampled(w, s.frame, until, rate / sub / tps, sub));
    s.frame = s.frame2 = s.place = s.place2 = s.part = s.world = 0;
    s.dead = s.done = false;
    o.rest.clear(), o.guide = {};
    o.unit = static_cast<float>(rate / sub / 240);
    if (sub > 1) o.width = 96;
    Solver solver(part, s, o);
    while (solver.result() == Solver::Running && solver.ticks() < budget && !stop) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    if (solver.result() != Solver::Solved) return 0;
    if (path) for (auto hold : solver.inputs()) Sim(*part, s).tick(hold), path->push_back({s.p[0].x, s.p[0].y, static_cast<float>(hold & 1)});
    return static_cast<double>(std::max(1ll, solver.ticks()));
}

inline double turnSpeed(Player const& q) { return q.mode == Wave ? q.speed * speedOf(q.speed).x * 60 * (q.mini ? 2 : 1) : 600; } // up or down, units per second. the others: about what an orb does

// The rate that the gaps of a whole level need, 0 = the usual ones are fine for nearly all of it. `flight` = the players on their way through, by tick.
// A few single ones can be decoration, those get measured when it is stuck there
inline double rateOfLevel(World const& w, std::map<int, State> const& flight) {
    auto const strips = stripsOf(w);
    auto const gaps = Solver::findGaps(w, strips);
    auto const tunnels = Solver::findTunnels(w, strips);
    std::vector<double> needs;
    for (auto& [t, s] : flight) {
        double most = 0;
        for (int k = 0; k < 1 + s.dual; k++) {
            auto& q = s.p[k];
            float const at = q.x + strips.at(t / w.sub);
            int const c = static_cast<int>(at / Solver::kColumn), x = static_cast<int>(at);
            if (c >= 0 && c < static_cast<int>(gaps.size())) for (auto& gap : gaps[c]) if (float const room = gap.room(q); room > 1e-4f && gap.steered(q)) most = std::max(most, turnSpeed(q) / room);
            if (q.flies() && x >= 0 && x < static_cast<int>(tunnels.size())) for (auto& tunnel : tunnels[x]) if (float const room = tunnel.room(q); room > .05f) most = std::max(most, turnSpeed(q) / room);
        }
        needs.push_back(most);
    }
    std::sort(needs.rbegin(), needs.rend());
    if (needs.empty() || needs[needs.size() / 20] <= 960) return 0;
    return std::ceil(needs[needs.size() / 2000]);
}

// The tightest gap between two frames says about which rate it takes: the player has to turn around inside of it. 0 = no gap
// `wall` = how the players are at the wall, they may change their mode on the way there
inline double rateOfGaps(World const& w, State const& s, int until, State const& wall) {
    double most = 0;
    auto const strips = stripsOf(w);
    auto const gaps = Solver::findGaps(w, strips);
    auto const tunnels = Solver::findTunnels(w, strips);
    for (auto& q : wall.p) if (&q == wall.p || wall.dual) {
        double const speed = turnSpeed(q);
        int const last = std::min(until, w.ticks() - 1);
        float const from = w.frames[s.frame].x + strips.at(s.frame), to = w.frames[last].x + strips.at(last);
        for (int c = static_cast<int>(from / Solver::kColumn), e = static_cast<int>(to / Solver::kColumn); c <= e && c < static_cast<int>(gaps.size()); c++)
            if (c >= 0) for (auto& gap : gaps[c]) if (float const room = gap.room(q); room > 1e-4f && gap.steered(q)) most = std::max(most, speed / room);
        if (q.flies()) for (int x = static_cast<int>(from), e = static_cast<int>(to); x <= e && x < static_cast<int>(tunnels.size()); x++)
            if (x >= 0) for (auto& tunnel : tunnels[x]) if (float const room = tunnel.room(q); room > .05f) most = std::max(most, speed / room);
    }
    return most;
}

// The lowest rate that does, 0 = none up to `most`, `tps` = the rate is not the problem.
// Every click window in between has to have a tick in it then, so this measures them without knowing where they are.
// `wall` = right before the wall and `past` = right behind it: seconds are too much for the rates over 1000, and it only looks there if some gap is that tight
// `rough` = 960 will do when that is enough, lowestTps() finds the best one for the whole level later. every wall wants another one, and each time all of it starts over
inline double leastTps(World const& w, State const& s, int until, double tps, double most, Solver::Options const& o, std::atomic<bool> const& stop, State const* wall = nullptr, int past = 0, State const* at = nullptr /* the wall itself */, bool rough = false) {
    double const frames = tps / w.sub, slow = std::min(most, 960.);
    double took = 0; // at the last rate that worked, a lower one does not get much more than that
    auto passes = [&](double rate) {
        bool const fast = rate > 1000;
        double const all = fast ? 6e7 : (w.two ? 5e6 : 2.5e6) * rate / 240, now = fits(w, fast ? *wall : s, fast ? past : until, frames, rate, o, took ? std::min(all, 3 * took + 5e5) : all, stop);
        if (now) took = now;
        return now > 0;
    };
    double low = tps, high = 0;
    // shortly behind the wall there may be another one that takes even more, so if there is no way through all of it, just past this one is fine too
    int const closest = past > s.frame ? std::min(past, until) : until, farthest = until;
    until = closest;
    if (rough && tps < slow) { // a short look is enough, whoever asks was stuck there for seconds
        if (passes(slow)) return fits(w, s, until, frames, tps, o, w.two ? 1e7 : 2.5e6 /* hard is not the same as impossible */, stop) > 0 ? tps : stop ? 0 : slow;
    }
    else if (tps <= 1000 ? fits(w, s, until, frames, tps, o, 1e7, stop) > 0 : passes(tps)) return tps; // gets more, so a wall that is just hard does not count
    for (int const to : {farthest, closest}) if (!high && !rough) {
        until = to;
        if (low < slow && passes(slow)) high = slow; // if that is too slow, so is everything below
        if (past == until || tps > 1000) break;
    }
    if (!high) {
        double const guess = wall ? rateOfGaps(w, *wall, past, at ? *at : *wall) : 0;
        if (guess * 4 <= slow || low >= most) return 0;
        low = std::max(low, slow);
        took = 0;
        high = std::min(most, low * 2); // 960 fails, so everything below does. then 1920, 3840... until one works, and the lowest one is between the last two
        while (!stop && !passes(high)) {
            if (high >= most || high > guess * 4) return 0;
            low = high, high = std::min(most, high * 2);
        }
    }
    while (!stop && high - low > std::max(1., low * (low < 960 ? .04 : .05) /* a few percent less are not worth the seconds */)) {
        double const middle = std::round(std::sqrt(low * high)); // low ones are more likely, and faster to try
        (passes(middle) ? high : low) = middle;
    }
    return stop ? 0 : high;
}

// The lowest rate that a whole level can be done with. `low` was too slow for it, at `high` it took `ticks`. When it is stopped the best one so far
inline double lowestTps(World const& w, State const& s, double tps, double low, double high, double ticks, Solver::Options const& o, std::atomic<bool> const& stop) {
    ticks /= high; // a slower one has fewer of them
    while (!stop && high - low > low * .05) {
        double const middle = std::round(std::sqrt(low * high));
        (fits(w, s, w.ticks() - 2, tps / w.sub, middle, o, 3 * ticks * middle + 1e6, stop) > 0 ? high : low) = middle;
    }
    return high;
}

// Which of two players cannot get on from here? Each one alone with random clicks for up to `ticks`, the one who does not live as long
inline int whoEnds(World const& w, State const& from, int ticks) {
    std::array<int, 2> best{};
    if (from.dual) for (int who : {0, 1}) {
        std::minstd_rand dice(1);
        for (int k = 0; k < 200 && best[who] < ticks; k++) {
            State s = from;
            uint8_t hold = s.hold;
            int t = 0;
            for (; t < ticks && !s.dead; t++) {
                if (dice() % (4 + k % 5 * 8) == 0) hold ^= w.two ? 1 << who : 3;
                Sim(w, s).tick(hold, who);
            }
            best[who] = std::max(best[who], t);
        }
    }
    return best[1] < best[0];
}

// Is it just the moment inside of a tick when they get there? Everything goes on in steps of one tick, and some orb or spike does not fit those.
// No click in front of the wall changes that, only another tick for the last speed change or teleport does. So: how many eighths of a step further on does it work, one bit for each.
// All of them, because the change before it cannot give every one. 0 = that is not it
inline int offbeat(World const& w, State const& s, int until, double tps, Solver::Options const& o, std::atomic<bool> const& stop) {
    float const step = static_cast<float>(s.p[0].speed * speedOf(s.p[0].speed).x * 60 / tps); // of one tick
    int good = 0;
    for (int part = 0; part < 8; part++) {
        State x = s;
        for (auto& p : x.p) p.x += part * .125f * (p.left ? -step : step);
        if (fits(w, x, until, tps / w.sub, tps, o, w.two ? 3e6 : 1.5e6, stop)) good |= 1 << part;
        if (stop || good & 1) return 0;
    }
    return good;
}

// Is there a place in the next `ahead` units that a player does not fit into, on any way there? No rate helps then.
// Follows everything that is connected to where the player is, no matter how fast it would have to be. Blocks only stop the core, the rest of the player gets pushed out.
// shortcut: things that move with a player do not count, and it ends at the first portal. until someone builds a gap out of those
struct Small { float x = 0, room = 0, size = 0; Mode mode = Cube; };
inline std::optional<Small> tooSmall(World const& w, State const& s, float ahead) {
    constexpr uint32_t kUnsure = Passable | FollowsX | FollowsY | Ends | Slides | Appears;
    for (int k = 0; k < 1 + s.dual; k++) {
        auto& p = s.p[k];
        auto& frames = w.seenBy(k);
        if (!p.flies() || p.left || p.dashing) continue;
        float const half = p.side() * .5f - .01f, core = p.mode == Wave ? 1.5f : 4.5f;
        using Spans = std::vector<std::pair<float, float>>;
        Spans at{{p.y, p.y}}; // where its middle can be
        for (int t = k && !w.second.empty() ? s.frame2 : s.frame; t < static_cast<int>(frames.size()) && frames[t].x < p.x + ahead; t++) {
            auto& f = frames[t];
            if (f.x <= p.x) continue;
            uint32_t const solids = f.at + f.others, end = solids + f.solids + f.hazards;
            bool portal = f.left || f.jump[0] || f.jump[1];
            for (uint32_t i = f.at; i < solids; i++) {
                auto& r = w.rects[i];
                auto const type = w.objects[w.nearby[i]].type;
                if (r.x0 > f.x + 30 || r.x1 < f.x - 30 || std::none_of(at.begin(), at.end(), [&](auto& a) { return a.first <= r.y1 + 30 && a.second >= r.y0 - 30; })) continue; // for the other player
                portal |= type >= ShipPortal && type <= CubePortal || type >= BallPortal && type <= UfoPortal || type >= DualPortal && type <= SoloPortal || type >= WavePortal && type <= Teleport
                    || type == SpiderPortal || type == SwingPortal || type == TeleportOrb || type == SpiderOrb || type == SpiderPad || type == DashOrb || type == GravityDashOrb || type == Special || type == Switch;
            }
            if (portal) break;
            Spans walls{{-1e9f, 90}}, blocked{{-1e9f, 90 + core}}; // as they are, and where the middle can not be. there is ground everywhere
            for (uint32_t i = solids; i < end; i++) {
                auto& r = w.rects[i];
                auto& o = w.objects[w.nearby[i]];
                if (o.flags & kUnsure || (o.type != Solid && o.type != Hazard && o.type != MovingHazard)) continue;
                if (o.radius > 0) { // how the game does it: a corner is in there, or with the other rule the middle is that close
                    float const off = std::abs(o.x - f.x), closest = w.circles ? off : std::min(std::abs(o.x - f.x - half), std::abs(o.x - f.x + half)), reach = w.circles ? o.radius + half : o.radius;
                    if (closest >= reach) continue;
                    float const high = std::sqrt(reach * reach - closest * closest) + (w.circles ? 0 : half);
                    walls.push_back({o.y - high + half, o.y + high - half}), blocked.push_back({o.y - high, o.y + high});
                    continue;
                }
                if (r.x0 > f.x || r.x1 < f.x) continue;
                if (o.is(Turned)) {
                    if (auto const span = spanOf(w, o, r, f.x, f.x)) walls.push_back(*span), blocked.push_back({span->first - (o.type == Solid ? core : half), span->second + (o.type == Solid ? core : half)});
                    continue;
                }
                float const more = o.type == Solid ? core : half;
                walls.push_back({r.y0, r.y1}), blocked.push_back({r.y0 - more, r.y1 + more});
            }
            for (auto& [y0, y1] : at) y0 -= 40 * f.dt * w.per(), y1 += 40 * f.dt * w.per(); // faster than anybody gets
            auto free = [&](Spans& taken, Spans const& of) { // what is left of those
                std::sort(taken.begin(), taken.end());
                Spans out;
                float top = -1e9f;
                auto gap = [&](float y0, float y1) { if (y1 > y0) for (auto [a, b] : of) if (a <= y1 && b >= y0) out.push_back({std::max(a, y0), std::min(b, y1)}); };
                for (auto [y0, y1] : taken) gap(top, y0), top = std::max(top, y1);
                gap(top, 1e9f);
                return out;
            };
            auto next = free(blocked, at);
            if (next.empty()) {
                float room = 0, top = -1e9f; // the biggest one there
                std::sort(walls.begin(), walls.end());
                for (auto [y0, y1] : walls) {
                    for (auto [a, b] : at) if (y0 > top && a <= y0 && b >= top) room = std::max(room, y0 - top);
                    top = std::max(top, y1);
                }
                if (room > 0 && room < 2 * half) return Small{f.x, room, p.side(), p.mode};
                break;
            }
            at.clear(); // the ones that touch each other become one
            std::sort(next.begin(), next.end());
            for (auto& n : next) if (!at.empty() && n.first <= at.back().second) at.back().second = std::max(at.back().second, n.second); else at.push_back(n);
        }
    }
    return {};
}

} // namespace genie::sim
