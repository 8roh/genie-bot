// our own copy of the player physics. a state is only a few hundred bytes so it does millions of ticks a second on all cores.
// moving stuff comes from a recording (see Frame), it doesnt know any triggers.
// learned a lot of this from the Auto Pathing Tool by aliaky, see about.md
#pragma once
#include <atomic>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <immintrin.h>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace genie::sim {

// same numbers as GameObjectType, engine.cpp checks that
enum Type : uint8_t {
    Solid = 0, Hazard = 2, GravityUp = 3, GravityDown = 4, ShipPortal = 5, CubePortal = 6, YellowPad = 8, PinkPad = 9, GravityPad = 10,
    YellowOrb = 11, PinkOrb = 12, GravityOrb = 13, BallPortal = 16, NormalSize = 17, MiniSize = 18, UfoPortal = 19, Modifier = 20,
    Breakable = 21, DualPortal = 23, SoloPortal = 24, Slope = 25, WavePortal = 26, RobotPortal = 27, Teleport = 28, GreenOrb = 29,
    BlackOrb = 32, SpiderPortal = 33, RedPad = 34, RedOrb = 35, CustomOrb = 36, DashOrb = 37, GravityDashOrb = 38, Special = 40,
    SwingPortal = 41, GravityToggle = 42, SpiderOrb = 43, SpiderPad = 44, TeleportOrb = 46, MovingHazard = 47,
    Switch = 100, // ours: a trigger, key or coin that changes something when it is touched
};
enum Mode : uint8_t { Cube, Ship, Ball, Ufo, Wave, Robot, Spider, Swing };

struct Rect {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool touches(Rect const& o) const { return x0 <= o.x1 && o.x0 <= x1 && y0 <= o.y1 && o.y0 <= y1; }
    Rect scaled(float w, float h) const {
        float const cx = (x0 + x1) * .5f, cy = (y0 + y1) * .5f, hw = (x1 - x0) * .5f * w, hh = (y1 - y0) * .5f * h;
        return {cx - hw, cy - hh, cx + hw, cy + hh};
    }
    bool operator==(Rect const&) const = default;
};

struct Box { // turned rectangle
    std::array<float, 4> x{}, y{};
    std::array<float, 2> ax{}, ay{};
    std::array<double, 2> from{};
    void move(float dx, float dy) {
        for (int i = 0; i < 4; i++) x[i] += dx, y[i] += dy;
        finish();
    }
    void finish() {
        for (int a = 0; a < 2; a++) {
            int const to = a ? 3 : 1;
            float const dx = x[to] - x[0], dy = y[to] - y[0], inv = 1 / (dx * dx + dy * dy);
            ax[a] = dx * inv, ay[a] = dy * inv;
            from[a] = y[0] * ay[a] + x[0] * ax[a];
        }
    }
    static Box around(float cx, float cy, float w, float h, float angle) { // radians, counterclockwise
        float const s = std::sin(angle), c = std::cos(angle), xx = c * w * .5f, xy = s * w * .5f, yx = -s * h * .5f, yy = c * h * .5f;
        Box b;
        b.x = {cx - xx - yx, cx + xx - yx, cx + xx + yx, cx - xx + yx};
        b.y = {cy - xy - yy, cy + xy - yy, cy + xy + yy, cy - xy + yy};
        b.finish();
        return b;
    }
    bool covers(Box const& o) const {
        for (int a = 0; a < 2; a++) {
            double lo = 1e30, hi = -1e30;
            for (int i = 0; i < 4; i++) {
                double const p = ax[a] * o.x[i] + ay[a] * o.y[i];
                lo = std::min(lo, p), hi = std::max(hi, p);
            }
            if (from[a] + 1 < lo || hi < from[a]) return false;
        }
        return true;
    }
    bool operator==(Box const&) const = default;
};

enum Flag : uint32_t {
    Passable = 1, Again = 2 /* may be used more than once */, Extended = 4 /* checked from any distance */, Uphill = 8, Deadly = 16 /* slope */,
    Down = 32 /* pad or orb on a ceiling */, Claims = 64 /* orb takes the click */, NoStick = 128, Sticky = 256, NoBoost = 512, Turned = 1024 /* has a Box */, FreeCamera = 2048, NoGrid = 4096,
    Turns = 8192 /* pad, orb or portal that makes the player go the other way */,
    FollowsX = 16384, FollowsY = 32768 /* moves with the first player */, FollowsSecond = 65536 /* no, with the other one */,
    Mirrored = 131072 /* dash orb that points to the left */,
    Ends = 262144 /* a trigger takes it away when somebody gets to x = More::toX. the recording only knows in which frame that was */,
    Appears = 524288 /* its gate brings it, all others take something away */,
    Slides = 1048576 /* its gate moves it, see World::slides */,
};

inline int kindOf(uint8_t type) { return type == Solid || type == Breakable ? 1 : type == Hazard || type == MovingHazard ? 2 : 0; } // the order in a Frame

// Sideways parts are recorded with x and y swapped, so for everything here the player always flies along x
enum Turn : uint8_t { Rotates = 1, Sideways = 2 /* the rest is how it goes on: */, TurnsLeft = 4, TurnsDown = 8, EditsSpeed = 16 /* times More::forceY */, SetsSpeed = 32 /* to that */, Stands = 64 /* no push off the ground */, Back = 128 /* it really changed. twice in one tick is back again, but with another speed */ };

struct More { // what only a few kinds have
    float startY = 0;           // portals: where the borders are around
    float toX = 0, toY = 0;     // teleports: where to
    bool relative = false, keepX = false, keepY = false;
    uint8_t turn = 0;           // the gameplay gets rotated: see Turn, and then its nothing else
    int gravity = 0;
    bool force = false, addForce = false, redirect = false;
    float forceY = 0, angle = 0, redirectMod = 1, redirectMin = 0, redirectMax = 0;
    float pushX = 0, pushY = 0; // force blocks. with `force` the push goes from redirectMin to redirectMax over `toX` units towards `angle`, `relative` ones push away from their middle
    int key = 0;
    int next = 0;               // what else happens in the same tick, after this one. counted from 1
    bool operator==(More const&) const = default;
};

struct Object { // as it is at some moment
    uint32_t id = 0; // its unique id, never 0
    uint8_t type = Solid, slope = 0;
    uint8_t gate = 0; // see World::gates, counted from 1
    uint8_t slide = 0; // see World::slides, counted from 1
    uint32_t flags = 0;
    int16_t col = 0, row = 0;
    int16_t special = 0; // object id of special blocks and speed portals, or how much an orb or Switch counts
    Rect box;
    float x = 0, y = 0, lastX = 0, lastY = 0, radius = 0, angle = 0, lastAngle = 0;
    int32_t turned = -1, more = -1;
    uint32_t rank = 0; // see World::ends, counted from 1, 0 = not one of them
    bool is(Flag f) const { return flags & f; }
    bool operator==(Object const&) const = default;
    bool top() const { return slope < 7 && (0x6a >> slope & 1); } // the slanted side looks down
};

struct Frame { // one tick of the recording
    uint32_t at = 0;            // its objects in World::nearby: portals and such, solids, hazards
    uint16_t others = 0, solids = 0, hazards = 0;
    bool zooming = false, left = false;
    float x = 0;                // where the recorded player was before it
    float y = 0;
    uint32_t followAt = 0;      // what moves with p1, wherever it is
    uint16_t follow = 0;
    uint8_t locked = 0;         // whose controls are off, a bit for each player
    bool sideways = false;      // x and y are swapped
    int32_t jump[2]{};          // in World::more, counted from 1: where a trigger sends the player at its end
    float chase = 1;            // how much of the way to its height they go in this tick
    float dt = .25f, zoom = 1, offsetY = 0, gravity = 1;
    float lo = 0, hi = 0;       // fixed borders, when hi > 0
};

constexpr int kGates = 32; // shortcut: the first ones of a level, more are just always closed or open. until a level has more

constexpr int kTimers = 8;  // shortcut: of those with a delay or something that moves, more just stay where the recording had them. until a level has more

// how far a move trigger got after `t` of its time (0 to 1), by its easing like the game counts them
inline double eased(int type, double rate, double t) {
    constexpr double pi = 3.14159265358979323846;
    t = std::clamp(t, 0., 1.);
    if (t == 0 || t == 1) return t;
    rate = rate > 0 ? rate : 1;
    auto bounce = [](double t) {
        if (t < 1 / 2.75) return 7.5625 * t * t;
        if (t < 2 / 2.75) return t -= 1.5 / 2.75, 7.5625 * t * t + .75;
        if (t < 2.5 / 2.75) return t -= 2.25 / 2.75, 7.5625 * t * t + .9375;
        return t -= 2.625 / 2.75, 7.5625 * t * t + .984375;
    };
    double const twice = t * 2, back = 1.70158, both = back * 1.525;
    switch (type) {
        case 1: return twice < 1 ? .5 * std::pow(twice, rate) : 1 - .5 * std::pow(2 - twice, rate);
        case 2: return std::pow(t, rate);
        case 3: return std::pow(t, 1 / rate);
        case 4: { double const v = twice - 1, wave = std::sin((v - rate / 4) * 2 * pi / rate); return v < 0 ? -.5 * std::pow(2, 10 * v) * wave : std::pow(2, -10 * v) * wave * .5 + 1; }
        case 5: return -std::pow(2, 10 * (t - 1)) * std::sin((t - 1 - rate / 4) * 2 * pi / rate);
        case 6: return std::pow(2, -10 * t) * std::sin((t - rate / 4) * 2 * pi / rate) + 1;
        case 7: return twice < 1 ? (1 - bounce(1 - twice)) * .5 : bounce(twice - 1) * .5 + .5;
        case 8: return 1 - bounce(1 - t);
        case 9: return bounce(t);
        case 10: return twice < 1 ? .5 * std::pow(2, 10 * (twice - 1)) : .5 * (2 - std::pow(2, -10 * (twice - 1)));
        case 11: return std::pow(2, 10 * (t - 1)) - .001;
        case 12: return 1 - std::pow(2, -10 * t);
        case 13: return -.5 * (std::cos(pi * t) - 1);
        case 14: return 1 - std::cos(t * pi / 2);
        case 15: return std::sin(t * pi / 2);
        case 16: return twice < 1 ? twice * twice * ((both + 1) * twice - both) / 2 : (twice - 2) * (twice - 2) * ((both + 1) * (twice - 2) + both) / 2 + 1;
        case 17: return t * t * ((back + 1) * t - back);
        case 18: return (t - 1) * (t - 1) * ((back + 1) * (t - 1) + back) + 1;
        default: return t;
    }
}

struct Serial { // of each its own, copies too
    uint64_t n = next();
    Serial() = default;
    Serial(Serial const&) {}
    Serial& operator=(Serial const&) { n = next(); return *this; }
    static uint64_t next() { static std::atomic<uint64_t> last{0}; return ++last; }
};

// ticks per frame, see World::sub. the search decides once per frame.
// shortcut: up to 480 times a second then, more leaves too few ways side by side to find a gap. use more when a level needs finer timing besides its gaps
inline int subOf(double tps) { return tps > 1000 ? static_cast<int>(std::ceil(tps / 480)) : 1; }

