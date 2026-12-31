#include "engine.hpp"
#include "gdr2.hpp"
#include "record.hpp"
#include "snap.hpp"
#include "solve.hpp"
#include "walk.hpp"
#include <Geode/modify/GameStatsManager.hpp>
#include <Geode/modify/CCEGLView.hpp>
#include <Geode/modify/CheckpointObject.hpp>
#include <Geode/modify/EffectGameObject.hpp>
#include <Geode/modify/SpawnTriggerGameObject.hpp>
#include <Geode/modify/CountTriggerGameObject.hpp>
#include <Geode/modify/ItemTriggerGameObject.hpp>
#include <Geode/modify/RandTriggerGameObject.hpp>
#include <Geode/modify/SequenceTriggerGameObject.hpp>
#include <Geode/modify/TimerTriggerGameObject.hpp>
#include <Geode/modify/TransformTriggerGameObject.hpp>
#include <Geode/modify/CameraTriggerGameObject.hpp>
#include <Geode/modify/ArtTriggerGameObject.hpp>
#include <Geode/modify/TriggerControlGameObject.hpp>
#include <Geode/modify/EndTriggerGameObject.hpp>
#include <Geode/modify/EventLinkTrigger.hpp>
#include <Geode/modify/CheckpointGameObject.hpp>
#include <Geode/modify/EnhancedGameObject.hpp>
#include <Geode/modify/RingObject.hpp>
#include <Geode/binding/TeleportPortalObject.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/GJEffectManager.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Psapi.h>
#include <bit>
#include <chrono>
#include <deque>
#include <fstream>
#include <map>
#include <numbers>
#include <numeric>
#include <set>
#include <unordered_set>

using namespace geode::prelude;
using namespace genie;

static_assert(GEODE_COMP_GD_VERSION == 22081 || GEODE_COMP_GD_VERSION == 22091, "the addresses and registers below are only known for GD 2.2081 and 2.2091");

// == tick rate

// the game does steps = max(1, round(delta * 240)). we patch that whole bit out and hand it our own number,
// so any tps works
#if GEODE_COMP_GD_VERSION == 22081
static constexpr uintptr_t kStepRead = 0x237a5b, kStepPatch = kStepRead;
static constexpr int kStepPatchSkip = 0x43;
static constexpr uint8_t kStepRegister[] = {0x44, 0x8b, 0x18}; // mov r11d, [rax]
#else
static constexpr uintptr_t kStepRead = 0x3408df, kStepPatch = kStepRead + 0x11; // leaves the 1.0 in xmm10 alone
static constexpr int kStepPatchSkip = 0x31;
static constexpr uint8_t kStepRegister[] = {0x8b, 0x38}; // mov edi, [rax]
#endif
static int s_steps = 1;
static double s_delta = 0;          // level time for this update call
static double s_carry = 0;
#ifdef GENIE_SELFTEST
static bool s_likeMegahack = false;
static size_t s_nextClick = 0;
static int s_shift = 0;
#endif
static bool s_driving = false;      // our update hook is calling the original
static Patch* s_patch = nullptr;

static bool setStepPatch(bool on) {
    auto addr = reinterpret_cast<uint8_t*>(base::get() + kStepPatch);
    if (!s_patch) {
        if (!on) return true;
        static constexpr uint8_t vanilla[] = {0xf3, 0x0f, 0x10, 0x86, 0x30, 0x03, 0x00, 0x00};
        if (std::memcmp(reinterpret_cast<void*>(base::get() + kStepRead), vanilla, sizeof vanilla) != 0) {
            g.conflict = "Another mod's TPS/physics bypass is on. Turn it off and restart GD.";
            return false;
        }
        std::vector<uint8_t> code{0x48, 0xb8};
        auto target = reinterpret_cast<uint64_t>(&s_steps);
        for (int i = 0; i < 8; i++) code.push_back(static_cast<uint8_t>(target >> (8 * i)));
        code.insert(code.end(), std::begin(kStepRegister), std::end(kStepRegister));
        code.push_back(0xeb);
        code.push_back(static_cast<uint8_t>(kStepPatchSkip - (code.size() + 1)));
        auto res = Mod::get()->patch(addr, code);
        if (!res) {
            g.conflict = "Could not patch the physics loop: " + res.unwrapErr();
            return false;
        }
        s_patch = res.unwrap();
        return true;
    }
    if (s_patch->isEnabled() == on) return true;
    return (on ? s_patch->enable() : s_patch->disable()).isOk();
}

// == auto bot state

namespace {
struct Node {
    Ref<CheckpointObject> cp; // null for the level start
    int frame = 0;
    size_t inputs = 0;
    std::array<bool, 2> held{};
};

// two runs with the same key here end the same way (almost, thats why everything gets verified after)
struct State {
    std::array<double, 8> motion{};
    uint64_t flags = 0;
    bool matches(State const& o, double tolerance) const {
        for (size_t i = 0; i < motion.size(); i++) if (std::abs(motion[i] - o.motion[i]) > tolerance) return false;
        return flags == o.flags;
    }
};

struct Dot : CCPoint { // of a drawn path
    bool dash = false;
    std::optional<CCPoint> second; // the other player, in dual parts
    Dot(CCPoint const& p, bool dash = false, std::optional<CCPoint> second = {}) : CCPoint(p), dash(dash), second(second) {}
};

// inputs since the last state. routes that split later share the start so this doesnt eat all the ram
struct Leg {
    std::shared_ptr<Leg const> before;
    std::vector<Input> inputs;
    std::vector<Dot> path;
};
struct Tail { // the longest way on from a state that was found so far
    std::vector<Input> inputs;
    int death = 0;
};
struct Script { // inputs that the planner expects to work until `end`
    std::vector<Input> inputs;
    int end = 0;
};
struct Spot { // a state the search can continue from
    Ref<CheckpointObject> cp;
    std::shared_ptr<std::vector<Script>> plans = std::make_shared<std::vector<Script>>(); // from here, not played yet
    std::shared_ptr<Tail> tail = std::make_shared<Tail>();
    std::shared_ptr<Leg const> route;
    std::array<bool, 2> held{};
};

// looks ahead with fake players only, so a try costs almost nothing and the level never has to reset.
// same states get merged, dead ones thrown out. it has no clue about triggers tho, so the real game has to play it after
struct Planner {
    struct Branch { int parent = -1, press = -1, release = -1; bool open = false; int same = -1; uint64_t place = 0; CCPoint pos; };
    struct Live { int branch = -1; std::array<Snap, 2> snap; bool held = false, ring = false; std::vector<GameObject*> used; Span borders{}; bool dual = false; };
    std::vector<Branch> tree;
    std::vector<Live> front, next;          // reused, only the first `alive` / `reached` are valid
    size_t alive = 0, reached = 0, at = 0;
    std::vector<std::pair<int, int>> goals; // branch and tick where it got to a portal, pad or orb
    int start = 0, tick = 0, step = 1, horizon = 0, lastDead = -1;
    size_t width = 0;
    int fine = 1;
    bool daring = false;                    // go look where everything died so far too, near misses look the same
    long long budget = 0;                   // out of time at this many planTicks, take what we got
    bool running = false, first = false;    // first: looking at where it starts
    std::array<int, 2> shape{};             // gamemode and size that the simulated players have now
    bool dual = false;                      // the branch being simulated has two players
    int split = 0;                          // 1: a second one appears, -1: it goes, -2: it takes the place of the first
    bool rotates = false; // has sideways parts
    std::vector<float> triggers;            // gameplay triggers waiting here, only the real game can run those
    std::vector<GameObject*> targets;       // orbs, pads and portals by x, to highlight
    std::vector<GameObject*> doors[2];      // speed portals and all the others, by where they begin
    std::vector<GameObject*> switches;      // triggers that work when they are touched
    bool scanned = false;
    Span borders{};                         // floor and ceiling for the branch being simulated
    std::unordered_map<uint64_t, uint8_t> doomed; // how often every branch from a place died
    int doomedAt = 0;                       // tries when that was started over
    std::unordered_map<uint64_t, int> visits; // how often the real game got to a place
    static uint64_t area(CCPoint p) { return static_cast<uint64_t>(static_cast<int64_t>(std::floor(p.x / 90))) << 32 ^ static_cast<uint32_t>(static_cast<int>(std::floor(p.y / 45))); }
    std::unordered_map<GameObject*, Span> known; // the ones each portal leads to, seen in the real game
    std::vector<GameObject*> ignored;       // touched there
    std::vector<GameObject*> used;          // orbs / pads / portals this branch already used
};

// the old search: load a state, mash random inputs until it dies, remember everything new it saw
struct View {
    CCPoint pos;
    float zoom = 1, angle = 0, flip = 1, flipping = 0;
};

// the new search (solve.hpp): fly through the level once and record what everything does, then find a route in our own sim
// on every core. the real game plays it, and if something is off we continue from there with a new recording.
// if that goes nowhere the old search takes over
struct Probe { // finds out in the background which rate a wall needs
    std::atomic<bool> stop = false;
    std::atomic<double> rate = -1;
    bool beats = false; // or in which parts of a tick it gets past, `rate` is that then
    std::chrono::steady_clock::time_point until = std::chrono::steady_clock::time_point::max(); // then it takes what it has
    std::thread thread; // no std::async: when the game quits its threads are gone, and waiting for that future never ends. a join does
    ~Probe() { stop = true; if (thread.joinable()) thread.join(); }
};

struct Pilot {
    enum { Off, Start, Fly, Think } phase = Start;
    std::vector<uint8_t> route;         // buttons by tick, see sim::State::hold
    sim::Solver::Path want, best; // where the sim expects both players (+ their vy), per tick. best = the plan that got furthest
    std::map<int, sim::State> real;     // states of the running flight, up to `lost`
    std::map<int, sim::State> scouted;  // of the first look at the level, all of it
    int lost = -1;                      // tick where it left the route: route was over, player died or just wasnt there
    bool died = false, second = false;  // there; it was the second player that was elsewhere
    std::shared_ptr<sim::World> world;
    std::vector<std::shared_ptr<sim::World>> olds; // earlier ones, where the player went other ways
    std::vector<sim::World::Mine> mines;
    bool afresh = false; // quick try from 0, a different seed might take a different lane way earlier
    bool hard = false;   // it was stuck before
    int same = 0, lostBefore = -9; // how often in a row it got lost at this very spot: then the old plan is no good
    std::vector<uint8_t> plan; // the last route that went all the way to the end
    bool whole = false;  // the recording goes all the way to the end
    std::array<std::vector<float>, 2> aims; // where the running one steers, see Solver::steered
    int closed = 0;      // block the lane that ends here, that many ticks before the wall. 0 = dont
    std::vector<sim::World::Shut> shuts; // where that led to the end
    int closings = 0;    // how many of those it tried at this wall
    bool other = false;  // it works on a wall in the other lane now, so the dead one stays closed although it went further
    int others = 0;      // how often it did that
    sim::World::Beat beat;   // the parts of a tick that get past the wall, see sim::offbeat
    int beaten = -1;         // walls up to this tick were asked for it
    int beatFrom = 0, beatBack = 0; // where it goes back to for that, and how far back it was before
    int beatTries = 0;
    float beatStep = 0; // units per tick there
    std::set<int> walls; // ticks where it was stuck before
    int afreshAt = 0, closedAt = 0; // where it was stuck then
    std::unique_ptr<sim::Solver> solver;
    std::unique_ptr<Probe> probe;
    bool raised = false; // the rate, in this level
    double slow = 0;     // the last one that was not enough
    double bestTps = 0;    // of those before, the one that got furthest
    float bestX = 0;     // and how far that was
    bool settled = false; // the lowest one that is enough was found already
    int checked = -1;    // up to there it looked for gaps that are too small
    std::string narrow;  // it does not fit through there, see sim::tooSmall
    int measured = -1;   // walls up to this tick already were
    int gapped = -1;     // up to there it looked at how tight the gaps are
    int from = 0, back = 0;             // tick the solver started at, and how far back from `lost` that was
    int rounds = 0, cycles = 0;         // since it last got further / how often it was stuck from everywhere
    int furthest = 0;
    int beyond = 0;                     // how long the last button is held at the end, can be a bit later than expected
    float x = 0;                        // of the scout, and the tick when that last grew
    int moved = 0;
    double flightSeconds = 0;           // of the running one, without the drawing
    bool heavy = false;                 // recording all of the level takes too long to do it every time
    long long ticks = 0, wasted = 0;    // simulated by earlier solvers, and how many of those at another rate
    std::chrono::steady_clock::time_point asked, grew; // when the solver started, when it last got further (to `reach`)
    float reach = 0;
    int lasted = 0;                     // until which tick it lives there
    bool explained = false;             // the simulation knows why the last flight went wrong
    std::set<size_t> looked;            // plans that were flown just to see how it is there
    int flown = 0;                      // length of the last unfinished route, its recorded up to there
    bool look = false;                  // that is what the running flight is for
    // triggers you can touch are annoying, what they do depends on the run. so when its stuck, try avoiding / hitting the ones nearby
    std::set<std::set<int>> families; // groups of what was in the way, whose triggers were all tried at once
    std::set<GameObject*> touched, visit, tried, oldAvoid, oldVisit; // by the last flight / on purpose / since it got further / before the last change
    float stuck = -1e9f, cut = 0;       // how far it got at best, and where the last changed one is
    std::array<bool, sim::kGates> must{};         // see sim::World::gates
    bool guessed = false, sure = false;           // that the last gate of the level is one of those, and that it is not
};

struct Walk { // platformer levels, see walk.hpp
    struct Place { Ref<CheckpointObject> cp; std::shared_ptr<Leg const> route; std::array<bool, 2> held{}; std::array<int, 2> ran{}; int due = 0, by = -1; uint64_t past = 0; };
    walk::Walker<Place> all;
    walk::Flow flow, toWish;  // to the end, to the keys and buttons nobody touched yet
    std::vector<EffectGameObject*> wishes;
    struct Wait { int due, by; uint64_t past; };
    std::map<int, Wait> waited;  // how that was on the way through all of it, by tick
    struct Button { EffectGameObject* object; int takes; bool done = false, over = false; /* somebody waited for all of it */ };
    std::vector<Button> buttons; // those that set off something that takes a while, and how many ticks
    int due = 0, by = -1;        // when all of that is over, and which one takes that long
    uint64_t past = 0;           // those that are, the level is different then
    std::array<walk::Legs, 2> legs;
    std::array<int, 2> ran{}; // which way each player is running now
    std::vector<int> groups;  // that something in the level switches on and off
    std::set<int> items;      // that something in the level asks for
#ifdef GENIE_SELFTEST
    std::map<int, int> offs;  // how often each of them was away, less than 0 = items
    int saves = 0;
#endif
    struct Mover { GameObject* object; CCPoint was; };
    std::vector<Mover> movers; // one object of everything that can move, to wait for lifts
    bool waits = false;       // one of them is around
    float whole = 1;          // the way from the start
    int newAt = 0;            // last tick that got somewhere new
};

struct AutoBot {
    Pilot pilot;
    std::unique_ptr<Walk> walk;
    View furthest, aim, view;           // camera at the best %, on the way there, on screen
    std::unique_ptr<EffectManagerState> look; // colors and alpha at the highest percentage
    std::chrono::steady_clock::time_point lookedAt;
    CCPoint viewed;                     // where the background was drawn last, and at which zoom
    float viewedZoom = 1;
    bool viewing = false;               // drawing now
    std::chrono::steady_clock::time_point viewedAt;
    double drawMs = 0;
    std::chrono::steady_clock::time_point searched; // when the search of this frame ended
    double resetMs = 0;                 // what going back to a state takes
    double restMs = 2;                  // everything else in a frame, without vsync
    Explorer<Spot> explorer;
    std::shared_ptr<Leg const> route;   // of the running attempt, up to its last stored state
    size_t routed = 0;                  // inputs of the running attempt that `route` covers
    std::vector<Input> furthestInputs;  // of the attempt with the highest percentage
    std::vector<Input> redo;            // the next attempt follows these as far as they work
    std::vector<Dot> path, gold; // path of the running try and of the best one, for drawing
    size_t pathed = 0;                  // points of `path` that `route` covers
    struct Failed { std::vector<Dot> path; std::chrono::steady_clock::time_point at; };
    std::deque<Failed> failed;          // the last ones, they fade out
    std::vector<Dot> dead;          // of the last plan
    CCPoint head;                       // the icon glides along the best path
    bool improved = false;              // since the last frame
    Recorder tape;                      // the level as the real game plays it, for the simulation
    bool taping = false, taped = false; // taping this attempt, taped the running tick
    bool scouting = false;              // the real player only flies ahead to see what moves
    size_t nextPortal[2]{};             // that it has to go through on the way
    float scoutX = 0;                   // of the scout, one tick ago
    float scoutY = 0;                   // stays around here (the last portals), because some objects follow the player
    std::vector<sim::State> checkStates; // self test: the real states by tick
    Planner planner;
    bool planning = false;              // running try follows plans, not random inputs
    Script script;
    bool expected = false;              // the planner really found a way, not just the longest one
    std::shared_ptr<std::vector<Script>> plans; // where this plan is saved, null = doesnt start at a state
    std::shared_ptr<Tail> tail;         // of the state the running attempt started from
    size_t started = 0;                 // inputs before that state
    size_t memoryAtStart = 0;
    int novelAt = 0;                    // last tick that reached something new
    long long progressTicks = 0;        // simulated until then
    int progressTry = 0;                // attempt that last got further than all before
    Ref<CCArray> resettable;            // objects that playing can change
    bool quick = false;                 // only those are being reset
    std::set<std::pair<int, int>> unsorted; // sections where something moved in or out since the last reset

    // Verifying and shortening follow one run:
    std::vector<Node> nodes{1};     // savestates along `best` by frame, first one is the level start
    std::vector<Node> fresh;        // savestates of the running attempt
    std::vector<Input> best;
    int cut = 0;                    // this attempt follows `best` before this tick
    std::array<Schedule, 2> plan;
    std::array<bool, 2> held{};
    std::mt19937 rng{std::random_device{}()};
    bool died = false, completed = false, restore = true, verifying = false;
    int deathTick = 0;
    std::chrono::steady_clock::time_point drawn;
    int verifyRounds = 0;
    float deathX = 0, deathY = 0;
    int killer = 0; // object id, 0 when the game gave none
    CCPoint killed;  // where which player died, and its speed up
    float killedV = 0;
    bool killedSecond = false;
    std::array<double, 2> lastY{};

    // once it works, throw out inputs that dont matter: drop some flips or glue a few holds together, keep it if it still lives.
    // every pass ends with a full run from 0%
    bool shortenOnly = false;           // started from the loaded macro instead of a search
    bool trimming = false, converged = false;
    bool merging = false;               // this pass merges, the next one drops
    bool exact = false;                 // a pass died from 0%, so being close to a known state isnt good enough
    bool thorough = false;              // the last passes are ok with never meeting the known path again
    bool finishNow = false;
    int spread = 1;                     // savestate spacing factor of the running verification
    std::vector<Input> verified, base;  // shortest macro that made it from 0%, shortest one so far
    std::vector<std::array<float, 4>> verifiedPath; // see Macro::path
    size_t firstSize = 0;
    std::vector<State> trace, trail;    // states of `base` and of the running attempt, every traceStep() ticks
    size_t trailStart = 0, trimAt = 0, trimSize = 4, dropped = 0, passDropped = 0, lastDropped = 1;
    int trimFrom = 0, trimTo = 0, convergedAt = 0;
} a;
}

#ifdef GENIE_SELFTEST
static std::string deathLog;
// .tape=<file>: noclip + random inputs through the whole level, dumps what the sim needs to replay it
static bool s_check = false;
namespace genie { int s_playDeaths = 0; }
static void writeTape(std::string const& path) {
    std::ofstream out(path, std::ios::binary);
    auto put = [&](auto const& v) { uint64_t const n = v.size(); out.write(reinterpret_cast<char const*>(&n), 8); out.write(reinterpret_cast<char const*>(v.data()), n * sizeof(v[0])); };
    auto& w = a.tape.w;
    put(w.objects), put(w.boxes), put(w.more), put(w.nearby), put(w.rects), put(w.ids), put(w.frames), put(w.second), put(w.places), put(w.rows[0]), put(w.rows[1]);
    uint64_t const columns = w.heights.size();
    out.write(reinterpret_cast<char const*>(&columns), 8);
    for (auto& c : w.heights) put(c);
    std::array<float, 15> const rest{w.sectionX, w.sectionY, w.ceiling, w.end, static_cast<float>(w.fixGravity), static_cast<float>(w.circles), static_cast<float>(w.noSqueeze), static_cast<float>(w.unlinked), static_cast<float>(w.legacyRobot), static_cast<float>(w.impulseFix), static_cast<float>(w.two), static_cast<float>(w.turnSync), static_cast<float>(w.columns), static_cast<float>(w.exact), static_cast<float>(w.steps)};
    put(rest);
    put(w.gates), put(w.slides), put(w.ends);
    put(a.checkStates);
}
#endif
static CheckpointObject* s_loaded = nullptr; // set while resetLevel restores a checkpoint
static int s_subStep = 0;

static int traceStep() { return std::max(1, static_cast<int>(g.tps / 240)); }

static State stateOf(GJBaseGameLayer* gl) {
    State s;
    int i = 0;
    for (auto p : {gl->m_player1, gl->m_player2}) {
        if (!p || (i && !gl->m_gameState.m_isDualMode)) break;
        s.motion[i++] = p->m_position.x;
        s.motion[i++] = p->m_position.y;
        s.motion[i++] = p->m_yVelocity;
        s.motion[i++] = p->m_platformerXVelocity;
        for (bool b : {p->m_isUpsideDown, p->m_isOnGround, p->m_isShip, p->m_isBall, p->m_isBird, p->m_isDart, p->m_isRobot, p->m_isSpider,
                       p->m_isSwing, p->m_vehicleSize != 1.f, p->m_isDashing, p->m_jumpBuffered, p->m_stateRingJump, p->m_isGoingLeft})
            s.flags = s.flags << 1 | b;
    }
    return s;
}

// keeps the ram in check, states stay spread out over the level
static bool halve(std::vector<Node>& nodes) {
    if (nodes.size() <= 240) return false;
    size_t keep = 1; // careful: assigning the first one to itself frees its checkpoint
    for (size_t i = 2; i < nodes.size(); i += 2) nodes[keep++] = nodes[i];
    nodes.resize(keep);
    return true;
}

static void press(GJBaseGameLayer* gl, Input const& i) {
    g.injecting = true;
    gl->handleButton(i.down, i.button, !i.p2);
    g.injecting = false;
}

// == 2.1 physics

// 2.2 still has all the old bugs behind per-level flags, so 2.1 physics = turn all of those off + Engine::substeps().
// 2.2 also rounds the vertical speed to 3 digits, 2.1 didnt. these are all the calls to round() that do it, what they get is in the register for the result already
static void exactSpeed(bool on) {
    static std::vector<Patch*> const patches = [] {
        std::vector<Patch*> out;
#if GEODE_COMP_GD_VERSION == 22081
        constexpr uintptr_t calls[] = {0x388d54, 0x38c338, 0x38daea, 0x393269, 0x39ff38, 0x3a3192};
#else
        constexpr uintptr_t calls[] = {0x4e6f94, 0x4ea5cb, 0x4ebe1b, 0x4f1497, 0x4fe348, 0x501746};
#endif
        for (uintptr_t at : calls) {
            auto const code = reinterpret_cast<uint8_t*>(base::get() + at);
            if (code[0] != 0xff || code[1] != 0x15) { log::error("2.1 physics: no call at {:x}", at); continue; }
            if (auto made = Mod::get()->patch(code, {0x66, 0x0f, 0x1f, 0x44, 0, 0})) out.push_back(made.unwrap());
        }
        return out;
    }();
    for (auto p : patches) if (p->isEnabled() != on && !(on ? p->enable() : p->disable())) log::error("2.1 physics: cant patch");
}

// has to run before PlayLayer::resetLevel
static void applyPhysicsFlags(PlayLayer* pl) {
    static bool used = false;
    if (used |= g.legacy) exactSpeed(g.legacy);
    using S = LevelSettingsObject;
    static constexpr bool S::* flags[] = {
        &S::m_fixGravityBug, &S::m_fixNegativeScale, &S::m_fixRobotJump, &S::m_fixRadiusCollision,
        &S::m_enable22Changes, &S::m_allowStaticRotate, &S::m_reverseSync, &S::m_decreaseBoostSlide,
        &S::m_enableImpulseFix, &S::m_allowMultiRotation, &S::m_enablePlayerSqueeze,
    };
    struct Saved : CCObject { std::array<bool, std::size(flags)> v; };
    auto s = pl->m_levelSettings;
    auto saved = static_cast<Saved*>(pl->getUserObject("flags"_spr));
    if (!g.legacy && !saved) return; // never touched
    if (!saved) {
        saved = new Saved;
        saved->autorelease();
        for (size_t i = 0; i < std::size(flags); i++) saved->v[i] = s->*flags[i];
        pl->setUserObject("flags"_spr, saved);
    }
    for (size_t i = 0; i < std::size(flags); i++) s->*flags[i] = !g.legacy && saved->v[i];
    pl->loadLevelSettings();
    // resetLevel sets everything from these (some are inverted, yes really), so thats all we need to copy
}

// attempts and jumps get counted even in test mode and they unlock achievements, so no
struct $modify(GameStatsManager) {
    void incrementStat(char const* key, int amount) {
        if (PlayLayer::get() && (g.cheated || g.cheating())) return;
        GameStatsManager::incrementStat(key, amount);
    }
    void incrementChallenge(GJChallengeType type, int amount) {
        if (PlayLayer::get() && (g.cheated || g.cheating())) return;
        GameStatsManager::incrementChallenge(type, amount);
    }
};

