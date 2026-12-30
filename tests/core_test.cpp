#include "../src/core.hpp"
#include "../src/gdr2.hpp"
#include "../src/solve.hpp"
#include "../src/walk.hpp"
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace genie;

// .gdr2 files: everything comes back, the ticks count from 1 in there, and broken ones dont crash
static void files() {
    Macro m;
    m.tps = 6000.5, m.legacy = true, m.seed = 0xfedcba9876543210ull, m.level = "Life goes on", m.levelID = 151553378;
    m.inputs = {{0, 1, false, true}, {0, 1, false, false}, {0, 1, true, true} /* player 1 always comes first in a tick */, {90, 1, false, true}, {90, 1, false, true}, {1000000, 1, false, false}, {1000000, 1, true, false}};
    m.path = {{0, 105, Macro::kNobody, Macro::kNobody}, {5.2f, 110.5f, 5.2f, -3.1f}};
    auto const data = gdr2::write(m);
    Macro back;
    CHECK(!gdr2::read(data, back));
    CHECK(back.inputs == m.inputs && back.tps == m.tps && back.seed == m.seed && back.legacy && back.level == m.level && back.levelID == m.levelID);
    CHECK(back.path.size() == 2 && std::abs(back.path[1][1] - 110.5f) < .05f && back.path[0][2] == Macro::kNobody);
    CHECK(data.substr(data.size() - 12, 1) == std::string(1, 1 << 1 | 1)); // first input: tick 1, down
    for (size_t n = 0; n < data.size(); n++) { Macro cut; CHECK(gdr2::read(std::string_view(data).substr(0, n), cut)); }
    std::mt19937 rng(1);
    for (int i = 0; i < 20000; i++) { Macro junk; auto d = data; d[3 + rng() % (d.size() - 3)] = static_cast<char>(rng()); (void)gdr2::read(d, junk); }
    // letting go of a button nobody holds does nothing, pressing it twice does
    m.inputs = {{1, 1, false, false}, {2, 1, false, true}, {3, 1, false, true}, {4, 1, false, false}, {5, 1, false, false}, {5, 1, true, false}, {6, 3, false, true}, {7, 2, false, false}};
    CHECK(withoutIdle(m.inputs).size() == 4);
    CHECK(!gdr2::read(gdr2::write(m), back = {}) && back.inputs == withoutIdle(m.inputs)); // with the buttons to walk
    CHECK(exactTps(3192) == 3192 && exactTps(31413) == kPairTps);
    CHECK(nextTps(240) == 960 && nextTps(960) == 1920 && nextTps(1920) == 3840 && nextTps(40000) == kPairTps);
    CHECK(tickOffset("genie", 0) == 0 && tickOffset("genie", kFormat) == 1 && tickOffset("xdBot", 0) == 1);
}

// A cube, spikes on the ground and one that moves up and down over it: the solver has to find a way, and it has to be right.
static void solve() {
    auto w = std::make_shared<sim::World>();
    w->objects.resize(1);
    w->end = 1500;
    w->heights.assign(20, {105}); // there is something everywhere, otherwise it counts as outside of the level
    for (int t = 0; t < 1400; t++) {
        sim::Frame f;
        f.x = t * 1.2983f;
        f.at = static_cast<uint32_t>(w->nearby.size());
        for (int i = 0; i < 6; i++) {
            float const x = 300 + i * 190.f, y = i % 2 ? 105.f : 150 + 45 * std::sin(t * .02f);
            if (std::abs(x - f.x) > 75) continue;
            sim::Object o;
            o.id = i + 1, o.type = sim::Hazard, o.x = o.lastX = x, o.y = o.lastY = y;
            o.box = {x - 3, y - 6, x + 3, y + 6};
            o.col = static_cast<int16_t>(x / 100), o.row = static_cast<int16_t>(y / 100);
            w->nearby.push_back(static_cast<uint32_t>(w->objects.size()));
            w->rects.push_back(o.box);
            w->ids.push_back(o.id);
            w->objects.push_back(o);
            f.hazards++;
        }
        w->frames.push_back(f);
    }
    sim::State start;
    start.p[0].y = 105, start.p[0].speed = .9f, start.p[0].ground = start.p[0].ground2 = true;
    auto run = [&](auto hold) { auto s = start; for (int t = 0; t < 1400 && !s.dead && !s.done; t++) sim::Sim(*w, s).tick(hold(t)); return s; };
    CHECK(run([](int) { return 0; }).dead && run([](int) { return 1; }).dead);
    sim::Solver solver(w, start, {.threads = 2});
    while (solver.result() == sim::Solver::Running) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(solver.result() == sim::Solver::Solved);
    solver.stop();
    auto const& way = solver.route();
    auto const s = run([&](int t) { return t < static_cast<int>(way.size()) ? way[t] : 0; });
    CHECK(s.done && !s.dead);
    // a little off the plan: the rest of it still does it, without searching again
    auto off = start;
    for (int t = 0; t < 100; t++) sim::Sim(*w, off).tick(way[t]);
    off.p[0].y += off.p[0].ground ? 0 : .3f, off.p[0].x += .2f;
    sim::Solver again(w, off, {.threads = 2, .rest = {way.begin() + 100, way.end()}});
    while (again.result() == sim::Solver::Running) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(again.result() == sim::Solver::Solved && again.ticks() * 4 < solver.ticks());
    again.stop();
    auto r = off;
    for (auto hold : again.route()) if (!r.dead && !r.done) sim::Sim(*w, r).tick(hold);
    CHECK(r.done && !r.dead);
    // most of a plan: goes on from its end instead of looking for all of it again
    sim::Solver most(w, off, {.threads = 2, .rest = {way.begin() + 100, way.begin() + 1100}});
    while (most.result() == sim::Solver::Running) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(most.result() == sim::Solver::Solved && most.ticks() * 2 < solver.ticks());
    most.stop();
    r = off;
    for (auto hold : most.route()) if (!r.dead && !r.done) sim::Sim(*w, r).tick(hold);
    CHECK(r.done && !r.dead);
    // a plan that stops halfway is no way to the end
    sim::Solver half(w, off, {.threads = 2, .rest = {way.begin() + 100, way.begin() + 300}});
    while (half.result() == sim::Solver::Running) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    half.stop();
    r = off;
    for (auto hold : half.route()) if (!r.dead && !r.done) sim::Sim(*w, r).tick(hold);
    CHECK(half.result() == sim::Solver::Solved && r.done && !r.dead);
}

// An orb on the ground takes every click for a dash. A second one within the same tick jumps.
// what gets drawn in the editor
static void path() {
    Macro m;
    m.tps = 480;
    for (int f = 0; f < 80; f++) m.trace(f, {f * 1.f, 100, Macro::kNobody, Macro::kNobody});
    CHECK(m.path.size() == 10 && m.path[9][0] == 72);
    for (int f = 0; f < 20; f++) m.trace(f, {f * 1.f, 100, Macro::kNobody, Macro::kNobody}); // played again, left early
    CHECK(m.path.size() == 10);
    m.trace(16, {16, 130, Macro::kNobody, Macro::kNobody}); // another way from here on
    CHECK(m.path.size() == 3 && m.path[2][1] == 130);
    m.trace(64, {64, 100, 0, 0}); // a start in the middle of nowhere is no part of it
    CHECK(m.path.size() == 3);
}

static void trap() {
    sim::World w;
    w.objects.resize(2);
    auto& o = w.objects[1];
    o.id = 1, o.type = sim::DashOrb, o.flags = sim::Again, o.angle = 90, o.x = o.lastX = 45, o.y = o.lastY = 75;
    o.box = {27, 57, 63, 93};
    w.nearby = {1}, w.rects = {o.box}, w.ids = {1};
    for (int t = 0; t < 60; t++) w.frames.push_back({.others = 1, .x = t * 1.2983f});
    sim::State s;
    s.p[0].x = 20, s.p[0].y = 105, s.p[0].ground = s.p[0].ground2 = true;
    for (int t = 0; t < 4; t++) sim::Sim(w, s).tick(0);
    CHECK(sim::Sim::canAgain(s.p[0]));
    auto one = s, two = s;
    sim::Sim(w, one).tick(1);
    sim::Sim(w, two).tick(1 | sim::Sim::kAgain);
    CHECK(one.p[0].dashing && one.p[0].y == 105 && !two.p[0].dashing && two.p[0].y > 107 && two.hold == 1);
}

// The wide lane ends in a wall seconds later, the narrow one above it is the way. Alone, and for each player of a level for two.
static void lanes() {
    auto w = std::make_shared<sim::World>();
    w->objects.resize(9);
    auto put = [&](uint32_t id, sim::Rect box) {
        auto& o = w->objects[id];
        o.id = id, o.type = sim::Hazard, o.flags = sim::Extended, o.box = box, o.x = o.lastX = (box.x0 + box.x1) / 2, o.y = o.lastY = (box.y0 + box.y1) / 2;
        w->nearby.push_back(id), w->rects.push_back(box), w->ids.push_back(id);
    };
    put(1, {400, 220, 2400, 230}), put(2, {2390, 0, 2400, 225});
    for (uint32_t k = 0; k < 3; k++) { // up and down between spikes
        float const x = 420 + 100.f * k, y = k % 2 ? 252 : 275;
        put(3 + 2 * k, {x, 0, x + 6, y - 18}), w->objects[3 + 2 * k].box.y0 = 225, w->rects.back().y0 = 225;
        put(4 + 2 * k, {x, y + 18, x + 6, 900});
    }
    for (int t = 0; t < 2000; t++) w->frames.push_back({.hazards = 8, .x = t * 1.2983f});
    for (int two = 0; two < 2; two++) {
        w->two = two;
        if (two) w->second = w->frames;
        sim::State s;
        s.dual = two, s.freeCamera = true;
        for (auto& p : s.p) p.mode = sim::Ship, p.y = p.lastY = 120;
        sim::Solver solver(w, s, {.threads = 2, .width = 64, .aside = true});
        while (solver.result() == sim::Solver::Running && solver.ticks() < 10'000'000) std::this_thread::yield();
        solver.stop();
        CHECK(solver.result() == sim::Solver::Solved);
    }
}