struct World {
    Serial serial;
    std::vector<Object> objects;
    std::vector<Box> boxes;
    std::vector<More> more;
    std::vector<uint32_t> nearby;
    std::vector<Rect> rects;    // the hitboxes of `nearby`, side by side
    std::vector<uint32_t> ids;  // and their ids
    std::vector<Frame> frames;
    std::vector<Frame> second;  // same ticks but how p2 sees them, only for 2p levels
    // for places the recorded players never went to, for levels that teleport you around. one frame every kPlace units:
    // first the whole level how it is at the start (`columns`), then around each player, every tick when its close
    // and not as often further away
    std::vector<Frame> places;
    static constexpr float kPlace = 30;
    int columns = 0;
    struct Row { int at, from[2]; }; // in `places`, 2 * around + 1 for each player, starting at which column
    static constexpr struct { int around, every; } kRows[2]{{8, 1}, {50, 8}};
    std::array<std::vector<Row>, 2> rows;
    static int column(float x) { return static_cast<int>(std::floor(x / kPlace + .5f)); }
    int placeAt(int tick, float x) const { // counted from 1
        int const c = tick >= 0 && frames[tick].sideways ? column(x) : std::clamp(column(x), 0, columns - 1);
        for (int k : {0, 1}) if (int const row = std::min(tick / kRows[k].every, static_cast<int>(rows[k].size()) - 1), n = 2 * kRows[k].around + 1; row >= 0)
            for (int i : {0, 1}) if (int const to = c - rows[k][row].from[i]; to >= 0 && to < n) return 1 + rows[k][row].at + i * n + to;
        if (tick >= 0 && frames[tick].sideways && !rows[1].empty()) { // the others are not sideways
            auto& row = rows[1][std::min(tick / kRows[1].every, static_cast<int>(rows[1].size()) - 1)];
            return 1 + row.at + std::clamp(column(x) - row.from[0], 0, 2 * kRows[1].around);
        }
        return 1 + c;
    }
    std::vector<std::vector<float>> heights; // of everything that can be touched, by section
    struct Mine { int frame; float x, y, vy; int player = 0; };
    // hazards that go away after enough orb clicks. most can be passed some other way, `must` = this one cant
    struct Gate { int need = 0, orbs = 0; bool must = false, lane = false; uint8_t also = 0; /* the next one that counts the same clicks, from 1 */ uint8_t timer = 0; /* in State::since, from 1 */ float delay = 0; /* seconds from the last click on */ float by = 1e9f; /* the level looks at it there, what comes later does not count */  /* opens when somebody touches a trigger, maybe in the lane of the other player */ int each() const { return (need + orbs - 1) / orbs; } };
    std::vector<Gate> gates;
    // things that move once a gate opens. the recording has them where they rest
    struct Slide { int gate = 0; float x = 0, y = 0, takes = 0; int easing = 0; float rate = 1; };
    std::vector<Slide> slides;
    bool feeds(Object const& o, int gate) const {
        if (o.type != CustomOrb && o.type != Switch) return false;
        for (int g = o.gate; g; g = gates[g - 1].also) if (g == gate + 1) return true;
        return false;
    }
    // Is it right in front of the end? Then it checks the whole level and there is no way around it, so better know that from the start
    bool final(int gate) const {
        return !gates[gate].lane && std::any_of(objects.begin(), objects.end(), [&](Object const& o) { return o.gate == gate + 1 && o.type != CustomOrb && o.type != Switch && !o.is(Appears) && o.x > end - 600 && o.x < end; });
    }
    // how many of its orbs are still coming, by tick. ones p1 never got past always count
    std::vector<uint8_t> ahead(int gate) const {
        std::unordered_map<uint32_t, int> last;
        for (auto& o : objects) if (feeds(o, gate)) last[o.id] = ticks();
        for (auto& l : last) for (auto seen : {&frames, &second}) if (seen == &frames || l.second < ticks()) for (int t = static_cast<int>(seen->size()); t-- > 0;) {
            auto& f = (*seen)[t];
            uint32_t i = f.at, e = i + f.others;
            while (i < e && !(ids[i] == l.first && std::abs(objects[nearby[i]].x - f.x) < 30)) i++;
            if (i == e || (seen == &frames && f.x < objects[nearby[i]].x)) continue;
            l.second = l.second == ticks() ? t : std::max(l.second, t);
            break;
        }
        std::vector<uint8_t> out(ticks(), static_cast<uint8_t>(gates[gate].orbs - last.size()));
        for (auto& [id, t] : last) for (int k = 0; k < std::min(t + 8, ticks()); k++) out[k]++;
        return out;
    }
    std::vector<Mine> mines;    // where the real game said no: it died there and the sim didnt
    struct Shut { int frame; float y; int frames = 1; int player = 0; };
    std::vector<Shut> shuts;    // that player isnt allowed here for those ticks, the lane ends at a wall. one tick is not enough, a cube just jumps over it
    struct Beat { int frame = -1; float part = 0; int good = 0; } beat; // p1 has to be `part` + one of the `good` eighths of a step further than the recording at that tick (or whole steps more), see offbeat()
    std::vector<Rect> spots;    // triggers the recording hit on purpose. a route has to hit them too or nothing matches
    std::vector<float> ends;    // the right sides of pads and gravity portals that stay where they are and work once, sorted. the same in all recordings
    int first = 0;              // tick of the first frame
    int steps = 1;              // physics steps per tick, 2.1 has 4. `dt` is that of a step
    int per() const { return sub * steps; }
    float dtOf(Frame const& f) const { return f.dt * steps; } // of the whole tick
    int sub = 1;                // at very high rates a frame is this many ticks long, one for each would be gigabytes
    float sectionX = 100, sectionY = 100, ceiling = 1e9f, end = 1e9f;
    bool fixGravity = false, circles = false, noSqueeze = false, unlinked = false, legacyRobot = false, impulseFix = false, two = false /* players */, turnSync = false, exact = false /* 2.1 doesnt round the speed */, turns = false /* has sideways parts */;
    bool empty(float x, float side, float y0, float y1) const {
        int const n = static_cast<int>(heights.size());
        for (int c = std::max(0, static_cast<int>((x - side) / sectionX)); c <= static_cast<int>((x + side) / sectionX) && c < n; c++)
            if (auto it = std::upper_bound(heights[c].begin(), heights[c].end(), y0); it != heights[c].end() && *it < y1) return false;
        return true;
    }
    int ticks() const { return static_cast<int>(frames.size()); }
    // other recordings where p1 went somewhere else, because then other things move
    std::vector<std::shared_ptr<World>> others;
    static constexpr float kSame = .3f; // two recordings closer than this are the same way
    World const& as(uint8_t which) const { return which ? *others[which - 1] : *this; }
    std::vector<Frame> const& seenBy(int i) const { return i && !second.empty() ? second : frames; }
};

struct Player {
    float x = 0, y = 0, lastX = 0, lastY = 0;
    double vy = 0;
    float angle = 0, spin = 0, drawnX = 0, drawnY = 0;
    Mode mode = Cube;
    bool mini = false, down = false /* gravity points up */, left = false;
    bool ground = false, ground2 = true, boosted = false, gravityOff = false /* no speed limit until slower */;
    bool held = false, fresh = false /* pressed and not used yet */, released = false /* since the last jump */, padded = false;
    bool dashing = false, onSlope = false, wasOnSlope = false, slopeTop = false, slopeFlip = false, slopeUnder = false, slopeCapped = false, slopeEnded = false;
    bool sticking = false, snapMoves = false /* the block it snapped to */, seen = false, teleported = false, outside = false, ringReady = false, ballFast = false, ballRing = false;
    int8_t hHead = 0, dSlide = 0, jStop = 0, fFlip = 0, force = 0, noBoost = 0;
    float speed = .9f, wide = 30 /* its hitbox, a new size counts from the next move on */;
    float slopeV = 0, slopeAngle = 0;
    double slopeV0 = 0, slopeLift = 0, slopeY = -1e9;
    double hold = 0 /* robot */, dashY = 0, groundV = 0;
    double flipAt = -9, modeAt = -9, spiderAt = -9, slopeAt = -9;
    double snapDist = 0;
    double owed = 0, owedNow = 0; // distance to make up for after turning around, and in this tick
    float snapX = 0, snapY = 0, pushY = 0;
    uint32_t snapped = 0, standing = 0, slopeOn = 0, slope2 = 0, maybeSlope = 0, slopeId = 0, lastTop = 0, lastBottom = 0;
    std::array<uint32_t, 8> rings{}; // orbs that it touched in the last two ticks, oldest first. shortcut: one per click that fits into a tick, see extra(). jumping out of 8 on one spot needs another bit
    uint8_t ringsNow = 0;            // which of them in the last one
    bool operator==(Player const&) const = default;
    bool flies() const { return mode == Ship || mode == Ufo || mode == Wave || mode == Swing; }
    float side() const { return (mode == Wave ? 10.f : mode == Spider ? 27.f : 30.f) * (mini ? .6f : 1.f); }
    int sign() const { return down ? -1 : 1; }
};

// ForceBlockGameObject::calculateForceToTarget
inline float pushOf(Player const& p, Object const& o, More const& m) {
    float const dx = o.x - p.x, dy = o.y - p.y, away = std::sqrt(dx * dx + dy * dy);
    float const angle = m.relative ? std::atan2(dy, dx) + m.angle : m.angle;
    float const part = m.relative ? 1 - away / m.toX : ((std::cos(angle) * dx + std::sin(angle) * dy) / m.toX + 1) * .5f;
    return std::sin(angle) * (m.redirectMin + (m.redirectMax - m.redirectMin) * std::clamp(part, 0.f, 1.f));
}

// Which of World::ends a player has used, a bit each. Levels stack hundreds of them, State::used forgets those after 20.
// shortcut: 1024 around the player, more on the same spot count as used too early. use a bigger window when a level has that
struct Been {
    std::array<uint64_t, 16> bits{};
    uint32_t from = 0; // those before it are behind the player
    static constexpr uint32_t kMany = 16 * 64;
    bool operator==(Been const&) const = default;
    uint64_t bit(uint32_t rank) const { return 1ull << rank % 64; }
    bool has(uint32_t rank) const { return rank >= from && bits[rank % kMany / 64] & bit(rank); }
    void set(uint32_t rank) { if (rank >= from) bits[rank % kMany / 64] |= bit(rank); }
    void move(std::vector<float> const& ends, float x) {
        while (from < ends.size() && ends[from] < x - 20) bits[from % kMany / 64] &= ~bit(from), from++;
        while (from > 0 && ends[from - 1] >= x - 20) from--;
    }
};

struct State {
    Player p[2];
    std::array<Been, 2> been{};
    double time = 0;
    float lag = 0;              // how far off the height followers are from the recording
    int frame = 0, frame2 = 0;  // in World::frames and World::second
    int place = 0, place2 = 0;  // or in World::places, counted from 1
    int part = 0;               // steps since the start of the frame, see World::per
    uint8_t aimed = 0;          // who flies at the height of a gap now, see Solver::drive()
    uint8_t world = 0;          // which recording, see World::as
    uint32_t events = 0;        // what happened that matters to both players and when. same number = they fit together
    uint8_t hold = 0;           // bit 0: button, bit 1: that of the second player, only in levels for two
    bool dual = false, dead = false, freeCamera = false, noGrid = false, done = false;
    uint8_t lastMode = Cube;       // of the last gamemode portal
    float middle = 0, height = 300, lastHi = 0; // borders
    float portalY[2]{};         // of the last gamemode portal and the dual portal
    bool secondPortal = false;
    std::array<uint32_t, 20> used{}; // orbs, pads and portals it has been through
    std::array<float, 20> usedTo{};  // where they end
    uint8_t usedAt = 0;
    std::array<uint32_t, 8> kept{}, keptNow{}; // those that work again, while it is inside
    uint32_t killer = 0;
    std::array<std::array<uint8_t, kGates>, 2> clicks{}; // on the orbs of World::gates, by player
    std::array<float, kTimers> since{}; // when the gates with a timer got enough clicks, 0 = not yet
    bool operator==(State const&) const = default;
};

inline double round3(double v) {
    double const t = static_cast<int>(v);
    return v == t ? v : std::round((v - t) * 1000) / 1000 + t;
}

struct Speed { double x, jump, gravity; };
inline Speed const& speedOf(float s) {
    static constexpr Speed slow{5.980002, 10.620032, .940199}, normal{5.7700018882751465, 11.180031776428223, .9581990242004395}, fast{5.870002, 11.420032, .957199}, faster{6.000002, 11.230032, .961199};
    return s == .7f ? slow : s == 1.1f ? fast : s >= 1.3f ? faster : normal;
}

// height of its slanted side there
inline double slopeAt(Object const& o, float x) {
    Rect const& r = o.box;
    float const ratio = (r.y1 - r.y0) / (r.x1 - r.x0);
    double d;
    if (r.x0 < x) d = (static_cast<double>(x) - r.x1) * ratio, d = o.is(Uphill) ? d + r.y1 : r.y0 - d;
    else d = (static_cast<double>(r.x0) - x) * ratio, d = o.is(Uphill) ? r.y0 - d : d + r.y1;
    if (o.is(Deadly)) d += o.top() ? -4 : 4;
    return d;
}

// runs one state, one tick at a time
class Sim {
    World const& all;
    World const& w; // the recording this tick happens in
    State& s;
    Frame const* f = nullptr;
    // only valid during a tick, for whoever its working on
    double top = 0, bottom = 0;
    bool hasTop = false, hasBottom = false;
    uint32_t oldTop = 0, oldBottom = 0, collided = 0;
    std::array<uint32_t, 16> tops, bottoms, slopes; // only the first `n…` of them mean something
    int nTop = 0, nBottom = 0, nSlope = 0, nKept = 0;
    double ground = 0; // speed of what it stands on
    bool ringNow = false, customNow = false, teleportNow = false;
    float nextSpeed = 0;
    bool resized = false, clicking = false;