// == savestates

struct $modify(GenieCheckpoint, CheckpointObject) {
    struct Fields { Snap p1, p2; int frame = 0; };
};

static void restoreSnaps(PlayLayer* pl, CheckpointObject* cp) {
    auto f = static_cast<GenieCheckpoint*>(cp)->m_fields.self();
    g.frame = f->frame;
    if (f->p1.valid()) f->p1.load(pl->m_player1);
    if (f->p2.valid() && pl->m_player2) f->p2.load(pl->m_player2);
}

// == trajectory

static CCDrawNode* s_draw = nullptr;
static PlayerObject* s_ghost = nullptr;
static PlayerObject* s_ghost2 = nullptr; // for dual parts
static PlayerObject* s_icon = nullptr;  // what is seen of the player during the search
static PlayerObject* s_icon2 = nullptr; // and of the second one
static CCDrawNode* s_glow = nullptr;
static std::vector<Ref<CCNode>> s_hidden; // particles, until the search is over
static bool s_ghostDead = false;
static bool s_planning = false;         // the simulation belongs to the planner
static bool s_ghostRing = false, s_ghostGoal = false; // touches an orb, reached something that changes the way it moves

static void drawTrajectory(PlayLayer* pl) {
    s_draw->clear();
    if (!g.trajectory || !s_ghost || pl->m_player1->m_isDead) return;
    double const rate = std::min(g.tps * g.substeps(), 960.0); // exact would be minutes per frame at 100k tps
    float const dt = static_cast<float>(60.0 / rate);
    int const steps = static_cast<int>(rate);
    g.simulating = true;
    for (auto real : {pl->m_player1, pl->m_player2}) {
        if (!real || (real == pl->m_player2 && !pl->m_gameState.m_isDualMode)) continue;
        Snap snap;
        snap.save(real);
        for (bool hold : {true, false}) {
            s_ghost->copyAttributes(real);
            snap.load(s_ghost);
            s_ghost->setVisible(false);
            s_ghostDead = false;
            hold ? s_ghost->pushButton(PlayerButton::Jump) : s_ghost->releaseButton(PlayerButton::Jump);
            auto color = hold ? ccc4f(.2f, 1, .3f, 1) : ccc4f(1, .25f, .3f, 1);
            for (int i = 0; i < steps && !s_ghostDead; i++) {
                auto from = s_ghost->getPosition();
                for (auto log : {s_ghost->m_collisionLogTop, s_ghost->m_collisionLogBottom, s_ghost->m_collisionLogLeft, s_ghost->m_collisionLogRight})
                    log->removeAllObjects();
                s_ghost->update(dt);
                pl->checkCollisions(s_ghost, dt, false);
                s_draw->drawSegment(from, s_ghost->getPosition(), .6f, color);
            }
        }
    }
    g.simulating = false;
}

// == hooks: level layer

struct $modify(GenieGame, GJBaseGameLayer) {
    double getModifiedDelta(float dt) {
        if (s_driving) {
            if (m_resumeTimer > 0) {
                --m_resumeTimer;
                return 0;
            }
            return s_delta;
        }
        double d = GJBaseGameLayer::getModifiedDelta(dt);
        s_steps = std::max(1, static_cast<int>(std::lround(d * 240 / std::min(m_gameState.m_timeWarp, 1.f))));
        return d;
    }

    // only visual, and setting every shader value is slower than the ticks themselves lol
    void updateShaderLayer(float dt) {
        if (g.mode == Mode::Auto) {
            static std::chrono::steady_clock::time_point last;
            auto const now = std::chrono::steady_clock::now();
            if (now - last < std::chrono::milliseconds(30)) return;
            last = now;
        }
        GJBaseGameLayer::updateShaderLayer(dt);
    }

    // == auto bot camera

    // background scrolls by how far the camera moved, so only let it follow the one you actually see
    void updateCameraBGArt(CCPoint pos, float zoom) {
        if (g.mode != Mode::Auto || !g.autoCamera || a.viewing) GJBaseGameLayer::updateCameraBGArt(pos, zoom);
    }

    View camera() {
        auto& s = m_gameState;
        return {s.m_cameraPosition, s.m_cameraZoom, s.m_cameraAngle, m_cameraFlip, s.m_levelFlipProgress};
    }

    // glides to the furthest point. the levels own camera goes back after drawing because triggers still need it
    void drawView(PlayLayer* pl) {
        auto const now = std::chrono::steady_clock::now();
        auto const real = camera();
        auto& s = m_gameState;
        auto const realLast = s.m_cameraLastPosition, realStep = s.m_cameraStepDiff;
        float const realLastZoom = s.m_lastCameraZoom;
        float dt = std::chrono::duration<float>(now - std::exchange(a.viewedAt, now)).count();
        if (dt > 1) { // first frame
            a.view = a.aim = real;
            a.viewed = realLast;
            a.viewedZoom = realLastZoom;
            dt = 0;
        }
        auto const& to = a.trimming || a.verifying ? real : a.furthest;
        float const k = 1 - std::exp(-dt * static_cast<float>(g.cameraSpeed) * 1.6f);
        auto& v = a.view;
        for (auto [at, goal] : {std::pair{&a.aim, &to}, {&v, &std::as_const(a.aim)}}) { // following a follower starts and stops gently
            at->pos = at->pos + (goal->pos - at->pos) * k;
            at->zoom += (goal->zoom - at->zoom) * k;
            at->angle += (goal->angle - at->angle) * k;
        }
        v.flip = to.flip;
        v.flipping = to.flipping;

        auto apply = [&](View const& c) {
            s.m_cameraPosition = c.pos;
            s.m_cameraZoom = c.zoom;
            s.m_cameraAngle = c.angle;
            m_cameraFlip = c.flip;
            s.m_levelFlipProgress = c.flipping;
        };
        apply(v);
        s.m_cameraLastPosition = a.viewed;
        s.m_lastCameraZoom = a.viewedZoom;
        // same as the end of GJBaseGameLayer::updateCamera
        m_objectLayer->setScaleX(v.zoom * v.flip);
        m_objectLayer->setScaleY(v.zoom);
        m_objectLayer->setPosition({v.flip == -1 ? v.pos.x * v.zoom + CCDirector::get()->getWinSize().width : -v.pos.x * v.zoom, -v.pos.y * v.zoom});
        a.viewing = true;
        updateCameraBGArt(v.pos, v.zoom);
        s.m_cameraLastPosition = a.viewed = v.pos;
        s.m_lastCameraZoom = a.viewedZoom = v.zoom;
        updateExtraGameLayers();
        // keep the colors of the furthest point or older tries make it flicker
        static auto const running = new EffectManagerState;
        bool const swap = a.look && !a.trimming && !a.verifying;
        if (swap) m_effectManager->saveToState(*running), m_effectManager->loadFromState(*a.look);
        pl->updateVisibility(dt);
        if (swap) m_effectManager->loadFromState(*running);
        a.viewing = false;
        apply(real);
        s.m_cameraLastPosition = realLast;
        s.m_cameraStepDiff = realStep;
        s.m_lastCameraZoom = realLastZoom;
        a.drawMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - now).count();
        autoStats.drawMs += a.drawMs;
    }

    // instead of drawing thousands of tries: best path as a glowing line with your icon at the end, and the last few deaths fading out
    void drawSearch() {
        using clock = std::chrono::steady_clock;
        auto const now = clock::now();
        static clock::time_point last;
        float const dt = std::min(.1f, std::chrono::duration<float>(now - std::exchange(last, now)).count());
        float const time = std::fmod(std::chrono::duration<float>(now.time_since_epoch()).count(), 1000.f);
        auto const age = [&](auto& f) { return std::chrono::duration<float>(now - f.at).count(); };

        for (auto p : {m_player1, m_player2}) if (p) {
            p->setVisible(false);
            for (CCNode* trail : {static_cast<CCNode*>(p->m_regularTrail), static_cast<CCNode*>(p->m_shipStreak), static_cast<CCNode*>(p->m_waveTrail)}) if (trail) trail->setVisible(false);
        }
        for (auto n : CCArrayExt<CCNode*>(m_objectLayer->getChildren()))
            if (n->isVisible() && (typeinfo_cast<CCParticleSystem*>(n) || typeinfo_cast<CCCircleWave*>(n))) {
                n->setVisible(false);
                s_hidden.emplace_back(n);
            }

        float const zoom = std::max(.1f, m_objectLayer->getScaleY()), thin = 1 / zoom;
        auto const win = CCDirector::get()->getWinSize();
        auto const shown = g.autoCamera ? a.view.pos : m_gameState.m_cameraPosition;
        CCRect const screen(shown.x - 60, shown.y - 60, win.width * thin + 120, win.height * thin + 120);

        float const fadeTime = static_cast<float>(g.failedFade);
        if (!a.dead.empty() && (a.failed.empty() || age(a.failed.back()) > fadeTime / 5)) {
            auto const from = std::find_if(a.dead.begin(), a.dead.end(), [&](auto& p) { return screen.containsPoint(p); });
            if (a.dead.end() - from > 3 && !a.trimming && !a.verifying) a.failed.push_back({{from, a.dead.end()}, now});
            a.dead.clear();
        }
        while (!a.failed.empty() && (a.failed.size() > 5 || age(a.failed.front()) > fadeTime)) a.failed.pop_front();

        s_draw->clear();
        s_glow->clear();
        auto const mix = [](ccColor3B x, ccColor3B y, float t) {
            auto f = [t](GLubyte x, GLubyte y) { return static_cast<GLubyte>(x + (y - x) * t); };
            return ccColor3B{f(x.r, y.r), f(x.g, y.g), f(x.b, y.b)};
        };
        auto const tint = [](ccColor3B c, float alpha) { return ccColor4F{c.r / 255.f, c.g / 255.f, c.b / 255.f, std::clamp(alpha, 0.f, 1.f)}; };
        // one big ribbon with soft edges, separate segments look ugly at every corner
        auto line = [&](CCDrawNode* node, std::vector<Dot> const& path, size_t first, size_t count, auto width, auto color, auto alpha) {
            auto side = [&](size_t i) { // across the line at a point
                auto along = path[std::min(i + 1, path.size() - 1)] - path[i ? i - 1 : 0];
                float const length = along.getLength(), w = width(i) * thin;
                return length > 0 ? CCPoint{-along.y, along.x} * (w / length) : CCPoint{0, w};
            };
            for (size_t i = first + 1; i < count; i++) {
                auto const &from = path[i - 1], &to = path[i];
                if (!screen.containsPoint(from) && !screen.containsPoint(to)) continue;
                if (from.getDistance(to) > 90) continue; // teleport
                node->drawDot({0, 0}, 1, {0, 0, 0, 0}); // makes room for two triangles
                auto v = node->m_pBuffer + node->m_nBufferCount - 6;
                for (auto [at, up] : {std::pair{i - 1, 1}, {i - 1, -1}, {i, 1}, {i - 1, -1}, {i, 1}, {i, -1}}) {
                    auto const pos = path[at] + side(at) * static_cast<float>(up);
                    auto const c = color(at);
                    *v++ = {{pos.x, pos.y}, {c.r, c.g, c.b, static_cast<GLubyte>(255 * std::clamp<float>(alpha(at), 0, 1))}, {0, static_cast<float>(up)}};
                }
            }
        };
        auto const star = [&](CCPoint at, float size, ccColor3B color, float alpha, float turn = 0) {
            for (int i = 0; i < 2; i++) {
                auto const l = CCPoint::forAngle(turn + i * std::numbers::pi_v<float> / 2) * (size * thin), w = CCPoint{-l.y, l.x} * .16f;
                CCPoint corners[]{at + l, at + w, at - l, at - w};
                s_glow->drawPolygon(corners, 4, tint(color, alpha), 0, {0, 0, 0, 0});
            }
        };
        auto const ring = [&](CCPoint at, float radius, float width, ccColor3B color, float alpha) {
            s_glow->drawCircle(at, radius, {0, 0, 0, 0}, width * thin, tint(color, alpha), 40);
        };
        ccColor3B const main = g.pathColor, warm = mix(main, {255, 226, 190}, .55f), white{255, 255, 255};
        float const size = static_cast<float>(g.pathWidth), glow = static_cast<float>(g.pathGlow);

        for (auto& f : a.failed) { // they shoot out, fade and fall apart into sparkles
            float const t = age(f) / fadeTime;
            size_t const count = static_cast<size_t>(f.path.size() * std::min(1.f, age(f) / .15f));
            float const strength = .5f * std::min(1.f, (g.sparkles ? .75f - t : 1 - t) * 2.2f);
            if (strength > 0) line(s_draw, f.path, 0, count, [&](size_t) { return .8f * size; }, [&](size_t) { return g.failedColor; }, [&](size_t) { return strength; });
            if (!g.sparkles || t < .3f) continue;
            float const s = (t - .3f) / .7f;
            for (size_t i = 0; i < count; i += 3) {
                float const seed = std::fmod(i * .618f + f.path[0].x * .137f, 1.f), angle = seed * 6.28f;
                float const twinkle = .5f + .5f * std::sin(time * 14 + seed * 40);
                star(f.path[i] + CCPoint{std::cos(angle), std::sin(angle) + .6f} * (s * (6 + 9 * seed)), (1.4f + 2.2f * seed) * (1.2f - s), mix(g.failedColor, white, .4f), (1 - s) * (.35f + .65f * twinkle), angle);
            }
        }

        auto const& best = a.verifying ? a.path : a.gold;
        if (best.size() < 2) return;
        // icon sits at the end of the line, or on the running try while its checking / shortening
        auto const goal = a.trimming ? m_player1->m_position : static_cast<CCPoint>(best.back());
        if (a.head.isZero() || std::abs(goal.x - a.head.x) > 900) a.head = goal;
        a.head = a.head + (goal - a.head) * (1 - std::exp(-dt * 8));
        size_t end = best.size();
        std::optional<CCPoint> other; // the second player
        if (a.trimming) other = second();
        else { // on the line, not beside it
            size_t i = best.size() - 1;
            while (i > 1 && best[i - 1].x > a.head.x) i--;
            end = i + 1;
            float const span = best[i].x - best[i - 1].x;
            float const part = span > 0 && span < 90 ? std::clamp((a.head.x - best[i - 1].x) / span, 0.f, 1.f) : 1;
            if (span > 0 && span < 90) a.head.y = best[i - 1].y + (best[i].y - best[i - 1].y) * part;
            other = best[i].second;
            if (auto const& was = best[i - 1].second; other && was && was->getDistance(*other) < 90) other = *was + (*other - *was) * part;
        }

        if (g.highlights && !a.trimming && !a.verifying) { // what comes next
            planScan();
            auto& targets = a.planner.targets;
            int shown = 0;
            for (auto it = std::lower_bound(targets.begin(), targets.end(), a.head.x - 10, [](auto o, float x) { return o->getPositionX() < x; }); it != targets.end() && shown < 6; ++it) {
                auto const o = *it;
                float const ahead = (o->getPositionX() - a.head.x) * zoom;
                if (ahead > 320) break;
                if (!screen.containsPoint(o->getPosition()) || o->m_isGroupDisabled) continue;
                float const wave = .5f + .5f * std::sin(time * 4 - shown), close = 1 - std::max(0.f, ahead) / 340;
                auto const box = o->getObjectRect().size;
                float const radius = std::clamp(std::max(box.width, box.height) / 2, 14.f, 50.f) + 3 + 3 * wave;
                ring(o->getPosition(), radius, 1.f, warm, .55f * close);
                ring(o->getPosition(), radius, 3.5f, main, .16f * glow * close);
                shown++;
            }
        }

        float const tail = screen.origin.x + 60 * thin, reach = win.width * thin * .3f;
        auto const taper = [&](size_t i) { return std::clamp((best[i].x - tail) / reach, 0.f, 1.f); }; // thin and soft at the left border
        auto const pulse = [&](size_t i) { return std::pow(.5f + .5f * std::sin(best[i].x * .02f - time * 6), 6.f); }; // light that runs to the icon
        auto const beam = [&](size_t i) { return best[i].dash ? 1.7f + .25f * std::sin(time * 18) : 1.f; };
        auto const wide = [&](float w) { return [&, w](size_t i) { return w * size * (.35f + .65f * taper(i)) * beam(i); }; };
        auto const color = [&](size_t i) { return mix(main, warm, .5f + .5f * std::sin(best[i].x * .012f)); };
        size_t const first = std::lower_bound(best.begin(), best.end(), tail - 60 * thin, [](Dot const& p, float x) { return p.x < x; }) - best.begin(); // not exact on parts that go back
        size_t const from = m_player1->m_isGoingLeft || first >= end ? 0 : first ? first - 1 : 0;
        for (float width : {8.f, 5.5f, 3.4f}) line(s_glow, best, from, end, wide(width), color, [&](size_t i) { return (.09f + .1f * pulse(i)) * glow * taper(i) * beam(i); });
        line(s_draw, best, from, end, wide(2.1f), [&](size_t) { return mix(main, {70, 10, 50}, .75f); }, [&](size_t i) { return .5f * taper(i); });
        line(s_draw, best, from, end, wide(1.5f), color, [&](size_t i) { return std::min(1.f, taper(i) * 2); });
        line(s_draw, best, from, end, wide(.6f), [&](size_t) { return mix(warm, white, .7f); }, [&](size_t i) { return (.45f + .55f * std::max<float>(pulse(i), best[i].dash)) * taper(i); });
        for (size_t i : {from, end - 1}) s_draw->drawCircle(best[i], wide(1.5f)(i) * thin, tint(color(i), taper(i) * 2), 0, {0, 0, 0, 0}, 16); // round ends
        for (size_t i = from + 1; i < end; i++) {
            if (best[i].dash == best[i - 1].dash || !screen.containsPoint(best[i])) continue;
            float const t = std::fmod(time * 1.6f, 1.f);
            if (best[i].dash) ring(best[i], (6 + 22 * t) * thin, 1.6f, warm, (1 - t) * (1 - t)); // grabs the orb
            else for (int k = 0; k < 5; k++) { // lets go
                float const angle = k * 1.2566f + 1;
                star(best[i] + CCPoint::forAngle(angle) * ((4 + 12 * t) * thin), 3.5f * (1 - t) + 1, warm, 1 - t, angle);
            }
        }
        if (other) {
            std::vector<Dot> two;
            for (size_t i = from; i < end; i++) if (best[i].second) two.push_back(*best[i].second);
            if (!a.trimming && !two.empty()) two.back() = *other;
            auto const soft = [&](size_t i) { return std::clamp((two[i].x - tail) / reach, 0.f, 1.f); };
            line(s_glow, two, 0, two.size(), [&](size_t) { return 4.f * size; }, [&](size_t) { return g.failedColor; }, [&](size_t i) { return .14f * glow * soft(i); });
            line(s_draw, two, 0, two.size(), [&](size_t) { return 1.1f * size; }, [&](size_t) { return g.failedColor; }, [&](size_t i) { return .9f * soft(i); });
        }
        // little spark at the tip
        float const beat = .5f + .5f * std::sin(time * 6);
        for (float radius : {20.f, 13.f, 7.f}) s_glow->drawCircle(a.head, (radius + 3 * beat) * thin, tint(main, .1f * glow), 0, {0, 0, 0, 0}, 40);
        star(a.head, 21 + 6 * beat, mix(warm, white, .5f), .55f + .3f * beat, time * .5f);
        ring(a.head, (15 + 14 * std::fmod(time / 1.3f, 1.f)) * thin, 1.1f, main, .55f * std::pow(1 - std::fmod(time / 1.3f, 1.f), 2.f));
        bool const changed = std::exchange(a.improved, false) || a.trimming || a.verifying;
        if (changed) {
            s_icon->copyAttributes(m_player1);
            s_icon->setRotation(m_player1->getRotation());
            s_icon->setScale(m_player1->getScale());
        }
        s_icon->setVisible(true);
        static_cast<CCNode*>(s_icon)->setPosition(a.head);
        if (other && m_player2 && (changed || !s_icon2->isVisible())) {
            s_icon2->copyAttributes(m_player2);
            s_icon2->setRotation(m_player2->getRotation());
            s_icon2->setScale(m_player2->getScale());
            s_icon2->setColor(m_player2->m_playerColor1);
            s_icon2->setSecondColor(m_player2->m_playerColor2);
        }
        s_icon2->setVisible(other.has_value());
        if (other) static_cast<CCNode*>(s_icon2)->setPosition(*other);
    }

    // runs exactly n ticks
    void runTicks(int n) {
        s_delta = n * std::min(m_gameState.m_timeWarp, 1.f) / g.tps;
        s_steps = n * g.substeps();
        s_driving = true;
        GJBaseGameLayer::update(static_cast<float>(s_delta));
        s_driving = false;
    }

    void update(float dt) {
        auto pl = PlayLayer::get();
        if (static_cast<GJBaseGameLayer*>(pl) != this || !g.active()) {
            setStepPatch(false);
            return GJBaseGameLayer::update(dt);
        }
        if (runningCbf()) {
            setStepPatch(false);
            if (g.mode != Mode::Off) setMode(Mode::Off);
            return GJBaseGameLayer::update(dt);
        }
        if (!setStepPatch(true)) return GJBaseGameLayer::update(dt);
        m_clickBetweenSteps = false;
        if (g.cheating()) g.cheated = true;

        if (g.mode == Mode::Auto && m_started) return autoFrame(pl);
        if (g.stepper) {
            if (g.stepRequests > 0) {
                g.stepRequests--;
                runTicks(1);
            }
            return;
        }
        if (m_resumeTimer > 0 || !m_started) return runTicks(1);
        double const tick = std::min(m_gameState.m_timeWarp, 1.f) / g.tps;
        s_carry += dt * g.speed;
        int n = static_cast<int>(s_carry / tick);
        s_carry -= n * tick;
        n = std::min(n, std::max(1, static_cast<int>(g.tps / 8))); // after a lag spike slow down instead of spiralling
        if (n > 0) runTicks(n);
    }

    // the scout touches everything on its way, also what sends you back and what turns you around. it has to see the whole level,
    // so that doesnt count. when that gets nowhere, maybe the level needs it
    bool straight() const { return a.taping && a.scouting && a.pilot.phase != Pilot::Off && a.pilot.rounds < 3; }

    void teleportPlayer(TeleportPortalObject* object, PlayerObject* player) {
        bool const trigger = object && object->m_objectID == 3022;
        if (trigger && a.taping) a.tape.jump(object, player == m_player2);
        float const x = m_player1->getPositionX();
        GJBaseGameLayer::teleportPlayer(object, player);
        if (player == m_player1 && !trigger && straight()) player->setPosition({x, player->getPositionY()});
    }

    static bool tickBegins(int step) { return a.tape.w.steps == 1 || step % g.substeps() == 0; }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        a.taped = false;
        if (a.taping && s_driving) {
            if (a.scouting) followPortals();
#ifdef GENIE_SELFTEST
            if (s_check) a.checkStates.push_back(a.tape.state(true));
#endif
            if (!tickBegins(s_subStep)) {} // 2.1 is between two steps of the same tick
            else if (a.pilot.phase == Pilot::Fly && a.pilot.lost < 0) pilotTick();
            else if (a.pilot.phase == Pilot::Fly && a.pilot.route.empty() && a.tape.w.two && g.frame % 32 == 0) a.pilot.scouted.emplace(g.frame, a.tape.state(true));
            for (int i : {0, 1}) if (auto p = i ? m_player2 : m_player1) { auto const at = a.tape.at(p); a.tape.before[i] = at.x, a.tape.beforeY[i] = at.y; }
            a.tape.locked = static_cast<uint8_t>(m_player1->m_controlsDisabled | (m_player2 && m_player2->m_controlsDisabled) << 1);
        }
        if (s_driving && s_subStep++ % g.substeps() == 0) onTick();
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
#ifdef GENIE_SELFTEST
        // .like-megahack: clicks when Mega Hack 9.1.3 would play them, that is after the tick was counted and by half of that counter
        if (s_likeMegahack && g.mode == Mode::Play && s_driving)
            for (int const now = *reinterpret_cast<unsigned*>(reinterpret_cast<char*>(this) + 0x3e8) >> 1; s_nextClick < g.macro.inputs.size() && g.macro.inputs[s_nextClick].frame + s_shift <= now; s_nextClick++) press(this, g.macro.inputs[s_nextClick]);