// In a dual the gravity of both is linked when they are in the same gamemode, and the game takes a wave for a cube there.
static void linked() {
    sim::World w;
    w.objects.resize(2);
    auto& o = w.objects[1];
    o.id = 1, o.type = sim::GravityToggle, o.x = o.lastX = 100, o.y = o.lastY = 300, o.box = {90, 260, 110, 340}, o.col = 1, o.row = 3;
    w.nearby = {1}, w.rects = {o.box}, w.ids = {1};
    for (int t = 0; t < 20; t++) w.frames.push_back({.others = 1, .x = 90 + t * 1.2983f});
    for (auto mode : {sim::Cube, sim::Ship}) {
        sim::State s;
        s.dual = s.freeCamera = true;
        for (auto& p : s.p) p.x = p.lastX = 90;
        s.p[0].mode = sim::Wave, s.p[0].y = s.p[0].lastY = 150, s.p[1].mode = mode, s.p[1].y = s.p[1].lastY = 300, s.p[1].down = true;
        sim::Sim(w, s).tick(0);
        CHECK(!s.p[1].down && s.p[0].down == (mode == sim::Cube));
    }
}

// A player that is somewhere else than the recorded one: what follows it comes along, and a pad can turn it around.
static void elsewhere() {
    auto w = std::make_shared<sim::World>();
    w->objects.resize(3);
    auto& block = w->objects[1];
    block.id = 1, block.flags = sim::FollowsX, block.x = block.lastX = 100, block.y = block.lastY = 200, block.box = {85, 185, 115, 215};
    auto& pad = w->objects[2];
    pad.id = 2, pad.type = sim::YellowPad, pad.flags = sim::Turns, pad.x = pad.lastX = 600, pad.y = pad.lastY = 95, pad.col = 6, pad.box = {585, 90, 615, 100};
    w->nearby = {1, 2}, w->rects = {block.box, pad.box}, w->ids = {1, 2};
    for (int t = 0; t < 60; t++) w->frames.push_back({.x = 100, .y = 230, .followAt = 0, .follow = 1});
    w->columns = 40;
    for (int c = 0; c < 40; c++) w->places.push_back({.at = 1, .others = 1, .x = c * sim::World::kPlace, .y = 230, .followAt = 0, .follow = 1});
    for (auto& f : w->places) if (std::abs(f.x - 600) > 75) f.others = 0;
    auto run = [&](float x, float y, int ticks) {
        sim::State s;
        s.p[0].x = s.p[0].lastX = x, s.p[0].y = s.p[0].lastY = y, s.p[0].ground = s.p[0].ground2 = true;
        s.place = w->placeAt(0, x);
        for (int t = 0; t < ticks && !s.dead; t++) sim::Sim(*w, s).tick(0);
        return s;
    };
    CHECK(run(400, 230, 20).p[0].y == 230 && run(400, 230, 20).p[0].x > 420); // still on the block
    block.flags = 0;
    CHECK(run(400, 230, 20).p[0].y < 230);
    auto const back = run(575, 105, 20);
    CHECK(!back.dead && back.p[0].left && back.p[0].x < 575);
    // another recording, where the player was here
    auto other = std::make_shared<sim::World>();
    for (int t = 0; t < 60; t++) other->frames.push_back({.x = 400 + t * 1.2983f});
    w->others = {other};
    CHECK(run(400, 105, 1).world == 1 && run(500, 105, 1).world == 0);
}

// A spider bounces off a pad on the ceiling, the orb up there still counts: the next click jumps from the ground.
static void bounce() {
    sim::World w;
    w.objects.resize(4);
    auto put = [&](uint32_t id, uint8_t type, uint32_t flags, float y, float half) {
        auto& o = w.objects[id];
        o.id = id, o.type = type, o.flags = flags, o.x = o.lastX = 400, o.y = o.lastY = y, o.col = 4, o.row = static_cast<int16_t>(y / 100), o.box = {400 - 15 * half, y - 15 * half, 400 + 15 * half, y + 15 * half};
        w.nearby.push_back(id), w.rects.push_back(o.box), w.ids.push_back(id);
    };
    put(1, sim::SpiderPad, sim::Down, 268, .5f);
    put(2, sim::YellowOrb, 0, 262, .6f);
    put(3, sim::Solid, 0, 285, 1);
    for (int t = 0; t < 40; t++) w.frames.push_back({.others = 2, .solids = 1, .x = 400, .y = 103});
    sim::State s;
    auto& p = s.p[0];
    p.x = p.lastX = 390, p.y = p.lastY = 103.5f, p.mode = sim::Spider, p.ground = p.ground2 = true;
    for (int t = 0; t < 30; t++) {
        sim::Sim(w, s).tick(t == 2 || t == 4);
    }
    CHECK(!s.dead && !p.down && p.y > 110 && p.y < 200);
}

// A dash orb that was turned upwards sends the player down when it is mirrored.
static void rules() {
    // a robot that lets go within the same tick hops lower than one that holds for a tick
    sim::World flat;
    for (int t = 0; t < 60; t++) flat.frames.push_back({.x = t * 1.2983f});
    auto top = [&](uint8_t first) {
        sim::State s;
        s.p[0].mode = sim::Robot, s.p[0].y = 105, s.p[0].ground = s.p[0].ground2 = true;
        CHECK(sim::Sim::canAgain(s.p[0]));
        float most = 0;
        for (int t = 0; t < 50; t++) sim::Sim(flat, s).tick(t ? 0 : first), most = std::max(most, s.p[0].y);
        return most;
    };
    CHECK(top(0) == 105 && top(sim::Sim::kAgain) > 115 && top(sim::Sim::kAgain) < top(1) - .1f);

    // two orbs at once: the one in the section before comes first, although what follows the player is last in the list,
    // and it can still be clicked when it was turned off since
    sim::World w;
    w.objects.resize(3);
    for (int i : {1, 2}) {
        auto& o = w.objects[i];
        o.id = i, o.type = i == 1 ? sim::YellowOrb : sim::DashOrb, o.x = o.lastX = i == 1 ? 110 : 90, o.y = o.lastY = 250, o.box = {o.x - 18, 232, o.x + 18, 268};
        o.col = i == 1, o.row = 2;
    }
    w.objects[2].flags = sim::FollowsX;
    w.nearby = {1, 2}, w.rects = {w.objects[1].box, w.objects[2].box}, w.ids = {1, 2};
    w.frames = {{.others = 2, .x = 100, .followAt = 1, .follow = 1}, {.others = 1, .x = 100}, {.x = 100}, {.x = 100}};
    sim::State s;
    s.p[0].mode = sim::Ship, s.p[0].x = 100, s.p[0].y = 250, s.p[0].released = true;
    sim::Sim(w, s).tick(0);
    CHECK(s.p[0].rings[0] == 2 && s.p[0].rings[1] == 1);
    sim::Sim(w, s).tick(1);
    CHECK(s.p[0].dashing);
    // in the frame where it starts to follow it is marked, but not on the list yet. it is still there
    w.frames[0].follow = 0;
    s = {};
    s.p[0].mode = sim::Ship, s.p[0].x = 100, s.p[0].y = 250, s.p[0].released = true;
    sim::Sim(w, s).tick(0);
    CHECK(s.p[0].rings[0] == 2 && s.p[0].rings[1] == 1);
    w.frames[0].follow = 1;

    // two black orbs on each other push a ufo down, only a third click in the same tick makes it jump instead
    for (int i : {1, 2}) w.objects[i].type = sim::BlackOrb, w.objects[i].flags = sim::Again, w.objects[i].x = w.objects[i].lastX = 100, w.objects[i].box = {82, 232, 118, 268};
    w.rects = {w.objects[1].box, w.objects[2].box};
    auto speed = [&](uint8_t clicks) {
        sim::State ufo;
        ufo.p[0].mode = sim::Ufo, ufo.p[0].x = 100, ufo.p[0].y = 250, ufo.p[0].released = true;
        sim::Sim(w, ufo).tick(0);
        CHECK(sim::Sim::canAgain(ufo.p[0]) == 2);
        sim::Sim(w, ufo).tick(clicks);
        return ufo.p[0].vy;
    };
    CHECK(speed(1) < 0 && speed(1 | sim::Sim::kAgain) < 0 && speed(1 | sim::Sim::kTwice) > 0);

    // four of them: five clicks
    w.objects.resize(5), w.nearby = {1, 2, 3, 4}, w.ids = {1, 2, 3, 4}, w.rects.assign(4, w.objects[1].box);
    for (int i : {3, 4}) w.objects[i] = w.objects[1], w.objects[i].id = i;
    w.frames[0] = w.frames[1] = {.others = 4, .x = 100};
    {
        sim::State ufo;
        ufo.p[0].mode = sim::Ufo, ufo.p[0].x = 100, ufo.p[0].y = 250, ufo.p[0].released = true;
        sim::Sim(w, ufo).tick(0);
        auto less = ufo;
        sim::Sim(w, less).tick(1 | sim::Sim::kAgain | sim::Sim::kTwice);
        sim::Sim(w, ufo).tick(1 | sim::Sim::kFour);
        CHECK(less.p[0].vy < 0 && ufo.p[0].vy > 0);
        auto many = w; // out of eight it cannot jump with eight clicks
        many.objects.resize(9), many.nearby = many.ids = {1, 2, 3, 4, 5, 6, 7, 8}, many.rects.assign(8, w.objects[1].box);
        for (int i = 5; i < 9; i++) many.objects[i] = w.objects[1], many.objects[i].id = i;
        many.frames[0] = many.frames[1] = {.others = 8, .x = 100};
        sim::State stuck;
        stuck.p[0].mode = sim::Ufo, stuck.p[0].x = 100, stuck.p[0].y = 250, stuck.p[0].released = true;
        sim::Sim(many, stuck).tick(0);
        sim::Sim(many, stuck).tick(1 | sim::Sim::kAgain | sim::Sim::kTwice | sim::Sim::kFour);
        CHECK(stuck.p[0].vy < 0);
        ufo.used[19] = 12345; // what was used before is still known after that many clicks
        for (int i = 0; i < 10; i++) sim::Sim(w, ufo).tick(0), sim::Sim(w, ufo).tick(1 | sim::Sim::kFour);
        CHECK(std::find(ufo.used.begin(), ufo.used.end(), 12345u) != ufo.used.end());
    }

    // 700 pads on the same spot: each one is remembered until the player is past it, and only then its place is free again
    {
        std::vector<float> ends;
        for (int i = 0; i < 3000; i++) ends.push_back(1000 + i * .1f);
        sim::Been been;
        been.move(ends, 1000);
        for (uint32_t i = 0; i < 700; i++) been.set(i);
        been.move(ends, 1030); // the first 100 are behind
        CHECK(!been.has(50) && been.has(150) && been.has(699) && !been.has(700) && !been.has(1024 + 50));
        been.set(1024 + 50);
        CHECK(been.has(1024 + 50) && !been.has(50));
    }

    // a spider that jumps by a click hits the moving block that was over it a tick ago
    sim::World lane;
    lane.objects.resize(2);
    auto& block = lane.objects[1];
    block.id = 1, block.type = sim::Solid, block.col = 1, block.row = 3, block.x = 150, block.lastX = 115, block.y = block.lastY = 315, block.box = {135, 300, 165, 330};
    lane.nearby = {1}, lane.rects = {block.box}, lane.ids = {1};
    lane.frames = {{.solids = 1, .x = 100}, {.x = 100}};
    sim::State spider;
    spider.freeCamera = true;
    spider.p[0].mode = sim::Spider, spider.p[0].x = 100, spider.p[0].y = 103.5f, spider.p[0].ground = spider.p[0].ground2 = true;
    sim::Sim(lane, spider).tick(1);
    CHECK(spider.p[0].down && std::abs(spider.p[0].y - 286.5f) < 1);
}