    // == helpers
    void set(Player& p, double v) const { p.vy = w.exact ? v : round3(v); }
    // everything in `f`. things that follow p1 are where the recorded p1 had them, so move them if were somewhere else
    struct Shifted {
        Frame const* of = nullptr; // made for this one
        Object const* objectsOf = nullptr;
        uint64_t world = 0, size = 0;
        struct Moving { uint32_t from, at; Rect box; float x, y; int by; }; // in World::nearby, here. x and y: 1 if it follows that way
        std::vector<Moving> moving;
        Frame f;
        std::vector<Object const*> objects;
        std::vector<Rect> rects;
        std::vector<uint32_t> ids;
        std::vector<Object> own;
        std::vector<Box> boxes;
        std::vector<uint32_t> made; // which of `own` are up to date, see make()
        uint32_t now = 0;
    };
    Shifted* shifted = nullptr;
    Rect const* rects = nullptr;
    uint32_t const* ids = nullptr;
    struct Off { float x = 0, y = 0, lastX = 0, lastY = 0; bool any() const { return std::abs(x) > .01f || std::abs(y) > .01f; } };
    std::array<Off, 2 + kTimers> off{}; // from where the players were recorded, and how far each of World::slides is
    static int moverOf(Object const& o) { return o.is(Slides) ? 1 + o.slide : o.is(FollowsSecond); }
    // of the slide `i` at that time
    std::pair<float, float> slid(size_t i, double time) const {
        auto& m = w.slides[i];
        auto& g = w.gates[m.gate - 1];
        float const since = s.since[g.timer - 1];
        if (since == 0) return {0.f, 0.f};
        double const t = time - since - g.delay, part = m.takes > 0 ? eased(m.easing, m.rate, t / m.takes) : t >= 0;
        return {static_cast<float>(m.x * part), static_cast<float>(m.y * part)};
    }
    Object const& object(uint32_t i) const {
        if (!shifted) return w.objects[w.nearby[i]];
        auto const o = shifted->objects[i];
        if (auto const by = reinterpret_cast<uintptr_t>(o) - reinterpret_cast<uintptr_t>(shifted->own.data()); by < shifted->own.size() * sizeof(Object)) // one of the moving ones
            if (size_t const n = by / sizeof(Object); shifted->made[n] != shifted->now) make(n);
        return *o;
    }
    int16_t column(float x) const { return static_cast<int16_t>(x / (f->sideways ? w.sectionY : w.sectionX)); }
    int16_t row(float y) const { return static_cast<int16_t>(y / (f->sideways ? w.sectionX : w.sectionY)); }
    // Copying all of them for every tick was 3/4 of the whole search in some levels, and almost none get touched
    void make(size_t n) const {
        auto& h = *shifted;
        h.made[n] = h.now;
        auto& o = h.own[n] = w.objects[w.nearby[h.moving[n].from]];
        auto& by = off[moverOf(o)];
        bool const alongX = o.flags & (FollowsX | Slides), alongY = o.flags & (FollowsY | Slides);
        float const x = alongX ? by.x : 0, y = alongY ? by.y : 0;
        o.x += x, o.y += y, o.lastX += alongX ? by.lastX : 0, o.lastY += alongY ? by.lastY : 0;
        o.box.x0 += x, o.box.x1 += x, o.box.y0 += y, o.box.y1 += y;
        o.col = column(o.x), o.row = row(o.y);
        if (o.is(Turned)) {
            h.boxes[n] = w.boxes[o.turned];
            h.boxes[n].move(x, y);
            o.turned = static_cast<int>(w.boxes.size() + n);
        }
    }
    Box const& turned(Object const& o) const { size_t const i = o.turned; return i < w.boxes.size() ? w.boxes[i] : shifted->boxes[i - w.boxes.size()]; }
    void shift() {
        thread_local Shifted here;
        auto& h = here;
        // this part is the same for everyone right now
        bool const known = h.of == f && h.world == w.serial.n && h.size == w.nearby.size() && h.objectsOf == w.objects.data();
        if (!known) {
            h.of = f, h.world = w.serial.n, h.size = w.nearby.size(), h.objectsOf = w.objects.data();
            h.objects.clear(), h.rects.clear(), h.ids.clear(), h.own.clear(), h.moving.clear();
            h.own.resize(f->follow), h.f = *f, h.f.at = 0;
            std::array<uint16_t*, 3> const counts{&h.f.others, &h.f.solids, &h.f.hazards};
            uint32_t i = f->at;
            for (int kind = 0; kind < 3; kind++) {
                auto add = [&](uint32_t k) {
                    auto& o = w.objects[w.nearby[k]];
                    h.moving.push_back({k, static_cast<uint32_t>(h.objects.size()), w.rects[k], o.flags & (FollowsX | Slides) ? 1.f : 0, o.flags & (FollowsY | Slides) ? 1.f : 0, moverOf(o)});
                    h.objects.push_back(&h.own[h.moving.size() - 1]), h.rects.push_back({}), h.ids.push_back(w.objects[w.nearby[k]].id);
                };
                uint32_t const follow = f->followAt, last = follow + f->follow, from = i;
                uint32_t const e = i + *counts[kind];
                for (; i < e; i++) {
                    auto& o = w.objects[w.nearby[i]];
                    uint32_t k = o.flags & (FollowsX | FollowsY | Slides) ? follow : last;
                    while (k < last && w.nearby[k] != w.nearby[i]) k++;
                    if (k < last) add(k); // the order matters
                    else h.objects.push_back(&o), h.rects.push_back(w.rects[i]), h.ids.push_back(w.ids[i]); // in the frame where it starts to follow it is not one of those yet
                }
                for (uint32_t k = follow; k < last; k++) // those that can come here from elsewhere
                    if (kindOf(w.objects[w.nearby[k]].type) == kind && std::find(w.nearby.begin() + from, w.nearby.begin() + e, w.nearby[k]) == w.nearby.begin() + e) add(k);
                *counts[kind] = static_cast<uint16_t>(h.objects.size() - (kind > 0 ? h.f.others : 0) - (kind > 1 ? h.f.solids : 0));
            }
        }
        if (!known) h.boxes.resize(h.own.size()), h.made.assign(h.own.size(), 0), h.now = 0;
        h.now++;
        for (auto& m : h.moving) {
            float const x = m.x * off[m.by].x, y = m.y * off[m.by].y;
            h.rects[m.at] = {m.box.x0 + x, m.box.y0 + y, m.box.x1 + x, m.box.y1 + y};
        }
        shifted = &h, f = &h.f, rects = h.rects.data(), ids = h.ids.data();
    }
    Object const* find(uint32_t id) const {
        if (id) for (uint32_t i = f->at, e = i + f->others + f->solids; i < e; i++) if (ids[i] == id) return &object(i);
        return nullptr;
    }
    // was there a tick or two ago. a trigger might have just turned it off, but you can still click it if you touched it
    Object const* gone(uint32_t id) const {
        auto& seen = w.seenBy(cur);
        int const now = cur && !w.second.empty() ? s.frame2 : s.frame;
        if (id) for (int last = now - 1; last >= std::max(0, now - 2); last--)
            for (uint32_t i = seen[last].at, e = i + seen[last].others; i < e; i++) if (w.ids[i] == id) return &w.objects[w.nearby[i]];
        return nullptr;
    }
    static Rect rect(Player const& p, float factor = 1) {
        float const w = p.wide * factor, x = p.x - w * .5f, y = p.y - w * .5f;
        return {x, y, x + w, y + w}; // rounded like in the game: upside down under a block that decides in which ticks a spider can jump
    }
    static Rect core(Player const& p) { // dead when this is inside of a block. minis have the same one
        float const h = (p.mode == Wave ? 1.5f : p.mode == Spider ? 4.05f : 4.5f);
        return {p.x - h, p.y - h, p.x + h, p.y + h};
    }
    bool falling(Player const& p) const {
        double const g = speedOf(p.speed).gravity;
        if (p.mode == Swing || w.fixGravity || f->sideways) return p.vy * p.sign() < static_cast<double>(static_cast<float>(g + g));
        if (!p.down) { float const h = static_cast<float>(s.dual ? -g : g); return p.vy < static_cast<double>(h + h); }
        return g + g < p.vy;
    }
    // portals and pads only work once per player
    uint32_t key(Object const& o) const { return o.id | (cur && o.type != Breakable && o.type != Modifier ? 1u << 30 : 0); }
    bool wasUsed(uint32_t id) const { return std::find(s.used.begin(), s.used.end(), id) != s.used.end(); }
    bool wasUsed(Object const& o) const { return o.rank ? s.been[cur].has(o.rank - 1) : wasUsed(key(o)); }
    void use(Object const& o) { if (o.rank) s.been[cur].set(o.rank - 1); else if (!o.is(Again)) remember(key(o), o); }
    bool enough(Object const& o) const {
        auto& gate = w.gates[o.gate - 1];
        return s.clicks[0][o.gate - 1] + s.clicks[1][o.gate - 1] >= gate.need && (gate.delay <= 0 || s.time + 1e-4 >= s.since[gate.timer - 1] + gate.delay);
    }
    void click(Player const& p, Object const& o) {
        for (int g = o.gate; g; g = w.gates[g - 1].also) {
            auto& gate = w.gates[g - 1];
            if (p.x > gate.by) continue;
            auto& n = s.clicks[cur][g - 1];
            n = static_cast<uint8_t>(std::min(255, n + std::max<int>(1, o.special)));
            if (gate.timer && !s.since[gate.timer - 1]) {
                concernsBoth(o);
                if (s.clicks[0][g - 1] + s.clicks[1][g - 1] >= gate.need) s.since[gate.timer - 1] = static_cast<float>(s.time + static_cast<double>(w.frames.empty() ? .25f : w.frames[s.frame].dt) * w.per() / 60); // it takes one more tick. measured
            }
        }
    }
    // is it gone? needs both players clicks to know
    bool opened(Object const& o) {
        if (!o.gate) return false;
        if (o.is(Appears)) {
            concernsBoth(o);
            if (enough(o)) return false;
            if (kindOf(o.type) != 2) sealed = o.gate; // nobody misses a spike that is not there
            return true;
        }
        if (wasUsed(key(o))) return true;
        auto const a = s.clicks[0][o.gate - 1], b = s.clicks[1][o.gate - 1];
        concernsBoth(o);
        s.events = (s.events ^ a ^ b << 8) * 0x9E3779B1u;
        if (alone && s.dual && w.gates[o.gate - 1].lane) return true; // the other one has to do it, that shows when both fly
        if (!enough(o)) return sealed = o.gate, false;
        remember(key(o), o);
        return true;
    }
    void concernsBoth(Object const& o) { shared = true, s.events = (s.events ^ o.id ^ static_cast<uint32_t>(s.frame) << 12) * 0x9E3779B1u; }
    void remember(uint32_t id, Object const& o) {
        if (auto const free = std::find(s.used.begin(), s.used.end(), 0u); free != s.used.end()) s.usedAt = static_cast<uint8_t>(free - s.used.begin()); // many clicks at once would push out what still counts
        s.used[s.usedAt] = id;
        s.usedTo[s.usedAt] = o.box.x1;
        s.usedAt = static_cast<uint8_t>((s.usedAt + 1) % s.used.size());
    }
    // only works again after you left it
    bool enters(Object const& o) {
        if (!o.is(Again)) return !wasUsed(o);
        uint32_t const id = key(o);
        bool const inside = std::find(s.kept.begin(), s.kept.end(), id) != s.kept.end();
        if (nKept < static_cast<int>(s.keptNow.size())) s.keptNow[nKept++] = id;
        return !inside;
    }
    void die(Object const* o) { s.dead = true; s.killer = o ? o->id : 0; }
    int cur = 0;

    // == rotation, only turned hitboxes care
    static void spinNormal(Player& p) {
        if (p.flies() || p.mode == Robot || p.mode == Spider || p.dashing || p.mode == Ball) return;
        p.spin = (p.down ? -180.f : 180.f) * (p.left ? -1 : 1) / (p.mini ? .33333334f : .43333334f);
    }
    static float ballFactor(float speed) { return speed == .7f ? 1.2405638f : speed == 1.1f ? .80424345f : speed == 1.3f ? .6657693f : speed == 1.6f ? .5409375f : 1; }
    static void spinBall(Player& p, float factor = 1) {
        if (p.dashing) return;
        p.ballFast = factor != 1;
        p.spin = (p.down ? -120.f : 120.f) * (p.left ? -1 : 1) / ((p.mini ? .8f : 1.f) * .2f * ballFactor(p.speed)) * factor;
    }
    static void spinBallRing(Player& p) {
        if (p.dashing) return;
        p.ballRing = true;
        p.spin = (p.down ? 340.f : -340.f) * (p.left ? -1 : 1) / ((p.mini ? .8f : 1.f) * .8f * ballFactor(p.speed));
    }
    static void stopSpin(Player& p) { p.spin = 0; p.ballFast = p.ballRing = false; }
    static void respin(Player& p) {
        if (p.dashing) return;
        stopSpin(p);
        p.mode == Ball ? spinBall(p) : spinNormal(p);
    }
    static float closest(Player const& p, float to) {
        if (p.flies() || p.mode == Robot || p.mode == Spider || p.dashing) return to;
        float const now = static_cast<float>(static_cast<int>(p.angle) % 360);
        return to + 90 * std::nearbyint((now - to) / 90);
    }
    static float turn(float from, float to, float t) { return from + std::remainder(to - from, 360.f) * t; }
    static void turnTo(Player& p, float dt, float to) {
        if (p.dashing) return;
        float k = p.speed * .175f;
        if (p.mode == Ship) k *= .5f;
        else if (!p.flies() && p.mode != Ball && p.ground2 && !p.onSlope && !p.wasOnSlope) k *= 3;
        p.angle = turn(p.angle, to, std::min(k * dt, dt));
    }
    void rotate(Player& p, float dt) {
        if (!p.dashing) {
            if (p.onSlope) { if (p.mode != Ball) turnTo(p, p.flies() ? dt * 2 : dt, closest(p, p.slopeAngle)); }
            else if (p.flies()) {
                float const dx = p.x - p.drawnX, dy = p.drawnY - p.y;
                if (dx * dx + dy * dy >= dt * 1.2f) {
                    float to = std::atan2(dy, std::abs(dx)), k = .15f;
                    if (p.mode == Ufo) to *= -.4f;
                    if (p.sticking) to = 0;
                    if (p.left) to = -to;
                    if (p.mode == Ufo) k = .07f, to = p.left == p.down ? std::max(-.1f, to) : std::min(.1f, to);
                    else if (p.mode == Wave) k = p.mini ? .4f : .25f;
                    if (p.sticking) k *= .25f;
                    p.angle = turn(p.angle, to * 57.29578f, std::min(dt, k * dt));
                }
            }
            else if (p.mode != Ball) {
                bool const rests = p.ground2 && p.vy * p.sign() >= -.25;
                if (rests) { if (!p.wasOnSlope && p.spin == 0) turnTo(p, dt, closest(p, 0)); }
                else if ((p.mode == Robot || p.mode == Spider) && !p.wasOnSlope) turnTo(p, dt * .5f, 0);
            }
            p.angle += dt / 60 * p.spin;
        }
        p.drawnX = p.x, p.drawnY = p.y;
    }