#endif
    }

    int checkCollisions(PlayerObject* p, float dt, bool ignoreDamage) {
        if (a.taping && s_driving && !g.simulating && !std::exchange(a.taped, true) && tickBegins(s_subStep - 1) && (g.frame - 1) % a.tape.w.sub == 0) a.tape.frame(dt);
        return GJBaseGameLayer::checkCollisions(p, dt, ignoreDamage);
    }

    void rotateGameplay(RotateGameplayGameObject* object) {
        bool const was = m_player1->m_isSideways;
        GJBaseGameLayer::rotateGameplay(object);
        if (a.taping) a.tape.turn(object, was), a.scoutY = 0;
    }

    // scouting: has to go through every portal no matter what, otherwise speed and triggers are wrong
    void followPortals() {
        if (auto p = m_player1; p->m_isSideways) { // the same up or down
            auto const at = p->getPosition();
            if (!a.scoutY) a.scoutY = at.x;
            if (std::abs(at.x - a.scoutY) > 250) p->setPosition({a.scoutY, at.y}), p->m_yVelocity = 0;
            for (int k : {0, 1}) for (auto o : a.planner.doors[k]) if (float const dy = (o->getPositionY() - at.y) * (p->m_isGoingLeft ? -1 : 1); dy > 0 && dy < 20 && std::abs(o->getPositionX() - at.x) < 500 && !a.pilot.touched.contains(o)) {
                if (static_cast<EnhancedGameObject*>(o)->m_activatedByPlayer1 || o->m_isGroupDisabled || o->m_isDisabled) continue;
                p->setPosition({a.scoutY = o->getPositionX(), at.y});
                return;
            }
            return;
        }
        for (auto o : a.pilot.visit) if (auto const dx = o->getPositionX() - m_player1->getPositionX(); dx < 5 && dx > -10 && !a.pilot.touched.contains(o)) m_player1->setPosition({m_player1->getPositionX(), o->getPositionY()});
        auto p = m_player1;
        if (p->m_isGoingLeft && straight() && std::none_of(a.planner.triggers.begin(), a.planner.triggers.end(), [&](float x) { return std::abs(x - p->getPositionX()) < 60; })) {
            p->doReversePlayer(false);
            p->m_maybeReverseSpeed = p->m_reverseSyncStep = 0; // it would run a bit faster to make up for the turn, and then every trigger fires half a tick early
        }
        if (!a.scoutY) a.scoutY = p->getPositionY();
        if (std::abs(p->getPositionY() - a.scoutY) > 250) p->setPosition({p->getPositionX(), a.scoutY}), p->m_yVelocity = 0;
        // speed ones have to be touched on the same tick as a real run would, or every trigger behind them is off
        float const x = p->getPositionX(), reach = p->getObjectRect().getMaxX() + std::clamp(x - std::exchange(a.scoutX, x), 0.f, 8.f);
        for (int k : {0, 1}) while (a.nextPortal[k] < a.planner.doors[k].size()) {
            auto o = a.planner.doors[k][a.nextPortal[k]];
            if (o->getObjectRect().getMinX() > reach) break;
            a.nextPortal[k]++;
            if (a.planner.rotates && std::abs(o->getPositionY() - p->getPositionY()) > 600) continue; // belongs to a sideways part
            if (static_cast<EnhancedGameObject*>(o)->m_activatedByPlayer1 || o->m_isGroupDisabled || o->m_isDisabled || o->getObjectRect().getMaxX() < p->getObjectRect().getMinX()) continue;
            CCPoint const to{p->getPositionX(), o->getPositionY()};
            p->setPosition(to);
            a.scoutY = to.y;
            return; // one per tick, or only the last one gets touched
        }
    }

    void onTick() {
#ifdef GENIE_SELFTEST
        // .watch=<tick>: where both players are in the 200 ticks around it, to compare with the simulation
        if (static int const watch = std::atoi(Mod::get()->getLaunchArgument("watch").value_or("0").c_str()); watch && std::abs(g.frame - watch) < 100)
            for (auto p : {m_player1, m_player2}) log::info("watch {} p{} x {:.4f} y {:.4f} vy {:.4f} ground {}{} down {} orbs {}", g.frame, p == m_player2 ? 2 : 1, p->getPositionX(), p->getPositionY(), p->m_yVelocity, p->m_isOnGround, p->m_isOnGround2, p->m_isUpsideDown, p->m_touchingRings->count());
#endif
        int const f = g.frame++;
        if (g.mode != Mode::Off) // same tick = same randomness, no matter how we got here
            GameToolbox::fast_srand(g.macro.seed * 0x9E3779B97F4A7C15ull + static_cast<uint64_t>(f));

        if (g.mode != Mode::Off && !a.scouting) {
            auto const one = m_player1->getPosition(), two = m_gameState.m_isDualMode && m_player2 ? m_player2->getPosition() : CCPoint{Macro::kNobody, Macro::kNobody};
            g.macro.trace(f, {one.x, one.y, two.x, two.y});
        }

        if (g.mode == Mode::Auto) return autoTick(f);
#ifdef GENIE_SELFTEST
        if (s_likeMegahack && g.mode == Mode::Play) return;
#endif
        if (g.mode == Mode::Play || (g.mode == Mode::Record && g.overdub >= 0)) {
            // copy it AND keep the index, the list can grow while were in here
            for (size_t i = g.macro.indexAt(f); i < g.macro.inputs.size() && g.macro.inputs[i].frame == f; i++) {
                Input in = g.macro.inputs[i];
                if (g.mode == Mode::Play || in.p2 != (g.overdub == 1)) press(this, in);
            }
        }
        if (g.autoclick && g.mode != Mode::Play) {
            int const at = f % (g.clickHold + g.clickRelease);
            if (at == 0) handleButton(true, 1, true);
            else if (at == g.clickHold) handleButton(false, 1, true);
        }
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        if (!g.injecting && PlayLayer::get() && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this) {
            if (g.mode == Mode::Play || g.mode == Mode::Auto) return;
            if (g.mode == Mode::Record) {
                if (g.overdub >= 0 && isPlayer1 == (g.overdub == 1)) return;
                Input in{std::max(0, g.frame - 1), button, !isPlayer1, down};
                auto& v = g.macro.inputs;
                // the game also lets go of buttons nobody is holding, on every respawn. ok
                if (down || g.macro.heldBefore(in.frame + 1, button, in.p2))
                    v.insert(v.begin() + g.macro.indexAt(in.frame + 1), in);
            }
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    // == auto bot

    int players() { return m_levelSettings->m_twoPlayerMode ? 2 : 1; }

    // == planner

    static bool taps(PlayerObject* p) { return p->m_isBall || p->m_isSpider || p->m_isBird || p->m_isSwing || !(p->isFlying() || p->m_isRobot); }
    static bool canAct(PlayerObject* p) { return p->isFlying() || p->m_isOnGround; }

    // 0 = going fine, 6 = really stuck
    static int stuck() { return std::min<int>(6, std::bit_width(static_cast<unsigned>(autoStats.tries - a.progressTry) / 30)); }

    void planScan() {
        auto& p = a.planner;
        if (std::exchange(p.scanned, true)) return;
        for (auto o : CCArrayExt<GameObject*>(m_objects)) {
            if (o->m_objectType != GameObjectType::Decoration && planTouches(o) && !o->m_isHide) p.targets.push_back(o);
            p.rotates |= o->m_objectID == 2900;
            auto e = typeinfo_cast<EffectGameObject*>(o);
            if (e && e->m_isTouchTriggered && e->m_isTrigger) p.switches.push_back(o);
            if (!e || e->m_isTouchTriggered || e->m_isSpawnTriggered) continue;
            switch (o->m_objectID) { case 1917: case 2900: case 2066: case 3022: case 1932: p.triggers.push_back(o->getPositionX()); } // reverse, rotate, gravity, teleport, control
        }
        for (auto o : p.targets) {
            using T = GameObjectType;
            bool const ring = typeinfo_cast<RingObject*>(o) || o->m_objectType == T::Special || o->m_objectType == T::YellowJumpPad || o->m_objectType == T::PinkJumpPad || o->m_objectType == T::GravityPad || o->m_objectType == T::RedJumpPad || o->m_objectType == T::SpiderPad;
            if (!ring && typeinfo_cast<EnhancedGameObject*>(o)) p.doors[o->m_objectType != GameObjectType::Modifier].push_back(o);
        }
        for (auto& doors : p.doors) std::sort(doors.begin(), doors.end(), [](auto l, auto r) { return l->getObjectRect().getMinX() < r->getObjectRect().getMinX(); });
        std::sort(p.triggers.begin(), p.triggers.end());
        std::sort(p.targets.begin(), p.targets.end(), [](auto l, auto r) { return l->getPositionX() < r->getPositionX(); });
    }

    void planBegin() {
        auto& p = a.planner;
        for (auto [ghost, real] : {std::pair{s_ghost, m_player1}, {s_ghost2, m_player2}}) if (real) ghost->copyAttributes(real);
        p.shape = {-1, -1};
        p.tree.assign(1, {});
        p.goals.clear();
        p.ignored.clear();
        p.start = p.tick = g.frame;
        int const unit = std::max(1, static_cast<int>(g.tps / 240));
        static constexpr int steps[] = {3, 6, 6, 12};
        p.step = steps[a.rng() % 4] * unit;
        p.horizon = static_cast<int>(g.tps * .8);
        // longer stuck = look wider and further
        int const effort = stuck();
        p.horizon += p.horizon * effort;
        p.budget = autoStats.planTicks + (80000ll << std::max(0, effort - 4)) * unit; // about half a second, more when nothing else helps
        p.width = 12u << effort;
        p.daring = a.rng() % 4 == 0;
        p.fine = 1 << a.rng() % (effort / 2 + 1); // and tells more situations apart
        p.lastDead = 0;
        if (p.front.empty()) p.front.resize(1);
        auto& root = p.front[0];
        root.branch = 0;
        root.held = a.held[0];
        root.ring = m_player1->m_touchingRings->count() > 0;
        root.used.clear();
        root.borders = p.borders;
        p.used.clear();
        root.snap[0].save(m_player1, m_player1->m_position);
        p.dual = root.dual = m_gameState.m_isDualMode;
        if (p.dual) root.snap[1].save(m_player2, m_player2->m_position);
        planScan();
        p.alive = 1;
        p.at = p.reached = 0;
        p.running = p.first = true;
        for (int i = 0; i < 1 + p.dual; i++) { // what it touches already does nothing any more
            planLoad(root, i);
            checkCollisions(i ? s_ghost2 : s_ghost, 0, false);
        }
        p.first = false;
    }

    static int shapeOf(PlayerObject* p) { return static_cast<int>(p->getActiveMode()) * 2 + (p->m_vehicleSize != 1.f); }

    // what gamemode portals do to you
    static void planSwitch(PlayerObject* p, GameObjectType mode) {
        using T = GameObjectType;
        p->switchedToMode(mode);
        switch (mode) {
            case T::ShipPortal: p->toggleFlyMode(true, true); break;
            case T::UfoPortal: p->toggleBirdMode(true, true); break;
            case T::WavePortal: p->toggleDartMode(true, true); break;
            case T::SwingPortal: p->toggleSwingMode(true, true); break;
            case T::BallPortal: p->toggleRollMode(true, true); break;
            case T::RobotPortal: p->toggleRobotMode(true, true); break;
            case T::SpiderPortal: p->toggleSpiderMode(true, true); break;
            default: break;
        }
    }

    // the hitbox isnt in the snapshot and only updates when something changes
    static void planShape(PlayerObject* p, int shape) {
        p->m_vehicleSize = shape % 2 ? 1.f : .6f;
        p->togglePlayerScale(shape % 2, true);
        for (bool PlayerObject::* m : {&PlayerObject::m_isShip, &PlayerObject::m_isBird, &PlayerObject::m_isBall, &PlayerObject::m_isDart, &PlayerObject::m_isRobot, &PlayerObject::m_isSpider, &PlayerObject::m_isSwing}) p->*m = false;
        planSwitch(p, static_cast<GameObjectType>(shape / 2));
    }

    void planSplit() {
        auto& p = a.planner;
        int const split = std::exchange(p.split, 0);
        static Snap half;
        if (split == -1) { p.dual = false; return; }
        auto from = split == 1 ? s_ghost : s_ghost2, to = split == 1 ? s_ghost2 : s_ghost;
        half.save(from);
        int const shape = shapeOf(from);
        planShape(to, shape);
        half.load(to);
        p.shape[to == s_ghost2] = shape;
        to->m_isSecondPlayer = split == 1;
        p.dual = split == 1;
        if (p.dual) to->flipGravity(!from->m_isUpsideDown, true);
    }

    void planLoad(Planner::Live const& from, int i) {
        auto ghost = i ? s_ghost2 : s_ghost;
        from.snap[i].load(ghost);
        int const shape = shapeOf(ghost);
        if (std::exchange(a.planner.shape[i], shape) == shape) return;
        planShape(ghost, shape);
        from.snap[i].load(ghost);
    }

    // one branch for `step` ticks. press/release = after how many ticks the button changes, -1 = never
    void planBranch(Planner::Live const& from, int press, int release) {
        auto& p = a.planner;
        float const dt = static_cast<float>(60 / (g.tps * g.substeps()));
        std::array<PlayerObject*, 2> const ghosts{s_ghost, s_ghost2};
        p.dual = from.dual;
        p.split = 0;
        for (int i = 0; i < 1 + p.dual; i++) planLoad(from, i);
        bool held = from.held, ring = from.ring;
        Planner::Branch b{from.branch};
        s_ghostDead = s_ghostGoal = false;
        p.used = from.used;
        p.borders = from.borders;
        int t = 0;
        for (; t < p.step && !s_ghostDead && !s_ghostGoal; t++) {
            if (held && release >= 0 && t >= release && b.release < 0 && !(b.press >= 0 && (s_ghost->m_isDashing || (p.dual && s_ghost2->m_isDashing)))) { // a tap that started a dash is held
                for (int i = 0; i < 1 + p.dual; i++) ghosts[i]->releaseButton(PlayerButton::Jump);
                b.release = p.tick + t;
                held = false;
            }
            else if (!held && press >= 0 && t >= press && b.press < 0 && (ring || canAct(s_ghost) || (p.dual && canAct(s_ghost2)))) {
                for (int i = 0; i < 1 + p.dual; i++) ghosts[i]->pushButton(PlayerButton::Jump);
                if (release >= press) release = t + release - press;
                b.press = p.tick + t;
                held = true;
            }
            s_ghostRing = false;
            float const x = s_ghost->getPositionX();
            for (int k = 0; k < g.substeps(); k++)
                for (int i = 0; i < 1 + p.dual; i++) {
                    auto ghost = ghosts[i];
                    for (auto log : {ghost->m_collisionLogTop, ghost->m_collisionLogBottom, ghost->m_collisionLogLeft, ghost->m_collisionLogRight}) log->removeAllObjects();
                    ghost->update(dt);
                    checkCollisions(ghost, dt, false);
                }
            ring = s_ghostRing;
            if (p.split) planSplit();
            float const from = std::min(x, s_ghost->getPositionX()), to = std::max(x, s_ghost->getPositionX());
            auto const trigger = std::upper_bound(p.triggers.begin(), p.triggers.end(), from); // the game runs them when their place is passed
            if (trigger != p.triggers.end() && *trigger <= to && to - from < 60) s_ghostGoal = true;
        }
        for (int i = 0; i < 1 + p.dual; i++) p.shape[i] = shapeOf(ghosts[i]);
        autoStats.planTicks += t;
        if (press >= 0 && b.press < 0) return; // had no chance to press: the same as doing nothing
        int const id = static_cast<int>(p.tree.size());
        b.pos = s_ghost->getPosition();
        s_ghostDead |= outside(s_ghost); // it would survive there forever
        p.tree.push_back(b);
        if (s_ghostDead) { p.lastDead = id; return; }
        if (s_ghostGoal) { p.goals.emplace_back(id, p.tick + t); return; }
        if (p.next.size() <= p.reached) p.next.emplace_back();
        auto& to = p.next[p.reached++];
        to.branch = id;
        to.held = held;
        to.ring = ring;
        to.used = p.used;
        to.borders = p.borders;
        to.dual = p.dual;
        for (int i = 0; i < 1 + p.dual; i++) to.snap[i].save(ghosts[i]);
    }

    void planExpand(Planner::Live const& from) {
        auto& p = a.planner;
        int const unit = std::max(1, static_cast<int>(g.tps / 240));
        auto when = [&] { return static_cast<int>(a.rng() % p.step); };
        from.snap[0].load(s_ghost);
        if (s_ghost->m_isDashing) { // keep holding or let go at some tick, thats every possible length
            planBranch(from, -1, -1);
            if (from.held) for (int i = 0; i < 2; i++) planBranch(from, -1, when());
            return;
        }
        if (taps(s_ghost)) {
            planBranch(from, -1, from.held ? 0 : -1);
            auto tap = [&](int at) { planBranch(from, at + from.held, from.held ? 0 : at + (1 + 2 * static_cast<int>(a.rng() % 2)) * unit); };
            // some jumps are frame perfect. there arent many different spots on the ground so just try all of them
            if (p.alive * p.step > p.width * unit && (s_ghost->isFlying() || !s_ghost->m_isOnGround)) tap(when());
            else for (int at = 0; at < p.step; at += unit) tap(at);
            return;
        }
        planBranch(from, -1, -1);
        if (from.held) planBranch(from, -1, when());
        else {
            planBranch(from, when(), -1);
            if (int const at = when(); a.rng() % 2 && at + unit < p.step) planBranch(from, at, at + unit);
        }
    }

    // two branches with the same key at the same time are the same thing
    static uint64_t planKey(Planner::Live const& l, double ySize, double vySize) {
        uint64_t key = l.held;
        for (int i = 1 + l.dual; i-- > 0;) {
            auto ghost = i ? s_ghost2 : s_ghost;
            l.snap[i].load(ghost);
            for (auto v : {static_cast<int64_t>(ghost->getPositionX() * 2), static_cast<int64_t>(std::floor(ghost->getPositionY() / ySize)), static_cast<int64_t>(std::floor(ghost->m_yVelocity / vySize)),
                           static_cast<int64_t>(shapeOf(ghost) * 8 + ghost->m_isDashing * 4 + ghost->m_isOnGround * 2 + ghost->m_isUpsideDown)})
                key = (key ^ static_cast<uint64_t>(v)) * 0x9E3779B97F4A7C15ull, key ^= key >> 29;
        }
        return key;
    }

#ifdef GENIE_SELFTEST
    // .check: sims the seed inputs from the real state every quarter second and compares
    void planCheck() {
        static bool const on = Mod::get()->getLaunchFlag("check");
        if (!on || autoStats.tries || g.frame > a.cut) return;
        struct Seen { CCPoint pos; bool dead; std::string note; };
        static std::map<int, Seen> ahead;
        static int bad = 0, good = 0;
        auto const real = m_player1->m_position;
        if (auto it = ahead.find(g.frame); it != ahead.end()) {
            float const off = std::abs(it->second.pos.x - real.x) + std::abs(it->second.pos.y - real.y);
            if (it->second.dead || off > .1f) { if (bad++ < 60) log::info("CHECK {} real {:.2f} {:.2f} sim {:.2f} {:.2f} dead {}{}", g.frame, real.x, real.y, it->second.pos.x, it->second.pos.y, it->second.dead, it->second.note); }
            else good++;
            if ((good + bad) % 50 == 0) log::info("CHECK good {} bad {}", good, bad);
        }
        if (g.frame % 60) return;
        auto& p = a.planner;
        p.borders = {getMinPortalY(), getMaxPortalY()};
        g.simulating = s_planning = true;
        planBegin();
        p.step = 1;
        std::string note = fmt::format(" from {:.2f} {:.2f} mode {}", real.x, real.y, static_cast<int>(m_player1->getActiveMode()));
        Seen last{real};
        bool held = a.held[0];
        int t = 0;
        for (; t < 90 && !last.dead; t++) {
            int press = -1, release = -1;
            for (auto& i : a.best) if (i.frame == p.start + t) (i.down ? press : release) = 0;
            if (press == 0 && held) press = -1;
            p.reached = 0;
            size_t const tree = p.tree.size();
            planBranch(p.front[0], press, release);
            if (p.tree.size() == tree) { note += fmt::format(" nopress@{}", t); planBranch(p.front[0], -1, -1); }
            last.pos = p.tree.back().pos;
            last.dead = s_ghostDead;
            if (!p.reached) { note += s_ghostGoal ? " goal" : ""; t++; break; }
            std::swap(p.front[0], p.next[0]);
            held = p.front[0].held;
            if (p.front[0].used.size() && t == 89) for (auto o : p.front[0].used) note += fmt::format(" {}@{:.0f}", o->m_objectID, o->getPositionX());
        }
        g.simulating = s_planning = false;
        if (!s_ghostGoal) ahead[p.start + t] = {last.pos, last.dead, note};
        p.running = false;
    }
#endif

    // keeps going until its done or out of time. true = a.script has something to play
    bool plan(std::chrono::steady_clock::time_point until) {
        auto& p = a.planner;
        auto const t0 = std::chrono::steady_clock::now();
        if (!p.running) p.borders = {getMinPortalY(), getMaxPortalY()}; // the real ones
        g.simulating = s_planning = true;
        if (!p.running) planBegin();
        bool done = false;
        do {
            if (p.at < p.alive) {
                planExpand(p.front[p.at++]);
                continue;
            }
            p.tick += p.step;
            std::unordered_map<uint64_t, int> seen;
            size_t kept = 0;
            for (size_t i = 0; i < p.reached; i++) {
                auto& b = p.tree[p.next[i].branch];
                if (auto [it, isNew] = seen.emplace(planKey(p.next[i], 1.5 / p.fine, .5 / p.fine), p.next[i].branch); !isNew) { b.same = it->second; continue; }
                b.place = planKey(p.next[i], 3. / p.fine, 1. / p.fine) * 31 + static_cast<uint64_t>(s_ghost->getPositionX() * p.fine / 8);
                auto const known = p.doomed.find(b.place);
                if (known != p.doomed.end() && known->second >= 6 && !p.daring) {
                    b.open = true; // has to count as unknown, or one doomed spot dooms everything before it too
                    autoStats.skipped++;
                    continue;
                }
                std::swap(p.next[kept++], p.next[i]);
            }
            if (kept > p.width) { // keep one of every sort first, then others
                std::vector<int> order(kept);
                std::iota(order.begin(), order.end(), 0);
                std::shuffle(order.begin(), order.end(), a.rng);
                std::set<uint64_t> sorts;
                std::stable_partition(order.begin(), order.end(), [&](int i) { return sorts.insert(planKey(p.next[i], 10, 4)).second; });
                order.resize(p.width);
                std::sort(order.begin(), order.end());
                for (size_t i = 0; i < p.width; i++) std::swap(p.next[i], p.next[order[i]]);
            }
            for (size_t i = p.width; i < kept; i++) p.tree[p.next[i].branch].open = true; // not looked at any further
            p.alive = std::min(kept, p.width);
            std::swap(p.front, p.next);
            p.at = p.reached = 0;
            if (autoStats.planTicks > p.budget) p.horizon = p.tick - p.start;
            done = !p.alive || p.tick >= p.start + p.horizon;
        } while (!done && std::chrono::steady_clock::now() < until);
        g.simulating = s_planning = false;
        if (done) planDone();
        autoStats.planMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return done;
    }

    Script planScript(int branch, int end) {
        Script s{{}, end};
        for (int b = branch; b > 0; b = a.planner.tree[b].parent) {
            auto& x = a.planner.tree[b];
            std::array<Input, 2> flips{Input{x.press, 1, false, true}, {x.release, 1, false, false}}; // the later one first
            if (x.press < x.release) std::swap(flips[0], flips[1]);
            for (auto& i : flips) if (i.frame >= 0 && i.frame < end) s.inputs.push_back(i);
        }
        std::reverse(s.inputs.begin(), s.inputs.end());
        return s;
    }

    void planDone() {
        auto& p = a.planner;
        p.running = false;
        autoStats.plans++;
        for (auto [branch, tick] : p.goals) p.tree[branch].open = true;
        for (size_t i = 0; i < p.alive; i++) p.tree[p.front[i].branch].open = true;
        if (p.doomed.size() > 1000000 || autoStats.tries > p.doomedAt + 500) { // in case it judged too fast
            p.doomed.clear();
            p.doomedAt = autoStats.tries;
        }
        for (int i = static_cast<int>(p.tree.size()) - 1; i > 0; i--) {
            auto& b = p.tree[i];
            if (b.same >= 0) b.open = p.tree[b.same].open;
            if (b.open) p.tree[b.parent].open = true;
            else if (b.place) if (auto& n = p.doomed[b.place]; n < 255) n++;
        }
        a.dead.clear();
        if (p.tree.size() > 1) // one that ended somewhere on the way, to show
            for (int b = 1 + static_cast<int>(a.rng() % (p.tree.size() - 1)); b > 0; b = p.tree[b].parent) a.dead.push_back(p.tree[b].pos);
        if (!a.dead.empty()) a.dead.push_back(m_player1->m_position);
        std::reverse(a.dead.begin(), a.dead.end());
        std::vector<Script> found;
        std::vector<int> ends;
        for (auto [branch, tick] : p.goals) found.push_back(planScript(branch, tick)), ends.push_back(branch);
        // nobody knows what comes after the last layer, so start the next plan a bit before it
        for (size_t i = 0; i < p.alive; i++) found.push_back(planScript(p.front[i].branch, p.start + p.horizon * 6 / 10)), ends.push_back(p.front[i].branch);
        a.expected = !found.empty();
        if (found.empty()) {
            autoStats.planDead++;
            found.push_back(planScript(p.lastDead, p.tick + p.step)); // see whether the real game agrees
        }
        else if (stuck() && a.rng() % 2) { // hardly been here, so the way on could be something completely different
            auto often = [&](int branch) { auto it = p.visits.find(Planner::area(p.tree[branch].pos)); return it == p.visits.end() ? 0 : it->second; };
            std::vector<std::pair<int, size_t>> order;
            for (size_t i = 0; i < found.size(); i++) order.emplace_back(often(ends[i]) * 64 + static_cast<int>(a.rng() % 64), i);
            std::sort(order.rbegin(), order.rend());
            if (order.size() > 9) order.erase(order.begin(), order.end() - 9);
            std::vector<Script> sorted;
            for (auto& [visits, i] : order) sorted.push_back(std::move(found[i]));
            found = std::move(sorted);
        }
        else std::shuffle(found.begin(), found.end(), a.rng);
        a.script = std::move(found.back());
        found.pop_back();
        if (found.size() > 8) found.erase(found.begin(), found.end() - 8);
        if (a.plans) *std::exchange(a.plans, nullptr) = std::move(found);
    }

    std::optional<CCPoint> second() { return m_gameState.m_isDualMode && m_player2 ? std::optional(where(m_player2)) : std::nullopt; }
    void autoTick(int f) {
        if (f % (4 * traceStep()) == 0) a.path.push_back({where(m_player1), m_player1->m_isDashing, second()});
        if (auto portal = m_gameState.m_lastActivatedPortal1) {
            a.planner.known[portal] = {getMinPortalY(), getMaxPortalY()};
        }
        if ((a.verifying || a.trimming) && f % traceStep() == 0) {
            size_t const at = f / traceStep();
            if (at == a.trailStart + a.trail.size()) a.trail.push_back(stateOf(this));
            if (a.trimming && !a.converged && !a.died && f > a.trimTo && at < a.trace.size() && a.trail.back().matches(a.trace[at], a.exact ? 0 : .02)) {
                a.converged = true;
                a.convergedAt = f;
            }
        }
#ifdef GENIE_SELFTEST
        if (s_check && !a.redo.empty()) { for (auto& i : a.redo) if (i.frame == f) autoPress(i); return; }
        if (s_check) { for (int p = 0; p < players(); p++) if (a.rng() % (a.held[p] ? 14 : 20) == 0) autoPress({f, 1, p == 1, !a.held[p]}); return; }
#endif
        if (a.pilot.phase == Pilot::Fly) {
            auto& r = a.pilot.route;
            uint8_t const hold = a.pilot.lost < 0 && !r.empty() ? r[std::min<size_t>(f, r.size() - 1)] : 0;
            for (auto& i : clicksAt(f, hold, a.held)) autoPress(i);
            return;
        }
        if (f < a.cut) {
            auto it = std::lower_bound(a.best.begin(), a.best.end(), f, [](auto& i, int x) { return i.frame < x; });
            for (; it != a.best.end() && it->frame == f; ++it) autoPress(*it);
            return;
        }
        if (a.walk) return walkPress(f);
        if (a.planning) {
            for (auto& i : a.script.inputs) if (i.frame == f && i.down != a.held[0]) autoPress(i);
            return;
        }
        for (int p = 0; p < players(); p++) {
            auto player = p ? m_player2 : m_player1;
            double const y = where(player).y, vy = y - std::exchange(a.lastY[p], y);
            bool flip;
            if (a.plan[p].steering(f) && player->isFlying())
                flip = (a.plan[p].wantUp(f, y, f == a.cut ? 0 : vy) != player->m_isUpsideDown) != a.held[p];
            else flip = a.plan[p].flips(a.rng, f);
            if (flip) autoPress({f, 1, p == 1, !a.held[p]});
        }
    }

    void autoPress(Input in) {
        if (in.button == 1) a.held[in.p2] = in.down;
        g.macro.inputs.push_back(in);
        press(this, in);
    }

    // resetting like 50k objects is what makes this slow. blocks and spikes only change when a trigger touches their group,
    // so only reset those. the final check resets everything like normal
    void quickReset(PlayLayer* pl) {
        if (!a.resettable) {
            a.resettable = CCArray::create();
            std::unordered_set<int> changing;
            for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) {
                auto e = typeinfo_cast<EffectGameObject*>(o);
                if (!e || o->m_objectID == 1006 || o->m_objectID == 1007) continue; // pulse and alpha only change looks
                changing.insert({e->m_targetGroupID, e->m_centerGroupID, e->m_targetModCenterID});
                if (auto spawn = typeinfo_cast<SpawnTriggerGameObject*>(o))
                    for (auto& remap : spawn->m_remapObjects) changing.insert({remap.m_groupID, remap.m_oldGroupID});
            }
            for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) {
                auto const t = o->m_objectType;
                bool moves = typeinfo_cast<EnhancedGameObject*>(o); // animated ones crash the game when they are left out
                for (int i = 0; i < o->m_groupCount; i++) moves |= changing.contains((*o->m_groups)[i]);
                if (moves || (t != GameObjectType::Solid && t != GameObjectType::Hazard && t != GameObjectType::Decoration && t != GameObjectType::Slope))
                    a.resettable->addObject(o);
            }
        }
        auto const all = std::exchange(pl->m_objects, a.resettable.data());
        a.quick = true;
        pl->resetLevel();
        a.quick = false;
        pl->m_objects = all;
    }

    // the game resorts every section on every reset, but the order only changes where something came or went
    void removeObjectFromSection(GameObject* o) {
        if (g.mode == Mode::Auto && o->m_outerSectionIndex >= 0) a.unsorted.insert({o->m_outerSectionIndex, o->m_middleSectionIndex});
        GJBaseGameLayer::removeObjectFromSection(o);
    }
    void addToSection(GameObject* o) {
        // the game crashes on objects that some trigger or mod sent to nowhere, so put those far below the level
        if (!(std::abs(o->m_positionX) < 1e8 && std::abs(o->m_positionY) < 1e8)) o->m_positionX = 0, o->m_positionY = -10000;
        GJBaseGameLayer::addToSection(o);
        if (g.mode == Mode::Auto && o->m_outerSectionIndex >= 0) a.unsorted.insert({o->m_outerSectionIndex, o->m_middleSectionIndex});
    }
    void sortSectionVector() {
        if (!a.quick) {
            a.unsorted.clear();
            return GJBaseGameLayer::sortSectionVector();
        }
        static_assert(offsetof(GameObject, m_uniqueID) == 0x39c && offsetof(GameObject, m_innerSectionIndex) == 0x274); // what the game uses
        auto& blocks = reinterpret_cast<decltype(m_nonEffectObjects)&>(m_collisionBlockSections); // same layout, the bindings drop a level
        for (auto [outer, middle] : a.unsorted) {
            auto sort = [&](auto& sections, auto& sizes) {
                if (outer >= static_cast<int>(sections.size()) || !sections[outer] || middle >= static_cast<int>(sections[outer]->size())) return;
                auto list = (*sections[outer])[middle];
                if (!list) return;
                int const n = (*sizes[outer])[middle];
                std::sort(list->begin(), list->begin() + n, [](GameObject* x, GameObject* y) { return x->m_uniqueID < y->m_uniqueID; });
                for (int i = 0; i < n; i++) (*list)[i]->m_innerSectionIndex = i;
            };
            sort(m_nonEffectObjects, m_nonEffectObjectsSizes);
            sort(blocks, m_collisionBlockSectionSizes);
        }
#ifdef GENIE_SELFTEST
        static int beat = 0, checked = 0;
        if (++beat % 50 == 0) {
            auto check = [&](auto& sections, auto& sizes) {
                for (size_t o = 0; o < sections.size(); o++) for (size_t m = 0; sections[o] && m < sections[o]->size(); m++)
                    if (auto list = (*sections[o])[m]) for (int i = 0; i < (*sizes[o])[m]; i++, checked++)
                        if ((*list)[i]->m_innerSectionIndex != i || (i && (*list)[i]->m_uniqueID <= (*list)[i - 1]->m_uniqueID)) {
                            log::error("section {} {} is not sorted", o, m);
                            return;
                        }
            };
            check(m_nonEffectObjects, m_nonEffectObjectsSizes);
            check(blocks, m_collisionBlockSectionSizes);
            if (beat % 1000 == 0) log::info("{} sorted places checked, {} sections changed", checked, a.unsorted.size());
        }
#endif
        a.unsorted.clear();
    }

    // speed portals slide the icon ahead for a moment, m_position is the real one.
    // only gets written at the end of an update tho, and never for the ghosts
    static CCPoint where(PlayerObject* p) { return s_driving || p == s_ghost || p == s_ghost2 ? p->getPosition() : p->m_position; }

    static float progress(PlayLayer* pl) {
        return pl->getCurrentPercent() - std::max(0.f, pl->m_player1->getPositionX() - pl->m_player1->m_position.x) / pl->m_levelLength * 100;
    }

    // floating in nothing for over a second = its outside of the level. some levels can be beaten like that but nobody wants that
    bool outside(PlayerObject* p) {
        bool const ground = p->m_isOnGround;
        if (ground ? where(p).x < 1000 || where(p).x > m_levelLength * .97f : p->isFlying() || p->m_isBall) return false;
        float const side = ground ? 450 * p->m_playerSpeed : 400, up = ground ? 300 : 500, down = ground ? 100 : 500;
        auto section = [](double v, float factor) { return static_cast<int>(std::floor(v * factor)); };
        auto const at = where(p);
        float const top = at.y + (p->m_isUpsideDown ? down : up), bottom = at.y - (p->m_isUpsideDown ? up : down);
        auto& all = m_nonEffectObjects;
        for (int o = std::max(0, section(at.x - side, m_sectionXFactor)); o <= section(at.x + side, m_sectionXFactor) && o < static_cast<int>(all.size()); o++)
            for (int m = std::max(0, section(bottom, m_sectionYFactor)); all[o] && m <= section(top, m_sectionYFactor) && m < static_cast<int>(all[o]->size()); m++)
                for (int i = 0; (*all[o])[m] && i < (*m_nonEffectObjectsSizes[o])[m]; i++) // some levels have only one section from top to bottom
                    if (float const y = (*(*all[o])[m])[i]->getPositionY(); y > bottom && y < top) return false;
        return true;
    }

    // states can be a whole megabyte each with lots of triggers
    static size_t memoryUsed() {
        PROCESS_MEMORY_COUNTERS m{};
        K32GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m);
        return m.PagefileUsage;
    }

    // saves the state if we havent been in this spot before
    void explore(PlayLayer* pl, int layer) {
        if (outside(m_player1)) {
            a.died = true;
            a.deathTick = g.frame;
#ifdef GENIE_SELFTEST
            deathLog += fmt::format("d {} {} outside 0\n", m_player1->m_position.x, m_player1->m_position.y);
#endif
            return;
        }
        a.planner.visits[Planner::area(m_player1->m_position)]++;
        uint32_t kind = 0, fine = 0;
        uint64_t key = 0;
        auto coarse = [](double v, double size) { return static_cast<uint64_t>(static_cast<int64_t>(std::floor(v / size))) & 0xffff; };
        for (int p = 0; p < 2; p++) {
            auto player = p ? m_player2 : m_player1;
            if (!player || (p && !m_gameState.m_isDualMode)) break;
            // see Explorer::kTraits
            uint32_t const speed = player->m_playerSpeed < .8f ? 0 : player->m_playerSpeed < 1 ? 1 : player->m_playerSpeed < 1.2f ? 2 : player->m_playerSpeed < 1.5f ? 3 : 4;
            kind |= (speed << 8 | (1 + static_cast<uint32_t>(player->getActiveMode()) % 31) << 2 | player->m_isUpsideDown << 1 | (player->m_vehicleSize != 1.f)) << 11 * p;
            double const y = player->m_position.y, vy = player->m_yVelocity;
            key = (key << 16 ^ coarse(y, 30)) * 3 + (vy > 1 ? 2 : vy < -1 ? 0 : 1);
            fine = fine * 16 + static_cast<uint32_t>(coarse(y, 6) % 5 * 2 + a.held[p]);
        }
        key = key << 16 ^ coarse(m_player1->m_position.x, 60); // other speeds and teleports
        bool isNew;
        size_t const reached = a.explorer.layers.size();
        auto spot = a.explorer.reach(a.rng, layer, kind, key, fine, isNew);
        if (a.explorer.layers.size() > reached) a.progressTry = autoStats.tries, a.progressTicks = autoStats.planTicks;
        if (isNew) a.novelAt = g.frame;
        if (!spot) return;
        if (a.explorer.cells % 64 == 0) {
            if (!a.memoryAtStart) a.memoryAtStart = memoryUsed();
            if (memoryUsed() > a.memoryAtStart + (static_cast<size_t>(g.autoMemory) << 20)) a.explorer.max = std::clamp<size_t>(a.explorer.cells, 200, a.explorer.max);
        }
        auto& in = g.macro.inputs;
        a.pathed = std::min(a.pathed, a.path.size());
        a.route = std::make_shared<Leg const>(a.route, std::vector<Input>(in.begin() + a.routed, in.end()), std::vector<Dot>(a.path.begin() + a.pathed, a.path.end()));
        a.routed = in.size();
        a.pathed = a.path.size();
        *spot = {.cp = layer ? pl->createCheckpoint() : nullptr, .route = a.route, .held = a.held};
    }

    void autoRestore(PlayLayer* pl) {
        bool const search = !a.trimming && !a.verifying;
        if (a.trimming) trimNext(); // may switch to verifying, or be done
        if (g.mode != Mode::Auto) return;
        Node start;
        if (search) {
            if (a.explorer.layers.empty()) {
                bool isNew;
                *a.explorer.reach(a.rng, 0, 0, 0, 0, isNew) = {};
            }
            a.explorer.runUp = std::min(160, (autoStats.tries - a.progressTry) / 12); // a dead end is often decided seconds earlier
            auto& spot = a.explorer.pick(a.rng);
            a.best.clear();
            a.route = spot.route;
            std::vector<Leg const*> legs;
            for (auto l = spot.route.get(); l; l = l->before.get()) legs.push_back(l);
            for (auto l = legs.rbegin(); l != legs.rend(); ++l) a.best.insert(a.best.end(), (*l)->inputs.begin(), (*l)->inputs.end());
            a.routed = a.started = a.best.size();
            a.path.clear();
            for (size_t i = std::min<size_t>(legs.size(), 40); i-- > 0;) a.path.insert(a.path.end(), legs[i]->path.begin(), legs[i]->path.end()); // enough to fill the screen
            a.pathed = a.path.size();
            a.tail = spot.tail;
            a.plans = spot.plans;
            a.best.insert(a.best.end(), a.tail->inputs.begin(), a.tail->inputs.end());
            start = {spot.cp, 0, a.routed, spot.held};
        }
        else a.path.clear(), start = *std::prev(std::upper_bound(a.nodes.begin(), a.nodes.end(), a.trimming ? a.trimFrom : a.cut, [](int f, auto& n) { return f < n.frame; }));
        auto& n = start;
        pl->m_checkpointArray->removeAllObjects();
        pl->m_isPracticeMode = n.cp != nullptr;
        if (n.cp) pl->m_checkpointArray->addObject(n.cp);
        a.verifying ? pl->resetLevel() : quickReset(pl);
        g.macro.inputs.assign(a.best.begin(), a.best.begin() + n.inputs);
        a.held = n.held;
        a.novelAt = g.frame;
        if (search) {
            a.cut = g.frame;
            if (a.rng() % 2) a.cut = pickCut(a.rng, g.frame, a.tail->death);
            else {
                a.best.resize(a.routed);
                if (a.rng() % 2) a.cut += static_cast<int>(std::pow(g.tps, std::uniform_real_distribution<>(0, 1)(a.rng))); // doing nothing for up to a second is a choice too
            }
        }
#ifdef GENIE_SELFTEST
        // .seed=<search.txt from before> + .seedx=<x>: start right before a wall
        static auto const seed = Mod::get()->getLaunchArgument("seed");
        if (search && seed && autoStats.tries == 0) {
            std::ifstream in(*seed);
            for (std::string line; std::getline(in, line);) if (int frame, down; std::sscanf(line.c_str(), "m %d %d", &frame, &down) == 2) a.redo.push_back({frame, 1, false, down != 0});
        }
#endif
        if (search && !a.redo.empty()) {
            a.best = std::exchange(a.redo, {});
            a.cut = a.best.back().frame;
        }
        a.planning = search && players() == 1 && a.rng() % 4;
        a.planner.running = false;
        a.script = {{}, a.cut};
        if (a.cut > g.frame) a.plans = nullptr;
        else if (a.planning && a.plans && !a.plans->empty()) {
            a.script = std::move(a.plans->back());
            a.plans->pop_back();
        }
        a.fresh.clear();
        a.trail.clear();
        a.spread = 1;
        a.trailStart = (g.frame + traceStep() - 1) / traceStep();
        a.died = a.completed = a.restore = a.converged = false;
        int const lead = a.rng() % players();
        for (int p = 0; p < players(); p++) a.plan[p].begin(a.rng, a.cut, g.tps, p == lead);
    }

    // == platformer

    void walkBegin(PlayLayer* pl) {
        a.walk = std::make_unique<Walk>();
        auto& w = *a.walk;
        using T = GameObjectType;
        std::set<int> groups;
        float right = 0, top = 300, left = 0, bottom = 90;
        for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) {
            auto const e = typeinfo_cast<EffectGameObject*>(o);
            if (e) switch (o->m_objectID) { case 1611: case 1811: case 3619: case 3620: w.items.insert({e->m_itemID, e->m_itemID2}); } // count, instant count, item edit and compare
            if (e && o->m_objectID != 1006 && o->m_objectID != 1007 && o->m_objectID != 899) groups.insert(e->m_targetGroupID); // pulse, alpha and color only change looks
            if (o->m_objectType == T::Decoration || (e && !e->m_isTouchTriggered && o->m_objectID != 3600)) continue;
            auto const at = o->getPosition();
            right = std::max(right, at.x), top = std::max(top, at.y), left = std::min(left, at.x), bottom = std::min(bottom, at.y);
        }
        groups.erase(0);
        // what goes on and off all the time by itself is no news
        std::map<int, std::set<int>> spawns, toggles;
        for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) if (int const id = o->m_objectID; id == 1268 || id == 1912 || id == 2068 || id == 3607 || id == 1049) for (int i = 0; i < o->m_groupCount; i++) {
            auto& to = (id == 1049 ? toggles : spawns)[(*o->m_groups)[i]];
            to.insert(static_cast<EffectGameObject*>(o)->m_targetGroupID);
            if (auto const random = typeinfo_cast<ChanceTriggerGameObject*>(o)) for (auto& it : random->m_chanceObjects) to.insert(it.m_groupID);
        }
        for (auto& [begin, _] : spawns) {
            std::set<int> been;
            std::vector<int> open{begin};
            bool loops = false;
            while (!open.empty()) {
                int const at = open.back();
                open.pop_back();
                if (auto const it = spawns.find(at); it != spawns.end()) for (int const to : it->second) { loops |= to == begin; if (been.insert(to).second) open.push_back(to); }
            }
            if (loops) for (int const at : been) if (auto const it = toggles.find(at); it != toggles.end()) for (int const id : it->second) groups.erase(id);
        }
        for (int const id : groups) if (auto const all = pl->getGroup(id)) // only looks do not matter
            for (auto o : CCArrayExt<GameObject*>(all)) if (o->m_objectType != T::Decoration) { w.groups.push_back(id); break; }
        w.flow.size(left, bottom, right, top);
        auto const changes = [&](GameObject* o) { for (int i = 0; i < o->m_groupCount; i++) if (groups.contains((*o->m_groups)[i])) return true; return false; };
        std::vector<std::pair<float, float>> goals;
        std::set<int> moving;
        for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) switch (o->m_objectID) {
            case 901: case 1346: case 1347: case 1814: case 2067: case 3006: case 3007: case 3008: case 3016: case 1585: // move, rotate, follow, scale and the area ones
                moving.insert(static_cast<EffectGameObject*>(o)->m_targetGroupID);
        }
        for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (o->m_objectType != T::Decoration) for (int i = 0; i < o->m_groupCount; i++) if (moving.erase((*o->m_groups)[i])) { // shortcut: only the first object of a group. until lifts are wider than what is near
                w.movers.push_back({o, {}});
                break;
            }
            auto const& b = o->getObjectRect();
            auto const t = o->m_objectType;
            // doors and lifts may be somewhere else later. spikes are smaller than their square, but it should rather go around them
            if (t == T::Solid) w.flow.fill(b.getMinX(), b.getMinY(), b.getMaxX(), b.getMaxY(), changes(o) ? 4 : 0);
            else if (t == T::Hazard || t == T::AnimatedHazard) w.flow.fill(b.getMinX() - 5, b.getMinY() - 5, b.getMaxX() + 5, b.getMaxY() + 5, 12);
            else if (o->m_objectID == 3600) goals.emplace_back(o->getPositionX(), o->getPositionY());
            else if (t == T::TeleportPortal || t == T::TeleportOrb) {
                GameObject* to = nullptr;
                if (t == T::TeleportPortal) to = static_cast<TeleportPortalObject*>(o)->m_orangePortal;
                if (!to) if (auto const group = pl->getGroup(static_cast<EffectGameObject*>(o)->m_targetGroupID); group && group->count()) to = static_cast<GameObject*>(group->objectAtIndex(0));
                if (to) w.flow.link(o->getPositionX(), o->getPositionY(), to->getPositionX(), to->getPositionY());
            }
        }
        w.flow.fill(-1e6f, -1e6f, 1e6f, 90, bottom < 60 ? 8 : 0); // the ground, some levels go below it
        if (goals.empty()) for (float y = 105; y < top + 60; y += 30) goals.emplace_back(right + 60, y); // something else ends it, most likely at the right
        w.flow.solve(goals);
        for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) if (auto const e = typeinfo_cast<EffectGameObject*>(o)) {
            bool const collects = o->m_objectType == T::Collectible;
            if (!collects && o->m_objectType != T::CustomRing && !e->m_isTouchTriggered) continue;
            bool matters = w.items.contains(Recorder::counts(pl, o).first);
            if (!matters && (!collects || e->m_collectibleIsToggleTrigger) && o->m_objectID != 901) matters = !Recorder::changes(pl, e->m_targetGroupID, o->m_objectID == 1268 || e->m_activateGroup).empty();
            if (!matters && o->m_objectID == 901) matters = moving.contains(e->m_targetGroupID) || std::any_of(w.movers.begin(), w.movers.end(), [&](auto& m) { return m.object->belongsToGroup(e->m_targetGroupID); });
            if (matters) w.wishes.push_back(e);
        }
        std::map<int, float> known;
        for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) if (auto const e = typeinfo_cast<EffectGameObject*>(o); e && (o->m_objectType == T::Collectible || o->m_objectType == T::CustomRing || e->m_isTouchTriggered)) {
            float takes = o->m_objectID == 901 ? e->m_duration : lasts(pl, e->m_targetGroupID, e->m_spawnOrdered, known) + (o->m_objectID == 1268 ? std::max(0.f, static_cast<SpawnTriggerGameObject*>(e)->m_spawnDelay) : 0);
            if (takes > 1) w.buttons.push_back({e, static_cast<int>(std::min(takes, 180.f) * g.tps)});
        }
        w.toWish = w.flow;
        walkWishes();
        log::info("walk: {} groups, {} items, {} things that move, {} keys and buttons, {} that take a while", w.groups.size(), w.items.size(), w.movers.size(), w.wishes.size(), w.buttons.size());
    }
    // seconds until the last thing that a group of triggers moves or switches is done
    static float lasts(GJBaseGameLayer* pl, int group, bool ordered, std::map<int, float>& known) {
        if (group <= 0) return 0;
        if (auto const it = known.find(group); it != known.end()) return it->second;
        known[group] = 0; // while it is looked at: loops
        auto const all = pl->getGroup(group);
        if (!all) return 0;
        float first = 1e9f, most = 0;
        for (auto o : CCArrayExt<GameObject*>(all)) if (typeinfo_cast<EffectGameObject*>(o)) first = std::min(first, o->getPositionX());
        auto const touches = [&](int id) { for (auto o : CCArrayExt<GameObject*>(pl->getGroup(id))) if (o->m_objectType != GameObjectType::Decoration) return true; return false; };
        for (auto o : CCArrayExt<GameObject*>(all)) if (auto const e = typeinfo_cast<EffectGameObject*>(o); e && e->m_isSpawnTriggered) {
            float const at = ordered ? (o->getPositionX() - first) / 311.58f : 0; // shortcut: at normal speed, it only has to know about how long
            switch (o->m_objectID) {
                case 1268: most = std::max(most, at + std::max(0.f, static_cast<SpawnTriggerGameObject*>(e)->m_spawnDelay) + lasts(pl, e->m_targetGroupID, e->m_spawnOrdered, known)); break;
                case 1912: case 2068: if (auto const c = typeinfo_cast<ChanceTriggerGameObject*>(o)) for (auto& it : c->m_chanceObjects) most = std::max(most, at + lasts(pl, it.m_groupID, false, known)); break;
                case 1049: if (touches(e->m_targetGroupID)) most = std::max(most, at); break;
                case 901: case 1346: case 1347: case 1814: case 2067: case 3006: case 3007: case 3008: case 3016: if (touches(e->m_targetGroupID)) most = std::max(most, at + std::max(0.f, e->m_duration)); break;
                case 3600: most = std::max(most, at);
            }
        }
        return known[group] = most;
    }
    void walkWishes() {
        auto& w = *a.walk;
        std::vector<std::pair<float, float>> goals;
        for (auto o : w.wishes) goals.emplace_back(o->getPositionX(), o->getPositionY());
        w.toWish.solve(goals);
        w.all.nearest = walk::Flow::kNone, w.all.nearer = w.all.tries;
        for (auto& c : w.all.cells) if (auto const cp = static_cast<GenieCheckpoint*>(c.state.cp.data())) {
            auto const at = cp->m_player1Checkpoint->m_position;
            c.wish = w.toWish.from(at.x, at.y), w.all.nearest = std::min(w.all.nearest, c.wish);
        }
    }

    // what is different in the level now: keys, coins, doors
    uint64_t worldNow() {
        uint64_t hash = 0;
        for (auto& [id, n] : m_effectManager->m_itemCountMap) if (n && a.walk->items.contains(id)) hash += (static_cast<uint64_t>(id) << 32 ^ static_cast<uint32_t>(n)) * 0x9E3779B97F4A7C15ull;
#ifdef GENIE_SELFTEST
        a.walk->saves++;
        for (int const id : a.walk->groups) if (!m_effectManager->isGroupEnabled(id)) a.walk->offs[id]++;
        for (auto& [id, n] : m_effectManager->m_itemCountMap) if (n && a.walk->items.contains(id)) a.walk->offs[-id * 100000 - n]++;
#endif
        for (int const id : a.walk->groups) if (!m_effectManager->isGroupEnabled(id)) hash += static_cast<uint64_t>(id + 77777) * 0xC2B2AE3D27D4EB4Full;
        return hash;
    }

    static CCPoint physical(GameObject* o) { return {static_cast<float>(o->m_positionX), static_cast<float>(o->m_positionY)}; } // the node only moves when it is drawn

    // did somebody set off something that takes a while, or is it over
    void walkWatch() {
        auto& w = *a.walk;
        for (auto& b : w.buttons) if (!std::exchange(b.done, b.object->m_activatedByPlayer1 || b.object->m_activatedByPlayer2) && b.done && g.frame + b.takes > w.due) w.due = g.frame + b.takes, w.by = static_cast<int>(&b - w.buttons.data());
        if (w.by >= 0 && g.frame >= w.due) {
            if (!std::exchange(w.buttons[w.by].over, true)) {
                w.all.holds = 0;
                for (auto& c : w.all.cells) { if (c.state.by == w.by) c.due = 0; w.all.holds += c.due > c.frame; }
            }
            w.past += static_cast<uint64_t>(w.by + 1) * 0xD6E8FEB86659FD93ull, w.by = -1;
        }
    }

    void walkSave(PlayLayer* pl) {
        auto& w = *a.walk;
        auto cut = [](double v, double size) { return static_cast<uint64_t>(static_cast<int64_t>(std::floor(v / size))) & 0xffff; };
        auto mix = [](uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001B3ull ^ h >> 29; };
        int const detail = w.all.detail();
        walkWatch();
        uint64_t const world = worldNow() + w.past;
        uint64_t place = mix(14695981039346656037ull, world), key = 0;
        for (auto p : {m_player1, m_player2}) {
            if (!p || (p == m_player2 && !m_gameState.m_isDualMode)) break;
            place = mix(mix(mix(place, cut(p->m_position.x, 30)), cut(p->m_position.y, 30)), static_cast<uint64_t>(p->getActiveMode()) << 2 | p->m_isUpsideDown << 1 | (p->m_vehicleSize != 1.f));
            double const vx = p->m_platformerXVelocity, vy = p->m_yVelocity;
            auto const sign = [](double v) { return v > 1 ? 2ull : v < -1 ? 0ull : 1ull; };
            key = mix(key, detail > 0 ? cut(vx, detail > 1 ? 1.5 : 3) << 16 | cut(vy, detail > 1 ? 3 : 7) : sign(vx) << 16 | sign(vy));
            if (detail > 1) key = mix(key, cut(p->m_position.x, 10) << 16 | cut(p->m_position.y, 10));
        }
        Walk::Mover* close = nullptr;
        float least = 700; // about what somebody sees
        for (auto& m : w.movers) if (float const d = m_player1->m_position.getDistance(physical(m.object)); d < least) least = d, close = &m;
        bool const holds = w.by >= 0;
        if (holds) place = mix(place, g.frame / static_cast<int>(g.tps)); // later is further then
        w.waits = close || holds;
        if (close && least < 100) { // on a lift: which way it goes
            auto const by = physical(close->object) - close->was;
            place = mix(place, (by.x > .1f ? 2 : by.x < -.1f) * 3 + (by.y > .1f ? 2 : by.y < -.1f));
        }
        for (auto& m : w.movers) m.was = physical(m.object);
        if (detail > 2) key = mix(key, g.frame / static_cast<int>(g.tps / 2)); // things that move are somewhere else then
        auto const at = m_player1->m_position;
        float const away = w.flow.from(at.x, at.y);
        if (g.frame == 0) w.whole = std::max(1.f, away < walk::Flow::kNone ? away : 1.f);
        float const before = w.all.best;
        size_t const known = w.all.cells.size();
        uint64_t const area = mix(mix(7, cut(at.x, 60)), cut(at.y, 60));
        if (std::erase_if(w.wishes, [](auto o) { return o->m_activatedByPlayer1 || o->m_activatedByPlayer2 || (o->m_objectType == GameObjectType::Collectible && o->m_isDisabled); })) walkWishes(); // and it is still alive
        auto spot = w.all.reach(mix(place, key), place, area, world, away, g.frame, w.wishes.empty() ? walk::Flow::kNone : w.toWish.from(at.x, at.y), holds && !w.buttons[w.by].over ? w.due : 0);
        if (w.all.best < before && g.frame) {
            autoStats.best = std::clamp(100 * (1 - w.all.best / w.whole), autoStats.best, 99.9f);
            a.furthest = camera();
            a.gold = a.path;
            a.improved = true;
        }
        if (!spot) return;
        if (w.all.cells.size() > known) w.newAt = g.frame;
        auto& in = g.macro.inputs;
        a.pathed = std::min(a.pathed, a.path.size());
        a.route = std::make_shared<Leg const>(a.route, std::vector<Input>(in.begin() + a.routed, in.end()), std::vector<Dot>(a.path.begin() + a.pathed, a.path.end()));
        a.routed = in.size();
        a.pathed = a.path.size();
        *spot = {g.frame ? pl->createCheckpoint() : nullptr, a.route, a.held, w.ran, w.due, w.by, w.past};
        if (w.all.cells.size() % 64 == 0) {
            if (!a.memoryAtStart) a.memoryAtStart = memoryUsed();
            if (memoryUsed() > a.memoryAtStart + (static_cast<size_t>(g.autoMemory) << 20)) w.all.max = std::clamp<size_t>(w.all.cells.size(), 200, w.all.max);
        }
    }

    void walkRestore(PlayLayer* pl) {
        auto& w = *a.walk;
        Walk::Place from;
        if (!w.all.cells.empty()) from = w.all.pick(a.rng).state;
        pl->m_checkpointArray->removeAllObjects();
        pl->m_isPracticeMode = from.cp != nullptr;
        if (from.cp) pl->m_checkpointArray->addObject(from.cp);
        quickReset(pl);
        auto& in = g.macro.inputs;
        in.clear();
        a.path.clear();
        std::vector<Leg const*> legs;
        for (auto l = from.route.get(); l; l = l->before.get()) legs.push_back(l);
        for (auto l = legs.rbegin(); l != legs.rend(); ++l) in.insert(in.end(), (*l)->inputs.begin(), (*l)->inputs.end());
        for (size_t i = std::min<size_t>(legs.size(), 400); i-- > 0;) a.path.insert(a.path.end(), legs[i]->path.begin(), legs[i]->path.end());
        a.route = from.route;
        a.routed = in.size();
        a.pathed = a.path.size();
        a.held = from.held;
        w.ran = from.ran;
        w.due = from.due, w.by = from.by, w.past = from.past;
        for (auto& b : w.buttons) b.done = b.object->m_activatedByPlayer1 || b.object->m_activatedByPlayer2;
        for (int p = 0; p < 2; p++) w.legs[p] = {w.ran[p], a.held[p]};
        a.cut = w.newAt = g.frame;
        a.died = a.completed = a.restore = a.planning = false;
        for (auto& m : w.movers) m.was = physical(m.object);
        if (w.all.cells.empty()) walkSave(pl);
    }

    void walkPress(int f) {
        auto& w = *a.walk;
        for (int p = 0; p < players(); p++) {
            auto const player = p ? m_player2 : m_player1;
            if (!player) break;
            auto& l = w.legs[p];
            l.next(a.rng, f, f >= l.dirUntil ? (w.all.wishing ? w.toWish : w.flow).way(player->m_position.x, player->m_position.y) : 0, player->isFlying(), w.waits, g.tps / 240);
            if (l.dir != w.ran[p]) {
                if (w.ran[p]) autoPress({f, w.ran[p] < 0 ? 2 : 3, p == 1, false});
                if (l.dir) autoPress({f, l.dir < 0 ? 2 : 3, p == 1, true});
                w.ran[p] = l.dir;
            }
            if (l.jump != a.held[p]) autoPress({f, 1, p == 1, l.jump});
        }
    }

    void walkFrame(PlayLayer* pl, std::chrono::steady_clock::time_point end) {
        if (!a.walk) walkBegin(pl);
        auto& w = *a.walk;
        int const step = std::max(1, static_cast<int>(g.tps / 10)); // every call into the game costs as much as 20 ticks
        do {
            using clock = std::chrono::steady_clock;
            auto spent = [t = clock::now()](double& ms) mutable { auto const now = clock::now(); ms += std::chrono::duration<double, std::milli>(now - std::exchange(t, now)).count(); };
            if (a.restore) walkRestore(pl), spent(autoStats.restoreMs);
            int const before = g.frame;
            runTicks(step - g.frame % step);
            spent(autoStats.tickMs);
            autoStats.ticks += g.frame - before;
            autoStats.planTicks += g.frame - before;
            if (a.completed && !a.died) {
                log::info("walk: at the end after {} tries, tick {}, {} places", autoStats.tries, g.frame, w.all.cells.size());
                autoStats.best = 100;
                a.gold = a.path;
                return autoFinish(pl);
            }
            if (!a.died) walkSave(pl);
            spent(autoStats.saveMs);
            if (a.died || g.frame > std::max(w.newAt, w.legs[0].waited) + 1.5 * g.tps) autoStats.tries++, a.restore = true;
        } while (g.mode == Mode::Auto && std::chrono::steady_clock::now() < end);
    }

    // it did not survive from 0%: only what really happened there counts
    void walkAgain() {
        auto& w = *a.walk;
        auto const max = w.all.max;
        w.all = {};
        w.all.max = max;
        a.route = nullptr;
        a.routed = 0;
        a.verifying = autoStats.verifying = false;
        auto& in = g.macro.inputs;
        a.fresh.insert(a.fresh.begin(), Node{});
        for (auto& n : a.fresh) {
            if (n.frame >= a.deathTick) break;
            a.route = std::make_shared<Leg const>(a.route, std::vector<Input>(in.begin() + a.routed, in.begin() + n.inputs), std::vector<Dot>{});
            a.routed = n.inputs;
            std::array<int, 2> ran{};
            for (size_t i = 0; i < n.inputs; i++) if (in[i].button != 1) ran[in[i].p2] = in[i].down ? in[i].button == 2 ? -1 : 1 : 0;
            float away = w.whole;
            if (n.cp) {
                auto const at = static_cast<GenieCheckpoint*>(n.cp.data())->m_player1Checkpoint->m_position;
                away = w.flow.from(at.x, at.y);
            }
            if (auto spot = w.all.reach(n.frame + 1, n.frame + 1, 0, 0, away, n.frame)) {
                auto const it = w.waited.find(n.frame);
                auto const wait = it != w.waited.end() ? it->second : Walk::Wait{0, -1, 0};
                *spot = {n.cp, a.route, n.held, ran, wait.due, wait.by, wait.past};
            }
        }
    }

    static int searchSpacing() { return std::clamp(static_cast<int>(g.tps / 10), 8, 1500); }

    void autoDeath() {
        if (a.planning && !a.trimming && !a.verifying && a.died && g.frame >= a.cut && a.expected) autoStats.planWrong++;
        autoStats.tries++;
        a.restore = true;
        if (a.trimming) {
            if (a.trimSize > (a.merging ? 2 : 1)) a.trimSize /= 2;
            else a.trimAt++;
            return;
        }
        if (a.verifying && !a.verified.empty()) { // last pass doesnt survive from 0%, but the macro before it does
            log::info("shortened macro died from 0% at tick {}, x {:.0f} y {:.0f}, object {}", a.deathTick, a.deathX, a.deathY, a.killer);
            if (a.exact || a.finishNow) return autoDone();
            a.exact = true;
            a.best = a.verified; // once more, for its states
            return;
        }
        if (a.shortenOnly) {
            autoStats.result = fmt::format("The macro dies at {:.1f}%, so it cannot be shortened", static_cast<PlayLayer*>(static_cast<GJBaseGameLayer*>(this))->getCurrentPercent());
            g.macro.inputs = a.best;
            return setMode(Mode::Off);
        }
        if (a.verifying && a.walk) return walkAgain();
        if (a.verifying) { // what really happens from 0% replaces everything
            a.explorer = {};
            a.route = nullptr;
            a.routed = 0;
            a.fresh.insert(a.fresh.begin(), Node{});
            for (auto& n : a.fresh) {
                if (n.frame >= a.deathTick) break;
                auto& in = g.macro.inputs;
                a.route = std::make_shared<Leg const>(a.route, std::vector<Input>(in.begin() + a.routed, in.begin() + n.inputs), std::vector<Dot>{});
                a.routed = n.inputs;
                bool isNew;
                if (auto spot = a.explorer.reach(a.rng, n.frame / searchSpacing(), 0, 0, 0, isNew)) *spot = {.cp = n.cp, .route = a.route, .held = n.held};
            }
            a.verifying = autoStats.verifying = false;
        }
        else if (a.died && a.deathTick >= a.tail->death) *a.tail = {{g.macro.inputs.begin() + a.started, g.macro.inputs.end()}, a.deathTick};
        autoStats.lookback = a.explorer.lookback * searchSpacing() / g.tps;
        if (autoStats.tries % 50 == 1) autoStats.lastDeath = fmt::format("x {:.0f} y {:.0f}, object {}", a.deathX, a.deathY, a.killer);

        // some jumps just dont exist at this tps. raising it means almost starting over, so wait longer every time
        bool const hopeless = players() == 1 ? autoStats.planTicks - a.progressTicks > 10e6 * std::pow(g.tps / 240, 2) : a.explorer.sweeps >= 3 && autoStats.tries - a.progressTry > 40000;
        if (hopeless && g.autoTps && g.tps < 100000) {
            double const before = g.tps;
            g.tps = std::min(100000., before * 2);
            g.macro.tps = g.tps;
            g.tpsReason = fmt::format("the Pathfinder was stuck, raised to {:.0f}", g.tps);
            auto redo = std::move(a.furthestInputs);
            for (auto& i : redo) i.frame = static_cast<int>(i.frame * (g.tps / before));
            int const until = redo.empty() ? 0 : redo.back().frame - static_cast<int>(8 * g.tps); // not into the same dead end
            std::erase_if(redo, [&](auto& i) { return i.frame > until; });
            a = AutoBot{};
            a.redo = std::move(redo);
            a.progressTry = autoStats.tries;
            a.progressTicks = autoStats.planTicks;
            autoStats.best = 0;
        }
    }

    void autoSave(PlayLayer* pl) {
        if (a.verifying && a.walk) {
            auto& w = *a.walk;
            if (w.waited.empty() || w.waited.rbegin()->first > g.frame) w.waited.clear(), w.due = 0, w.by = -1, w.past = 0;
            walkWatch();
            w.waited[g.frame] = {w.due, w.by, w.past};
        }
        if (auto cp = pl->createCheckpoint()) a.fresh.push_back({cp, g.frame, g.macro.inputs.size(), a.held});
    }

    // picks what the next try goes without
    void trimNext() {
        if (a.finishNow || a.trimAt + 2 > a.base.size()) { // end of a pass: check it from 0%
            a.trimAt = 0;
            a.merging = !a.merging;
            bool const changed = a.passDropped > 0;
            if (!changed && a.lastDropped == 0) { // neither kind of pass finds more
                a.finishNow |= a.thorough;
                a.thorough = true;
            }
            a.lastDropped = std::exchange(a.passDropped, 0);
            if (a.finishNow && !changed && a.base == a.verified) return autoDone();
            if (!changed && !a.finishNow) return trimNext();
            a.trimming = autoStats.trimming = false;
            a.verifying = autoStats.verifying = true;
            a.best = a.base;
            a.cut = Schedule::kNever;
            a.nodes.resize(1);
            return;
        }
        bool const p2 = a.base[a.trimAt].p2;
        int const button = a.base[a.trimAt].button;
        std::vector<Input> flips;
        size_t left = a.trimSize * 2;
        size_t const ahead = std::count_if(a.base.begin() + a.trimAt, a.base.end(), [&](auto& i) { return i.p2 == p2 && i.button == button; });
        if (ahead < left) left = a.merging ? 4 : 2;
        if (ahead < left) { // one hold cannot be merged
            a.trimAt++;
            return trimNext();
        }
        a.best.clear();
        for (size_t i = 0; i < a.base.size(); i++) {
            if (i >= a.trimAt && flips.size() < left && a.base[i].p2 == p2 && a.base[i].button == button) flips.push_back(a.base[i]);
            else a.best.push_back(a.base[i]);
        }
        a.trimFrom = flips.front().frame;
        a.trimTo = flips.back().frame;
        a.dropped = flips.size();
        if (a.merging) {
            for (auto& i : mergeHolds(flips)) a.best.insert(std::upper_bound(a.best.begin(), a.best.end(), i, [](auto& x, auto& y) { return x.frame < y.frame; }), i);
            a.dropped -= 2;
        }
        a.cut = Schedule::kNever;
        autoStats.trimAt = a.trimAt;
        autoStats.inputs = a.base.size();
    }

    // still alive without those, so thats the new one
    void trimAccept() {
        size_t const end = a.converged ? a.convergedAt / traceStep() : a.trailStart + a.trail.size();
        if (!a.converged) a.trace.resize(end);
        std::copy_n(a.trail.begin(), end - a.trailStart, a.trace.begin() + a.trailStart);
        std::erase_if(a.nodes, [&](auto& n) { return n.frame > a.trimFrom && (!a.converged || n.frame < a.convergedAt); });
        for (auto& n : a.nodes) if (n.frame > a.trimFrom) n.inputs -= a.dropped;
        if (!a.converged) {
            a.nodes.insert(a.nodes.end(), a.fresh.begin(), a.fresh.end());
            std::stable_sort(a.nodes.begin(), a.nodes.end(), [](auto& x, auto& y) { return x.frame < y.frame; });
        }
        halve(a.nodes);
        a.base = a.best;
        a.passDropped += a.dropped;
        a.trimSize = std::min<size_t>(32, a.trimSize * 2);
        a.restore = true;
    }

    void autoDone() {
        g.macro.inputs = a.verified;
        g.macro.path = a.verifiedPath;
        autoStats.result = fmt::format("Done: {} inputs at {:.0f} TPS, verified from 0%{}", g.macro.inputs.size(), g.tps,
            a.firstSize > a.verified.size() ? fmt::format(" (first route had {})", a.firstSize) : "");
        auto const popup = fmt::format("Done in {:.0f} seconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - autoStats.began).count());
        log::info("pathfinder: {}, {} ({} tries)", popup, autoStats.result, autoStats.tries);
        Notification::create(popup, NotificationIcon::Success)->show();
        setMode(Mode::Play);
    }

    void autoFinish(PlayLayer* pl) {
        if (a.trimming) return trimAccept();
        if (a.verifying) {
            a.gold = a.path;
            a.verified = a.base = g.macro.inputs;
            a.verifiedPath = g.macro.path;
            if (!a.firstSize) a.firstSize = a.verified.size();
            if (a.finishNow || (!g.autoShorten && !a.shortenOnly)) return autoDone();
            a.trace = a.trail;
            a.nodes.resize(1);
            a.nodes.insert(a.nodes.end(), a.fresh.begin(), a.fresh.end());
            a.verifying = autoStats.verifying = false;
            a.trimming = autoStats.trimming = a.restore = true;
            return;
        }
        if (++a.verifyRounds > 50) {
            autoStats.result = "Found a route, but it would not replay cleanly from 0%";
            Notification::create(autoStats.result, NotificationIcon::Warning)->show();
            return setMode(Mode::Off);
        }
        // savestates arent perfect, so it only counts if it survives from 0%. if not, continue from where it died
        a.best = g.macro.inputs;
        a.nodes.resize(1);
        a.cut = Schedule::kNever;
        a.restore = a.verifying = autoStats.verifying = true;
    }

    // is the player where the sim says it is? if not were just scouting from here
    void pilotTick() {
        auto& p = a.pilot;
        int const t = g.frame, sub = a.tape.w.sub;
        if (t % sub && !a.died) return; // between two frames
        bool const over = t >= static_cast<int>(p.route.size()) + p.beyond;
        auto const at = a.tape.at(m_player1);
        auto other = [&](PlayerObject* player, int i) { auto const at = a.tape.at(player); return std::abs(p.want[t][i] - at.x) > .05f || std::abs(p.want[t][i + 1] - at.y) > .05f; };
        p.second = false;
#ifdef GENIE_SELFTEST
        if (static int told = -1; t < static_cast<int>(p.want.size()) && told != autoStats.tries) for (auto [player, i] : {std::pair{m_player1, 0}, {m_player2, 3}}) // where it begins to be different
            if (player && (i == 0 || m_gameState.m_isDualMode)) if (float const y = a.tape.at(player).y - p.want[t][i + 1], x = a.tape.at(player).x - p.want[t][i]; std::abs(y) > .004f || std::abs(x) > .004f)
                log::info("pilot: player {} starts to be different at tick {}, x {:.3f} ({:+.4f}) y {:.4f} ({:+.4f})", i ? 2 : 1, t, player->getPositionX(), x, player->getPositionY(), y), told = autoStats.tries;
#endif
        bool const off = t < static_cast<int>(p.want.size()) && (other(m_player1, 0) || (m_gameState.m_isDualMode && (p.second = other(m_player2, 3))));
        if (a.died || over || off) {
            p.lost = t;
            p.died = a.died;
            if (a.died) p.mines.push_back({t / sub, a.killed.x, a.killed.y, a.killedV, a.killedSecond});
            a.scouting = true;
            p.flown = std::min(p.flown, t);
            if (auto two = m_gameState.m_isDualMode ? m_player2 : nullptr) log::info("pilot: second at x {:.2f} y {:.2f}{}", two->getPositionX(), two->getPositionY(), a.died ? a.killedSecond ? ", it died" : ", the first died" : "");
            log::info("pilot: {} at tick {}, x {:.1f} y {:.2f}{}", a.died ? "died" : off ? "elsewhere" : "end of the route", t, at.x, at.y, off ? fmt::format(", expected y {:.2f}", p.want[t][1 + 3 * p.second]) : a.died ? fmt::format(", object {}", a.killer) : "");
        }
        if (t % sub == 0 && ((p.lost >= 0 && !p.died) || t % (8 * sub) == 0)) {
            auto& s = p.real.emplace(t, a.tape.state(true)).first->second;
            s.frame = s.frame2 = t / sub;
            if (t > 0 && t <= static_cast<int>(p.route.size())) s.hold = p.route[t - 1] & 3; // the games own value is wrong for player 2 sometimes
        }
    }

    // what a tick of the route does to the buttons, see sim::State::hold and Sim::kAgain
    static std::vector<Input> clicksAt(int f, uint8_t hold, std::array<bool, 2> const& held) {
        std::vector<Input> out;
        for (int p = 0; p < 2; p++) {
            bool const down = hold >> p & 1;
            for (int n = (down != held[p]) + 2 * sim::Sim::extra(hold, p); n-- > 0;) out.push_back({f, 1, p == 1, down != (n % 2 != 0)});
        }
        return out;
    }

    void pilotFly(PlayLayer* pl) {
        auto& p = a.pilot;
        if (!a.planner.scanned) planScan();
        pl->m_checkpointArray->removeAllObjects();
        pl->m_isPracticeMode = false;
        quickReset(pl);
        g.macro.inputs.clear();
        a.held = {};
        a.path.clear();
        a.best.clear();
        a.died = a.completed = a.restore = a.converged = a.scouting = a.planning = false;
        a.nextPortal[0] = a.nextPortal[1] = 0;
        a.scoutY = a.scoutX = 0;
        a.tape.begin(this, g.frame);
        a.taping = true;
        if (p.world) a.tape.like(*p.world);
        p.real.clear();
        p.touched.clear();
        p.lost = -1;
        p.x = 0, p.moved = 0, p.flightSeconds = 0;
        p.phase = Pilot::Fly;
        autoStats.ahead = -1;
        autoStats.tries++;
    }

    static void solverThread() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); // the picture stays smooth
        // windows runs those on slow cores at a low clock when you click into another window
        THREAD_POWER_THROTTLING_STATE full{THREAD_POWER_THROTTLING_CURRENT_VERSION, THREAD_POWER_THROTTLING_EXECUTION_SPEED, 0};
        SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &full, sizeof full);
    }
    void pilotThink() {
        auto& p = a.pilot;
        auto it = std::prev(p.real.upper_bound(std::max(0, p.lost - p.back)));
#ifdef GENIE_SELFTEST
        if (auto must = Mod::get()->getLaunchArgument("must")) for (char c : *must) p.must[c - '0'] = true;
#endif
        if (!p.sure) for (int g = 0; g < static_cast<int>(p.world->gates.size()); g++) if (!p.must[g] && p.world->final(g)) {
            p.must[g] = p.guessed = true;
            log::info("pilot: gate {} is right in front of the end, so it takes {} clicks on {} orbs", g, p.world->gates[g].need, p.world->gates[g].orbs);
        }
        for (int g = 0; g < static_cast<int>(p.world->gates.size()); g++) if (auto& gate = p.world->gates[g]; (gate.must = p.must[g])) { // back to where it can still be opened
            auto const ahead = p.world->ahead(g);
            while (it != p.real.begin() && it->second.clicks[0][g] + ahead[std::min<size_t>(it->first, ahead.size() - 1)] * gate.each() < gate.need) --it;
        }
        p.from = it->first;
        p.world->mines = p.mines;
        if (p.back > 8 * g.tps && !p.other) p.shuts.clear(); // they may be what is in the way
        if (auto const at = std::prev(p.real.upper_bound(std::max(0, p.lost - p.closed))); p.closed) {
            auto s = std::prev(p.real.upper_bound(std::max(0, p.lost - static_cast<int>(g.tps) / 4)))->second; // the lane of whoever is stuck at the end. further away it is just luck
            s.dead = false;
            int const who = sim::whoEnds(*p.world, s, static_cast<int>(g.tps) / 2);
            p.shuts = {{at->first / p.world->sub, at->second.p[who].y, std::max(1, static_cast<int>(g.tps / p.world->sub / 4)), who}};
            log::info("pilot: closes the lane of player {} at tick {}, y {:.0f}", who + 1, at->first, at->second.p[who].y);
        }
        p.world->shuts = p.shuts;
        p.world->beat = p.beat;
        bool const beats = p.beatBack > 0; // the old plans have the wrong one
        p.world->spots.clear();
        for (auto o : p.visit) {
            auto const r = o->getObjectRect();
            p.world->spots.push_back({r.getMinX(), r.getMinY(), r.getMaxX(), r.getMaxY()});
        }
        sim::Solver::Options o;
        o.any = g.autoAnyRoute, o.shorten = g.autoShorten;
        o.threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 2, 1, 24);
        o.seed = 1 + p.rounds + 100 * p.cycles + p.back + 1000 * p.beatTries; // another way every time
        int const sub = p.world->sub;
        if (!beats && static_cast<int>(p.best.size()) > p.lost + 2 * g.tps) for (size_t t = 0; t < p.best.size(); t += sub) o.guide.push_back(p.best[t]); // it does not end right there
        if (!beats && p.from / sub < static_cast<int>(p.plan.size()) && p.same < 2) o.rest.assign(p.plan.begin() + p.from / sub, p.plan.end());
        if (!beats && p.from < static_cast<int>(p.route.size()) && p.same < 2) {
            o.old.assign(p.route.begin() + p.from, p.route.end());
            for (int i : {0, 1}) if (p.from / sub < static_cast<int>(p.aims[i].size())) o.aims[i].assign(p.aims[i].begin() + p.from / sub, p.aims[i].end());
        }