// Clicks that do nothing go away, gaps that nobody fits through are found, and the rate for a whole level
static void cleanup() {
    auto world = [](float at, float gap) { // two spikes above each other at x 200
        sim::World w;
        w.objects.resize(3), w.end = 1000, w.two = true;
        w.heights.assign(12, {300});
        for (int i : {1, 2}) {
            auto& o = w.objects[i];
            o.id = i, o.type = sim::Hazard, o.flags = sim::Extended, o.x = o.lastX = 200, o.y = o.lastY = 300;
            o.box = i == 1 ? sim::Rect{199, at - gap / 2 - 2000, 201, at - gap / 2} : sim::Rect{199, at + gap / 2, 201, at + gap / 2 + 2000};
        }
        w.nearby = {1, 2}, w.rects = {w.objects[1].box, w.objects[2].box}, w.ids = {1, 2};
        for (int t = 0; t < 300; t++) w.frames.push_back({.hazards = 2, .x = t * 1.2983f});
        return w;
    };
    auto two = std::make_shared<sim::World>(world(320, 40));
    sim::State s;
    s.freeCamera = s.dual = true;
    for (auto& p : s.p) p.mode = sim::Wave, p.y = 300, p.speed = .9f;
    std::mt19937 random(5);
    std::vector<uint8_t> way;
    for (sim::State now = s; way.size() < 290;) { // the first one stays near the gap, the second one just flips around
        way.push_back(static_cast<uint8_t>((now.p[0].y < 320) | (now.p[1].y + static_cast<float>(random() % 9) - 4 < 320) << 1));
        sim::Sim(*two, now).tick(way.back());
        CHECK(!now.dead);
    }
    auto clicks = [](std::vector<uint8_t> const& in, int k) { int n = 0; for (size_t t = 0, held = 0; t < in.size(); held = in[t++] >> k & 1) n += held != static_cast<size_t>(in[t] >> k & 1); return n; };
    sim::Solver idle(two, s, {.threads = 1});
    idle.stop();
    auto const few = idle.shortened(way, true, 5);
    std::printf("clicks %d and %d, shortened %d and %d\n", clicks(way, 0), clicks(way, 1), clicks(few, 0), clicks(few, 1));
    CHECK(few.size() == way.size() && clicks(way, 1) > 60 && clicks(few, 0) <= 8 && clicks(few, 1) <= 8);
    sim::State now = s;
    for (auto hold : few) sim::Sim(*two, now).tick(hold);
    CHECK(!now.dead && now.p[1].x > 300);

    s.dual = false, s.p[0].mode = sim::Ship, s.p[0].x = 130, s.frame = 100;
    CHECK(!sim::tooSmall(world(300, 30.1f), s, 150));
    auto const small = sim::tooSmall(world(300, 29.95f), s, 150);
    CHECK(small && std::abs(small->room - 29.95f) < .01f && small->size == 30 && std::abs(small->x - 200) < 3);
    CHECK(!sim::tooSmall(world(300, 29.95f), s, 40)); // too far away to say anything
    // on top of a block it may be smaller than the player, that one only gets pushed out. many ticks in a step: it is said to be unreachable when they are not counted
    auto pushed = world(332, 24);
    pushed.objects[1].type = sim::Solid, pushed.sub = 12;
    for (auto& f : pushed.frames) f.dt = 60 / 3192.f;
    CHECK(!sim::tooSmall(pushed, s, 150));
    s.p[0].mini = true;
    CHECK(!sim::tooSmall(world(300, 29.95f), s, 150));
}

// Spams a green orb with a ship or swing to stay at one height above 1000 TPS. It fell through all of them: one tick after the click that goes the wrong way
static void green() {
    for (auto mode : {sim::Ship, sim::Swing}) {
        auto w = std::make_shared<sim::World>();
        w->objects.resize(2), w->end = 4000, w->two = true, w->sub = 12;
        w->heights.assign(80, {300});
        auto& o = w->objects[1];
        o.id = 1, o.type = sim::GreenOrb, o.flags = sim::Again | sim::Extended, o.x = o.lastX = 500, o.y = o.lastY = 300, o.box = {-500, 0, 3500, 600};
        w->nearby = {1}, w->rects = {o.box}, w->ids = {1};
        for (int t = 0; t < 280; t++) w->frames.push_back({.others = 1, .x = t * 1.2983f, .dt = 60 / 3192.f});
        sim::State s;
        s.freeCamera = s.dual = true;
        for (auto& p : s.p) p.mode = mode, p.y = 300, p.speed = .9f;
        sim::Solver solver(w, s, {.threads = 1});
        solver.stop();
        float off = 0;
        for (int t = 0, ticks = 0; t < 3192; t++) {
            sim::Sim(*w, s).tick(solver.steer(s, 0, 300.4f, 0, 0, ticks), 0);
            off = std::max(off, std::abs(s.p[0].y - 300.4f));
        }
        std::printf("green orb: %.2f off\n", off);
        CHECK(!s.dead && off < 1);
    }
}