    // == what things do to a player
    void flip(Player& p, bool down) {
        if (p.down == down) return;
        p.down = down;
        p.flipAt = s.time;
        if (p.wasOnSlope || p.onSlope) p.slopeFlip = !p.slopeFlip;
        p.lastTop = p.lastBottom = 0;
        if (&p == &s.p[cur]) hasTop = hasBottom = false, nTop = nBottom = 0, oldTop = oldBottom = 0;
        p.vy *= .5;
        p.ground = false;
        if (p.mode == Ball) stopSpin(p), spinBallRing(p);
    }
    void flipBoth(Player& p, bool down) {
        if (p.down == down) return;
        flip(p, down);
        auto same = [](Mode m) { return m == Wave ? Cube : m; }; // the game forgot the wave when it compares them
        if (s.dual && !w.unlinked && !w.two && same(s.p[0].mode) == same(s.p[1].mode)) flip(&p == s.p ? s.p[1] : s.p[0], !down);
    }
    void switchMode(Player& p, Mode to) {
        if (p.mode == to) return;
        auto halves = [](Mode m) { return m == Ship || m == Ufo || m == Wave || m == Swing; };
        Mode const from = p.mode;
        p.modeAt = s.time;
        for (Mode m : {from, to}) if (halves(m)) p.vy *= .5, p.ground = p.ground2 = false;
        p.mode = to;
        if (to != Ball && to != Ufo) resized = true; // those keep the old size until the next move
        stopSpin(p);
        if (from == Ball || from == Swing) p.angle = p.down ? 180.f : 0.f;
        if (to == Ship || to == Ufo || to == Wave || to == Swing || to == Robot || to == Spider || from == Ship || from == Ufo || from == Wave) p.angle = 0;
        if (to == Robot || to == Spider) p.hold = 1.5;
        if (to == Cube && halves(from)) spinNormal(p);
        if (p.dashing) p.angle = static_cast<float>(std::atan(p.dashY) * (p.left ? 57.29578 : -57.29578));
    }
    void stopDash(Player& p) {
        if (!p.dashing) return;
        p.dashing = false;
        if (p.mode == Ball) spinBall(p);
        else if (p.mode == Cube) p.angle = 0;
    }
    void startDash(Player& p, Object const& o) {
        if (p.dashing) return;
        p.dashing = true;
        stopSpin(p);
        float a = std::remainder((o.is(Mirrored) ? 180 : 0) - (clicking ? o.lastAngle : o.angle), 360.f); // a click comes before things turn
        if (std::abs(a) > 90) a = std::remainder((a <= 0 ? -180.f : 180.f) - a, 360.f); // it never dashes back
        a = std::clamp(a, -70.f, 70.f);
        float const rad = a * .017453292f;
        p.dashY = std::sin(rad) / std::abs(std::cos(rad));
        p.angle = p.left ? a : -a;
    }
    void boost(Player& p, double v) { // off a slope or a rising block
        p.boosted = p.gravityOff = true;
        p.ground = p.ground2 = false;
        set(p, v);
        if (p.mode == Cube && !p.dashing) p.spin = (p.down ? 180.f : -180.f) / (p.mini ? .6666667f : .8666667f), p.ballFast = p.ballRing = false;
    }
    void propel(Player& p, float bump) {
        p.boosted = true;
        p.ground = p.ground2 = p.onSlope = p.wasOnSlope = false;
        set(p, static_cast<double>(static_cast<float>(p.sign()) * bump * 16.f * (p.mini ? .8f : 1.f)));
        if (p.mode == Ball || p.mode == Spider || p.mode == Swing) p.vy *= .6000000238418579;
        respin(p);
        p.gravityOff = false;
    }
    void hitGround(Player& p) {
        double const v = p.vy * p.sign();
        p.vy = 0;
        p.ground2 = true;
        if (v <= 5) p.ground = true;
        if (p.mode != Ball) { if (p.spin != 0 || p.wasOnSlope) stopSpin(p); }
        else {
            if ((p.ballFast && !p.onSlope) || p.ballRing) stopSpin(p);
            if (p.spin == 0 && !p.dashing) spinBall(p);
        }
    }
    void hitCeiling(Player& p) {
        bool const g = p.ground, g2 = p.ground2;
        hitGround(p);
        p.ground = g, p.ground2 = g2;
    }
    void hitHead(Player& p) { // F blocks
        if (p.fFlip <= 0) return;
        flip(p, !p.down);
        set(p, p.down ? 2 : -2);
        p.boosted = true;
        p.ground2 = false;
        if (p.jStop > 0) p.ground = p.held = p.fresh = false;
    }
    // remembers what is above and below, to notice getting crushed
    void note(Player& p, bool above, double edge, uint32_t id) {
        double const e = edge * p.sign();
        if (above) {
            top = hasTop ? std::min(top, e) : e, hasTop = true;
            if (id && id != p.lastTop) { p.lastTop = id; if (nTop < static_cast<int>(tops.size())) tops[nTop++] = id; }
        }
        else {
            bottom = hasBottom ? std::max(bottom, e) : e, hasBottom = true;
            if (id && id != p.lastBottom) { p.lastBottom = id; if (nBottom < static_cast<int>(bottoms.size())) bottoms[nBottom++] = id; }
        }
    }
    // staircase jumps always land on the same spot
    void snap(Player& p, Object const& o) {
        if (p.snapped && p.snapped != o.id) {
            float two = 90, one = 120, fall = 150, tolerance = 1;
            bool tight = false;
            if (p.speed == .9f) tight = p.mini;
            else if (p.speed == .7f) two = 60, fall = 120, tight = true;
            else if (p.speed == 1.1f) one = 150, two = 120, fall = 195, tolerance = 2, tight = p.mini;
            else if (p.speed == 1.3f) one = 180, two = 135, fall = 225, tolerance = 2, tight = p.mini;
            if (tight) one = 90;
            float const up = static_cast<float>(p.sign());
            auto lies = [&](float ax, float ay, float by) { return std::abs(o.x - p.snapX - ax) <= by && std::abs((o.y - p.snapY) * up - ay) <= by; };
            auto fits = [&](float by) { return lies(one, 30, by) || lies(fall, -30, by) || lies(two, 60, by); };
            if (p.snapMoves && fits(30)) { // where it is by now
                auto& seen = w.seenBy(cur);
                int const now = cur && !w.second.empty() ? s.frame2 : s.frame;
                [&] {
                    for (int t = now; t >= std::max(0, now - 300); t--) for (uint32_t i = seen[t].at + seen[t].others, e = i + seen[t].solids; i < e; i++) if (w.ids[i] == p.snapped) {
                        auto& b = w.objects[w.nearby[i]];
                        p.snapX = b.x, p.snapY = b.y;
                        return;
                    }
                }();
            }
            if (fits(tolerance)) {
                double const to = o.x + p.snapDist, now = p.x, t = tolerance;
                p.x = static_cast<float>(std::clamp(to, now - t, now + t));
            }
        }
        p.snapped = o.type == Solid ? o.id : 0;
        p.snapX = o.x, p.snapY = o.y, p.snapMoves = o.x != o.lastX || o.y != o.lastY;
        p.snapDist = p.x - o.x;
    }

    // == orbs, pads, portals
    static void pay(Player& p, double step) {
        p.owedNow = p.owed == 0 ? 0 : std::copysign(std::min(std::abs(p.owed), std::abs(step) * .02), p.owed);
        p.owed -= p.owedNow;
    }
    void turn(Player& p, Object const& o) {
        if (!o.is(Turns)) return;
        if (s.dual && w.turnSync && &p == s.p) concernsBoth(o);
        if (w.turnSync) p.owed += 2 * static_cast<double>(o.x - (p.x + static_cast<float>(p.owed)));
        p.left = !p.left;
    }
    void ring(Player& p, Object const& o) {
        bool const plain = o.type != CustomOrb && o.type != TeleportOrb;
        if (!p.ringReady || p.dashing || !p.held || wasUsed(key(o)) || wasUsed(key(o) | 1u << 31)) return;
        if (plain ? ringNow : o.type == CustomOrb ? customNow : teleportNow) return;
        remember(o.is(Again) ? key(o) | 1u << 31 : key(o), o); // those work again after the next click
        forget(p, o.id);
        (plain ? ringNow : o.type == CustomOrb ? customNow : teleportNow) = true;
        if (plain) p.padded = true, turn(p, o);
        switch (o.type) {
            case CustomOrb: click(p, o); p.fresh = false; return;
            case TeleportOrb: teleport(p, o); p.fresh = false; return;
            case SpiderOrb:
                if (o.is(Down) != p.down) flip(p, !p.down);
                spiderJump(p, clicking);
                return;
            case GravityDashOrb: flipBoth(p, !p.down); startDash(p, o); return;
            case DashOrb: startDash(p, o); return;
            case BlackOrb: {
                p.fresh = false;
                float v = p.sign() * (p.flies() ? -14.f : -15.f);
                if (p.mode == Ufo) v *= .8f;
                if (p.mode == Spider) v *= 1.1f;
                set(p, v);
                p.mode == Ball ? spinBallRing(p) : respin(p);
                p.gravityOff = true;
                if (p.mode == Ball || p.mode == Swing) p.held = false;
                return;
            }
            default: break;
        }
        p.fresh = false;
        p.boosted = true;
        p.ground = p.ground2 = false;
        float v = static_cast<float>(speedOf(p.speed).jump);
        switch (o.type) {
            case GravityOrb: v *= .8f; break;
            case GreenOrb: if (p.mode == Ship) v *= .7f; break;
            case PinkOrb: v *= p.mode == Ship ? .37f : p.mode == Ufo ? .42f : p.mode == Ball ? .77f : .72f; break;
            case RedOrb: v *= p.mode == Ship ? (p.mini ? 1.4f : 1.f) : p.mode == Ufo ? (p.mini ? 1.36f : 1.02f) : p.mode == Ball || p.mode == Spider ? 1.34f : p.mode == Robot ? 1.28f : 1.38f; break;
            default: if (p.mode == Robot) v *= .9f;
        }
        if (o.type == GreenOrb) flipBoth(p, !p.down);
        set(p, static_cast<double>(static_cast<float>(p.sign()) * v * (p.mini ? .8f : 1.f)));
        p.mode == Ball ? spinBallRing(p) : respin(p);
        if (p.mode == Ball || p.mode == Spider) p.vy *= .699999988079071, p.held = false;
        else if (p.mode == Swing) p.vy *= .6000000238418579, p.held = false;
        if (o.type == GravityOrb) flipBoth(p, !p.down);
        if (o.type == RedOrb) p.gravityOff = true;
    }
    // a used orb doesnt count as touched until you move. click again before that and you just jump
    static void forget(Player& p, uint32_t id) {
        size_t kept = 0;
        uint8_t now = 0;
        for (size_t k = 0; k < p.rings.size(); k++) if (uint32_t const r = std::exchange(p.rings[k], 0); r && r != id) now |= (p.ringsNow >> k & 1) << kept, p.rings[kept++] = r;
        p.ringsNow = now;
    }
    void touchRing(Player& p, Object const& o) {
        auto at = std::find(p.rings.begin(), p.rings.end(), o.id);
        if (at == p.rings.end()) at = std::find(p.rings.begin(), p.rings.end(), 0u);
        if (at != p.rings.end()) {
            // the game goes section by section, followers are at the end here
            if (auto const older = p.rings.begin() + ringsOld; !*at) for (; at > older; --at) {
                auto const last = find(*(at - 1));
                if (!last || std::pair(last->col, last->row) <= std::pair(o.col, o.row)) break;
                *at = *(at - 1), p.ringsNow |= 1 << (at - p.rings.begin());
            }
            *at = o.id, p.ringsNow |= 1 << (at - p.rings.begin());
        }
        if (!p.flies() && !o.is(Claims)) ring(p, o);
    }
    void pad(Player& p, Object const& o) {
        if (o.type == GravityPad) {
            bool const down = !o.is(Down);
            if (p.down == down || !enters(o)) return;
            use(o);
            turn(p, o);
            bool const off = p.gravityOff;
            propel(p, .8f);
            p.gravityOff = off;
            flipBoth(p, down);
            p.padded = true;
            return;
        }
        if (!enters(o)) return;
        use(o);
        turn(p, o);
        if (w.legacyRobot) p.released = true;
        if (o.type == SpiderPad) {
            if (o.is(Down) != p.down) flip(p, !p.down);
            spiderJump(p, false);
            return;
        }
        float bump = 1;
        if (o.type == PinkPad) bump = p.mode == Ship ? .35f : p.mode == Ufo ? .4f : p.mode == Ball || p.mode == Spider ? .7f : .65f;
        else if (o.type == RedPad) bump = p.mode == Ship ? (p.mini ? .95f : .63f) : p.mode == Ufo ? (p.mini ? .98f : .6f) : 1.25f;
        propel(p, bump);
        p.gravityOff = o.type == RedPad;
    }
    // the speed in the level stays the same, so the one forwards is now the one up or down
    void turn(Player& p, More const& m) {
        bool const sideways = m.turn & Sideways;
        double const along = p.speed * speedOf(p.speed).x * (p.left ? -1 : 1);
        if (p.down != static_cast<bool>(m.turn & TurnsDown)) flip(p, !p.down);
        if (sideways != f->sideways) {
            std::swap(p.x, p.y), std::swap(p.lastX, p.lastY), std::swap(p.drawnX, p.drawnY);
            p.angle = -p.angle, p.spin = -p.spin;
        }
        if (sideways != f->sideways || m.turn & Back) {
            set(p, m.turn & SetsSpeed ? m.forceY : m.turn & EditsSpeed ? along * m.forceY : along);
            p.ground = p.ground2 = false;
            if (m.turn & Stands) p.boosted = false;
        }
        p.left = m.turn & TurnsLeft;
        p.onSlope = p.wasOnSlope = false;
    }
    void teleport(Player& p, Object const& o) {
        if (o.more < 0) return;
        auto& m = w.more[o.more];
        if (m.turn) return turn(p, m);
        p.teleported = true;
        if (o.type != TeleportOrb) use(o);
        if (!m.keepX) p.x = m.relative ? p.x + m.toX : m.toX;
        if (!m.keepY) p.y = m.relative ? p.y + m.toY : m.toY;
        if (m.gravity > 0 && m.gravity < 4) flip(p, m.gravity == 3 ? !p.down : m.gravity == 2);
        p.ground2 = false;
        if (m.redirect) {
            float v = static_cast<float>(p.vy), len = std::abs(v) * m.redirectMod;
            if (m.redirectMax > 0) len = std::min(len, m.redirectMax);
            if (m.redirectMin > 0) len = std::max(len, m.redirectMin);
            p.gravityOff = true;
            p.vy = std::sin(m.angle) * len;
        }
        else if (m.force) {
            if (m.forceY == 0 && !m.addForce) p.gravityOff = false, p.vy = 0;
            else p.gravityOff = true, p.vy = std::sin(m.angle) * m.forceY + (m.addForce ? p.vy : 0);
        }
    }
    // first floor, ceiling or spike in the way. on a click everything is still where it was last tick (`before`)
    void spiderJump(Player& p, bool before) {
        float const half = p.side() * .5f, w8 = p.mini ? 4.8f : 8.f;
        bool const free = s.freeCamera || p.mode == Cube || p.mode == Robot;
        float const low = free ? std::max(f->sideways ? -1e9f : 90.f, p.y - 3000) : lowest(), high = free ? p.y + 3000 : highest();
        Rect const me = rect(p);
        float const y0 = p.down ? low : me.y1 - 2, y1 = p.down ? me.y0 + 2 : high;
        Rect const ahead = p.left ? Rect{p.x - 2 * half - 1, y0, p.x - half, y1} : Rect{p.x, y0, p.x + half + 1, y1}; // `me` is 30 wide, the game looks with 27
        Rect const spikes{p.x - w8 * .5f, y0, p.x + w8 * .5f, y1}, wide{me.x0, y0, me.x1 + 4, y1};
        std::array<Object, 48> found;
        int n = 0;
        std::optional<Object> spike;
        auto then = [&](Object o) {
            if (float const dx = o.lastX - o.x, dy = o.lastY - o.y; before && (dx != 0 || dy != 0)) o.x += dx, o.y += dy, o.box = {o.box.x0 + dx, o.box.y0 + dy, o.box.x1 + dx, o.box.y1 + dy};
            return o;
        };
        auto order = [&](Object const& o) { return static_cast<int>((p.down ? -o.box.y1 : o.box.y0) * 10); };
        auto gather = [&](Rect const& r) {
            n = 0;
            for (uint32_t i = f->at, e = i + f->others + f->solids; i < e && n < static_cast<int>(found.size()); i++) {
                auto const o = then(object(i));
                if ((o.type == Solid || o.type == Slope || (o.type == Breakable && !wasUsed(o.id))) && o.box.touches(r) && !(o.is(Appears) && !enough(o))) found[n++] = o;
            }
            std::stable_sort(found.begin(), found.begin() + n, [&](auto& a, auto& b) { return order(a) < order(b); });
        };
        gather(ahead);
        for (uint32_t i = f->at + f->others + f->solids, e = i + f->hazards; i < e; i++) {
            auto const o = then(object(i));
            if (!o.box.touches(spikes) || (o.gate && enough(o) != o.is(Appears))) continue;
            if (o.is(Turned) && o.radius <= 0) {
                Box const r = Box::around((spikes.x0 + spikes.x1) * .5f, (spikes.y0 + spikes.y1) * .5f, spikes.x1 - spikes.x0, spikes.y1 - spikes.y0, 0);
                if (!turned(o).covers(r) || !r.covers(turned(o))) continue;
            }
            if (!spike || order(o) < order(*spike)) spike = o;
        }
        bool wider = !n && spike.has_value();
        float to = 0;
        for (;;) {
            if (wider) gather(wide);
            to = 0;
            for (int i = 0; i < n && to == 0; i++) {
                auto& o = found[i];
                float at = p.down ? o.box.y1 + half : o.box.y0 - half;
                bool slope = false;
                if (o.type == Slope && o.top() != p.down) at = static_cast<float>(slopeAt(o, p.x)) - half * p.sign(), slope = true;
                if (p.down ? p.y + 10 < at : at < p.y - 10) continue;
                if (p.left ? o.box.x1 < p.x : p.x < o.box.x0) { // only the front would land there
                    Rect const there{me.x0, at - half, me.x1, at + half};
                    bool blocked = false;
                    for (int k = 0; k < n && !blocked; k++) {
                        Rect r = found[k].box;
                        if (!slope) r.y0 += 2, r.y1 -= 2;
                        blocked = k != i && r.touches(there);
                    }
                    if (blocked) continue;
                }
                to = at;
            }
            if (!n && spike) to = spike->y;
            else if (to == 0) to = p.down ? low + half : high - half;
            if (n && spike && (p.down ? to < spike->y : spike->y < to)) {
                to = spike->y;
                if (!wider) { wider = true; continue; }
            }
            break;
        }
        p.y = to;
        flip(p, !p.down);
        set(p, p.down ? 1 : -1);
        p.held = false;
        p.spiderAt = s.time;
        if (p.mode == Cube || p.mode == Robot) p.angle = p.down ? 180.f : 0.f;
    }