#ifdef GENIE_SELFTEST
        if (auto file = Mod::get()->getLaunchArgument("old"); file && p.route.empty()) { // the route.txt of an earlier run at the same rate
            std::ifstream in(*file);
            std::array<std::pair<int, bool>, 2> now{}; // clicks in this tick, held after it
            int at = 0;
            auto flush = [&](int to) {
                for (; at < to; at++) {
                    uint8_t hold = 0;
                    for (int i : {0, 1}) {
                        int const more = std::exchange(now[i].first, 0) / 2;
                        hold |= static_cast<uint8_t>((now[i].second | (more & 1) * sim::Sim::kAgain | (more >> 1 & 1) * sim::Sim::kTwice | (more >> 2) * sim::Sim::kFour) << i);
                    }
                    o.old.push_back(hold);
                }
            };
            for (int t, down, second; in.ignore(2) && in >> t >> down >> second; in.ignore()) flush(t), now[second].first++, now[second].second = down;
            flush(at + 1);
        }
#endif
        o.unit = static_cast<float>(g.tps / sub / 240);
        if (sub > 1) o.width = 96; // each of them takes that many times longer
        o.few = !p.hard;
        o.aside = p.back >= 4 * g.tps && !beats; // the usual way first. always looking for others got stuck at 53 % of Carmine Bullet
        o.many = p.raised || p.cycles > 0 || p.back == static_cast<int>(2 * g.tps); // one try for each wall, or when nothing else worked. always was 59 instead of 77 % there
        o.onThread = solverThread;
        auto s = it->second;
        s.dead = false;
        p.solver = std::make_unique<sim::Solver>(p.world, s, o);
        p.asked = p.grew = std::chrono::steady_clock::now();
        p.reach = 0, p.lasted = 0;
        p.phase = Pilot::Think;
    }

    // where these inputs should end up
    void pilotWant(std::vector<uint8_t> const& way) {
        auto& p = a.pilot;
        p.want.resize(p.from);
        sim::State s = std::prev(p.real.upper_bound(p.from))->second;
        s.dead = false;
        for (auto hold : way) {
            p.want.push_back({s.p[0].x, s.p[0].y, static_cast<float>(s.p[0].vy), s.p[1].x, s.p[1].y, static_cast<float>(s.p[1].vy)});
            sim::Sim(*p.world, s).tick(hold);
        }
        if (p.want.size() >= p.best.size()) p.best = p.want;
    }

    // starts over with the rate that the wall needs, 0 = guess one
    void pilotRate(double least) {
        auto& p = a.pilot;
        bool const measured = least > g.tps, lower = least > 0 && least < g.tps;
        double const before = std::exchange(g.tps, least > 0 ? least : nextTps(g.tps));
        float const x = p.solver ? p.solver->reached() : 0;
        int const at = static_cast<int>(x / m_levelLength * 100);
        g.macro.tps = g.tps;
        g.tpsReason = lower ? fmt::format("{:.0f}: the lowest that gets through the whole level", g.tps) : !p.solver ? fmt::format("{:.0f}: what the tightest gaps of the level need", g.tps) : measured ? fmt::format("{:.0f}: enough for the gap at {} %, {:.0f} was too slow", g.tps, at, before) : fmt::format("{:.0f}: stuck at {} % with {:.0f}", g.tps, at, before);
        log::info("pilot: {} TPS now, {}, stuck at x {:.0f}", g.tps, lower ? "lowest" : measured ? "measured" : "guessed", x);
        if (p.solver) pilotWant(p.solver->inputs());
        decltype(p.best) best(static_cast<size_t>(p.best.size() * g.tps / before)); // the way there still shows where to go
        for (size_t t = 0; t < best.size(); t++) best[t] = p.best[std::min(p.best.size() - 1, static_cast<size_t>(t * before / g.tps))];
        long long const ticks = p.ticks;
        bool const settled = lower || p.settled;
        bool const further = x >= p.bestX;
        double const bestTps = further ? before : p.bestTps;
        float const bestX = further ? x : p.bestX;
        p = {};
        if (!lower) p.bestTps = bestTps, p.bestX = bestX;
        p.ticks = p.wasted = ticks, p.settled = settled, p.slow = lower ? 0 : before;
        p.raised = true;
        p.best = std::move(best);
        a.tape = {};
        autoStats.best = 0;
    }

    void pilotEnd(char const* why) {
        auto& p = a.pilot;
        log::info("pilot: {} after {} rounds", why, p.rounds);
        std::vector<Input> redo;
        std::array<bool, 2> held{};
        for (size_t t = 0; t < p.route.size(); t++) for (auto& i : clicksAt(static_cast<int>(t), p.route[t], held)) redo.push_back(i), held[i.p2] = i.down;
        a.redo = std::move(redo);
        p = {};
        p.phase = Pilot::Off;
        a.taping = a.scouting = false;
        a.tape = {};
        a.restore = true;
        autoStats.ahead = -1;
    }

    // closest trigger to flip when its stuck at x
    GameObject* pilotNext(float x) {
        auto& p = a.pilot;
        auto const place = [](GameObject* o) { return o->m_startPosition.x; };
        GameObject* next = nullptr;
        for (auto o : a.planner.switches)
            if (place(o) > x - 1500 && place(o) < x + 100 && (x > p.stuck + 15 || !p.tried.contains(o)) && (!next || std::abs(place(o) - x) < std::abs(place(next) - x))) next = o;
        return next;
    }

    // The next way to close the lane that ends at `lost`. Nobody knows where it began, so guess. False = out of ideas
    bool pilotClose() {
        auto& p = a.pilot;
        auto const sec = [](double s) { return static_cast<int>(s * g.tps); };
        if (!p.closings++) { // right behind the last hard part, so that one doesnt have to be beaten again
            auto const wall = p.walls.lower_bound(p.lost - sec(4));
            auto const it = wall == p.walls.begin() ? p.real.end() : p.real.upper_bound(*std::prev(wall));
            if (it != p.real.end() && it->first < p.lost - sec(3)) {
                p.back = p.lost - it->first;
                p.closed = p.back - std::min(p.back / 2, sec(5));
                return true;
            }
            p.closings++;
        }
        static constexpr int before[] = {2, 6, 18};
        if (p.closings > 4 || p.lost <= sec(before[p.closings - 2])) return false;
        p.closed = sec(before[p.closings - 2]);
        p.back = p.closed + sec(12);
        return true;
    }
    // Before anything else at a wall: maybe it just got there in the wrong part of a tick. That was decided at the last speed change, so go back there and take another one
    // shortcut: only at up to 1000 TPS, where a tick is long enough to matter, until a level at a higher rate gets stuck like that
    bool pilotBeat(std::vector<uint8_t> const& way, int wall) {
        auto& p = a.pilot;
        auto const tps = static_cast<int>(g.tps);
        p.beaten = wall;
        int last = -1, first = 0; // the last change that is not right at the wall, and the first of those shortly before it
        float speed = 0;
        std::optional<sim::State> after, close, wide; // a bit behind the change, 1 s before the wall and 2 s
        auto see = [&](int t, sim::State const& s) {
            if (t > wall - tps) return false;
            if (speed && s.p[0].speed != speed) {
                if (last < 0 || t - last > tps) first = t;
                last = t, after.reset(), wide.reset();
            }
            speed = s.p[0].speed;
            if (last >= 0 && !after && t >= last + tps / 4) after = s;
            close = s, close->dead = false;
            if (after && t <= wall - 2 * tps) wide = close; // 1 s can be too late already
            return true;
        };
        auto it = p.real.begin();
        for (; it != p.real.end() && it->first <= p.from; ++it) if (!see(it->first, it->second)) break;
        auto s = std::prev(p.real.upper_bound(p.from))->second;
        s.dead = false;
        for (int t = 0; t < static_cast<int>(way.size()) && !s.dead; t++) if (sim::Sim(*p.world, s).tick(way[t]); !see(p.from + t + 1, s)) break;
        if (!after || after->frame >= p.world->ticks()) return false;
        auto& frame = p.world->frames[after->frame];
        p.beatStep = static_cast<float>(speed * sim::speedOf(speed).x * p.world->dtOf(frame));
        p.beat = {after->frame, (after->p[0].x - frame.x) / p.beatStep, 255};
        p.beatFrom = std::max(0, first - tps);
        sim::Solver::Options o;
        o.threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 2, 1, 24);
        o.many = true;
        o.onThread = solverThread;
        p.probe = std::make_unique<Probe>();
        p.probe->beats = true;
        p.probe->thread = std::thread([world = p.world, s = *close, wide, until = std::min(wall + tps / 2, p.world->ticks() - 1), o, tps = g.tps, &probe = *p.probe] {
            int const good = sim::offbeat(*world, s, until, tps, o, probe.stop);
            probe.rate = good || !wide ? good : sim::offbeat(*world, *wide, until, tps, o, probe.stop);
        });
        return true;
    }
    // Does it take these groups away from somebody below them (or above), maybe through others that it sets off? 1 yes, -1 the other way, 0 neither
    static int takesAway(GJBaseGameLayer* pl, EffectGameObject* e, std::set<int> const& groups, bool above, std::set<int>& seen) {
        int const target = e->m_targetGroupID;
        if (target <= 0) return 0;
        if (e->m_objectID == 1268) {
            if (!seen.insert(target).second) return 0;
            int all = 0;
            for (auto o : CCArrayExt<GameObject*>(pl->getGroup(target))) if (auto next = typeinfo_cast<EffectGameObject*>(o); next && o->m_isTrigger) {
                int const one = takesAway(pl, next, groups, above, seen);
                if (one < 0) return -1; // the same block can do both
                all |= one;
            }
            return all;
        }
        if (!groups.contains(target)) return 0;
        if (e->m_objectID == 1049) return e->m_activateGroup ? -1 : 1;
        if (e->m_objectID != 901) return Recorder::movesThings(e);
        if (e->m_lockToPlayerX || e->m_lockToPlayerY || e->m_lockToCameraX || e->m_lockToCameraY) return 0;
        auto by = e->m_moveOffset;
        if (e->m_useMoveTarget) { // to where another group is
            auto const first = [&](int group) { auto all = group > 0 ? pl->getGroup(group) : nullptr; return all && all->count() ? static_cast<GameObject*>(all->objectAtIndex(0)) : nullptr; };
            auto const to = first(e->m_centerGroupID), from = first(e->m_targetModCenterID > 0 ? e->m_targetModCenterID : target);
            if (!to || !from) return 0;
            by = to->m_startPosition - from->m_startPosition;
        }
        return by.y ? (by.y > 0) == above ? 1 : -1 : by.x != 0;
    }
    // What is in the way at the end of these inputs may only be there because it missed a trigger, like the ceiling in Dash that goes up when you jump against the blocks.
    // First all of those at once, that is how such a part is meant. Then one by one from the closest on
    std::vector<GameObject*> pilotMover(std::vector<uint8_t> const& way) {
        auto& p = a.pilot;
        auto s = std::prev(p.real.upper_bound(p.from))->second;
        s.dead = false;
        for (auto hold : way) if (!s.dead) sim::Sim(*p.world, s).tick(hold);
        if (p.world->frames[std::clamp(s.frame, 0, p.world->ticks() - 1)].sideways) return {}; // x is something else there
        std::set<uint32_t> killers;
        bool above = true;
        for (uint8_t hold : {0, 3}) {
            auto one = s;
            for (int t = 0; t < g.tps * p.world->sub && !one.dead; t++) sim::Sim(*p.world, one).tick(hold);
            if (!one.dead || !one.killer) continue;
            killers.insert(one.killer);
            auto& f = p.world->frames[std::clamp(one.frame, 0, p.world->ticks() - 1)]; // where it was then, in the game it is somewhere else by now
            for (uint32_t i = f.at; i < f.at + f.others + f.solids + f.hazards; i++) if (auto& o = p.world->objects[p.world->nearby[i]]; o.id == one.killer) above = o.y > one.p[0].y;
        }
        std::set<int> groups;
        for (auto o : CCArrayExt<GameObject*>(m_objects)) if (killers.contains(static_cast<uint32_t>(o->m_uniqueID)) && !a.tape.opens(o)) for (int i = 0; i < o->m_groupCount; i++) groups.insert((*o->m_groups)[i]);
        if (groups.empty()) return {};
        float const x = s.p[0].x, y = s.p[0].y;
        auto const place = [](GameObject* o) { return o->m_startPosition.x; };
        std::vector<GameObject*> all;
        for (auto o : a.planner.switches) {
            std::set<int> seen;
            if (place(o) > x - 1500 && place(o) < x + 600 && std::abs(o->m_startPosition.y - y) < 120 /* others belong to another lane or are out of reach */ && takesAway(this, static_cast<EffectGameObject*>(o), groups, above, seen) > 0) all.push_back(o);
        }
        if (std::any_of(all.begin(), all.end(), [&](auto o) { return place(o) < x && !p.touched.contains(o) && !p.visit.contains(o); }) && p.families.insert(groups).second) return all;
        std::erase_if(all, [&](auto o) { return place(o) > x || p.touched.contains(o) || (x <= p.stuck + 15 && p.tried.contains(o)); });
        if (all.empty()) return {};
        return {*std::max_element(all.begin(), all.end(), [&](auto l, auto r) { return place(l) < place(r); })};
    }
    // stuck at x with the triggers like this
    bool pilotSwitch(float x, std::vector<GameObject*> const& all) {
        auto& p = a.pilot;
        auto const place = [](GameObject* o) { return o->m_startPosition.x; };
        if (x > p.stuck + 15) p.stuck = x, p.tried.clear();
        else a.tape.avoid = p.oldAvoid, p.visit = p.oldVisit;
        p.oldAvoid = a.tape.avoid, p.oldVisit = p.visit;
        if (all.empty()) return false;
        p.cut = 1e9f;
        for (auto next : all) {
            bool const leave = all.size() == 1 && p.touched.contains(next);
            for (auto o : a.planner.switches) if (std::abs(place(o) - place(next)) < 15) {
                if (all.size() == 1) p.tried.insert(o);
                if (leave) a.tape.avoid.insert(o), p.visit.erase(o);
                else a.tape.avoid.erase(o), p.visit.insert(o);
            }
            p.cut = std::min(p.cut, place(next) - 60);
            log::info("pilot: stuck at {:.0f}, {} the trigger at {:.0f}", x, leave ? "avoids" : "goes to", place(next));
        }
        return true;
    }

    void pilotFrame(PlayLayer* pl, std::chrono::steady_clock::time_point end) {
        auto& p = a.pilot;
        if (p.phase == Pilot::Start) pilotFly(pl);
        if (p.phase == Pilot::Fly) {
            auto const began = std::chrono::steady_clock::now();
            // millions of ticks to the end take minutes, and it knows the rest of the level already. not when it dies at the same spot again
            auto keeps = [&] { return p.lost >= 0 && p.whole && p.world && p.world->sub > 1 && p.same < 2; };
            auto flying = [&] { // if it takes many flights, or each one takes long, just record the next 20 s
                return !a.completed && !keeps() && m_player1->getPositionX() > -300 && g.frame < p.moved + 10 * g.tps && !((autoStats.tries > 8 || p.heavy) && p.lost >= 0 && g.frame > p.lost + 20 * g.tps);
            };
            do {
                runTicks(std::max(24, static_cast<int>(g.tps / 1000)));
                if (p.lost < 0) if (float const percent = m_player1->getPositionX() / m_levelLength * 100; percent > autoStats.best) {
                    autoStats.best = std::min(percent, 100.f);
                    a.furthest = camera();
                    a.gold = a.path;
                    a.improved = true;
                }
                if (float const x = m_player1->getPositionX(); x > p.x || m_player1->m_isSideways) p.x = std::max(p.x, x), p.moved = g.frame;
            } while (flying() && std::chrono::steady_clock::now() < end);
            p.flightSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
            if (flying()) return;
            p.heavy |= p.flightSeconds > 3;
            a.taping = a.scouting = false;
            if (a.completed && p.lost < 0) { // it is a real run
                log::info("pilot: finished, {} inputs", g.macro.inputs.size());
                p = {};
                p.phase = Pilot::Off;
                a.tape = {};
                autoStats.ahead = -1;
                a.finishNow = true; // shortening would take longer than everything else, and the solver keeps clicks low anyway
                return autoFinish(pl);
            }
            bool const kept = keeps();
            a.tape.finish(a.completed);
            if (p.lost < 0) p.lost = std::prev(p.real.end())->first;
            if (p.lost > p.furthest + g.tps / 4) p.furthest = p.lost, p.rounds = p.cycles = 0;
            else if (++p.rounds > 30) return pilotEnd("does not get further");
            if (!kept) p.whole = a.completed;
            if (p.from + 4 * g.tps < p.beaten) p.beaten = -1; // another way there, so maybe another part of a tick
            auto const old = kept ? nullptr : std::exchange(p.world, std::make_shared<sim::World>(std::move(a.tape.w)));
            if (int const at = p.beat.frame; old && at >= 0) { // that is compared to the recording
                if (at < std::min(old->ticks(), p.world->ticks()) && p.beatStep > 0) p.beat.part += (old->frames[at].x - p.world->frames[at].x) / p.beatStep;
                else p.beat = {};
            }
            if (old && p.world->columns) { // teleports: the other recordings still know stuff
                old->others.clear();
                p.olds.insert(p.olds.begin(), old);
                int const seen = (p.furthest + static_cast<int>(g.tps)) / p.world->sub;
                std::erase_if(p.olds, [&](auto const& o) { // it went the same way
                    for (int t = 0; t < std::min({seen, o->ticks(), p.world->ticks()}); t++) if (std::abs(o->frames[t].x - p.world->frames[t].x) > sim::World::kSame) return false;
                    return true;
                });
                // almost a GB each in carmine bullet, so all of them together get a third of the ram and thats it
                MEMORYSTATUSEX ram{.dwLength = sizeof(ram)};
                GlobalMemoryStatusEx(&ram);
                uint64_t const each = p.world->nearby.size() * 24 + p.world->objects.size() * sizeof(sim::Object);
                while (p.olds.size() > 5 || (!p.olds.empty() && (p.olds.size() + 2) * each > ram.ullTotalPhys / 3)) p.olds.pop_back();
                p.world->others = p.olds;
            }
            log::info("pilot: recorded {} ticks, {} objects, {} other recordings", p.world->ticks(), p.world->objects.size(), p.olds.size());
            if (auto const scouted = std::exchange(p.scouted, {}); g.autoTps && !p.raised && p.route.empty())
                if (double const needs = exactTps(sim::rateOfLevel(*p.world, scouted)); needs > g.tps) return pilotRate(needs);
            { // does the sim get it now, with the new recording?
                auto const end = std::prev(p.real.upper_bound(p.lost));
                auto const it = std::prev(p.real.upper_bound(std::max(0, p.lost - static_cast<int>(g.tps))));
                auto s = it->second;
                s.dead = false;
                auto tick = [&](int t) { if (!s.dead) sim::Sim(*p.world, s).tick(t < static_cast<int>(p.route.size()) ? p.route[t] : s.hold); };
                for (int t = it->first; t < end->first; t++) tick(t);
                p.explained = !s.dead;
                for (int i = 0; i < 1 + s.dual; i++) p.explained = p.explained && std::abs(s.p[i].x - end->second.p[i].x) < .05f && std::abs(s.p[i].y - end->second.p[i].y) < .05f;
                if (p.died) {
                    for (int t = end->first; t < p.lost + 2; t++) tick(t);
                    p.explained = s.dead;
                }
                log::info("pilot: {}", p.explained ? "understood" : "still not understood");
                // no idea what killed it, so dont go where the sim thought it was either
                if (p.died && !p.explained && p.lost < static_cast<int>(p.want.size())) p.mines.push_back({p.lost / p.world->sub, p.want[p.lost][p.second * 3], p.want[p.lost][p.second * 3 + 1], p.want[p.lost][p.second * 3 + 2], p.second});
                p.same = std::abs(p.lost - p.lostBefore) < 4 ? p.same + 1 : 0, p.lostBefore = p.lost;
            }
            p.back = p.died || (p.look && p.lost + 2 > static_cast<int>(p.route.size())) ? static_cast<int>(g.tps) : 0;
            return pilotThink();
        }
        if (p.probe) {
            if (std::chrono::steady_clock::now() > p.probe->until) p.probe->stop = true;
            if (double const least = p.probe->rate; least < 0) std::this_thread::sleep_until(std::min(end, std::chrono::steady_clock::now() + std::chrono::milliseconds(4)));
            else if (p.probe->beats) {
                p.probe.reset();
                if (least > 0) {
                    log::info("pilot: only gets past x {:.0f} in other parts of a tick ({:b}), back to the speed change at tick {}", p.solver->reached(), static_cast<int>(least), p.beatFrom + static_cast<int>(g.tps));
                    p.ticks += p.solver->ticks();
                    p.beat.good = static_cast<int>(least);
                    p.beatBack = std::max(1, p.back), p.back = std::max(0, p.lost - p.beatFrom), p.beatTries = 0;
                    p.hard = true;
                    return pilotThink();
                }
                p.beat = {};
            }
            else {
                log::info("pilot: measured {} TPS at x {:.0f}", least, p.solver->reached());
                p.probe.reset();
                autoStats.measuring = false;
                if (p.solver->result() == sim::Solver::Solved ? least < g.tps : least > g.tps) pilotRate(least);
            }
            return;
        }
        auto const result = p.solver->result();
        autoStats.planTicks = p.ticks + p.solver->ticks();
        autoStats.ahead = std::min(100.f, p.solver->reached() / p.world->end * 100);
        if (p.solver->gliding()) { // takes both players one by one, so there is no half a plan to fly
            p.asked = p.grew = std::chrono::steady_clock::now();
            std::this_thread::sleep_until(std::min(end, std::chrono::steady_clock::now() + std::chrono::milliseconds(4)));
            return;
        }
        double const seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - p.asked).count();
        int const sub = p.world->sub, lasted = p.from + p.solver->lasted() * sub;
        if (lasted > p.lasted) p.lasted = lasted, p.reach = p.solver->reached(), p.grew = std::chrono::steady_clock::now();
        bool const nearer = lasted > p.flown + g.tps / 3; // worth a look at how it really is there
        // a plan that is far ahead of what was really flown is probably wrong somewhere, so rather look at that first
        double const patience = p.heavy && lasted > std::max(p.lost, p.flown) + 5 * g.tps ? 1.5 : 4;
        bool const stalled = std::chrono::steady_clock::now() - p.grew > std::chrono::duration<double>(patience) && (nearer || pilotNext(p.reach)); // more likely the wrong triggers than too few tries
        // theres not much to try right before a wall, further back theres more
        bool const spent = std::chrono::duration<double>(std::chrono::steady_clock::now() - p.grew).count() > (p.closed ? 90. : std::min(60., 5. + 4 * (lasted - p.from) / g.tps)); // a closed lane needs a while to find the other one
        // (and if there is none it gives up by itself)
        // most of the time it is the rate, and that is quick to find out
        auto const now = std::chrono::steady_clock::now();
        if (result == sim::Solver::Running && lasted > p.checked && now - p.grew > std::chrono::milliseconds(1500)) {
            p.checked = lasted, p.narrow.clear();
            if (auto const gap = sim::tooSmall(*p.world, p.solver->nearest(), 300)) {
                p.narrow = fmt::format("There is no way through at {:.0f}%: the gap there is {:.2f} high and the {} {:.0f}. No TPS helps with that", gap->x / p.world->end * 100, gap->room, gap->mode == sim::Ship ? "ship is" : gap->mode == sim::Ufo ? "UFO is" : gap->mode == sim::Wave ? "wave is" : "swing is", gap->size);
                log::info("pilot: {}", p.narrow);
            }
        }
        bool const flown = (!nearer || p.raised) && !p.beatBack; // else fly there first, things may be somewhere else then. Carmine Bullet had a wall at 10 % that was not there
        bool const early = p.narrow.empty() && flown && g.autoTps && g.tps < kGapTps && !p.settled && lasted > p.measured && lasted > p.from + g.tps / 2 && now - p.grew > std::max<std::chrono::steady_clock::duration>(std::chrono::milliseconds(2500), p.grew - p.asked);
        bool const brief = !p.narrow.empty() && now - p.grew > std::chrono::seconds(4) || p.beatBack && now - p.grew > std::chrono::seconds(3) /* works soon or never, so rather more tries */ || p.afresh && (seconds > 30 || std::chrono::steady_clock::now() - p.grew > std::chrono::seconds(4));
        if (result == sim::Solver::Running && seconds < 300 && !stalled && !spent && !brief && !early) {
            std::this_thread::sleep_until(std::min(end, std::chrono::steady_clock::now() + std::chrono::milliseconds(4)));
            return;
        }
        p.solver->stop();
        auto const way = p.solver->inputs();
        auto const mover = result != sim::Solver::Solved && flown ? pilotMover(way) : std::vector<GameObject*>{}; // before asking for more TPS, that takes longer
        if (mover.empty() && result != sim::Solver::Solved && sub == 1 && p.narrow.empty() && flown && lasted > p.beaten + g.tps / 4 && pilotBeat(way, lasted)) return;
        if (result == sim::Solver::Solved && g.autoTps && !p.settled && p.slow > 0 && p.whole && g.tps <= kGapTps) { // now the lowest one for all of it, but that may not take long
            p.settled = true;
            sim::Solver::Options o;
            o.threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 2, 1, 24);
            o.many = true, o.shorten = false;
            o.onThread = solverThread;
            auto s = p.real.begin()->second;
            s.dead = false;
            p.probe = std::make_unique<Probe>();
            p.probe->until = std::chrono::steady_clock::now() + std::chrono::seconds(8);
            autoStats.measuring = true;
            p.probe->thread = std::thread([world = p.world, s, low = p.slow, tps = g.tps, ticks = static_cast<double>(p.ticks - p.wasted + p.solver->ticks()), o, &probe = *p.probe] { probe.rate = sim::lowestTps(*world, s, tps, low, tps, ticks, o, probe.stop); });
            return;
        }
        // does the jump exist at this rate? asked when going back did not help, or right away in a level that needed more before
        // or when the gap there is too small to turn around in
        bool const asks = early || p.raised || p.cycles > 0 || (!p.afresh && !p.closed && p.back > 0 && (p.from == 0 || p.back >= 4 * g.tps));
        if (mover.empty() && result != sim::Solver::Solved && flown && p.narrow.empty() && g.autoTps && g.tps < kMaxTps && lasted > (asks ? p.measured : std::max(p.measured, p.gapped))) {
            p.gapped = lasted + static_cast<int>(g.tps / 4);
            auto s = std::prev(p.real.upper_bound(p.from))->second, close = s, wall = s; // from 3 s before the wall to 3 s behind it
            s.dead = close.dead = wall.dead = false;
            auto before = [&](sim::State& s, double seconds) { for (int t = 0; t < static_cast<int>(way.size()) && (t % sub || p.from + t < lasted - seconds * g.tps); t++) sim::Sim(*p.world, s).tick(way[t]); };
            before(s, 3), before(close, 1), before(wall, .02);
            int const past = static_cast<int>((lasted + .5 * g.tps) / sub);
            bool const tight = sim::rateOfGaps(*p.world, close, past, wall) > 1.5 * g.tps;
            if (asks || tight) {
                p.measured = p.gapped;
                sim::Solver::Options o;
                o.threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 2, 1, 24);
                o.many = true;
                o.onThread = solverThread;
                p.probe = std::make_unique<Probe>();
                if (!p.raised && !p.cycles) p.probe->until = std::chrono::steady_clock::now() + std::chrono::seconds(tight ? 40 : 12); // took minutes in Carmine Bullet, and going back was all it needed
                autoStats.measuring = true;
                p.probe->thread = std::thread([world = p.world, s, close, wall, until = static_cast<int>((lasted + 3 * g.tps) / sub), past, tps = g.tps, o, &probe = *p.probe] { probe.rate = sim::leastTps(*world, s, until, tps, kMaxTps, o, probe.stop, &close, past, &wall, true); });
                return;
            }
        }
        p.ticks += p.solver->ticks();
        log::info("pilot: from tick {}: {} after {:.1f} s, tick {}, x {:.0f} of {:.0f}, back {} times, {:.1f}M ticks", p.from, result == sim::Solver::Solved ? "solved" : "stuck", seconds, lasted, p.solver->reached(), p.world->end, p.solver->backs(), p.solver->ticks() / 1e6);
        if (p.beatBack && result != sim::Solver::Solved && !nearer && ++p.beatTries < 6) { // sometimes from further away
            p.back = std::max(0, p.lost - p.beatFrom + (p.beatTries % 3 == 2 ? static_cast<int>(3 * g.tps) : 0));
            return pilotThink();
        }
        if (int const back = std::exchange(p.beatBack, 0); back && result != sim::Solver::Solved && !nearer) p.back = back, p.beat = {}; // not that either
        p.beatTries = 0;
        bool const afresh = std::exchange(p.afresh, false), closed = p.closed > 0;
        p.closed = 0;
        bool turned = false;
        if (closed && result != sim::Solver::Solved && !p.shuts.empty() && lasted > p.from + 2 * g.tps && lasted + g.tps / 4 < p.shuts[0].frame * sub && p.others < 4) {
            // they did not end where it is closed but before, so that is another lane with a wall of its own. now it is about that one
            log::info("pilot: the other lane ends at tick {}, goes on there", lasted);
            p.other = turned = true, p.others++;
            p.best.clear(); // leads into the dead one
            p.lost = p.furthest = p.flown = 0, p.rounds = 0, p.beaten = p.measured = p.gapped = -1;
        }
        else if (p.other && (result == sim::Solver::Solved || lasted > (p.shuts.empty() ? 0 : p.shuts[0].frame * sub) + 2 * g.tps)) p.other = false; // past the dead lane
        else if (p.other && p.back >= 16 * g.tps) p.other = false, p.shuts.clear(), p.closedAt = 0; // nothing there either
        else if (closed && result != sim::Solver::Solved) p.shuts.clear();
        p.hard |= result != sim::Solver::Solved;
        bool shut = false;
        if (result != sim::Solver::Solved) for (int g = 0; g < static_cast<int>(p.world->gates.size()); g++) if (p.solver->sealed(g)) {
            log::info("pilot: no way past gate {}, it takes {} clicks on {} orbs", g, p.world->gates[g].need, p.world->gates[g].orbs);
            p.must[g] = shut = true;
        }
        if (shut) { // how far it got without that says nothing any more
            p.flown = p.furthest = p.rounds = p.cycles = 0;
            p.best.clear();
            return pilotThink();
        }
        // goes through places the recording never saw, stuff there might move at a different time
        auto strays = [&] {
            sim::State s = std::prev(p.real.upper_bound(p.from))->second;
            s.dead = false;
            bool away = false;
            for (auto hold : way) sim::Sim(*p.world, s).tick(hold), away |= s.place || s.place2;
            return away && p.looked.insert(std::hash<std::string_view>{}({reinterpret_cast<char const*>(way.data()), way.size()})).second;
        };
        bool const look = result != sim::Solver::Solved && (nearer || turned || strays());
        p.look = look;
        if (look) p.flown = lasted;
        else if (!mover.empty()) pilotSwitch(p.solver->reached(), mover);
        else if (result != sim::Solver::Solved && (afresh || closed)) {
            if (!closed || !pilotClose()) p.back = static_cast<int>((closed ? 32 : 4) * g.tps);
            return pilotThink();
        }
        else if (result != sim::Solver::Solved && p.from > 0 && !(p.back > 4 * g.tps && pilotNext(p.solver->reached()))) { // it was too late there
            if (p.from == p.lost && !p.explained && p.lost < static_cast<int>(p.want.size())) // and the sim would run right into it again
                p.mines.push_back({p.lost / p.world->sub, p.want[p.lost][p.second * 3], p.want[p.lost][p.second * 3 + 1], p.want[p.lost][p.second * 3 + 2], p.second});
            p.walls.insert(p.lost);
            if (p.back == static_cast<int>(2 * g.tps) && p.lost > p.afreshAt + 2 * g.tps) p.afresh = true, p.afreshAt = p.back = p.lost;
            else if (p.back == static_cast<int>(16 * g.tps) && p.lost > p.closedAt + 2 * g.tps) p.closedAt = p.lost, p.closings = 0, pilotClose();
            else p.back = std::max(static_cast<int>(2 * g.tps), p.back * 2);
            return pilotThink();
        }
        else if (result != sim::Solver::Solved) {
            auto const next = pilotNext(p.solver->reached());
            if (!pilotSwitch(p.solver->reached(), next ? std::vector{next} : std::vector<GameObject*>{})) {
                if (p.cycles > 1 && std::exchange(p.guessed, false)) p.sure = true, p.must = {}; // maybe it is one of the orbs it cant get
                if (!p.cycles++ && p.measured < std::numeric_limits<int>::max()) p.measured = -1; // now it may take longer
                if (!p.narrow.empty()) {
                    autoStats.result = p.narrow;
                    Notification::create("The player does not fit through a gap", NotificationIcon::Warning)->show();
                    return setMode(Mode::Off);
                }
                // from the very start and still the same wall, twice: the jump probably doesnt exist at this rate
                if (p.cycles > 1 && g.autoTps && p.solver->reached() + 100 < p.bestX) { // more TPS only made it worse, so go back to what worked best
                    // shortcut: and stay there, until a level needs a third one
                    pilotRate(p.bestTps);
                    g.tpsReason = fmt::format("{:.0f}: gets further than more TPS", g.tps);
                    a.pilot.measured = std::numeric_limits<int>::max();
                    return;
                }
                if (p.cycles > 1 && g.autoTps && p.measured < std::numeric_limits<int>::max() && g.tps < (p.world->two ? kPairTps : kGapTps)) return pilotRate(0); // the measuring did not help either
                if (p.cycles > 4) return pilotEnd("no way");
                p.back = static_cast<int>(2 * g.tps); // start close to it again, every search goes differently
                return pilotThink();
            }
        }
        p.beyond = result == sim::Solver::Solved ? static_cast<int>(g.tps / 2) : 0;
        p.route.resize(p.from);
        p.route.insert(p.route.end(), way.begin(), way.end());
        p.plan.resize(p.from / sub);
        p.plan.insert(p.plan.end(), p.solver->route().begin(), p.solver->route().end()); // also half of a way, the next search goes on from its end
        for (int i : {0, 1}) p.aims[i].resize(p.from / sub, -1.f), p.aims[i].insert(p.aims[i].end(), p.solver->steered()[i].begin(), p.solver->steered()[i].end());
        // where that ends up
        pilotWant(way);
        a.gold.clear();
        if (result != sim::Solver::Solved && !look) // up to where the switched trigger is
            while (!p.want.empty() && p.want.back()[0] > p.cut) p.want.pop_back(), p.route.pop_back();
        p.solver.reset();