// One small wave in a diagonal tunnel, half a unit higher than it has to be: up, and down. Slopes pull a wave in from one unit away
static void diagonal() {
    for (bool rises : {true, false}) for (float room : {.5f, -.1f}) {
        sim::World w;
        w.objects.resize(1), w.end = 1000, w.heights.assign(12, {300});
        auto put = [&](uint8_t type, uint8_t slope, sim::Rect box) {
            auto& o = w.objects.emplace_back();
            o.id = static_cast<uint32_t>(w.ids.size() + 1), o.type = type, o.slope = slope, o.flags = sim::Extended | (slope && rises ? sim::Uphill : 0), o.box = box;
            o.x = o.lastX = (box.x0 + box.x1) * .5f, o.y = o.lastY = (box.y0 + box.y1) * .5f;
            w.ids.push_back(o.id), w.nearby.push_back(o.id), w.rects.push_back(type == sim::Slope ? box.scaled(2, 2) : box);
        };
        float const high = 6 * std::sqrt(2.f) + 1 + room;
        auto low = [&](int i) { return rises ? 300.f + 30 * i : 360.f - 30 * i; }; // of each column
        for (int i = 0; i < 3; i++) put(sim::Slope, rises ? 7 : 4, {200.f + 30 * i, low(i), 230.f + 30 * i, low(i) + 30}), put(sim::Slope, rises ? 6 : 5, {200.f + 30 * i, low(i) + high, 230.f + 30 * i, low(i) + high + 30});
        for (int i = 0; i < 3; i++) put(sim::Solid, 0, {200.f + 30 * i, -900, 230.f + 30 * i, low(i)}), put(sim::Solid, 0, {200.f + 30 * i, low(i) + high + 30, 230.f + 30 * i, 1900});
        for (int t = 0; t < 300; t++) w.frames.push_back({.others = 6, .solids = 6, .x = t * 1.2983f});
        sim::State s;
        s.freeCamera = true, s.height = 3000;
        s.p[0].mode = sim::Wave, s.p[0].mini = true, s.p[0].wide = 6, s.p[0].y = 340, s.p[0].speed = .9f;
        int const sub = sim::subOf(3600);
        auto const fast = std::make_shared<sim::World const>(sim::resampled(w, 0, 298, 3600. / sub / 240, sub));
        sim::Solver solver(fast, s, {.threads = 2, .width = 96, .many = true, .unit = 3600.f / sub / 240});
        for (int i = 0; i < (room > 0 ? 2000 : 400) && solver.result() == sim::Solver::Running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        solver.stop();
        std::printf("diagonal %s, room %.1f: x %.0f, %.1fM ticks\n", rises ? "up" : "down", room, solver.reached(), solver.ticks() / 1e6);
        CHECK((solver.result() == sim::Solver::Solved) == (room > 0));
    }
}

// A wave goes up or down 1.3 units in every tick, so at some heights a tight gap can not be reached at 240.
static double least(float at, float room) {
    sim::World w;
    w.objects.resize(3), w.end = 1000;
    w.heights.assign(12, {300});
    for (int i : {1, 2}) {
        auto& o = w.objects[i];
        float const y = i == 1 ? at - 5 - room / 2 - 300 : at + 5 + room / 2 + 300;
        o.id = i, o.type = sim::Hazard, o.flags = sim::Extended, o.x = o.lastX = 200, o.y = o.lastY = 300, o.box = {199, y - 300, 201, y + 300};
    }
    w.nearby = {1, 2}, w.rects = {w.objects[1].box, w.objects[2].box}, w.ids = {1, 2};
    for (int t = 0; t < 300; t++) w.frames.push_back({.hazards = 2, .x = t * 1.2983f});
    sim::State s;
    s.freeCamera = true;
    s.p[0].mode = sim::Wave, s.p[0].y = 300, s.p[0].speed = .9f;
    auto const twice = sim::resampled(w, 10, 110, 2.5);
    CHECK(twice.ticks() == 250 && std::abs(twice.frames[5].x - w.frames[12].x) < .01f && std::abs(twice.frames[7].dt - .1f) < 1e-5f);
    std::atomic<bool> const stop = false;
    double const exact = sim::leastTps(w, s, 250, 240, room < 1 ? 1e6 : 960, {.threads = 2, .width = 64}, stop, &s, 250);
    if (room >= 1) { // the quick look says 960 when that is enough, and then the lowest one for the whole level
        double const rough = sim::leastTps(w, s, 250, 240, 960, {.threads = 2, .width = 64}, stop, &s, 250, nullptr, true);
        CHECK(exact > 240 ? rough == 960 : rough == exact || rough == 960); // it does not try 240 for as long
        if (exact > 240) { double const whole = sim::lowestTps(w, s, 240, 240, 960, 1e6, {.threads = 2, .width = 64}, stop); CHECK(whole > 240 && whole < 700); }
    }
    return exact;
}
static void rate() {
    CHECK(least(300, 20) == 240);
    double low = 1e9, high = 0;
    for (float at : {300.f, 300.6f, 301.3f, 301.9f}) { double const tps = least(at, 2); low = std::min(low, tps), high = std::max(high, tps); }
    std::printf("tight gap: %.0f to %.0f tps\n", low, high);
    CHECK(low == 240 && high > 240 && high < 700);
    CHECK(least(300, -1) == 0); // no rate helps there
    // a ufo between blocks that leave its core one unit, only spamming a black orb keeps it there
    sim::World w;
    w.objects.resize(4), w.end = 1000;
    w.heights.assign(12, {300});
    for (int i : {1, 2, 3}) {
        auto& o = w.objects[i];
        o.id = i, o.type = i < 3 ? sim::Solid : sim::BlackOrb, o.flags = i < 3 ? 0 : sim::Again, o.x = o.lastX = 200, o.y = o.lastY = i == 1 ? 280.f : i == 2 ? 320.f : 300.f;
        o.box = {i < 3 ? 160.f : 100.f, o.y - (i < 3 ? 15 : 60), 260, o.y + (i < 3 ? 15 : 60)}, o.col = 2, o.row = static_cast<int16_t>(i + 1);
    }
    w.nearby = w.ids = {1, 2, 3}, w.rects = {w.objects[1].box, w.objects[2].box, w.objects[3].box};
    for (int t = 0; t < 230; t++) w.frames.push_back({.solids = 2, .others = 1, .x = 60 + t * 1.2983f});
    sim::State ufo;
    ufo.freeCamera = true;
    ufo.p[0].mode = sim::Ufo, ufo.p[0].x = 60, ufo.p[0].y = 300, ufo.p[0].speed = .9f, ufo.p[0].released = true;
    sim::Solver held(std::make_shared<sim::World const>(sim::resampled(w, 0, 220, 3000. / 7 / 240, 7)), ufo, {.threads = 2, .width = 96, .many = true, .unit = 3000.f / 7 / 240});
    for (int i = 0; i < 2000 && held.result() == sim::Solver::Running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    std::printf("held in a gap: x %.0f, %.1fM ticks\n", held.reached(), held.ticks() / 1e6);
    CHECK(held.result() == sim::Solver::Solved);
    held.stop();
}
static void waves() {
    // two waves, each of them has a gap with .1 units of room in its lane. solved one after the other, and both live when they fly together
    auto two = std::make_shared<sim::World>();
    two->objects.resize(5), two->end = 1000, two->two = true;
    two->heights.assign(12, {300});
    for (int i = 1; i < 5; i++) {
        auto& o = two->objects[i];
        float const y = (i < 3 ? 200.7f : 400.3f) + (i % 2 ? -1 : 1) * (5.05f + 60);
        o.id = i, o.type = sim::Hazard, o.flags = sim::Extended, o.x = o.lastX = 200, o.y = o.lastY = y, o.box = {195, y - 60, 215, y + 60};
        two->nearby.push_back(i), two->rects.push_back(o.box), two->ids.push_back(i);
    }
    for (int t = 0; t < 300; t++) two->frames.push_back({.hazards = 4, .x = t * 1.2983f});
    sim::State pair;
    pair.freeCamera = pair.dual = true;
    for (int i : {0, 1}) pair.p[i].mode = sim::Wave, pair.p[i].y = i ? 400.f : 200.f, pair.p[i].speed = .9f, pair.p[i].wide = 10;
    int const sub = sim::subOf(24000);
    auto const both = std::make_shared<sim::World const>(sim::resampled(*two, 0, 280, 24000. / sub / 240, sub));
    auto const start = pair;
    sim::Solver lanes(both, pair, {.threads = 2, .width = 96, .many = true, .unit = 24000.f / sub / 240});
    for (int i = 0; i < 4000 && lanes.result() == sim::Solver::Running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    std::printf("two lanes: x %.0f, %.1fM ticks\n", lanes.reached(), lanes.ticks() / 1e6);
    CHECK(lanes.result() == sim::Solver::Solved && lanes.route().empty()); // not by the beam
    lanes.stop();
    for (auto hold : lanes.inputs()) if (!pair.dead) sim::Sim(*both, pair).tick(hold);
    CHECK(!pair.dead && pair.p[0].x > 300 && pair.p[1].y > 300);
    // the same, but the second one flies through a speed portal before that. it counts for both, so the first one needs another way
    auto fast = std::make_shared<sim::World>(*both);
    fast->objects.resize(6);
    auto& boost = fast->objects[5];
    boost.id = 5, boost.type = sim::Modifier, boost.special = 203, boost.col = 1, boost.row = 4, boost.x = boost.lastX = 100, boost.y = boost.lastY = 400, boost.box = {85, 310, 115, 490};
    fast->nearby = fast->ids = {5, 1, 2, 3, 4}, fast->rects.clear();
    for (int i : fast->ids) fast->rects.push_back(fast->objects[i].box);
    for (auto& f : fast->frames) f.at = 0, f.others = 1, f.solids = 0, f.hazards = 4;
    pair = start;
    sim::Solver boosted(fast, pair, {.threads = 2, .width = 96, .many = true, .unit = 24000.f / sub / 240});
    for (int i = 0; i < 4000 && boosted.result() == sim::Solver::Running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(boosted.result() == sim::Solver::Solved && boosted.route().empty());
    boosted.stop();
    for (auto hold : boosted.inputs()) if (!pair.dead) sim::Sim(*fast, pair).tick(hold);
    CHECK(!pair.dead && pair.p[0].speed == 1.3f && pair.p[0].x > 300);
    // nothing in the way, but there is a ufo portal high up that the first one has no reason to take: then the second one has to
    auto fork = std::make_shared<sim::World>(*both);
    auto& door = fork->objects[1];
    door.type = sim::UfoPortal, door.flags = 0, door.col = 2, door.row = 3, door.x = door.lastX = 200, door.y = door.lastY = 340, door.box = {185, 320, 215, 360};
    fork->nearby = fork->ids = {1}, fork->rects = {door.box}, fork->objects.resize(2);
    for (auto& f : fork->frames) f.at = 0, f.others = 1, f.solids = f.hazards = 0;
    pair = start, pair.p[0].y = pair.p[1].y = 230;
    sim::Solver split(fork, pair, {.threads = 2, .width = 96, .many = true, .unit = 24000.f / sub / 240});
    for (int i = 0; i < 4000 && split.result() == sim::Solver::Running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(split.result() == sim::Solver::Solved);
    split.stop();
    for (auto hold : split.inputs()) if (!pair.dead) sim::Sim(*fork, pair).tick(hold);
    CHECK(!pair.dead && pair.p[0].mode == sim::Wave && pair.p[1].mode == sim::Ufo);
    // behind it only waves fit through, so both stay one when any route is fine
    auto slit = std::make_shared<sim::World>(*fork);
    for (sim::Rect box : {sim::Rect{290, -500, 300, 223}, sim::Rect{290, 237, 300, 900}}) {
        auto& o = slit->objects.emplace_back();
        o.id = static_cast<uint32_t>(slit->ids.size() + 1), o.type = sim::Hazard, o.flags = sim::Extended, o.box = box, o.x = o.lastX = 295, o.y = o.lastY = (box.y0 + box.y1) * .5f;
        slit->ids.push_back(o.id), slit->nearby.push_back(o.id), slit->rects.push_back(box);
    }
    for (auto& f : slit->frames) f.hazards = 2;
    pair = start, pair.p[0].y = pair.p[1].y = 230;
    sim::Solver either(slit, pair, {.threads = 2, .width = 96, .patience = 0, .any = true, .many = true, .unit = 24000.f / sub / 240});
    for (int i = 0; i < 4000 && either.result() == sim::Solver::Running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(either.result() == sim::Solver::Solved);
    either.stop();
    for (auto hold : either.inputs()) if (!pair.dead) sim::Sim(*slit, pair).tick(hold);
    CHECK(!pair.dead && pair.p[0].mode == sim::Wave && pair.p[1].mode == sim::Wave);
    // the recorded player was 1.5 units further, so everything that triggers did came that much too early
    auto early = *two;
    for (auto& f : early.frames) f.x += 1.5f;
    auto const shifted = sim::resampled(early, 0, 280, 24000. / sub / 240, sub);
    auto late = start;
    for (int t = 0; t < 40 * sub; t++) sim::Sim(shifted, late).tick(t % 2 ? 3 : 0);
    CHECK(!late.dead && std::abs(shifted.frames[late.frame].x - late.p[0].x) < .7f);
    // two small waves in a steep zigzag tunnel with 3.6 units of room. aiming at one height for a while ends at the next slope
    auto zigzag = std::make_shared<sim::World>();
    zigzag->end = 1000, zigzag->two = true, zigzag->heights.assign(12, {300}), zigzag->objects.resize(1);
    auto put = [&](uint8_t type, uint8_t slope, uint32_t flags, sim::Rect box) {
        auto& o = zigzag->objects.emplace_back();
        o.id = static_cast<uint32_t>(zigzag->ids.size() + 1), o.type = type, o.slope = slope, o.flags = flags | sim::Extended, o.box = box;
        o.x = o.lastX = (box.x0 + box.x1) * .5f, o.y = o.lastY = (box.y0 + box.y1) * .5f;
        zigzag->ids.push_back(o.id), zigzag->nearby.push_back(o.id), zigzag->rects.push_back(type == sim::Slope ? box.scaled(2, 2) : box);
    };
    for (int i = 0; i < 6; i++) for (bool top : {false, true}) {
        float const x = 100.f + i * 30, y = top ? 217.f : 200.f;
        put(sim::Slope, top ? i % 2 ? 5 : 6 : i % 2 ? 4 : 7, i % 2 ? 0 : sim::Uphill, {x, y, x + 30, y + 60});
    }
    put(sim::Hazard, 0, 0, {100, -500, 280, 200}), put(sim::Hazard, 0, 0, {100, 277, 280, 900});
    for (int t = 0; t < 300; t++) zigzag->frames.push_back({.others = 12, .hazards = 2, .x = t * 1.2983f});
    pair = start;
    for (auto& p : pair.p) p.mini = true, p.wide = 6, p.y = 208;
    auto const steep = std::make_shared<sim::World const>(sim::resampled(*zigzag, 0, 280, 24000. / sub / 240, sub));
    sim::Solver tunnel(steep, pair, {.threads = 2, .width = 96, .many = true, .unit = 24000.f / sub / 240});
    for (int i = 0; i < 4000 && tunnel.result() == sim::Solver::Running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    // out of a tip and then over everything is not the way, only a ufo may
    auto open = std::make_shared<sim::World>(*steep);
    for (auto& f : open->frames) f.hazards = 0;
    sim::Solver hull(open, pair, {.threads = 1});
    hull.stop();
    auto over = pair.p[0];
    over.x = 250, over.y = 300, over.mode = sim::Wave;
    CHECK(hull.outside(over));
    over.y = 230;
    CHECK(!hull.outside(over));
    over.y = 300, over.mode = sim::Ufo;
    CHECK(!hull.outside(over));
    std::printf("zigzag: x %.0f, %.1fM ticks\n", tunnel.reached(), tunnel.ticks() / 1e6);
    CHECK(tunnel.result() == sim::Solver::Solved);
    tunnel.stop();
    for (auto hold : tunnel.inputs()) if (!pair.dead) sim::Sim(*steep, pair).tick(hold);
    CHECK(!pair.dead && pair.p[0].x > 300 && pair.p[1].x > 300);
    std::map<int, sim::State> flight; // the rate for a whole level, before any search
    for (int t = 0; t < steep->ticks(); t++) { auto& at = flight[t] = pair; at.p[0].x = at.p[1].x = steep->frames[t].x; }
    CHECK(sim::rateOfLevel(*steep, flight) == 0 && sim::rateOfLevel(*open, flight) == 0); // 3.6 units are enough for the usual ones
    auto narrow = *steep;
    for (auto& o : narrow.objects) if (o.type == sim::Slope && o.top()) o.box.y0 -= 2, o.box.y1 -= 2; // with 3 nothing gets through: slopes pull a wave in from one unit away
    double const whole = sim::rateOfLevel(narrow, flight);
    std::printf("whole level: %.0f tps\n", whole);
    CHECK(whole > 960 && whole < 20000);
}
static void tiny() {
    // a small spider upside down under a block: its movement gets lost in the rounding, so it only lands in every 8th tick. measured in the game
    sim::World roof;
    roof.objects.resize(2), roof.end = 1000, roof.heights.assign(12, {300});
    auto& block = roof.objects[1];
    block.id = 1, block.type = sim::Solid, block.x = block.lastX = 6000, block.y = block.lastY = 225, block.box = {5000, 210, 7000, 240}, block.flags = sim::Extended;
    roof.nearby = roof.ids = {1}, roof.rects = {block.box}, roof.end = 9000;
    for (int t = 0; t < 40; t++) roof.frames.push_back({.solids = 1, .x = 6000 + t * 1.2983f});
    auto const under = sim::resampled(roof, 0, 38, 2, 106);
    sim::State hangs;
    hangs.freeCamera = true;
    auto& hung = hangs.p[0];
    hung.mode = sim::Spider, hung.mini = hung.down = hung.ground = hung.ground2 = true, hung.x = hung.lastX = 6000, hung.y = hung.lastY = 201.9f, hung.speed = 1.3f, hung.wide = hung.side();
    std::vector<int> stood;
    for (int t = 0; t < 400; t++) if (sim::Sim(under, hangs).tick(0); hung.vy == 0) stood.push_back(t);
    CHECK(!hangs.dead && stood.size() > 40 && stood[30] - stood[29] == 8 && stood[31] - stood[30] == 8);
    double const tps = least(300.6f, .05f); // way over what the search can try tick by tick
    std::printf("tiny gap: %.0f tps\n", tps);
    CHECK(tps > 2000 && tps < 60000);
}

// A spike in the way that only goes away after a click on an orb long before.
// A cube and a hazard that is just about as wide as it can jump: only taking off in the right part of a tick gets over
static void beats() {
    std::atomic<bool> const stop = false;
    sim::Solver::Options const o{.threads = 2, .width = 64};
    int always = 0, sometimes = 0;
    for (float wide = 94; wide < 98; wide += .25f) {
        sim::World w;
        w.objects.resize(2), w.end = 1000, w.heights.assign(12, {95});
        auto& h = w.objects[1];
        h.id = 1, h.type = sim::Hazard, h.flags = sim::Extended, h.box = {200, 90, 200 + wide, 100}, h.x = h.lastX = 200 + wide / 2, h.y = h.lastY = 95;
        w.nearby = {1}, w.rects = {h.box}, w.ids = {1};
        for (int t = 0; t < 400; t++) w.frames.push_back({.hazards = 1, .x = t * 1.2983f});
        sim::State s;
        s.p[0].y = 105, s.p[0].speed = .9f, s.p[0].ground = s.p[0].ground2 = true;
        auto solves = [&](int eighth) {
            auto b = std::make_shared<sim::World>(w);
            b->beat = {40, 0, 1 << eighth};
            sim::Solver v(b, s, {.threads = 2, .width = 64});
            for (int i = 0; i < 2000 && v.result() == sim::Solver::Running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return v.result() == sim::Solver::Solved;
        };
        if (sim::fits(w, s, 350, 240, 240, o, 5e5, stop)) {
            always++;
            CHECK(!sim::offbeat(w, s, 350, 240, o, stop));
            if (always == 1) CHECK(solves(0) && !solves(4)); // nothing here changes the part it is at
        }
        else if (sim::offbeat(w, s, 350, 240, o, stop)) sometimes++;
    }
    std::printf("wide jumps: %d work, %d only in another part of a tick\n", always, sometimes);
    CHECK(always > 2 && sometimes > 0 && sometimes < 6);
}

static void gate() {
    auto w = std::make_shared<sim::World>();
    w->objects.resize(3);
    auto& orb = w->objects[1];
    orb.id = 1, orb.type = sim::CustomOrb, orb.gate = 1, orb.col = 2, orb.row = 1, orb.x = orb.lastX = 200, orb.y = orb.lastY = 105, orb.box = {185, 90, 215, 120};
    auto& spike = w->objects[2];
    spike.id = 2, spike.type = sim::Hazard, spike.gate = 1, spike.col = 7, spike.row = 1, spike.x = spike.lastX = 700, spike.y = spike.lastY = 300, spike.box = {690, 0, 710, 9999};
    w->gates = {{.need = 1, .orbs = 1}};
    w->nearby = {1, 2}, w->rects = {orb.box, spike.box}, w->ids = {1, 2};
    for (int t = 0; t < 640; t++) w->frames.push_back({.others = 1, .hazards = 1, .x = t * 1.2983f});
    sim::State s;
    s.p[0].y = 105, s.p[0].ground = s.p[0].ground2 = true;
    auto fly = [&](std::vector<uint8_t> const& way) { auto x = s; for (auto hold : way) if (!x.dead) sim::Sim(*w, x).tick(hold); return x; };
    std::vector<uint8_t> way(639);
    CHECK(fly(way).dead);
    way[150] = 1;
    CHECK(!fly(way).dead && fly(way).clicks[0][0] == 1);
    auto const ahead = w->ahead(0);
    CHECK(ahead[100] == 1 && ahead[300] == 0);
    CHECK(!w->final(0));
    w->end = 900;
    CHECK(w->final(0)); // nothing but the end comes after it
    w->end = 1e9f;
    w->gates[0].must = true;
    sim::Solver solver(w, s, {.threads = 2, .width = 32});
    while (solver.result() == sim::Solver::Running) std::this_thread::yield();
    solver.stop();
    CHECK(solver.result() == sim::Solver::Solved && !fly(solver.route()).dead);

    // a key that counts twice for one door and is not enough for the next one, which takes three. and a block that only comes with it
    {
        auto v = *w;
        v.gates = {{.need = 2, .orbs = 1, .also = 2}, {.need = 3, .orbs = 1}};
        v.objects[1].type = sim::Switch, v.objects[1].special = 2;
        auto one = s;
        for (int t = 0; t < 639 && !one.dead; t++) sim::Sim(v, one).tick(0);
        CHECK(!one.dead && one.clicks[0][0] == 2 && one.clicks[0][1] == 2);
        CHECK(v.feeds(v.objects[1], 1) && v.ahead(1)[100] == 1 && !v.feeds(v.objects[2], 0));
        v.objects[2].gate = 2;
        for (uint32_t come : {0u, static_cast<uint32_t>(sim::Appears)}) {
            v.objects[2].flags = come, one = s;
            bool sealed = false;
            for (int t = 0; t < 639 && !one.dead; t++) { sim::Sim sim(v, one); sim.tick(0), sealed |= sim.sealed != 0; }
            CHECK(one.dead == !come);
            // a spike that only comes with the clicks is not what is in the way, a missing platform may be
            CHECK(sealed == (!come || sim::kindOf(v.objects[2].type) != 2));
        }
    }

    // doors that take a while: one that is only gone half a second after the click, and one that slides away
    {
        for (int t : {1, 4, 9, 18}) CHECK(sim::eased(t, 2, 0) == 0 && sim::eased(t, 2, 1) == 1);
        CHECK(sim::eased(0, 1, .3) == .3 && std::abs(sim::eased(1, 2, .25) - .125) < 1e-9 && std::abs(sim::eased(3, 2, .25) - .5) < 1e-9);
        auto v = *w;
        v.gates = {{.need = 1, .orbs = 1, .timer = 1, .delay = .5f}};
        v.objects[1].type = sim::Switch, v.objects[1].box = {185, 90, 215, 120};
        v.objects[2].flags = sim::Extended;
        auto fly = [&](float x) { v.objects[2].box = {x, 0, x + 20, 9999}, v.rects[1] = v.objects[2].box; auto one = s; for (int t = 0; t < 400 && !one.dead; t++) sim::Sim(v, one).tick(0); return one; };
        CHECK(fly(310).dead && !fly(345).dead); // 155 units later
        v.gates[0].by = 100; // too late for anybody
        CHECK(fly(345).dead);
        v.gates[0].by = 1e9f, v.gates[0].delay = 0;
        v.slides = {{.gate = 1, .y = 200, .takes = 1}};
        auto& door = v.objects[2];
        door.gate = 0, door.slide = 1, door.flags = sim::Slides | sim::Extended;
        v.nearby.push_back(2), v.rects.push_back({}), v.ids.push_back(2);
        for (auto& f : v.frames) f.followAt = 2, f.follow = 1;
        auto slide = [&](float x) { door.box = {x, 100, x + 20, 300}, v.rects[1] = v.rects[2] = door.box; auto one = s; for (int t = 0; t < 500 && !one.dead; t++) sim::Sim(v, one).tick(0); return one; };
        CHECK(slide(200).dead && !slide(260).dead && slide(260).since[0] > 0); // it has to be 20 units higher, thats 31 units later
        v.objects[1].box = {585, 90, 615, 120}, v.rects[0] = v.objects[1].box;
        CHECK(slide(260).dead);
    }

    // the gameplay gets rotated: goes on up from the same spot, and the speed forwards is the one to the side now
    {
        sim::World v;
        v.objects.resize(1), v.more.resize(1), v.end = 1e9f, v.turns = true;
        v.more[0].turn = sim::Rotates | sim::Sideways;
        for (int t = 0; t < 3; t++) v.frames.push_back({.x = t ? 500.f : 100.f, .sideways = t > 0});
        v.frames[0].jump[0] = 1;
        sim::State s;
        s.freeCamera = true, s.p[0].y = 500, s.p[0].x = 100, s.p[0].speed = .9f, s.p[0].wide = 30;
        sim::Sim(v, s).tick(0);
        CHECK(std::abs(s.p[0].x - 500) < 1 && std::abs(s.p[0].y - 101.298f) < .01f && s.p[0].vy == 5.193);
        sim::Sim(v, s).tick(0);
        CHECK(std::abs(s.p[0].y - 101.298f - 1.12f) < .01f); // and gravity slows it down
        s.p[0].mode = sim::Ship, s.p[0].x = 590, s.middle = 500, s.height = 200, s.freeCamera = false; // the border of the ship is right in front of it
        sim::Sim(v, s).tick(0), sim::Sim(v, s).tick(0);
        CHECK(s.dead);
    }

    // a force circle gets weaker the further down one is. measured in Dash at x 2587
    {
        sim::Player q;
        q.x = 2619.19f, q.y = 220.56f;
        sim::Object o;
        o.x = 2587, o.y = 235;
        CHECK(std::abs(sim::pushOf(q, o, {.toX = 26.7f, .force = true, .angle = -1.5707964f, .redirectMax = 2}) + .4592f) < .001f);
        CHECK(sim::pushOf(q, o, {.toX = 26.7f, .relative = true, .force = true, .redirectMin = 0, .redirectMax = 2}) == 0); // too far away
    }

    // who is it that ends at a wall
    for (int who : {0, 1}) {
        sim::World v;
        v.two = true, v.heights.assign(12, {300}), v.objects.resize(2), v.end = 1000;
        auto& wall = v.objects[1];
        wall.id = 1, wall.type = sim::Hazard, wall.flags = sim::Extended, wall.x = wall.lastX = 150, wall.y = wall.lastY = who ? 600.f : 200.f, wall.box = {140, wall.y - 180, 160, wall.y + 180};
        v.nearby = v.ids = {1}, v.rects = {wall.box};
        for (int t = 0; t < 300; t++) v.frames.push_back({.hazards = 1, .x = t * 1.2983f});
        sim::State duo;
        duo.dual = duo.freeCamera = true;
        for (auto& q : duo.p) q.mode = sim::Wave, q.wide = 10, q.speed = .9f;
        duo.p[0].y = 200, duo.p[1].y = 600;
        CHECK(sim::whoEnds(v, duo, 200) == who);
    }

    // a block in the lane of the first one that is gone after the second one touched a trigger in its own lane
    auto lane = std::make_shared<sim::World>();
    lane->two = true, lane->heights.assign(12, {300}), lane->objects.resize(3);
    auto &open = lane->objects[1], &wall = lane->objects[2];
    open.id = 1, open.type = sim::Switch, open.gate = 1, open.flags = sim::Extended, open.x = open.lastX = 100, open.y = open.lastY = 300, open.box = {92, 292, 108, 308};
    wall.id = 2, wall.type = sim::Solid, wall.gate = 1, wall.flags = sim::Extended, wall.x = wall.lastX = 200, wall.y = wall.lastY = 105, wall.box = {185, 90, 215, 120};
    lane->gates = {{1, 1, false, true}};
    lane->nearby = lane->ids = {1, 2}, lane->rects = {open.box, wall.box};
    for (int t = 0; t < 300; t++) lane->frames.push_back({.others = 1, .solids = 1, .x = t * 1.2983f});
    for (int who : {-1, 0}) for (float y : {300.f, 600.f}) { // the one at 600 flies past the trigger
        sim::State duo;
        duo.dual = duo.freeCamera = true;
        for (auto& q : duo.p) q.mode = sim::Wave, q.wide = 10;
        duo.p[0].y = 95, duo.p[1].y = y, duo.p[1].x = 90;
        for (int t = 0; t < 200 && !duo.dead; t++) sim::Sim(*lane, duo).tick(t % 2 ? 2 : 0, who);
        CHECK(duo.dead == (who < 0 && y > 500)); // alone it counts on the other one
    }

    // a gravity portal that a trigger takes away before somebody gets there
    for (float until : {150.f, 250.f}) {
        sim::World gone;
        gone.objects.resize(2), gone.heights.assign(12, {300}), gone.more.resize(1);
        auto& flip = gone.objects[1];
        flip.id = 1, flip.type = sim::GravityUp, flip.flags = sim::Extended | sim::Ends, flip.more = 0, gone.more[0].toX = until;
        flip.x = flip.lastX = 200, flip.y = flip.lastY = 105, flip.box = {185, 90, 215, 120};
        gone.nearby = gone.ids = {1}, gone.rects = {flip.box};
        for (int t = 0; t < 300; t++) gone.frames.push_back({.others = 1, .x = t * 1.2983f});
        auto one = s;
        for (int t = 0; t < 150; t++) sim::Sim(gone, one).tick(0);
        CHECK(!one.dead && one.p[0].down == (until > 200));
    }

    // a trigger in the air that the recording relies on: the route has to jump through it
    auto air = std::make_shared<sim::World>();
    for (int t = 0; t < 640; t++) air->frames.push_back({.x = t * 1.2983f});
    air->spots = {{385, 160, 415, 190}};
    air->heights.assign(20, {90}); // something in every section, or being in the air there counts as outside of the level
    sim::Solver jump(air, s, {.threads = 2, .width = 32});
    while (jump.result() == sim::Solver::Running) std::this_thread::yield();
    jump.stop();
    CHECK(jump.result() == sim::Solver::Solved);
    auto x = s;
    bool touched = false;
    for (auto hold : jump.route()) sim::Sim(*air, x).tick(hold), touched |= x.p[0].x > 370 && x.p[0].x < 430 && x.p[0].y > 145;
    CHECK(touched);
}

// In a level for two, nobody gets anywhere by leaving it over the top. For one it can be the way.
static void above() {
    auto w = std::make_shared<sim::World>();
    w->objects.resize(1);
    w->heights.assign(20, {105});
    for (int t = 0; t < 640; t++) w->frames.push_back({.x = t * 1.2983f});
    auto solve = [&](float y, bool two) {
        w->two = two;
        sim::State s;
        s.freeCamera = true;
        s.p[0].mode = sim::Ship, s.p[0].y = s.p[0].lastY = y;
        sim::Solver solver(w, s, {.threads = 2, .width = 32});
        while (solver.result() == sim::Solver::Running) std::this_thread::yield();
        solver.stop();
        return solver.result();
    };
    CHECK(solve(300, true) == sim::Solver::Solved);
    CHECK(solve(2500, true) == sim::Solver::Failed);
    CHECK(solve(2500, false) == sim::Solver::Solved);
}

static void mirrored() {
    sim::World w;
    w.objects.resize(2);
    auto& orb = w.objects[1];
    orb.id = 1, orb.type = sim::DashOrb, orb.angle = orb.lastAngle = -90, orb.x = orb.lastX = 400, orb.y = orb.lastY = 300, orb.col = 4, orb.row = 3, orb.box = {382, 282, 418, 318};
    w.nearby = {1}, w.rects = {orb.box}, w.ids = {1};
    for (int t = 0; t < 20; t++) w.frames.push_back({.others = 1, .x = 400, .y = 300});
    auto run = [&](uint32_t flags) {
        orb.flags = flags;
        sim::State s;
        auto& p = s.p[0];
        p.x = p.lastX = 390, p.y = p.lastY = 300;
        for (int t = 0; t < 12; t++) sim::Sim(w, s).tick(t > 2);
        CHECK(p.dashing);
        return p.y;
    };
    CHECK(run(0) > 310 && run(sim::Mirrored) < 290);
}

// Triggers can turn the buttons off and send a player somewhere, and things may chase the player's height.
static void triggers() {
    sim::World w;
    w.objects.resize(2);
    auto& orb = w.objects[1];
    orb.id = 1, orb.type = sim::YellowOrb, orb.flags = sim::FollowsY, orb.x = orb.lastX = 60, orb.y = orb.lastY = 150, orb.col = 0, orb.row = 1, orb.box = {42, 132, 78, 168};
    w.nearby = {1}, w.rects = {orb.box}, w.ids = {1};
    w.more.push_back({.toY = 200, .keepX = true});
    for (int t = 0; t < 40; t++) w.frames.push_back({.others = 1, .x = t * 1.2983f, .y = 105, .followAt = 0, .follow = 1, .locked = static_cast<uint8_t>(t < 10), .chase = .25f});
    auto start = [] { sim::State s; auto& p = s.p[0]; p.y = p.lastY = 105, p.ground = p.ground2 = true; return s; };
    auto s = start();
    for (int t = 0; t < 10; t++) sim::Sim(w, s).tick(1);
    CHECK(s.p[0].y == 105 && s.hold == 0); // no jump
    for (int t = 0; t < 4; t++) sim::Sim(w, s).tick(1);
    CHECK(s.p[0].y > 110 && s.lag > .5f && s.lag < s.p[0].y - 105); // jumps, and the orb goes after it
    w.frames[3].jump[0] = 1;
    s = start();
    for (int t = 0; t < 4; t++) sim::Sim(w, s).tick(0);
    CHECK(s.p[0].y == 200 && std::abs(s.p[0].x - 4 * 1.2983f) < .01f);
    w.more.push_back({.toY = 50, .relative = true, .keepX = true}); // and another one in the same tick
    w.more[0].next = static_cast<int>(w.more.size());
    s = start();
    for (int t = 0; t < 4; t++) sim::Sim(w, s).tick(0);
    CHECK(s.p[0].y == 250);
}

// 2.1 does 4 physics steps in a tick and does not round the speed
static void old() {
    auto fall = [](int steps, bool exact, int ticks) {
        sim::World w;
        w.steps = steps, w.exact = exact;
        for (int t = 0; t < 60; t++) w.frames.push_back({.dt = .0625f, .x = t * .3246f});
        sim::State s;
        s.p[0].y = 300;
        for (int t = 0; t < ticks; t++) sim::Sim(w, s).tick(0);
        return s.p[0];
    };
    CHECK(fall(4, true, 5).vy == fall(1, true, 20).vy && std::abs(fall(4, true, 5).y - fall(1, true, 20).y) < 1e-4f);
    auto const rough = fall(4, false, 5).vy, exact = fall(4, true, 5).vy;
    CHECK(exact < 0 && std::abs(rough * 1000 - std::round(rough * 1000)) < 1e-6 && std::abs(rough - exact) > 1e-9);
}

// platformer: the way goes around walls and through teleports, and the explorer leaves a room whose door needs a key from the other side
static void walking() {
    walk::Flow f;
    f.size(0, 90, 900, 600);
    f.fill(-1e6f, -1e6f, 1e6f, 90, 0);
    f.fill(300, 90, 330, 400, 0);
    f.solve({{600, 105}});
    CHECK(f.from(105, 105) > 20 && f.from(105, 105) < 40 && f.from(615, 105) < 2 && f.way(105, 105) == 1 && f.way(765, 105) == -1);
    f.link(75, 105, 585, 105);
    f.solve({{600, 105}});
    CHECK(f.from(105, 105) < 5 && f.way(165, 105) == -1);

    struct At { int x = 0; bool key = false; };
    std::mt19937 rng(3);
    walk::Walker<At> w;
    bool out = false;
    auto save = [&](At p, int t) { if (auto s = w.reach(p.x + 100 + p.key * 1000, p.x + 100, (p.x + 100) / 5 + p.key * 1000, p.key, static_cast<float>(60 - p.x), t)) *s = p; };
    save({}, 0);
    for (int n = 0; n < 20000 && !out; n++) {
        auto p = w.pick(rng).state;
        walk::Legs l;
        for (int t = 1; t < 60 && !out; t++) {
            l.next(rng, t, 1, false, false, .1);
            if (p.x + l.dir > (p.key ? 60 : 30) || p.x + l.dir < -40) break; // the door
            p.x += l.dir, p.key |= p.x == -40, out = p.x == 60;
            save(p, t);
        }
    }
    CHECK(out);
    w.max = 200;
    for (int i = 0; i < 5000; i++) w.reach(5000 + i, 5000 + i, 0, 0, 10, i), w.pick(rng);
    CHECK(w.cells.size() <= 200 && !w.cells[0].state.x);
}

// core_test [part parts]: only every `parts`th of them, to run them at the same time
// tight gaps between saws, turned spikes, things that move, and where the gameplay is sideways: the guides have to know them
static void shapes() {
    enum Kind { Saws, Diamonds, Moving, Turned, Count };
    for (int kind = 0; kind < Count; kind++) {
        sim::World w;
        w.objects.resize(1), w.end = 1000, w.heights.assign(12, {300});
        float const room = .2f, half = 5, reach = 30, up = kind == Moving ? .05f : 0; // units per tick
        auto put = [&](float y, float last) {
            auto& o = w.objects.emplace_back();
            o.id = y < 300 ? 1 : 2, o.type = sim::Hazard, o.flags = sim::Extended, o.x = o.lastX = 200, o.y = y, o.lastY = last, o.box = {200 - reach, y - reach, 200 + reach, y + reach};
            if (kind == Saws) o.radius = reach;
            if (kind == Diamonds) {
                o.flags |= sim::Turned, o.turned = static_cast<int>(w.boxes.size());
                w.boxes.push_back(sim::Box::around(o.x, o.y, reach * 1.41421356f, reach * 1.41421356f, .78539816f));
            }
            w.nearby.push_back(static_cast<uint32_t>(w.objects.size() - 1)), w.rects.push_back(o.box), w.ids.push_back(o.id);
        };
        for (int t = 0; t < 300; t++) {
            float const at = 300.4f + up * t, last = at - (t ? up : 0);
            if (!t || up > 0) put(at - half - room / 2 - reach, last - half - room / 2 - reach), put(at + half + room / 2 + reach, last + half + room / 2 + reach);
            w.frames.push_back({.at = static_cast<uint32_t>(w.nearby.size() - 2), .hazards = 2, .x = t * 1.2983f, .sideways = kind == Turned && t > 60});
        }
        w.turns = kind == Turned;
        if (w.turns) for (int t = 0; t <= 60; t++) w.frames[t].x += 150; // the first part is at the same x, with nothing there
        for (int t = 0; w.turns && t <= 60; t++) w.frames[t].hazards = 0;
        auto const strips = sim::stripsOf(w);
        auto const gaps = sim::Solver::findGaps(w, strips);
        int const there = 154; // its the frame at x 200
        auto& found = gaps.at(static_cast<size_t>((w.frames[there].x + strips.at(there)) / sim::Solver::kColumn));
        sim::Player q;
        q.mode = sim::Wave, q.wide = 10;
        CHECK(found.size() == 1);
        if (found.size() != 1) continue;
        std::printf("gap %d: middle %.2f of %.2f, room %.2f\n", kind, found[0].middle(q), 300.4f + up * there, found[0].room(q));
        CHECK(std::abs(found[0].room(q) - room) < .05f && std::abs(found[0].middle(q) + found[0].moves * (there - found[0].frame) - 300.4f - up * there) < .02f); // moves on while somebody is in that column
        if (w.turns) CHECK(strips.at(30) + w.frames[30].x != strips.at(there) + w.frames[there].x && gaps.at(static_cast<size_t>((w.frames[38].x + strips.at(38)) / sim::Solver::kColumn)).empty());
        // and somebody really gets through there
        int const sub = sim::subOf(24000), from = w.turns ? 62 : 0;
        sim::State s;
        s.freeCamera = true;
        s.p[0] = q, s.p[0].x = w.frames[from].x, s.p[0].y = 300 + up * from, s.p[0].speed = .9f;
        if (kind == Saws || kind == Diamonds) { // no way through half of that
            auto small = w;
            for (auto& o : small.objects) if (o.id) { float const by = o.id == 1 ? 2.f : -2.f; o.y += by, o.lastY += by, o.box.y0 += by, o.box.y1 += by; if (o.turned >= 0) small.boxes[o.turned].move(0, by); }
            for (size_t i = 0; i < small.nearby.size(); i++) small.rects[i] = small.objects[small.nearby[i]].box;
            for (float y : {-5000.f, 5600.f}) { // and none around them
                auto& o = small.objects.emplace_back();
                o.id = static_cast<uint32_t>(small.objects.size()), o.type = sim::Hazard, o.flags = sim::Extended, o.x = o.lastX = 200, o.y = o.lastY = y, o.box = {100, y - 5270, 300, y + 5270};
                small.nearby.push_back(static_cast<uint32_t>(small.objects.size() - 1)), small.rects.push_back(o.box), small.ids.push_back(o.id);
            }
            for (auto& f : small.frames) f.hazards = 4;
            for (auto world : {&w, &small}) if (auto const it = sim::tooSmall(*world, s, 300)) std::printf("too small at %.1f: %.2f\n", it->x, it->room);
            CHECK(!sim::tooSmall(w, s, 300));
            CHECK(sim::tooSmall(small, s, 300).has_value());
        }
        sim::Solver solver(std::make_shared<sim::World const>(sim::resampled(w, from, 280, 24000. / sub / 240, sub)), [&] { auto x = s; x.frame = x.frame2 = 0; return x; }(), {.threads = 2, .width = 96, .many = true, .unit = 24000.f / sub / 240});
        for (int i = 0; i < 4000 && solver.result() == sim::Solver::Running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::printf("gap %d: x %.0f, %.1fM ticks\n", kind, solver.reached(), solver.ticks() / 1e6);
        CHECK(solver.result() == sim::Solver::Solved);
        solver.stop();
    }
}

int main(int argc, char** argv) {
    int const parts = argc > 2 ? std::atoi(argv[2]) : 1, part = argc > 2 ? std::atoi(argv[1]) : 0;
    void (*const tests[])() = {rate, waves, tiny, shapes, old, walking, files, path, solve, trap, lanes, linked, elsewhere, bounce, triggers, mirrored, rules, cleanup, green, diagonal, beats, gate, above};
    for (int i = 0; i < static_cast<int>(std::size(tests)); i++) if (i % parts == part) {
        auto const began = std::chrono::steady_clock::now();
        tests[i]();
        if (auto const s = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(); s > 5) std::printf("test %d took %.0f s\n", i, s);
    }
    if (part) return 0;
    Macro m;
    m.inputs = {{30, 1, false, true}, {10, 1, false, true}, {20, 1, false, false}, {30, 1, true, true}};
    m.sort();
    CHECK(m.inputs[0].frame == 10 && !m.inputs[2].p2 && m.inputs[3].p2); // stable within a frame
    CHECK(m.indexAt(20) == 1 && m.indexAt(21) == 2 && m.indexAt(99) == 4);
    CHECK(m.heldBefore(20, 1, false) && !m.heldBefore(21, 1, false) && !m.heldBefore(10, 1, false));
    auto c = m; c.truncate(30, 1); CHECK(c.inputs.size() == 3 && !c.inputs.back().p2);
    m.truncate(20); CHECK(m.inputs.size() == 1);

    CHECK(tpsFromText("Verified by X on 360 FPS!") == 360);
    CHECK(tpsFromText("60fps or 240hz") == 240);
    CHECK(tpsFromText("level 128 with 999 fpsish, 5fps") == 0);

    CHECK(tpsFromText("re-uploaded for the Silent Levels List. [100,000 TPS]") == 100000);
    CHECK(tpsFromText("100k tps") == 100000 && tpsFromText("100.000fps, was 4 800 tps") == 100000);
    CHECK(tpsFromText("99999999999999999999 tps") == 0);

    CHECK(tightestClearance({}) < 0);
    CHECK(std::abs(tightestClearance({{50, 60}, {0, 30}, {72, 80}}) - 2.f) < 1e-4f);
    CHECK(tightestClearance({{0, 100}, {20, 30}, {105, 110}}) < 0); // nested spans, gap too small to enter
    CHECK(tpsForClearances({}, 311) == 240);
    CHECK(tpsForClearances({20, 20, 20}, 311) == 240);
    CHECK(tpsForClearances({.3f, 2, 2, 20}, 311) == 311); // one outlier ignored
    CHECK(tpsForClearances({.3f, .3f, .3f}, 576) == 960);
    std::vector<float> loose(1000, 20.f); for (int i = 0; i < 25; i++) loose[i] = .3f;
    CHECK(tpsForClearances(loose, 576) == 240); // 2.5% decoration noise ignored
    for (int i = 0; i < 100; i++) loose[i] = 2.f;
    CHECK(tpsForClearances(loose, 311) == 311); // 10% tight gaps count

    std::mt19937 rng(1);
    Schedule s;
    int fast = 0, slow = 0, once = 0, steered = 0;
    for (int t = 0; t < 1350; t++) {
        s.begin(rng, 0, 240);
        CHECK(s.next == 0);
        if (s.steering(0)) { steered++; continue; }
        int n = 0; for (int f = 0; f < 240; f++) n += s.flips(rng, f);
        fast += n > 40; slow += n > 1 && n <= 4; once += n == 1;
    }
    CHECK(fast > 50 && slow > 50 && once > 200); // spam, sparse clicking and single flips all get explored
    s.begin(rng, 10, 240, false); CHECK(s.next > 10);

    CHECK(steered > 300);
    // steering a wave (up or down by one unit per tick) holds the line
    s.origin = -1; s.slope = .25; s.lead = s.offset = 0;
    double y = 50;
    for (int f = 0; f < 400; f++) { y += s.wantUp(f, y, 0) ? 1 : -1; CHECK(std::abs(y - 50 - .25 * f) <= 2.1); }

    auto one = mergeHolds({{10, 1, false, true}, {12, 1, false, false}, {16, 1, false, true}, {20, 1, false, false}});
    CHECK((one[0] == Input{12, 1, false, true} && one[1] == Input{18, 1, false, false}));

    int nearDeath = 0, minCut = 1000;
    for (int t = 0; t < 1000; t++) {
        int c = pickCut(rng, 600, 1000);
        CHECK(c >= 600 && c < 1000 && pickCut(rng, 7, 0) == 7);
        nearDeath += c > 990;
        minCut = std::min(minCut, c);
    }
    CHECK(nearDeath > 300 && minCut < 650);

    // A trap: right after the start every path goes into the wrong gravity except one in 50. The wrong side is wide
    // open and leads much further than anything the right side shows at first, but only the right side has an exit.
    struct Pos { int step = 0; bool right = false; int y = 0; };
    long long total = 0;
    for (int seed = 0; seed < 20; seed++) {
        std::mt19937 r(seed);
        Explorer<Pos> e;
        bool isNew, out = false;
        *e.reach(r, 0, 0, 0, 0, isNew) = {};
        CHECK(isNew && !e.reach(r, 0, 0, 0, 0, isNew) && !isNew); // known and untried: nothing to store
        int tries = 0;
        for (; tries < 60000 && !out; tries++) {
            Pos p = e.pick(r);
            for (;;) {
                p.step++;
                if (p.step == 5) p.right = r() % 50 == 0;
                p.y += static_cast<int>(r() % 3) - 1;
                if (p.right ? std::abs(p.y) > 2 : p.step >= 80) break;
                if ((out = p.step == 120)) break;
                if (auto s = e.reach(r, p.step, p.right, p.y + 200, 0, isNew)) *s = p;
            }
        }
        CHECK(out);
        total += tries;
    }
    // memory stays bounded on long levels, recent layers and the start are kept
    Explorer<Pos> big;
    bool isNew;
    for (int l = 0; l < 4000; l++) for (int k = 0; k < 4; k++) for (uint32_t f = 0; f < 3; f++) {
        if (auto s = big.reach(rng, l, 0, k, f, isNew)) s->step = l;
        CHECK(big.cells <= big.max);
        if (l > 100) CHECK(big.pick(rng).step <= l);
    }
    CHECK(big.layers[0].regions[3].cells.size() == 3 && big.layers[3990].regions[0].cells.size() == 3);

    std::printf("core tests passed, %lld tries to leave the trap\n", total / 20);
}