    // == borders
    static float room(uint8_t mode) { return mode == Ship || mode == Ufo || mode == Wave || mode == Swing ? 300.f : mode == Ball ? 240.f : 270.f; }
    float lowest() const { return f->hi > 0 ? f->lo : std::max(f->sideways ? -1e9f : 90.f, s.middle - s.height * .5f / f->zoom + f->offsetY); }
    float highest() const { return f->hi > 0 ? f->hi : lowest() + s.height / f->zoom; }
    void borders(Player const& p, uint8_t mode, bool keepMode) {
        if (!keepMode) s.lastMode = mode;
        float h = room(mode);
        if (s.dual) {
            if (h == 240) h = 270;
            Mode const other = s.p[&p == s.p].mode;
            h = std::max(h, room(other == Ship || other == Ufo || other == Wave || other == Swing ? Ship : other == Ball ? Ball : Cube));
        }
        if (s.freeCamera || (h == 270 && mode != Spider && !s.dual)) return;
        float low = (s.dual && s.secondPortal ? s.portalY[1] : s.portalY[0]) - h * .5f;
        if (!s.noGrid) low = std::floor(low / 30) * 30;
        s.middle = std::max(f->sideways ? -1e9f : 90.f, low) + h * .5f;
        s.height = h;
    }
    void portal(Player& p, Object const& o, Mode to) {
        if (!enters(o)) return;
        use(o);
        if (s.dual) concernsBoth(o);
        if (o.more >= 0) s.portalY[0] = w.more[o.more].startY;
        camera(o);
        borders(p, to, false);
        if (s.dual) {
            auto& other = s.p[&p == s.p];
            if (other.mode == to && !w.unlinked && !w.two) flip(p, !other.down);
        }
        switchMode(p, to);
        if (s.dual && s.secondPortal && to != Cube) s.portalY[0] = s.portalY[1];
    }
    void camera(Object const& o) {
        s.freeCamera = o.is(FreeCamera), s.noGrid = o.is(NoGrid);
    }
    void dual(Player& p, Object const& o, bool on) {
        if (!enters(o)) return;
        use(o);
        if (s.dual == on) return;
        concernsBoth(o);
        if (on) s.events = (s.events ^ std::bit_cast<uint32_t>(p.y) ^ std::bit_cast<uint32_t>(static_cast<float>(p.vy)) * 31 ^ static_cast<uint32_t>(p.held)) * 0x9E3779B1u; // the second one starts as a copy of this
        s.dual = on;
        auto &a = s.p[0], &b = s.p[1];
        if (on) {
            b = a;
            s.frame2 = s.frame, s.place2 = s.place;
            b.gravityOff = b.boosted = b.dashing = b.onSlope = b.wasOnSlope = b.outside = false;
            b.slopeV = 0, b.slopeOn = b.slope2 = b.maybeSlope = b.slopeId = b.snapped = b.standing = 0;
            b.flipAt = b.modeAt = b.spiderAt = -9;
            flip(b, w.unlinked ? a.down : !a.down);
            set(b, w.unlinked ? a.vy : -a.vy);
            b.ground = b.ground2 = false;
            if (o.more >= 0) s.portalY[1] = w.more[o.more].startY;
            s.secondPortal = true;
            s.portalY[0] = s.portalY[1];
            camera(o);
            borders(p, s.lastMode, true);
            return;
        }
        if (&p == &b) { double const at = a.flipAt; a = b; a.flipAt = std::max(at, b.flipAt); if (!w.second.empty()) s.frame = s.frame2, s.place = s.place2; }
        s.secondPortal = false;
        camera(o);
        borders(a, a.flies() ? Ship : a.mode == Ball ? Ball : a.mode == Spider ? Spider : Cube, false);
    }

    // == slopes
    void addSlope(uint32_t id) { if (id && nSlope < static_cast<int>(slopes.size()) && std::find(slopes.begin(), slopes.begin() + nSlope, id) == slopes.begin() + nSlope) slopes[nSlope++] = id; }

    bool slopeSides(Player& p, float dt, Object const& o) { // the two straight sides are walls
        if (o.id == p.slopeId) return false;
        Rect const& r = o.box;
        Rect const me = rect(p);
        bool const wallLeft = (o.slope >= 2 && o.slope <= 4) || o.slope == 6, up = o.top();
        float const moved = o.x - o.lastX, step = static_cast<float>(p.speed * speedOf(p.speed).x * dt);
        bool handled = false;
        float inset = 0;
        if (wallLeft ? (!p.left || moved < step) && p.x < r.x0 : (p.left || step < moved) && r.x1 < p.x) {
            handled = true;
            inset = wallLeft ? p.left : !p.left;
            Rect const strip = wallLeft ? Rect{r.x0, r.y0 + inset, r.x0 + 1, r.y1 - inset} : Rect{r.x1 - 1, r.y0 + inset, r.x1, r.y1 - inset};
            if (me.touches(strip)) hitBlock(p, dt, o, strip, false);
        }
        Rect const flat = up ? Rect{r.x0 + inset, r.y1 - 1, r.x1 - inset, r.y1} : Rect{r.x0 + inset, r.y0, r.x1 - inset, r.y0 + 1};
        if (up ? flat.y1 <= p.y : p.y <= flat.y1) {
            handled = true;
            if (me.touches(flat)) hitBlock(p, dt, o, flat, false);
        }
        else if (!handled) {
            p.seen = false;
            if (!p.onSlope) {
                addSlope(o.id);
                auto now = find(p.maybeSlope);
                auto falls = [](Object const& s) { return !s.is(Uphill) || s.top(); };
                if (!now || (falls(*now) && falls(o) && o.x < now->x) || (now->is(Uphill) && !now->top() && now->x < o.x)) p.maybeSlope = o.id;
            }
        }
        return handled || !r.touches(me);
    }

    void hitSlope(Player& p, float dt, Object const& o, bool forced) {
        if (!forced && slopeSides(p, dt, o)) return;
        Rect const me = rect(p), &r = o.box;
        bool const rises = o.is(Uphill), up = o.top(), was = p.wasOnSlope;
        bool down = p.left ? rises : !rises, keep = false, overtakes = false;
        Speed const& sp = speedOf(p.speed);
        if (p.speed * sp.x * dt < static_cast<double>(o.x - o.lastX)) {
            keep = p.down != down;
            overtakes = true;
            down = !down;
        }
        if (p.down) down = !down;
        float const sign = static_cast<float>(p.sign());
        if (was && 0 < sign * p.slopeV && down && p.slopeTop == up && p.slopeTop == p.down) return;
        float const height = r.y1 - r.y0, width = r.x1 - r.x0;
        float const v0 = height / static_cast<float>(width / (p.speed * sp.x));
        if (was && 0 < sign * p.slopeV && v0 < p.slopeV0) return;
        float tolerance = down ? was ? 4.f : 1.f : 0.f;
        float const sinks = o.lastY - o.y;
        bool const away = p.down ? sinks < 0 : 0 < sinks;
        if (forced || away) tolerance += std::min(std::abs(sinks), 5 * dt);
        float const half = (me.y1 - me.y0) * .5f, foot = half / std::cos(p.slopeAngle * .017453292f);
        if (was) {
            if (p.down ? foot + p.y + tolerance < r.y0 : r.y1 < p.y - foot - tolerance) return;
        }
        else if (!me.touches({r.x0, r.y0 + 1, r.x1, r.y1 - 1})) return;
        float const angle = std::atan(height / width), slanted = (me.y1 - me.y0) / std::cos(angle) * .5f;
        bool const other = was && p.slopeId != o.id && p.slopeTop != up; // squeezed between two
        float const lift = other ? (p.mini ? .6f : 1.f) * 20 : 0, on = static_cast<float>(slopeAt(o, p.x));
        float to;
        bool capped, ended;
        if (!up) {
            float const cap = half + r.y1 - lift, y = on + slanted - lift;
            capped = cap <= y;
            to = std::min(cap, y);
            ended = to <= r.y0;
            to = std::max(to, r.y0);
        }
        else {
            float const cap = r.y0 - half + lift, y = on - slanted + lift;
            capped = y <= cap;
            to = std::max(cap, y);
            ended = r.y1 <= to;
            to = std::min(to, r.y1);
        }
        if (std::isnan(to)) return;
        bool const flies = p.flies();
        bool under = false, land, lifts = false, soft = false, press = false;
        float const above = (p.y - to) * sign; // how far it is over it
        if (p.down == up) { // on top of it
            bool snaps;
            if (!other && down && !p.onSlope) snaps = !p.boosted ? p.mode != Ship || !p.held : p.mode == Ship ? !p.held : flies;
            else snaps = !down && (forced || away);
            land = above < 0 || (snaps && above < tolerance && (p.mode != Ufo || p.vy * sign <= 0));
            if (p.held && flies && !down) lifts = soft = true;
            if (land && deadly(p, o, other)) return die(&o);
        }
        else { // its head is against it
            under = true;
            if (down) tolerance = 0;
            else if (flies && p.held) tolerance = was ? 2.f : 1.f;
            bool const snaps = !other && !(flies && down) && !p.onSlope;
            land = above > 0 || (snaps && -tolerance < above);
            soft = !p.held && (flies || p.mode == Ball) && down && was;
            if ((soft || !p.held) && flies) press = down;
            if (land) {
                if (!flies && p.mode != Ball && p.hHead < 1) {
                    if (s.time - p.modeAt < .10000000149011612 || s.time - p.flipAt < .10000000149011612) {
                        p.y = to;
                        set(p, sign * std::min(p.vy * sign, -2.));
                        p.ground = p.ground2 = false;
                        return;
                    }
                    if (above > 2) return die(&o);
                    p.ground = p.ground2 = false;
                    return;
                }
                if (deadly(p, o, other)) return die(&o);
            }
        }
        if (was) {
            if (p.slopeY == to) land = false;
            else if (o.y != o.lastY && ((capped && p.slopeCapped) || (ended && p.slopeEnded)) && !p.dashing) land = false;
        }
        if (down && p.mode == Wave && p.held && up == p.down) return;
        if (!land) return;
        p.slopeOn = p.maybeSlope = p.slopeId = o.id;
        addSlope(o.id);
        p.slopeLift = slanted - half;
        p.slopeTop = up;
        p.slopeY = to;
        p.slopeFlip = down;
        p.slopeCapped = capped, p.slopeEnded = ended;
        float turned = angle * 57.29578f * (p.down ? -1 : 1);
        if (!down) turned = -turned;
        if (overtakes) turned = -turned;
        if (p.left) turned = -turned;
        bool const changed = p.slopeAngle != turned;
        p.slopeAngle = turned;
        p.y = to;
        p.onSlope = true;
        if (!was) p.slopeAt = s.time;
        p.slopeUnder = under;
        if (!soft) {
            if (!under) {
                float const v = static_cast<float>(p.vy);
                hitGround(p);
                if (v * sign > 5) set(p, v);
                note(p, false, p.y - sign * half, o.id);
                p.slope2 = o.id;
                if (o.x != o.lastX || o.y != o.lastY) {
                    if (!p.down) { if (o.lastY < o.y) ground = (o.y - o.lastY) / dt; }
                    else if (o.x < o.lastX) ground = (o.x - o.lastX) / dt;
                }
            }
            else {
                set(p, sign * std::min(p.vy * sign, 0.));
                p.ground = p.ground2 = false;
                note(p, true, p.y + sign * half, o.id);
            }
        }
        if (press && p.vy * sign > -2) set(p, -2 * sign);
        if (lifts && p.vy * sign < 2) set(p, 2 * sign);
        p.slopeV0 = v0;
        float v = std::min(1.1f, .8f / angle) * (v0 * 1.4f);
        if (down && !keep) v = -v;
        p.slopeV = sign * v * (flies || p.mode == Ball ? .75f : 1.f);
        if (p.mode == Ball) {
            if (changed) {
                float k = 1 / std::cos(turned * .017453292f);
                if (k > 2) k = (k - 1) * .7f + 1;
                stopSpin(p);
                spinBall(p, k);
            }
        }
        else if (!flies) turnTo(p, dt, closest(p, turned));
    }
    static bool deadly(Player const& p, Object const& o, bool squeezed) { return o.is(Deadly) || ((squeezed || (p.mode == Wave && p.dSlide < 1)) && p.hHead < 1); }