#ifdef GENIE_SELFTEST
        static int routes = 0;
        for (auto name : {std::string("route.txt"), fmt::format("route{}.txt", routes++)}) {
        std::ofstream out(fromGeode(Mod::get()->getSaveDir()) / name);
        std::array<bool, 2> held{};
        for (size_t t = 0; t < p.route.size(); t++) for (auto& i : clicksAt(static_cast<int>(t), p.route[t], held)) held[i.p2] = i.down, out << "m " << t << ' ' << i.down << ' ' << i.p2 << '\n';
        }
#endif
        pilotFly(pl);
    }

#ifdef GENIE_SELFTEST
    void tapeRun(PlayLayer* pl, std::string const& file) {
        auto const t0 = std::chrono::steady_clock::now();
        if (!s_check) {
            planScan();
            a.rng.seed(std::atoi(Mod::get()->getLaunchArgument("dice").value_or("1").c_str()));
            pl->resetLevel();
            if (auto seed = Mod::get()->getLaunchArgument("seed")) { // those of an earlier run: "m <tick> <down>"
                std::ifstream in(*seed);
                for (std::string line; std::getline(in, line);) if (int frame, down, second = 0; std::sscanf(line.c_str(), "m %d %d %d", &frame, &down, &second) >= 2) a.redo.push_back({frame, 1, second != 0, down != 0});
            }
            a.tape.begin(this, g.frame);
            a.tape.w.steps = 1; // looks at every step
            a.taping = s_check = true;
            a.scouting = a.redo.empty();
            log::info("tape: ready after {:.0f} ms", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        static double ms = 0;
        static int const last = std::atoi(Mod::get()->getLaunchArgument("ticks").value_or("86400").c_str());
        if (Mod::get()->getLaunchArgument("then-scout")) a.scouting = a.redo.empty() || g.frame > a.redo.back().frame; // like the pilot does
        while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(200) && !a.completed && g.frame < last) runTicks(24);
        ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!a.completed && g.frame < last) return;
        auto& w = a.tape.w;
        a.tape.finish(a.completed);
        writeTape(file);
        auto const line = fmt::format("tape: {} ticks in {:.0f} ms, {} objects, {} near, {} boxes, x {:.0f} of {:.0f}\n", w.ticks(), ms, w.objects.size(), w.nearby.size(), w.boxes.size(), m_player1->m_position.x, w.end);
        log::info("{}", line);
        std::ofstream(fromGeode(Mod::get()->getSaveDir()) / "selftest.txt", std::ios::app) << line;
        TerminateProcess(GetCurrentProcess(), 0); // 2.2091 crashes in _Exit
    }
#endif

    void autoFrame(PlayLayer* pl) {
        using clock = std::chrono::steady_clock;
        // smooth camera = less time to search
        auto const end = clock::now() + std::chrono::microseconds(static_cast<int>(1000 * (g.autoCamera ? std::max(4., 1000. / g.autoFps - a.drawMs - a.restMs - 1) : 60.)));
        int spacing = std::max(8, static_cast<int>(g.tps / 8));
        if (a.trimming) spacing *= 4;
        else if (a.verifying) spacing *= a.spread;
        else spacing = searchSpacing();
        int const chunk = std::max(24, static_cast<int>(g.tps / 1000)); // each call has a fixed cost
        m_resumeTimer = 0;
#ifdef GENIE_SELFTEST
        if (static auto const file = Mod::get()->getLaunchArgument("tape"); file) return tapeRun(pl, *file);
        if (static bool const old = Mod::get()->getLaunchFlag("old"); old) a.pilot.phase = Pilot::Off;
#endif
        if (a.shortenOnly || m_levelSettings->m_platformerMode) a.pilot.phase = Pilot::Off;
        if (a.pilot.phase != Pilot::Off) {
            pilotFrame(pl, end);
            if (g.mode == Mode::Auto && g.autoCamera) drawView(pl);
            if (g.mode == Mode::Auto) drawSearch();
            a.searched = clock::now();
            return;
        }
        if (m_levelSettings->m_platformerMode && !a.verifying && !a.trimming) {
            walkFrame(pl, end);
            if (g.mode == Mode::Auto && g.autoCamera) drawView(pl);
            if (g.mode == Mode::Auto) drawSearch();
            a.searched = clock::now();
            return;
        }
        do {
            auto t0 = clock::now();
            if (a.restore) {
                autoRestore(pl);
                if (g.mode != Mode::Auto) return;
                double const ms = std::chrono::duration<double, std::milli>(clock::now() - t0).count();
                autoStats.restoreMs += ms;
                a.resetMs += (ms - a.resetMs) * .1;
                t0 = clock::now();
            }
            bool const planned = a.planning && !a.trimming && !a.verifying;
            if (planned && g.frame >= a.script.end && a.script.end > a.cut) { autoStats.planRight += a.expected; }
            if (planned && g.frame >= a.script.end && !plan(end)) break; // goes on in the next frame
            t0 = clock::now();
#ifdef GENIE_SELFTEST
            planCheck();
            if (static bool const on = Mod::get()->getLaunchFlag("check"); on && !autoStats.tries) { runTicks(1); if (a.died) autoDeath(); continue; }
#endif
            int toSave = spacing - g.frame % spacing;
            if (planned) toSave = std::min(toSave, a.script.end - g.frame);
            int const before = g.frame;
            // known inputs cant die, so just run them all at once
            runTicks(std::min(toSave, !a.verifying && !a.trimming && g.frame < a.cut ? a.cut - g.frame : chunk));
            autoStats.tickMs += std::chrono::duration<double, std::milli>(clock::now() - t0).count();
            autoStats.ticks += g.frame - before;
            // a platformer level never ends when somebody just stands there
            if (!m_levelSettings->m_platformerMode && !a.completed && !a.died && where(m_player1).x > m_levelLength + 600) a.died = true, a.deathTick = g.frame; // flew past the end, that one never comes
            if (m_levelSettings->m_platformerMode && !a.completed && !a.died && g.frame > (a.best.empty() ? 0 : a.best.back().frame) + 5 * g.tps) a.died = true, a.deathTick = g.frame;
            if (a.converged) trimAccept();
            else if (a.completed) autoFinish(pl);
            else if (a.died || (a.trimming && !a.thorough && g.frame > a.trimTo + 3 * g.tps)) autoDeath();
#ifdef GENIE_SELFTEST
            else if (static int const x = std::atoi(Mod::get()->getLaunchArgument("seedx").value_or("0").c_str()); x && autoStats.tries == 0 && m_player1->m_position.x > x) autoStats.best = 0, a.best.clear(), a.cut = g.frame, autoDeath();
#endif
            else if (!a.trimming && !a.verifying && g.frame > a.novelAt + 2 * g.tps) autoDeath(); // only known ground
            else {
                if (float const percent = progress(pl); percent > autoStats.best) {
                    autoStats.best = percent;
                    a.furthest = camera();
                    a.gold = a.path;
                    a.gold.push_back({m_player1->m_position, m_player1->m_isDashing, second()});
                    a.improved = true;
                    a.furthestInputs = g.macro.inputs;
                    if (g.autoCamera && t0 - a.lookedAt > std::chrono::milliseconds(50)) {
                        a.lookedAt = t0;
                        a.look = std::make_unique<EffectManagerState>();
                        m_effectManager->saveToState(*a.look);
                    }
                }
                if (g.frame % spacing == 0) {
                    t0 = clock::now();
                    a.verifying || a.trimming ? autoSave(pl) : explore(pl, g.frame / spacing);
                    if (a.died) autoDeath();
                    if (a.verifying && halve(a.fresh)) a.spread *= 2, spacing *= 2;
                    autoStats.saveMs += std::chrono::duration<double, std::milli>(clock::now() - t0).count();
                }
            }
            // going back can take half a frame, do it next frame instead of lagging this one
        } while (g.mode == Mode::Auto && clock::now() + std::chrono::microseconds(a.restore && g.autoCamera ? static_cast<int>(1000 * a.resetMs) : 0) < end);
        if (g.mode == Mode::Auto && g.autoCamera) drawView(pl);
        if (g.mode == Mode::Auto) drawSearch();
        a.searched = clock::now();
    }

    // things the fake player can touch besides blocks and spikes. the game does the real hit test (canBeActivatedByPlayer)
    // and orbs + pads without using them up (activatedByPlayer)
    static bool planTouches(GameObject* o) {
        using T = GameObjectType;
        switch (o->m_objectType) {
            case T::YellowJumpRing: case T::PinkJumpRing: case T::GravityRing: case T::GreenRing: case T::DropRing: case T::RedJumpRing:
            case T::CustomRing: case T::DashRing: case T::GravityDashRing: case T::SpiderOrb: case T::TeleportOrb:
            case T::YellowJumpPad: case T::PinkJumpPad: case T::GravityPad: case T::RedJumpPad: case T::SpiderPad:
            case T::InverseGravityPortal: case T::NormalGravityPortal: case T::GravityTogglePortal: case T::RegularSizePortal: case T::MiniSizePortal:
            case T::ShipPortal: case T::CubePortal: case T::BallPortal: case T::UfoPortal: case T::WavePortal: case T::RobotPortal: case T::SpiderPortal:
            case T::SwingPortal: case T::DualPortal: case T::SoloPortal: case T::TeleportPortal: return true;
            case T::Modifier: return speedOf(o) > 0;
            default: break;
        }
        switch (o->m_objectID) { case 1755: case 1813: case 1829: case 1859: case 2866: case 2069: case 3645: return true; } // D, J, S, H and F blocks, force blocks
        return false;
    }
    static float speedOf(GameObject* o) {
        switch (o->m_objectID) {
            case 200: return .7f;
            case 201: return .9f;
            case 202: return 1.1f;
            case 203: return 1.3f;
            case 1334: return 1.6f;
            default: return 0;
        }
    }

    // fake player hit a portal: do what the game does, just without effects and camera
    void planPortal(PlayerObject* player, GameObject* o) {
        using T = GameObjectType;
        auto& p = a.planner;
        if (p.first) p.ignored.push_back(o); // it is in there already
        if (std::find(p.ignored.begin(), p.ignored.end(), o) != p.ignored.end()) return;
        auto const type = o->m_objectType;
        if (float const speed = speedOf(o)) {
            s_ghost->updateTimeMod(speed, true);
            if (p.dual) s_ghost2->updateTimeMod(speed, true);
        }
        else if (type == T::DualPortal) {
            if (!p.dual) p.split = 1;
        }
        else if (type == T::SoloPortal) {
            if (p.dual) p.split = player == s_ghost2 ? -2 : -1;
        }
        else if (p.dual) s_ghostGoal = true; // what the other half does depends on both
        else switch (type) {
            case T::InverseGravityPortal: player->flipGravity(true, true); break;
            case T::NormalGravityPortal: player->flipGravity(false, true); break;
            case T::GravityTogglePortal: player->flipGravity(!player->m_isUpsideDown, true); break;
            case T::RegularSizePortal: player->togglePlayerScale(false, true); break;
            case T::MiniSizePortal: player->togglePlayerScale(true, true); break;
            case T::TeleportPortal: {
                auto t = static_cast<TeleportPortalObject*>(o);
                if (!t->m_orangePortal || t->m_staticForceEnabled || t->m_redirectForceEnabled || t->m_gravityMode) { s_ghostGoal = true; break; }
                auto const to = getPortalTargetPos(t, t->m_orangePortal, player);
                player->setPosition(to);
                player->m_positionX = to.x;
                player->m_positionY = to.y;
                break;
            }
            default: {
                if (player->getActiveMode() == type) break;
                auto const known = p.known.find(o);
                if (known == p.known.end()) { s_ghostGoal = true; break; } // never been here, the real game has to show us the borders
                p.borders = known->second;
                planSwitch(player, type);
            }
        }
        p.used.push_back(o);
    }

    // in some flying parts the game takes the border from where the ground is DRAWN, and thats wherever our smooth camera looks.
    // so work it out from the real camera, same as the end of updateCameraBGArt
    bool drawnBorders() { return g.mode == Mode::Auto && g.autoCamera && !a.viewing && m_gameState.m_staticCameraActive.y != 0 && !m_gameState.m_dualStaticCamera; }
    float getMinPortalY() {
        if (s_planning) return a.planner.borders.lo;
        if (!drawnBorders()) return GJBaseGameLayer::getMinPortalY();
        auto& s = m_gameState;
        static_assert(offsetof(GJGameState, m_staticCameraActive) == 0x90 && offsetof(GJGameState, m_dualStaticCamera) == 0xf8 && offsetof(GJGameState, m_dualAnimationProgress) == 0x27c && offsetof(GJBaseGameLayer, m_cameraUnzoomedHeightOffset) == (GEODE_COMP_GD_VERSION == 22081 ? 0x3234 : 0x3334));
        float const zoom = s.m_cameraZoom, away = -m_cameraUnzoomedHeightOffset * zoom / 2;
        float const slid = away + s.m_dualAnimationProgress * (1 - s.m_lastModeHeight / 2 + CCDirector::get()->getWinSize().height / 2 - away);
        return std::max(90.f, (std::max(slid, (91 - s.m_cameraPosition.y) * zoom) - 1) / zoom + s.m_cameraPosition.y);
    }
    float getMaxPortalY() {
        if (s_planning) return a.planner.borders.hi;
        if (!drawnBorders()) return GJBaseGameLayer::getMaxPortalY();
        auto& s = m_gameState;
        float const zoom = s.m_cameraZoom, height = CCDirector::get()->getWinSize().height, away = height + m_cameraUnzoomedHeightOffset * zoom / 2;
        return (away + s.m_dualAnimationProgress * (s.m_lastModeHeight / 2 - 1 + height / 2 - away) + 1) / zoom + s.m_cameraPosition.y;
    }

    // == trajectory guards

    void collisionCheckObjects(PlayerObject* player, gd::vector<GameObject*>* objects, int count, float dt) {
        if (!g.simulating) return GJBaseGameLayer::collisionCheckObjects(player, objects, count, dt);
        // the preview must NOT touch the real orbs, portals or triggers
        static gd::vector<GameObject*> solid;
        solid.clear();
        for (int i = 0; i < count; i++) {
            auto type = (*objects)[i]->m_objectType;
            if (type == GameObjectType::Solid || type == GameObjectType::Hazard || type == GameObjectType::AnimatedHazard || type == GameObjectType::Slope)
                solid.push_back((*objects)[i]);
            else if (s_planning && planTouches((*objects)[i])) solid.push_back((*objects)[i]);
        }
        GJBaseGameLayer::collisionCheckObjects(player, &solid, static_cast<int>(solid.size()), dt);
    }
    bool canBeActivatedByPlayer(PlayerObject* p, EffectGameObject* o) {
        if (g.simulating && !s_planning) return false;
        if (!GJBaseGameLayer::canBeActivatedByPlayer(p, o)) return false;
        using T = GameObjectType;
        if (!s_planning || typeinfo_cast<RingObject*>(o)) return true;
        switch (o->m_objectType) {
            case T::YellowJumpPad: case T::PinkJumpPad: case T::GravityPad: case T::RedJumpPad: case T::SpiderPad: return !a.planner.first;
            case T::InverseGravityPortal: case T::NormalGravityPortal: case T::GravityTogglePortal: case T::RegularSizePortal: case T::MiniSizePortal:
            case T::ShipPortal: case T::CubePortal: case T::BallPortal: case T::UfoPortal: case T::WavePortal: case T::RobotPortal: case T::SpiderPortal:
            case T::SwingPortal: case T::DualPortal: case T::SoloPortal: case T::TeleportPortal: planPortal(p, o); return false;
            default: return true;
        }
    }
    // orbs in dual flip the other player too, and that would be the real one
    void flipGravity(PlayerObject* p, bool flip, bool quiet) {
        if (g.simulating) p->flipGravity(flip, true);
        else GJBaseGameLayer::flipGravity(p, flip, quiet);
    }
    void playerTouchedTrigger(PlayerObject* p, EffectGameObject* o) {
        if (a.taping) {
            if (a.scouting && a.tape.avoids(o)) return;
            a.pilot.touched.insert(o);
        }
        if (!g.simulating) return GJBaseGameLayer::playerTouchedTrigger(p, o);
        if (s_planning && !o->hasBeenActivatedByPlayer(p)) planPortal(p, o);
    }
    void playerTouchedRing(PlayerObject* p, RingObject* o) {
        if (s_planning && !o->hasBeenActivatedByPlayer(p)) s_ghostRing = true;
        if (!g.simulating || s_planning) GJBaseGameLayer::playerTouchedRing(p, o);
    }
    void lightningFlash(CCPoint from, CCPoint to, ccColor3B color, float width, float duration, int displacement, bool flash, float opacity) {
        if (!g.simulating && g.mode != Mode::Auto) GJBaseGameLayer::lightningFlash(from, to, color, width, duration, displacement, flash, opacity);
    }
    void playExitDualEffect(PlayerObject* p) { if (!g.simulating && g.mode != Mode::Auto) GJBaseGameLayer::playExitDualEffect(p); }
    void shakeCamera(float duration, float strength, float interval) {
        if (!g.simulating && g.mode != Mode::Auto) GJBaseGameLayer::shakeCamera(duration, strength, interval);
    }
    void gameEventTriggered(GJGameEvent event, int material, int player) {
        if (!g.simulating) GJBaseGameLayer::gameEventTriggered(event, material, player);
    }
    void toggleGroupTriggered(int group, bool on, gd::vector<int> const& remap, int trigger, int control) {
        if (!g.simulating) GJBaseGameLayer::toggleGroupTriggered(group, on, remap, trigger, control);
    }
    void pickupItem(EffectGameObject* o) { if (!g.simulating) GJBaseGameLayer::pickupItem(o); }
};