    // == blocks
    // `box` can be just a part of it. everything here pretends gravity is down
    void hitBlock(Player& p, float dt, Object const& o, Rect const& box, bool whole) {
        Rect const me = rect(p);
        double const sign = p.sign();
        double tolerance = p.flies() ? 6 : 10;
        if (p.wasOnSlope) tolerance += p.slopeLift;
        bool const passable = whole && o.is(Passable), breakable = whole && o.type == Breakable;
        bool rising = false, sinking = false, fast = false;
        double moves = 0;
        if (dt > 0 && o.y != o.lastY) {
            if ((o.y - o.lastY) * sign < 0) sinking = true;
            else {
                rising = true;
                moves = static_cast<double>((o.y - o.lastY) / dt);
                fast = std::abs(moves) > 5;
                tolerance += std::abs(moves);
                ground = moves;
            }
        }
        bool const headOk = !((p.hHead < 1 && p.fFlip < 1) || passable);
        bool const round = (p.flies() || p.mode == Ball) && !passable; // may touch ceilings
        float const half = (me.y1 - me.y0) * .5f;
        double const dy = static_cast<double>(p.y - p.lastY) * sign, y = p.y * sign;
        double const lo = p.down ? -box.y1 : box.y0, hi = p.down ? -box.y0 : box.y1; // of the block
        double const foot = y - half + tolerance, head = y + half - tolerance;
        bool const above = lo >= foot || lo >= foot - dy; // it is on the side of the head
        bool inner = true, flush = false, hangs = false, covered = false;
        double const v = p.vy * sign;

        if (!(p.mode == Wave && p.dSlide < 1)) {
            if (p.onSlope || p.wasOnSlope || nSlope) nearSlopes(p, o, box, me, whole, covered, flush, hangs);
            // ground first, or whatever the game calls ground upside down
            auto onFoot = [&](bool first) {
                if (!(foot >= hi || foot - dy >= hi || (!first && whole && o.id == oldBottom))) return 0;
                bool const blockedBySlope = covered && (p.down ? hangs : flush);
                if ((v <= 0 || p.wasOnSlope || fast) && !blockedBySlope) {
                    p.y = static_cast<float>((hi + half) * sign);
                    if (p.mode == Cube && whole) snap(p, o);
                    hitGround(p);
                    note(p, false, hi * sign, whole ? o.id : 0);
                    stand(p, o);
                    ground = moves;
                    if (p.mode == Cube && p.jStop > 0 && p.padded) p.held = false;
                    return 1;
                }
                if (rising) {
                    double const old = p.vy;
                    p.y = static_cast<float>((hi + half) * sign);
                    hitGround(p);
                    note(p, false, hi * sign, whole ? o.id : 0);
                    stand(p, o);
                    set(p, old);
                    if (p.vy * sign <= ground * sign) set(p, ground);
                }
                inner = false;
                return 2;
            };
            auto onHead = [&](bool first) {
                if (!round && !headOk) return 0;
                if (first && p.mode == Ufo && breakable) return 0; // upside down it flies into those
                if (!(head <= lo || head - dy <= lo || (!first && whole && o.id == oldTop))) return 0;
                bool const blockedBySlope = covered && (p.down ? flush : hangs);
                if ((v >= 0 || p.wasOnSlope || fast) && !blockedBySlope) {
                    p.y = static_cast<float>((lo - half) * sign);
                    if (p.mode == Cube && whole) snap(p, o);
                    if (round) hitCeiling(p);
                    else p.vy = 0;
                    if (!breakable && !passable) note(p, true, lo * sign, whole ? o.id : 0);
                    if (p.mode == Cube && p.jStop > 0 && p.padded) p.held = false;
                    if (p.flies() && rising) set(p, ground);
                    hitHead(p);
                    return 1;
                }
                if (sinking) {
                    double const old = p.vy;
                    p.y = static_cast<float>((lo - half) * sign);
                    hitCeiling(p);
                    if (!breakable && !passable) note(p, true, lo * sign, whole ? o.id : 0);
                    set(p, old);
                    if (p.vy * sign >= ground * sign - 1) set(p, ground - sign);
                    hitHead(p);
                }
                inner = false;
                return 2;
            };
            if (!p.down) { int const r = onFoot(true); if (r == 1 || (r == 0 && onHead(false) == 1)) return; }
            else { int const r = onHead(true); if (r == 1 || (r == 0 && onFoot(false) == 1)) return; }
        }
        if (!inner || passable || !box.touches(core(p))) return;
        if (above && p.mode != Wave && s.time - p.flipAt < .10000000149011612) {
            p.y = static_cast<float>((lo - half) * sign);
            hitGround(p);
            p.ground2 = false;
            return;
        }
        if (p.mode == Spider && box.x1 < core(p).x1 && s.time - p.spiderAt < .03999999910593033) return;
        if (breakable) return use(o);
        die(&o);
    }
    void stand(Player& p, Object const& o) {
        p.standing = o.id;
        if (o.is(NoBoost)) p.noBoost = 2;
    }
    // blocks at the start / end of a slope shouldnt stop you
    void nearSlopes(Player const& p, Object const& o, Rect const& box, Rect const& me, bool whole, bool& covered, bool& flush, bool& hangs) {
        bool const all = p.onSlope || p.wasOnSlope || !whole;
        for (int i = 0; i < nSlope && !(flush && hangs); i++) {
            auto sl = find(slopes[i]);
            if (!sl) continue;
            if (!all && sl->id != p.slopeOn && !(sl->box.x0 < o.x && o.x < sl->box.x1)) continue;
            bool const lying = std::abs(std::remainder(sl->angle, 180.f)) > 45; // the game makes it bigger before it turns it
            Rect const wide = sl->box.scaled(lying ? 1.1f : 1.2f, lying ? 1.2f : 1.1f);
            if (!box.touches(wide) || !me.touches(wide)) continue;
            covered = true;
            bool const left = sl->slope == 1 || sl->slope == 3 || sl->slope == 5 || sl->slope == 6;
            double const y = slopeAt(*sl, left != sl->is(Uphill) ? box.x0 : box.x1);
            if (box.y1 <= y + 2 && (!left || p.slopeOn == sl->id)) flush = true;
            if (y - 2 <= box.y0 && (left || p.slopeOn == sl->id)) hangs = true;
        }
    }

    // == one tick of a player
    void jump(Player& p, float dt) {
        Speed const& sp = speedOf(p.speed);
        float g = p.mode == Cube || p.mode == Robot ? static_cast<float>(sp.gravity) : .958199f;
        float const plain = g;
        g *= f->gravity;
        float const sign = static_cast<float>(p.sign());
        if (p.flies()) {
            float size = p.mini ? .85f : 1.f, cap = .8f;
            if (double const v = p.vy * sign; v < 8 / size && v > -6.4f / size) p.gravityOff = false;
            if (p.mode == Wave) {
                set(p, p.speed * sp.x * p.sign() * (p.held ? 1 : -1));
                if (falling(p)) p.boosted = false;
                return;
            }
            if (p.mode == Ship) {
                float k = .8f, pull = .4f;
                if (p.gravityOff ? p.vy * sign < 0 : p.held) k = -1;
                bool const falls = falling(p);
                if (!p.held && !falls) k = 1.2f;
                if (p.held && falls) pull = .5f;
                set(p, static_cast<double>(-(sign * dt * (k >= 0 ? g : plain) * k * pull / size)) + p.vy);
            }
            else if (p.mode == Ufo) {
                if (p.fresh && p.held) {
                    p.fresh = false;
                    double const v = size * (p.mini ? 8.f : 7.f);
                    if (p.vy * sign < v) {
                        set(p, v * sign);
                        if ((p.wasOnSlope || p.onSlope) && 0 < p.slopeV) {
                            double const old = p.vy;
                            set(p, p.slopeV * .5f + old);
                            set(p, std::min<double>(static_cast<float>(old * 1.399999976158142), p.vy));
                        }
                    }
                }
                set(p, static_cast<double>(-(sign * dt * g * (falling(p) ? .8f : 1.2f) * .5f / size)) + p.vy);
            }
            else {
                if (p.fresh && p.held) {
                    p.fresh = false;
                    double const v = p.vy;
                    flip(p, !p.down);
                    set(p, static_cast<double>(static_cast<float>(v) * .8f));
                }
                size = cap = 1;
                set(p, static_cast<double>(-(static_cast<float>(p.sign()) * dt * g * (p.mini ? .6f : .4f))) + p.vy);
            }
            if (p.held) p.ground2 = false;
            if (!p.gravityOff) {
                float const up = 8 / size, down = cap * 8 / size;
                set(p, std::clamp<double>(p.vy, p.down ? -up : -down, p.down ? down : up));
            }
            if (falling(p)) p.boosted = false;
            return;
        }
        float const size = p.mini ? .8f : 1.f, k = p.mode == Ball || p.mode == Spider ? .6f : p.mode == Robot ? .9f : 1.f;
        if (p.held && (p.mode != Robot || p.fresh) && p.ground && !p.dashing) {
            if (p.mode == Spider) return spiderJump(p, dt == 0);
            p.boosted = true;
            p.ground = p.ground2 = p.fresh = p.released = false;
            p.hold = 0;
            set(p, static_cast<double>(sign * (static_cast<float>(sp.jump) * (p.mode == Robot ? .5f : 1.f)) * size));
            if ((p.wasOnSlope || p.onSlope) && 0 < sign * p.slopeV) {
                double const old = p.vy, since = s.time - p.slopeAt;
                double const ramp = since < .10000000149011612 ? std::max(.4000000059604645, since * 10) : 1;
                float const extra = p.mode == Ball ? p.slopeV : static_cast<float>(p.slopeV * ramp);
                set(p, extra * .25f + old);
                double const most = static_cast<float>(old * 1.399999976158142);
                set(p, p.down ? std::max(p.vy, most) : std::min(p.vy, most));
            }
            if (p.mode == Cube) respin(p);
            if (p.mode == Ball) flip(p, !p.down), p.vy *= .6000000238418579, p.held = false;
            return;
        }
        float const pull = sign * dt * g * k;
        if (p.boosted) {
            if (p.mode == Robot && p.held && !p.released && p.hold < 1.5) {
                p.hold += static_cast<double>(dt * .1f);
                set(p, pull + p.vy);
            }
            set(p, p.vy - pull);
            if (falling(p)) p.boosted = p.ground2 = false;
            return;
        }
        if (falling(p)) p.ground = false;
        set(p, p.vy - pull);
        set(p, p.down ? std::min(p.vy, 15.) : std::max(p.vy, -15.));
        if (p.vy * sign < -.25 && p.mode == Cube && p.spin == 0 && !p.onSlope && !p.sticking && !p.dashing) spinNormal(p);
        if (falling(p) && p.vy * sign < -4) p.ground2 = false;
    }