struct $modify(CCEGLView) {
    void swapBuffers() {
        if (g.mode == Mode::Auto) {
            double const ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a.searched).count();
            if (ms < 100) a.restMs += (ms - a.restMs) * .1;
            autoStats.restMs = a.restMs;
        }
        CCEGLView::swapBuffers();
    }
};
struct $modify(EffectGameObject) {
    void triggerObject(GJBaseGameLayer* layer, int id, gd::vector<int> const* remap) {
        if (!g.simulating) EffectGameObject::triggerObject(layer, id, remap);
    }
};
struct $modify(GJEffectManager) { // it spawns them in the next tick, and that is a real one
    void spawnGroup(int group, float delay, bool ordered, gd::vector<int> const& remap, int trigger, int control) {
        if (!g.simulating) GJEffectManager::spawnGroup(group, delay, ordered, remap, trigger, control);
    }
};
// these have their own one, and the ghost of the drawn path set them off: an orb far ahead already spawned its triggers
#define GENIE_GHOSTPROOF(Kind) struct $modify(Kind) { \
    void triggerObject(GJBaseGameLayer* layer, int id, gd::vector<int> const* remap) { if (!g.simulating) Kind::triggerObject(layer, id, remap); } \
};
GENIE_GHOSTPROOF(SpawnTriggerGameObject)
GENIE_GHOSTPROOF(CountTriggerGameObject)
GENIE_GHOSTPROOF(ItemTriggerGameObject)
GENIE_GHOSTPROOF(RandTriggerGameObject)
GENIE_GHOSTPROOF(SequenceTriggerGameObject)
GENIE_GHOSTPROOF(TimerTriggerGameObject)
GENIE_GHOSTPROOF(TransformTriggerGameObject)
GENIE_GHOSTPROOF(CameraTriggerGameObject)
GENIE_GHOSTPROOF(ArtTriggerGameObject)
GENIE_GHOSTPROOF(TriggerControlGameObject)
GENIE_GHOSTPROOF(EndTriggerGameObject)
GENIE_GHOSTPROOF(EventLinkTrigger)
GENIE_GHOSTPROOF(CheckpointGameObject)
#undef GENIE_GHOSTPROOF
// a branch can still use an orb that another branch already took
struct $modify(EnhancedGameObject) {
    void activatedByPlayer(PlayerObject* p) {
        if (!g.simulating) return EnhancedGameObject::activatedByPlayer(p);
        a.planner.used.push_back(this);
    }
    bool hasBeenActivatedByPlayer(PlayerObject* p) {
        // the game only knows its own two players
        if (s_planning) return (p == s_ghost2 ? m_activatedByPlayer2 : m_activatedByPlayer1) || std::find(a.planner.used.begin(), a.planner.used.end(), this) != a.planner.used.end();
        return EnhancedGameObject::hasBeenActivatedByPlayer(p);
    }
};
// a macro can click an orb in every tick. above 1000 TPS thats more circles and trail points than the game can hold, it froze
static bool tooSoon(int& last, double perSecond) {
    if (g.mode != Mode::Play || g.tps <= 1000) return false;
    if (g.frame >= last && g.frame - last < g.tps / perSecond) return true;
    last = g.frame;
    return false;
}
static int s_lastCircle = -1000000, s_lastEffect = -1000000, s_lastFlash = -1000000;
struct $modify(RingObject) {
    void powerOnObject(int state) { if (!g.simulating) RingObject::powerOnObject(state); }
    void triggerActivated(float x) { if (!g.simulating) RingObject::triggerActivated(x); }
    void spawnCircle() { if (!g.simulating && g.mode != Mode::Auto && !tooSoon(s_lastCircle, 60)) RingObject::spawnCircle(); }
};
struct $modify(HardStreak) {
    struct Fields { int last = -1000000, drawn = -1000000; };
    void addPoint(CCPoint p) { if (!g.simulating && g.mode != Mode::Auto && !tooSoon(m_fields->last, 480)) HardStreak::addPoint(p); } // grows with every flip
    void updateStroke(float dt) { if (g.mode != Mode::Play || !tooSoon(m_fields->drawn, 480)) HardStreak::updateStroke(dt); } // every dash and orb redraws all of it
};
struct $modify(PlayerObject) {
    // we restore states in practice mode, gds auto checkpoints would get in the way
    void tryPlaceCheckpoint() { if (g.mode != Mode::Auto) PlayerObject::tryPlaceCheckpoint(); }
    // landing can snap you up to 2 units depending on the block before it. the game uses where the block is DRAWN for that,
    // which is somewhere else during the enter animation, so it depends on fps and camera. same macro, different path. took a while
    void checkSnapJumpToObject(GameObject* o) {
        if (g.mode == Mode::Off || !o) return PlayerObject::checkSnapJumpToObject(o);
        auto const drawn = std::exchange(o->m_obPosition, o->getRealPosition());
        PlayerObject::checkSnapJumpToObject(o);
        o->m_obPosition = drawn;
    }
    static bool quiet() { return g.simulating || g.mode == Mode::Auto || tooSoon(s_lastEffect, 60); } // thousands of attempts would fill the screen
    void spawnCircle() { if (!quiet()) PlayerObject::spawnCircle(); }
    void spawnDualCircle() { if (!quiet()) PlayerObject::spawnDualCircle(); }
    void spawnScaleCircle() { if (!quiet()) PlayerObject::spawnScaleCircle(); }
    void spawnPortalCircle(ccColor3B color, float radius) { if (!quiet()) PlayerObject::spawnPortalCircle(color, radius); }
    void playBumpEffect(int type, GameObject* o) { if (!quiet()) PlayerObject::playBumpEffect(type, o); }
    void incrementJumps() { if (!g.simulating && !g.cheated) PlayerObject::incrementJumps(); }
    void playSpiderDashEffect(CCPoint from, CCPoint to) { if (!quiet()) PlayerObject::playSpiderDashEffect(from, to); }
    // an orb leaves a ring behind in the layer, and the start and end of a dash a flash. with thousands of clicks per second
    // it sorted ten thousands of them in every frame
    void flashless(auto call) {
        auto const layer = m_gameLayer ? m_gameLayer->m_objectLayer : nullptr;
        auto const before = layer && (g.simulating || g.mode == Mode::Auto || tooSoon(s_lastFlash, 60)) ? layer->getChildrenCount() : ~0u;
        call();
        while (layer && layer->getChildrenCount() > before) {
            auto const last = static_cast<CCNode*>(layer->getChildren()->lastObject());
            // the level keeps a list of the rings and goes through it on every tick, so they have to leave that one too
            if (auto wave = typeinfo_cast<CCCircleWave*>(last); wave && wave->m_delegate) wave->m_delegate->circleWaveWillBeRemoved(wave);
            layer->removeChild(last, true);
        }
    }
    void ringJump(RingObject* o, bool skip) { flashless([&] { PlayerObject::ringJump(o, skip); }); }
    void stopDashing() { flashless([&] { PlayerObject::stopDashing(); }); }
};

// == hooks: PlayLayer

static std::pair<int, std::string> s_lastLevel;
// the search is over, one way or another. a macro that already works stays
static void endAuto() {
    if (!a.verified.empty()) {
        g.macro.inputs = a.verified; // stopped while shortening it
        g.macro.path = a.verifiedPath;
        autoStats.result = fmt::format("Stopped: kept the verified macro with {} inputs", a.verified.size());
    }
    a = AutoBot{};
    autoStats.verifying = autoStats.trimming = false;
    autoStats.ahead = -1;
}
struct $modify(GeniePlay, PlayLayer) {
    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();
        for (auto ghost : {&s_ghost, &s_ghost2, &s_icon, &s_icon2}) {
            *ghost = PlayerObject::create(1, 1, this, this, true);
            (*ghost)->setVisible(false);
            (*ghost)->setID("trajectory-ghost"_spr);
            m_objectLayer->addChild(*ghost);
        }
        for (auto draw : {&s_glow, &s_draw}) {
            *draw = CCDrawNode::create();
            (*draw)->m_bUseArea = false;
            m_objectLayer->addChild(*draw, 1000);
        }
        s_glow->setBlendFunc({GL_SRC_ALPHA, GL_ONE});
        s_draw->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
        s_draw->setID("trajectory"_spr);
        s_icon->setID("search-icon"_spr);
        s_icon2->setID("search-icon-2"_spr);
        for (auto icon : {s_icon, s_icon2}) icon->setZOrder(1001);
        if (g.mode == Mode::Record && g.overdub < 0) setMode(Mode::Record); // new level: new macro and rate
    }

    // the editor button doesnt call onQuit, and other mods can replace the scene too. whatever is left of the last level is gone for good
    static void leave() {
        setStepPatch(false);
        if (g.mode == Mode::Auto) {
            g.mode = Mode::Off;
            if (g.autoTps) g.tps = 240;
            endAuto();
        }
        a = AutoBot{};
        s_ghost = s_ghost2 = s_icon = s_icon2 = nullptr;
        s_draw = s_glow = nullptr;
        s_hidden.clear();
    }
    void onQuit() {
        leave();
        PlayLayer::onQuit();
    }
    void opening(GJGameLevel* level) {
        leave();
        std::pair<int, std::string> now{level->m_levelID.value(), level->m_levelName};
        if (g.mode == Mode::Play && !s_lastLevel.second.empty() && now != s_lastLevel) { // a macro of the last level would only block the buttons here
            g.mode = Mode::Off;
            if (g.autoTps) g.tps = 240;
        }
        s_lastLevel = std::move(now);
    }
#if GEODE_COMP_GD_VERSION < 22090
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        opening(level);
        return PlayLayer::init(level, useReplay, dontCreateObjects);
    }
#else
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        opening(level);
        return PlayLayer::init(level, dontCreateObjects);
    }
#endif

    CheckpointObject* createCheckpoint() {
        auto cp = PlayLayer::createCheckpoint();
        if (cp && g.mode != Mode::Off) {
            auto f = static_cast<GenieCheckpoint*>(cp)->m_fields.self();
            f->frame = g.frame;
            f->p1.save(m_player1);
            if (m_player2) f->p2.save(m_player2);
        }
        return cp;
    }

    void loadFromCheckpoint(CheckpointObject* cp) {
        PlayLayer::loadFromCheckpoint(cp);
        s_loaded = cp;
    }

    void resetLevel() {
        if (g.mode != Mode::Off) GameToolbox::fast_srand(g.macro.seed);
        int const attempts = m_level->m_attempts.value();
        bool const wasCheated = g.cheated;
        s_loaded = nullptr;
        applyPhysicsFlags(this);
        PlayLayer::resetLevel();
        g.frame = 0;
        s_subStep = 0;
        s_carry = 0;
#ifdef GENIE_SELFTEST
        s_likeMegahack = Mod::get()->getLaunchFlag("like-megahack"), s_nextClick = 0, s_shift = Mod::get()->getLaunchFlag("old-frames") ? 0 : kFirstTick; // .old-frames has to fail
#endif
        if (wasCheated) m_level->m_attempts = attempts;
        // practice keeps the mark, its still the same cheated run
        g.cheated = g.cheating() || (s_loaded && wasCheated);
        if (s_loaded && g.mode != Mode::Off) restoreSnaps(this, s_loaded);

        if (g.mode == Mode::Record) {
            g.macro.truncate(g.frame, g.overdub);
            // state was saved with buttons down that nobody holds anymore
            for (bool p2 : {false, true})
                for (int b : {1, 2, 3})
                    if (g.macro.heldBefore(g.frame, b, p2) && (g.overdub < 0 || p2 == (g.overdub == 1))) {
                        g.macro.inputs.insert(g.macro.inputs.begin() + g.macro.indexAt(g.frame + 1), {g.frame, b, p2, false});
                        press(this, {g.frame, b, p2, false});
                    }
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (object == m_anticheatSpike) return PlayLayer::destroyPlayer(player, object);
        if (g.simulating) { s_ghostDead = true; return; }
        if (g.mode == Mode::Auto) {
#ifdef GENIE_SELFTEST
            if (s_check && !a.checkStates.empty()) a.checkStates.back().dead = true, a.checkStates.back().killer = object ? object->m_uniqueID : 0;
#endif
            if (a.died) return;
            a.died = true;
            a.deathX = GenieGame::where(player).x;
            a.deathY = GenieGame::where(player).y;
            a.killer = object ? object->m_objectID : 0;
            a.killed = player->getPosition(), a.killedV = static_cast<float>(player->m_yVelocity), a.killedSecond = player == m_player2;
#ifdef GENIE_SELFTEST
            deathLog += fmt::format("d {} {} {} {}\n", a.deathX, a.deathY, a.killer, player->m_yVelocity);
#endif
            a.deathTick = g.frame;
            return;
        }
        if (g.noclip) return;
#ifdef GENIE_SELFTEST
        if (g.mode == Mode::Play) if (auto const at = player->getPosition(); true) {
            if (object != m_anticheatSpike) s_playDeaths++;
            auto const& b = object ? object->getObjectRect() : CCRect{};
            std::ofstream(fromGeode(Mod::get()->getSaveDir()) / "died.txt", std::ios::app) << fmt::format("died while playing at tick {}, x {:.2f} y {:.2f}, object {} (id {}, type {}, groups {}) at {:.2f} {:.2f} {:.2f} {:.2f}", g.frame, at.x, at.y, object ? object->m_uniqueID : 0, object ? object->m_objectID : 0, object ? static_cast<int>(object->m_objectType) : -1, object ? object->m_groupCount : 0, b.getMinX(), b.getMinY(), b.getMaxX(), b.getMaxY()) << "\n";
        }
#endif
        countless([&] { PlayLayer::destroyPlayer(player, object); });
    }

    void levelComplete() {
        if (g.mode == Mode::Auto) { a.completed = true; return; }
        if (g.mode == Mode::Play) log::info("macro completed the level at tick {}", g.frame);
        countless([&] { PlayLayer::levelComplete(); });
    }
    void playEndAnimationToPos(CCPoint pos) {
        if (g.simulating) return;
        if (g.mode == Mode::Auto) { a.completed = true; return; }
        PlayLayer::playEndAnimationToPos(pos);
    }

    void activatePlatformerEndTrigger(EndTriggerGameObject* object, gd::vector<int> const& remapKeys) {
        if (g.simulating) return;
        if (g.mode == Mode::Auto) { a.completed = true; return; }
        if (g.mode == Mode::Play) log::info("macro completed the level at tick {}", g.frame);
        PlayLayer::activatePlatformerEndTrigger(object, remapKeys);
    }
    void checkpointActivated(CheckpointGameObject* object) {
        if (g.mode != Mode::Auto) PlayLayer::checkpointActivated(object); // the search would start there instead of where it wants to
    }

    // safe mode: test mode saves nothing, no progress no stats no rewards
    template <class F>
    void countless(F f) {
        bool const was = m_isTestMode;
        if (g.cheated || g.cheating()) m_isTestMode = true;
        f();
        m_isTestMode = was;
    }

    void updateVisibility(float dt) {
        if (g.mode == Mode::Auto && g.autoCamera && !a.viewing) return;
        if (g.mode == Mode::Auto && !g.autoCamera) { // only draw what will be seen
            auto const now = std::chrono::steady_clock::now();
            if (now - a.drawn < std::chrono::milliseconds(30)) return;
            a.drawn = now;
        }
        PlayLayer::updateVisibility(dt);
    }

    void startMusic() {
        if (g.mode != Mode::Auto) PlayLayer::startMusic();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (s_draw && g.mode != Mode::Auto) drawTrajectory(this);
        if (g.hitboxes && m_debugDrawNode) {
            m_isDebugDrawEnabled = true;
            m_debugDrawNode->setVisible(true);
            updateDebugDraw();
        }
    }
};

struct $modify(PauseLayer) {
    void goEdit() {
        GeniePlay::leave();
        PauseLayer::goEdit();
    }
};

// == commands

namespace genie {

void restartLevel() {
    Loader::get()->queueInMainThread([] {
        auto pl = PlayLayer::get();
        if (!pl) return;
        pl->removeAllCheckpoints(); // also unregisters their markers from the level grid
        if (pl->m_isPracticeMode && g.mode != Mode::Record) pl->togglePracticeMode(false);
        pl->resetLevel();
    });
}

geode::Mod* runningCbf() {
    static auto const cbf = Loader::get()->getLoadedMod("syzzi.click_between_frames");
    return cbf && !cbf->getSettingValue<bool>("soft-toggle") ? cbf : nullptr;
}

void setMode(Mode mode) {
    if (mode != Mode::Off && runningCbf()) return; // the menu says why
    auto pl = PlayLayer::get();
    if (mode == Mode::Auto) {
        if (!pl) { autoStats.result = "Open a level first"; return; }
        pl->removeAllCheckpoints();
    }
    if (g.autoTps) {
        if (mode == Mode::Auto || (mode == Mode::Record && g.overdub < 0)) pickTps(mode == Mode::Auto);
        else if (mode == Mode::Off) g.tps = 240; // back to vanilla
    }
    if (g.mode == Mode::Auto && pl) {
        // our states never had markers, removeAllCheckpoints would mess up the grid here
        pl->m_checkpointArray->removeAllObjects();
        pl->m_isPracticeMode = false;
        auto const done = autoStats.result;
        endAuto();
        if (mode != Mode::Off) autoStats.result = done;
        for (auto& n : std::exchange(s_hidden, {})) n->setVisible(true);
        for (auto p : {pl->m_player1, pl->m_player2}) if (p) {
            p->setVisible(p == pl->m_player1);
            for (CCNode* trail : {static_cast<CCNode*>(p->m_regularTrail), static_cast<CCNode*>(p->m_shipStreak), static_cast<CCNode*>(p->m_waveTrail)}) if (trail) trail->setVisible(true);
        }
        for (auto icon : {s_icon, s_icon2}) icon->setVisible(false);
        s_draw->clear();
        s_glow->clear();
    }
    g.mode = mode;
    if (mode == Mode::Play) {
        g.tps = g.macro.tps;
        g.legacy = g.macro.legacy;
    }
    else if (mode == Mode::Auto || (mode == Mode::Record && g.overdub < 0)) {
        g.macro = {};
        g.macro.tps = g.tps;
        g.macro.legacy = g.legacy;
        if (pl) {
            g.macro.level = pl->m_level->m_levelName;
            g.macro.levelID = pl->m_level->m_levelID.value();
        }
    }
    if (mode == Mode::Auto) {
        a = AutoBot{};
        autoStats = {};
    }
    else restartLevel();
}

void shortenMacro() {
    auto const macro = g.macro;
    setMode(Mode::Auto);
    if (g.mode != Mode::Auto) return;
    g.macro = macro;
    g.tps = macro.tps;
    g.legacy = macro.legacy;
    a.best = macro.inputs;
    a.cut = Schedule::kNever;
    a.shortenOnly = a.verifying = autoStats.verifying = true;
}

void finishTrimming() { a.finishNow = true; }

#ifdef GENIE_SELFTEST
std::string dumpSearch(std::filesystem::path const& path) {
    std::ofstream out(path);
    out << deathLog;
    for (auto& i : a.furthestInputs) out << "m " << i.frame << ' ' << i.down << '\n';
    if (a.walk) for (auto& [id, n] : a.walk->offs) out << "g " << id << ' ' << n << ' ' << a.walk->saves << '\n';
    if (a.walk) for (auto& c : a.walk->all.cells) if (c.state.cp) {
        auto const p = static_cast<GenieCheckpoint*>(c.state.cp.data())->m_player1Checkpoint->m_position;
        out << "w " << c.frame << ' ' << p.x << ' ' << p.y << ' ' << c.tries << ' ' << c.away << ' ' << c.world % 1000 << ' ' << c.due << '\n';
    }
    int l = 0, cells = 0;
    for (auto& layer : a.explorer.layers) {
        for (auto& r : layer.regions) for (auto& c : r.cells) if (c.state.cp) {
            auto p = static_cast<GenieCheckpoint*>(c.state.cp.data())->m_player1Checkpoint->m_position;
            out << "c " << l << ' ' << p.x << ' ' << p.y << ' ' << r.kind << ' ' << r.tries << ' ' << c.tries << '\n';
            cells++;
        }
        l++;
    }
    for (auto o : CCArrayExt<GameObject*>(PlayLayer::get()->m_objects)) {
        auto b = o->getObjectRect();
        if (o->m_objectType != GameObjectType::Decoration)
            out << "o " << static_cast<int>(o->m_objectType) << ' ' << b.getMinX() << ' ' << b.getMinY() << ' ' << b.getMaxX() << ' ' << b.getMaxY() << ' ' << o->m_objectID << '\n';
    }
    return fmt::format("{} layers, {} cells, window {}, limit {}, {} sweeps, {} of {} objects reset", l, cells, a.explorer.window, a.explorer.limit, a.explorer.sweeps, a.resettable ? a.resettable->count() : 0, PlayLayer::get()->m_objects->count());
}
#endif

// shortcut: this just guesses from the gap size, set the tps by hand if its too low
static double tpsFromGaps(PlayLayer* pl) {
    std::unordered_map<int, std::vector<Span>> columns;
    float speed = 311.58f;
    for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) {
        switch (o->m_objectID) { // speed portals
            case 202: speed = std::max(speed, 387.42f); break;
            case 203: speed = std::max(speed, 468.f); break;
            case 1334: speed = std::max(speed, 576.f); break;
        }
        if (o->m_objectType != GameObjectType::Solid && o->m_objectType != GameObjectType::Hazard) continue;
        auto r = o->getObjectRect();
        for (int c = static_cast<int>(std::ceil(r.getMinX() / 15)); c * 15 <= r.getMaxX(); c++)
            columns[c].push_back({r.getMinY(), r.getMaxY()});
    }
    std::vector<float> rooms;
    for (auto& [c, spans] : columns)
        if (float room = tightestClearance(std::move(spans)); room >= 0) rooms.push_back(room);
    return tpsForClearances(std::move(rooms), speed);
}

void pickTps(bool forSearch) {
    auto pl = PlayLayer::get();
    if (!pl) return;
    auto text = std::string(pl->m_level->m_levelName) + "\n" + pl->m_level->getUnpackedLevelDescription();
#ifdef GENIE_SELFTEST
    log::info("gaps: {} tps", tpsFromGaps(pl));
#endif
    if (double named = tpsFromText(text); named > 0) {
        g.tps = named;
        g.tpsReason = fmt::format("{:.0f}: named in the level's description", named);
        return;
    }
    if (forSearch) { // if a human beat it then at 240, and more tps only makes every try slower
        g.tps = kLeastTps;
        g.tpsReason = "240: the game's own rate, the Pathfinder measures what a gap needs if it is too slow";
        return;
    }
    g.tps = tpsFromGaps(pl);
    g.tpsReason = fmt::format("{:.0f}: from the tightest gaps in the level", g.tps);
}

} // namespace genie