    void move(Player& p, float dt) {
        float const slow = dt * .9f;
        p.vy = std::clamp(p.vy, -1000., 1000.);
        p.lastX = p.x, p.lastY = p.y;
        jump(p, slow);
        if (p.force > 0) {
            float k = p.mode == Ship ? .47f : p.mode == Ufo ? .58f : p.mode == Swing ? .4f : p.mode == Ball || p.mode == Spider ? .6f : p.mode == Robot ? .9f : 1.f;
            if (p.mini) k = p.mode == Ship ? .5875f : p.mode == Ufo ? .72499996f : p.mode == Swing ? .61538464f : k;
            double const push = slow * p.pushY * k;
            set(p, push + p.vy);
            if (push != 0) p.gravityOff = true;
            if (push * p.sign() > 0) p.hold += push / 12.9399995803833 * 1.5;
        }
        if (p.dashing) p.vy = 0;
        double step = p.speed * speedOf(p.speed).x * dt, rise = static_cast<double>(slow) * p.vy;
        if (p.dashing) rise = p.dashY * step;
        else if (p.mode == Wave) rise = step * p.sign() * (p.held ? 1 : -1) * (p.mini ? 2 : 1);
        if (p.left) step = -step;
        p.x += static_cast<float>(step + p.owedNow);
        pay(p, step);
        p.y += static_cast<float>(rise);
        p.wide = p.side();
        p.ringReady = p.fresh;
        ringNow = customNow = teleportNow = false;
        for (auto c : {&p.hHead, &p.dSlide, &p.jStop, &p.fFlip, &p.force, &p.noBoost}) if (*c > 0) --*c;
        p.pushY = 0;
        nPush = 0;
    }
    std::array<int, 4> pushes{};
    int nPush = 0;

    void touch(Player& p, float dt, Object const& o) {
        switch (o.type) {
            case GravityUp: if (enters(o)) use(o), turn(p, o), flipBoth(p, true); break;
            case GravityDown: if (enters(o)) use(o), turn(p, o), flipBoth(p, false); break;
            case GravityToggle: if (enters(o)) use(o), turn(p, o), flipBoth(p, !p.down); break;
            case CubePortal: portal(p, o, Cube); break;
            case ShipPortal: portal(p, o, Ship); break;
            case BallPortal: portal(p, o, Ball); break;
            case UfoPortal: portal(p, o, Ufo); break;
            case WavePortal: portal(p, o, Wave); break;
            case RobotPortal: portal(p, o, Robot); break;
            case SpiderPortal: portal(p, o, Spider); break;
            case SwingPortal: portal(p, o, Swing); break;
            case NormalSize: case MiniSize: if (enters(o)) { use(o), p.mini = o.type == MiniSize; if (p.mode == Ball && p.spin != 0 && !p.ballRing) spinBall(p); } break;
            case DualPortal: dual(p, o, true); break;
            case SoloPortal: dual(p, o, false); break;
            case Teleport: if (enters(o)) teleport(p, o); break;
            case YellowPad: case PinkPad: case RedPad: case SpiderPad: case GravityPad: pad(p, o); break;
            case Switch: if (!wasUsed(o.id)) remember(o.id, o), click(p, o); break; // once for both players
            case Modifier:
                if (enters(o)) use(o), nextSpeed = o.special == 200 ? .7f : o.special == 201 ? .9f : o.special == 202 ? 1.1f : o.special == 203 ? 1.3f : 1.6f;
                if (nextSpeed > 0 && nextSpeed != p.speed && s.dual) concernsBoth(o);
                break;
            case Slope: hitSlope(p, dt, o, false); break;
            case Special:
                switch (o.special) {
                    case 1859: p.hHead = 2; break;
                    case 1755: p.dSlide = 2; break;
                    case 1813: p.jStop = 2; break;
                    case 1829: if (p.dashing) stopDash(p), p.held = false; break;
                    case 2866: p.fFlip = 2; break;
                    default: if (o.more >= 0) {
                        auto& m = w.more[o.more];
                        p.force = 2;
                        if (m.key > 0) {
                            if (std::find(pushes.begin(), pushes.begin() + nPush, m.key) != pushes.begin() + nPush) break;
                            if (nPush < 4) pushes[nPush++] = m.key;
                        }
                        p.pushY += m.force ? pushOf(p, o, m) : m.pushY;
                    }
                }
                break;
            case YellowOrb: case PinkOrb: case GravityOrb: case GreenOrb: case BlackOrb: case RedOrb: case CustomOrb: case DashOrb: case GravityDashOrb: case SpiderOrb: case TeleportOrb: touchRing(p, o); break;
            default: break;
        }
    }

    bool inCircle(Player const& p, Object const& o) const {
        Rect const me = rect(p);
        auto dist = [&](float x, float y) { return std::hypot(x - o.x, y - o.y); };
        if (w.circles) return dist(p.x, p.y) <= p.wide * .5f + o.radius;
        if (me.touches({o.x, o.y, o.x, o.y})) return true;
        return dist(me.x1, me.y1) < o.radius || dist(me.x1, me.y0) < o.radius || dist(me.x0, me.y0) < o.radius || dist(me.x0, me.y1) < o.radius;
    }
    bool turnedHit(Player const& p, Object const& o) const {
        if (!o.is(Turned) || (w.circles && o.radius > 0)) return true;
        float const side = p.side();
        Box const me = Box::around(p.x, p.y, side, side, -p.angle * .017453292f);
        auto& b = turned(o);
        return b.covers(me) && me.covers(b);
    }

    // ground + floor and ceiling of the flying modes. false = this players tick is over
    bool edges(Player& p, bool teleported) {
        float const size = p.mode == Wave ? 20.f : p.mode == Spider ? 27.f : 30.f, half = size * .5f, less = p.mini ? (1 - .6f) * half : 0; // the game's own size, not that of the hitbox
        bool const borders = !s.freeCamera && (p.flies() || p.mode == Ball || p.mode == Spider || s.dual), corridor = borders && !f->sideways;
        bool const was = std::exchange(p.outside, false);
        bool out = p.left && p.x < -30;
        float const floor = half + 90 - less;
        if (f->sideways) {
            out |= w.ceiling < p.x || p.y < -300; // the level ends up there, and whoever falls out of it to the left never comes back
            if (borders) out |= p.left ? p.x < half + lowest() - less : highest() - half + less < p.x; // in front of it. it doesnt die there, but it never gets any further
        }
        else if (floor <= p.y || corridor) out |= less + w.ceiling < p.y;
        else if (!p.down) {
            if (!p.boosted) p.y = floor, hitGround(p), note(p, false, p.y - p.wide * .5f, 0);
        }
        else {
            if (s.time - p.flipAt < .10000000149011612) {
                p.y = floor;
                hitGround(p);
                p.ground2 = false;
                return false;
            }
            out = true;
        }
        if (corridor && !teleported) {
            float const high = highest(), moved = high - s.lastHi, hi = high - half + less, lo = half + lowest() - less;
            bool const round = p.flies() || p.mode == Ball || p.mode == Spider, thrust = (p.mode == Ship || p.mode == Wave) && p.fresh;
            bool const below = p.y < lo, over = p.y > hi;
            if (below || over) {
                if (p.wasOnSlope && (below ? p.y < lo - half : half + hi < p.y)) out = true;
                else {
                    bool const head = below == p.down; // gravity pulls away from it
                    bool const stops = !round && p.hHead < 1 && head;
                    if (stops && s.time - p.flipAt >= .20000000298023224 && s.time - p.modeAt >= .20000000298023224) out = true;
                    else {
                        float const old = static_cast<float>(p.vy);
                        bool const keeps = !stops && !(head || thrust || moved == 0);
                        p.y = below ? lo + (!stops && thrust && f->zooming ? 1 : 0) : hi;
                        if (stops) p.vy = 0, p.ground = p.ground2 = false;
                        else if (below ? (p.mode != Ship && p.mode != Swing) || p.vy < 0 : 0 < p.vy) hitGround(p);
                        note(p, head, p.y + (head ? 1 : -1) * p.sign() * p.wide * .5f, 0);
                        bool const pushed = head && p.mode == Ship && p.held && (below ? moved < 0 : 0 < moved);
                        if ((keeps && (below ? old < p.vy : p.vy < old)) || pushed) set(p, old);
                        p.wasOnSlope = false;
                    }
                }
            }
        }
        if (was && out) { die(nullptr); return false; }
        p.outside = out;
        return true;
    }

    void collide(Player& p, float dt) {
        bool const teleported = std::exchange(p.teleported, false);
        hasTop = hasBottom = false;
        p.wasOnSlope = std::exchange(p.onSlope, false);
        if (!p.seen) p.seen = true;
        else p.maybeSlope = 0;
        nSlope = 0;
        addSlope(p.maybeSlope);
        addSlope(p.slopeOn);
        if (!edges(p, teleported)) return;

        int const col = column(p.x), row = this->row(p.y);
        auto reachable = [&](Object const& o) { return !(o.is(Ends) && p.lastX >= w.more[o.more].toX) && (o.is(Extended) || (std::abs(o.col - col) <= 1 && std::abs(o.row - row) <= 1)); };
        Rect me = rect(p);
        auto moved = [&, x = p.x, y = p.y]() mutable { if (p.x != x || p.y != y) p.wide = p.side(), x = p.x, y = p.y; me = rect(p); };
        uint32_t at = f->at, solids = at + f->others, hazards = solids + f->solids, end = hazards + f->hazards;
        auto touches = [&](uint32_t i) { // Rect::touches at once
            __m128 const r = _mm_loadu_ps(&rects[i].x0), high = _mm_setr_ps(me.x1, me.y1, 1e30f, 1e30f), low = _mm_setr_ps(-1e30f, -1e30f, me.x0, me.y0);
            return _mm_movemask_ps(_mm_and_ps(_mm_cmple_ps(r, high), _mm_cmple_ps(low, r))) == 15;
        };
        resized = false;
        int section = 0;
        std::vector<uint32_t> before; // teleport in here, continue with whats there
        for (uint32_t i = at; i < solids || (p.teleported && before.empty() && w.columns); i++) {
            if (i >= solids) {
                before.assign(ids + at, ids + end);
                before.push_back(0);
                f = &w.places[w.placeAt(cur && !w.second.empty() ? s.frame2 : s.frame, p.x) - 1];
                see();
                at = f->at, solids = at + f->others, hazards = solids + f->solids, end = hazards + f->hazards;
                i = at - 1;
                continue;
            }
            if (!before.empty() && std::find(before.begin(), before.end(), ids[i]) != before.end()) continue;
            if (resized) if (auto& o = object(i); section != (o.col << 16 | (o.row & 0xffff))) resized = false, p.wide = p.side(), me = rect(p); // the old size counts for the rest of the section
            if (!touches(i)) continue;
            auto& o = object(i);
            if (!reachable(o) || (!o.is(Again) && o.type != Slope && o.type != Special && wasUsed(o)) || (o.is(Appears) && opened(o))) continue;
            if (o.radius > 0 && !inCircle(p, o)) continue;
            if (!turnedHit(p, o)) continue;
            section = o.col << 16 | (o.row & 0xffff);
            touch(p, dt, o);
            if (s.dead) return;
            if (o.type != SpiderPad) moved(); // uses where the player came from, so an orb up there counts as touched
        }
        if (resized) p.wide = p.side();
        me = rect(p);
        bool stick = p.standing && p.sticking;
        for (uint32_t i = hazards; i-- > solids;) {
            if (stick || touches(i)) {
                auto& o = object(i);
                if (!reachable(o) || (o.type == Breakable && wasUsed(o.id)) || opened(o)) continue;
                if (stick && (o.y - o.lastY) * p.sign() < 0) {
                    Rect r = o.box;
                    (p.down ? r.y0 : r.y1) += dt * 5 * p.sign();
                    if (r.touches(me)) collided = o.id, stick = false;
                }
                if (!rects[i].touches(me)) continue;
                hitBlock(p, dt, o, o.box, true);
                if (s.dead) return;
                moved();
            }
        }
        for (uint32_t i = hazards; i < end; i++) {
            if (!touches(i)) {
                if (graze > 0 && !grazed) if (auto const& r = rects[i]; Rect{r.x0 - graze, r.y0 - graze, r.x1 + graze, r.y1 + graze}.touches(me)) {
                    auto& o = object(i);
                    grazed = o.radius <= 0 && !o.is(Turned) && reachable(o) && !opened(o); // shortcut: just straight spikes, turned ones and saws once those kill somebody the same way
                }
                continue;
            }
            auto& o = object(i);
            if (!reachable(o) || (o.radius > 0 && !inCircle(p, o)) || !turnedHit(p, o) || opened(o)) continue;
            return die(&o);
        }
        settle(p, dt);
    }

    // after touching everything: leaving slopes, getting crushed, moving ground
    void settle(Player& p, float dt) {
        auto standing = find(p.standing);
        if (!standing) p.standing = 0;
        if (p.slope2 && !find(p.slope2)) p.slope2 = 0;
        double const sign = p.sign();
        if (!p.onSlope && p.wasOnSlope) {
            double const v = p.slopeV, up = p.vy;
            bool const pushes = (v < 0 && v < up && p.slopeTop) || (0 < v && up < v && !p.slopeTop);
            if ((!p.boosted || p.flies() || p.mode == Ball) && pushes) {
                double const since = s.time - p.slopeAt, ramp = since < .10000000149011612 ? std::max(.4000000059604645, since * 10) : 1;
                float const to = static_cast<float>(p.slopeV * ramp);
                bool const swapped = !p.down ? p.slopeTop && p.slopeFlip : p.slopeTop || !p.slopeFlip;
                if (swapped ? to < p.vy : p.vy < to) boost(p, to);
            }
            else if (p.slopeV * sign < 0 && !p.boosted && !p.held && !p.fresh && p.slopeTop == p.down) {
                p.ground = p.ground2 = false;
                set(p, sign * -p.slopeV0);
                respin(p);
            }
            p.slopeV0 = 0, p.slopeV = 0, p.slopeAngle = 0, p.slopeOn = 0;
        }
        if (hasTop && hasBottom && !w.noSqueeze) {
            double const gap = std::abs(static_cast<float>(top - bottom)), y = p.y * sign, last = p.lastY * sign;
            if (gap > 0 && !(top < y && top < last) && gap < p.wide * .7f) return die(nullptr);
        }
        for (int i = 0; i < nTop; i++) for (int k = 0; k < nBottom; k++) if (tops[i] == bottoms[k]) return die(nullptr);
        bool const fell = standing && !p.slope2 && !standing->is(NoStick) && (standing->y - standing->lastY) * sign < 0;
        if (!nBottom || fell) {
            p.sticking = false;
            p.standing = 0;
            if (fell) { // it goes down together with the block
                float const reach = (standing->is(Sticky) ? 20 : 5) * dt;
                Rect const me = rect(p);
                Rect r = standing->box;
                bool const close = p.down ? r.y0 - me.y1 < reach : me.y0 - r.y1 < reach;
                (p.down ? r.y0 : r.y1) += reach * p.sign();
                auto on = standing;
                bool touching = r.touches(me);
                if (!touching && collided) touching = true, on = find(collided);
                if (close && touching && on) {
                    p.sticking = true;
                    hitBlock(p, 0, *on, on->box, true);
                    if (s.dead) return;
                }
            }
        }
        auto slope = find(p.slope2);
        bool const slides = slope && !slope->is(NoStick) && (slope->y - slope->lastY) * sign < 0;
        if (!nBottom || slides) {
            p.sticking = p.sticking && !slides && nBottom;
            p.slope2 = 0;
            if (slides) p.sticking = true, hitSlope(p, 0, *slope, true);
            if (s.dead) return;
        }
        if (double v = p.groundV; v != 0 && p.noBoost < 1) { // thrown off by a block that stopped rising
            float const least = (w.impulseFix ? dt * 4 : 1) * .5f;
            if (least < static_cast<float>(std::abs(v - ground)) && v * sign > 5 && ground * sign < v * sign) {
                v = std::clamp(v, -20., 20.);
                if (p.vy * sign <= v * sign) boost(p, static_cast<float>(v));
                p.slope2 = p.standing = 0;
            }
        }
        collided = 0;
        p.groundV = ground;
        ground = 0;
        if (!p.onSlope && !p.wasOnSlope) p.slopeId = 0;
    }

    void look(int i) {
        cur = i;
        bool const own = i && !w.second.empty();
        int const place = own ? s.place2 : s.place;
        f = place ? &w.places[place - 1] : &w.seenBy(i)[own ? s.frame2 : s.frame];
        see();
    }
    void see() {
        shifted = nullptr, rects = w.rects.data(), ids = w.ids.data();
        if (f->follow && std::any_of(off.begin(), off.begin() + 2 + w.slides.size(), [](Off const& o) { return o.any(); })) shift();
    }

    void click(Player& p, int i, bool down) {
        look(i);
        p.held = p.fresh = down;
        if (!down) { p.released = true; stopDash(p); return; }
        p.padded = false;
        for (auto& u : s.used) if (u >> 31) u = 0;
        p.ringReady = true;
        ringNow = customNow = teleportNow = false;
        if (std::all_of(p.rings.begin(), p.rings.end(), [](uint32_t r) { return !r; })) {
            if (!p.flies() && p.ground) jump(p, 0);
            return;
        }
        clicking = true;
        auto const touching = p.rings;
        std::array<Object const*, std::tuple_size_v<decltype(p.rings)>> on{};
        for (size_t k = 0; k < touching.size(); k++) if ((on[k] = find(touching[k])) || (on[k] = gone(touching[k]))) if (on[k]->is(Claims)) { ring(p, *on[k]); p.held = clicking = false; return; }
        for (bool custom : {true, false}) for (auto o : on) if (o && (o->type == CustomOrb) == custom) ring(p, *o);
        clicking = false;
    }

    void one(int i, float dt) {
        auto& p = s.p[i];
        look(i);
        nTop = nBottom = 0;
        ringsOld = 0;
        if (p.rings[0]) {
            size_t kept = 0;
            for (size_t k = 0; k < p.rings.size(); k++) if (uint32_t const id = std::exchange(p.rings[k], 0); p.ringsNow >> k & 1) p.rings[kept++] = id;
            p.ringsNow = 0, ringsOld = kept;
        }
        oldTop = std::exchange(p.lastTop, 0), oldBottom = std::exchange(p.lastBottom, 0);
        ground = 0;
        collided = 0;
        move(p, dt);
        collide(p, dt);
    }

public:
    Sim(World const& world, State& state) : all(world), w(world.as(state.world)), s(state) {}

    size_t ringsOld = 0; // how many of the orbs it touched before this tick
    bool alone = false;  // just the first player is simulated
    bool shared = false; // something happened that concerns both players
    float graze = 0;     // looks for spikes that close too
    bool grazed = false; // there was one
    int sealed = 0;      // the gate that was still closed, counted from 1

    // swap to a recording where p1 was here at this time, if this ones wasnt. Best is the very same place: one tick earlier or later a trigger can send it somewhere else
    void choose() {
        auto here = [&](World const& v, float close) { return s.frame < v.ticks() && std::abs(v.frames[s.frame].x - s.p[0].x) < close; };
        for (float close : {World::kSame, 2.f}) {
            if (here(w, close)) return;
            for (uint8_t i = 0; i <= all.others.size(); i++) if (i != s.world && here(all.as(i), close)) {
                s.world = i, s.place = 0;
                shared = true, s.events = (s.events ^ i ^ static_cast<uint32_t>(s.frame) << 12) * 0x9E3779B1u;
                return;
            }
        }
    }
    static void follow(World const& w, std::vector<Frame> const& frames, int& frame, int& place, float x) {
        int const last = static_cast<int>(frames.size()) - 1;
        if (!w.columns) { frame = next(frames, frame, x, last, w.sub > 1 ? .5f : 2); return; }
        frame = std::min(frame + 1, last);
        place = std::abs(frames[frame].x - x) < 40 ? 0 : w.placeAt(frame, x);
    }
    // where in the recording x is, coming from the last frame
    static int next(std::vector<Frame> const& frames, int frame, float x, int most, float close /* enough. a trigger comes that much too early or late, many ticks at a high rate */) {
        int const n = static_cast<int>(frames.size());
        auto off = [&](int i) { return std::abs(frames[i].x - x); };
        int i = std::min(frame + 1, n - 1);
        if (off(i) < close) return i;
        for (; i + 1 < n && off(i + 1) < off(i); i++);
        if (i == frame + 1) for (; i > 0 && off(i - 1) < off(i); i--);
        if (off(i) < 60) return i;
        // got thrown somewhere else, take the closest tick there
        int best = i;
        for (int k = 1; k <= most && off(best) > 8; k++) for (int to : {frame + k, frame - k}) if (to >= 0 && to < n && off(to) < off(best)) best = to;
        for (int step : {1, -1}) for (; best + step >= 0 && best + step < n && off(best + step) < off(best); best += step);
        return best;
    }

    // goes on top of p1s button (shifted by one for p2): two more changes inside of the same tick. first click uses up the orb,
    // the next one takes another orb or jumps. press + release = flips gravity without the dash
    static constexpr uint8_t kAgain = 4, kTwice = 16, kFour = 64; // twice: four more changes, four: eight, together they add up
    static int extra(uint8_t hold, int i) { return (hold >> i & kAgain) / kAgain + (hold >> i & kTwice) / kTwice * 2 + (hold >> i & kFour) / kFour * 4; } // how many more times player `i` presses it
    // how often that makes sense: once for each orb, so two that are stacked and the jump after them fit in one tick.
    // robot hops super low if you let go right away
    static int canAgain(Player const& p) { return std::max<int>(static_cast<int>(p.rings.size() - std::count(p.rings.begin(), p.rings.end(), 0u)), p.mode == Robot && p.ground); }

    // who cant click right now
    uint8_t locked() const {
        if (w.frames.empty()) return 0;
        return (w.frames[s.frame].locked & 1) | ((w.second.empty() ? w.frames[s.frame] : w.second[s.frame2]).locked & 2);
    }
    // buttons that do nothing count as let go
    uint8_t allowed(uint8_t hold) const {
        uint8_t const off = locked();
        if (!w.two) return off == 3 || (off & 1 && !s.dual) ? 0 : hold;
        for (int i : {0, 1}) if (off >> i & 1) hold &= ~((1 | kAgain | kTwice | kFour) << i);
        return hold;
    }

    // `only` = just that player with the button in its place in `hold`. fine as long as nothing is `shared`
    void tick(uint8_t hold, int only = -1) {
        for (int k = 0; k < w.steps && !s.dead && !s.done; k++) step(k ? hold & 3 : hold, only);
    }

private:
    void step(uint8_t hold, int only) {
        alone = only == 0;
        auto was = [&](float now, float last) { return w.per() == 1 ? last : now - (now - last) / w.per(); }; // one step ago, not one frame
        if (only < 1 && !w.frames.empty()) { // alone, the second player only knows the recorded first one
            auto& now = w.frames[s.frame];
            auto& last = w.frames[std::max(0, s.frame - 1)];
            off[0].x = s.p[0].x - now.x, off[0].lastX = s.p[0].lastX - was(now.x, last.x), off[0].lastY = s.lag;
            off[0].y = s.lag = now.follow ? s.lag + now.chase * (s.p[0].y - now.y - s.lag) : 0;
        }
        if (only && s.dual && !w.second.empty()) {
            auto& now = w.second[s.frame2];
            auto& last = w.second[std::max(0, s.frame2 - 1)];
            off[1] = {s.p[1].x - now.x, s.p[1].y - now.y, s.p[1].lastX - was(now.x, last.x), s.p[1].lastY - was(now.y, last.y)};
        }
        for (size_t i = 0; i < w.slides.size(); i++) { // in the tick that starts now
            double const dt = static_cast<double>(w.frames.empty() ? .25f : w.frames[s.frame].dt) / 60;
            auto [x, y] = slid(i, s.time + dt);
            auto [lastX, lastY] = slid(i, s.time);
            if (!w.frames.empty() && w.frames[s.frame].sideways) std::swap(x, y), std::swap(lastX, lastY);
            off[2 + i] = {x, y, lastX, lastY};
        }
        look(std::max(0, only));
        float const dt = f->dt;
        s.time += static_cast<double>(dt) / 60;
        if (!w.ends.empty()) for (int i = 0; i < 1 + s.dual; i++) if (only < 0 || only == i) s.been[i].move(w.ends, f->sideways ? s.p[i].y : s.p[i].x);
        nKept = 0;
        s.keptNow = {};
        nextSpeed = 0;
        uint8_t const off = locked();
        hold = allowed(hold);
        auto const changed = std::exchange(s.hold, hold & 3) ^ (hold & 3);
        if (off) for (int i = 0; i < 1 + s.dual; i++) if ((only < 0 || only == i) && off >> i & 1 && s.p[i].held) click(s.p[i], i, false);
        if (changed || hold & ~3) for (int i = 0; i < 1 + s.dual; i++) if ((only < 0 || only == i) && !(off >> i & 1)) {
            int const k = w.two ? i : 0;
            for (int n = (changed >> k & 1) + 2 * extra(hold, k); n-- > 0;) click(s.p[i], i, (hold >> k ^ n) & 1);
        }
        bool const dual = s.dual;
        if (dual) s.p[1].owed = s.p[0].owed, s.p[1].owedNow = s.p[0].owedNow; // the game has it so
        if (only == 1) pay(s.p[0], s.p[0].speed * speedOf(s.p[0].speed).x * dt);
        if (only < 1) one(0, dt);
        if (dual && s.dual && !s.dead && only) one(1, dt);
        if (s.dead) return;
        if (only < 1) rotate(s.p[0], dt);
        if (s.dual && only) rotate(s.p[1], dt);
        if (!w.frames.empty() && !s.part) for (int i = 0; i < 1 + s.dual; i++) if (only < 0 || only == i) if (int const to = (i && !w.second.empty() ? w.second[s.frame2] : w.frames[s.frame]).jump[i]) for (int at = to; at; at = w.more[at - 1].next) {
            Object by;
            by.type = TeleportOrb, by.more = at - 1;
            teleport(s.p[i], by);
        }
        if (only < 1) look(0);
        s.lastHi = highest();
        if (s.dual && !w.two && s.p[0].mode == Ball && s.p[1].mode == Ball && s.p[0].down == s.p[1].down && std::abs(s.p[0].y - s.p[1].y) < (s.p[0].side() + s.p[1].side()) * .5f + 5) {
            if (auto p = !s.p[0].ground2 ? s.p[1].ground2 ? &s.p[0] : nullptr : &s.p[1]) flip(*p, !p->down), set(*p, p->down ? 2 : -2);
        }
        s.kept = s.keptNow;
        if (nextSpeed > 0) for (int i = 0; i < 1 + s.dual; i++) { // counts from the next tick on
            s.p[i].speed = nextSpeed;
            if (s.p[i].mode == Ball) respin(s.p[i]);
        }
        s.done = s.p[0].x >= w.end && (!w.turns || (w.frames[s.frame].sideways == w.frames.back().sideways && s.frame + 240 * w.sub > w.ticks()));
        if (++s.part < w.per()) return;
        s.part = 0;
        if (only < 1) follow(w, w.frames, s.frame, s.place, s.p[0].x);
        if (only < 1 && !all.others.empty()) choose();
        if (auto& now = all.as(s.world); only && s.dual && !now.second.empty()) follow(now, now.second, s.frame2, s.place2, s.p[1].x);
    }
};

} // namespace genie::sim
