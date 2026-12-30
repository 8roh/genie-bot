#define _CRT_SECURE_NO_WARNINGS
// Compares the simulation with a tape of the real game (see .tape in ingame_test.cpp): sim_check <tape> [what to print]
#include "../src/solve.hpp"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
using namespace genie::sim;

template <class T> static void get(std::ifstream& in, std::vector<T>& v) {
    uint64_t n = 0;
    in.read(reinterpret_cast<char*>(&n), 8);
    v.resize(n);
    in.read(reinterpret_cast<char*>(v.data()), n * sizeof(T));
}
static World load(char const* path, std::vector<State>& real) {
    std::ifstream in(path, std::ios::binary);
    World w;
    get(in, w.objects), get(in, w.boxes), get(in, w.more), get(in, w.nearby), get(in, w.rects), get(in, w.ids), get(in, w.frames), get(in, w.second), get(in, w.places), get(in, w.rows[0]), get(in, w.rows[1]);
    uint64_t columns = 0;
    in.read(reinterpret_cast<char*>(&columns), 8);
    w.heights.resize(columns);
    for (auto& c : w.heights) get(in, c);
    std::vector<float> rest;
    get(in, rest);
    w.sectionX = rest[0], w.sectionY = rest[1], w.ceiling = rest[2], w.end = rest[3];
    w.fixGravity = rest[4], w.circles = rest[5], w.noSqueeze = rest[6], w.unlinked = rest[7], w.legacyRobot = rest[8], w.impulseFix = rest[9], w.two = rest[10], w.turnSync = rest[11], w.columns = rest[12];
    if (rest.size() > 14) w.exact = rest[13], w.steps = rest[14];
    get(in, w.gates), get(in, w.slides), get(in, w.ends);
    for (auto& f : w.frames) w.turns |= f.sideways;
    if (auto must = std::getenv("MUST")) for (; *must; must++) w.gates.at(*must - '0').must = true;
    // tapes from when it had just 4 gates: less at the end of each State
    uint64_t n = 0;
    in.read(reinterpret_cast<char*>(&n), 8);
    std::string const rest2(std::istreambuf_iterator<char>(in), {});
    size_t const size = n ? rest2.size() / n : 0;
    real.assign(n, {});
    for (size_t i = 0; i < n; i++) std::memcpy(static_cast<void*>(&real[i]), rest2.data() + i * size, std::min(size, sizeof(State)));
    return w;
}
static char const* const names[] = {"cube", "ship", "ball", "ufo", "wave", "robot", "spider", "swing"};
static void show(char const* what, State const& s) {
    for (int i = 0; i < 1 + s.dual; i++) {
        auto& p = s.p[i];
        std::printf("   %s%d x %.3f y %.3f vy %.4f %s%s%s ground %d%d boost %d off %d held %d%d rel %d dash %d slope %d%d stick %d angle %.1f spin %.0f speed %.1f standing %u used %u dead %d by %u\n", what, i, p.x, p.y, p.vy, names[p.mode], p.mini ? " mini" : "", p.down ? " up" : "",
            p.ground, p.ground2, p.boosted, p.gravityOff, p.held, p.fresh, p.released, p.dashing, p.onSlope, p.wasOnSlope, p.sticking, p.angle, p.spin, p.speed, p.standing, s.used[(s.usedAt + 9) % 10], s.dead, s.killer);
    }
}
// What the player meets between two x, as text, 7.5 units a letter. Marks the ways of the solver's furthest states.
static void map(World const& w, float x0, float x1, float y0, float y1) {
    int const cols = static_cast<int>((x1 - x0) / 7.5f), rows = static_cast<int>((y1 - y0) / 7.5f);
    std::vector<std::string> out(rows, std::string(cols, '.'));
    for (auto& f : w.frames) if (f.x >= x0 - 60 && f.x <= x1 + 60) for (uint32_t i = f.at, e = i + f.others + f.solids + f.hazards; i < e; i++) {
        auto& o = w.objects[w.nearby[i]];
        if (std::abs(o.x - f.x) > 20 && f.x > x0 && f.x < x1) continue;
        char const c = o.type == Solid ? '#' : o.type == Hazard ? '^' : o.type == Slope ? '/' : o.type == Modifier ? '>' : o.type == Special ? 's' : o.type == GravityUp ? 'U' : o.type == GravityDown ? 'D' : o.type == MiniSize ? 'm' : o.type == NormalSize ? 'M' : o.type == DualPortal ? '2' : o.type == SoloPortal ? '1' : o.type == ShipPortal ? 'S' : o.type == CubePortal ? 'C' : o.type == BallPortal ? 'B' : o.type == UfoPortal ? 'F' : o.type == WavePortal ? 'W' : o.type == Teleport ? 'T' : 'o';
        for (int r = 0; r < rows; r++) for (int k = 0; k < cols; k++) if (float const x = x0 + k * 7.5f + 3.75f, y = y0 + r * 7.5f + 3.75f; x > o.box.x0 - 2 && x < o.box.x1 + 2 && y > o.box.y0 - 2 && y < o.box.y1 + 2 && (out[r][k] == '.' || c == '^' || c == 'o')) out[r][k] = c;
    }
    for (int r = rows; r-- > 0;) std::printf("%5.0f %s\n", y0 + r * 7.5f, out[r].c_str());
}
static int solve(World world, State start, int argc, char** argv) {
    auto const t0 = std::chrono::steady_clock::now();
    auto seconds = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    Solver::Options o;
    o.log = [](int at, int end) { std::printf("  step %d is a dead end, another lane at step %d\n", end, at); };
    if (argc > 3) o.threads = std::atoi(argv[3]);
    double const limit = argc > 4 ? std::atof(argv[4]) : 40;
    if (argc > 5) o.width = std::atoi(argv[5]);
    if (argc > 6) o.seed = std::atoi(argv[6]);
    float const end = world.end;
    auto w = std::make_shared<World const>(std::move(world));
    start.dead = false;
    Solver solver(w, start, o);
    double told = 0;
    while (solver.result() == Solver::Running && seconds() < limit) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (seconds() - told > 4) told = seconds(), std::printf("  %4.1f s  x %.0f (%.1f %%)  back %d times  width %d  %.1f M ticks\n", told, solver.reached(), solver.reached() / end * 100, solver.backs(), solver.width(), solver.ticks() / 1e6);
    }
    std::printf("%s after %.1f s: x %.0f of %.0f (%.1f %%), back %d times, %.1f M ticks\n", solver.result() == Solver::Solved ? "SOLVED" : solver.result() == Solver::Failed ? "gave up" : "time is up", seconds(), solver.reached(), end, solver.reached() / end * 100, solver.backs(), solver.ticks() / 1e6);
    solver.stop();
    if (auto file = std::getenv("ROUTE")) { // to play it in the real game
        std::ofstream out(file);
        uint8_t last = start.hold;
        for (size_t t = 0; t < solver.route().size(); t++) for (int p = 0; p < 2; p++) {
            auto const h = solver.route()[t];
            for (int n = ((h ^ last) >> p & 1) + 2 * Sim::extra(h, p); n-- > 0;) out << "m " << t << ' ' << ((h >> p ^ n) & 1) << ' ' << p << '\n';
            last = (last & ~(1 << p)) | (h & 1 << p);
        }
    }
    if (auto file = std::getenv("BYTES")) { std::ofstream out(file, std::ios::binary); out.write(reinterpret_cast<char const*>(solver.route().data()), solver.route().size()); }
    if (auto file = std::getenv("TRAIL")) { // where it went
        std::ofstream out(file);
        State s = start;
        for (auto h : solver.route()) {
            out << s.p[0].x << ' ' << s.p[0].y;
            if (s.dual) out << ' ' << s.p[1].x << ' ' << s.p[1].y;
            out << '\n';
            Sim(*w, s).tick(h);
        }
    }
    if (solver.result() == Solver::Solved) { // once more from the start
        State s = start;
        int clicks = 0;
        for (auto h : solver.route()) clicks += h != s.hold, Sim(*w, s).tick(h);
        std::printf("  route: %zu ticks, %d changes, %s at x %.0f\n", solver.route().size(), clicks, s.done ? "finishes" : s.dead ? "DIES" : "does not finish", s.p[0].x);
    }
    else if (!solver.route().empty()) { // where it got stuck
        State s = start;
        for (auto h : solver.route()) Sim(*w, s).tick(h);
        show("end ", s);
        for (int hold : {0, 1}) {
            State t = s;
            for (int i = 0; i < 200 && !t.dead; i++) Sim(*w, t).tick(hold);
            show(hold ? "hold" : "let ", t);
            auto& f = w->frames[t.frame];
            for (uint32_t i = f.at, e = i + f.others + f.solids + f.hazards; i < e; i++)
                if (auto& o = w->objects[w->nearby[i]]; o.id == t.killer || (hold && std::abs(o.x - t.p[0].x) < 50 && std::abs(o.y - t.p[0].y) < 90)) std::printf("     %u type %d box %.1f %.1f %.1f %.1f last y %.1f r %.1f angle %.0f flags %d slope %d special %d\n", o.id, o.type, o.box.x0, o.box.y0, o.box.x1, o.box.y1, o.lastY - o.y, o.radius, o.angle, o.flags, o.slope, o.special);
            if (hold) for (int x = 0; x < 12; x++) std::printf("f%d ", (int)w->frames[std::min<int>(t.frame + x, w->ticks() - 1)].hazards);
        }
    }
    return 0;
}
template <class F> static void differences(Player const& a, Player const& b, F each) {
    if (std::abs(a.x - b.x) > .002) each("x", a.x, b.x);
    if (std::abs(a.y - b.y) > .002) each("y", a.y, b.y);
    if (auto const x = double(a.vy), y = double(b.vy); std::abs(x - y) > .001) each("vy", x, y);
    if (auto const x = double(a.ground), y = double(b.ground); std::abs(x - y) > .001) each("ground", x, y);
    if (auto const x = double(a.ground2), y = double(b.ground2); std::abs(x - y) > .001) each("ground2", x, y);
    if (auto const x = double(a.boosted), y = double(b.boosted); std::abs(x - y) > .001) each("boosted", x, y);
    if (auto const x = double(a.gravityOff), y = double(b.gravityOff); std::abs(x - y) > .001) each("gravityOff", x, y);
    if (auto const x = double(a.held), y = double(b.held); std::abs(x - y) > .001) each("held", x, y);
    if (auto const x = double(a.fresh), y = double(b.fresh); std::abs(x - y) > .001) each("fresh", x, y);
    if (auto const x = double(a.released), y = double(b.released); std::abs(x - y) > .001) each("released", x, y);
    if (auto const x = double(a.padded), y = double(b.padded); std::abs(x - y) > .001) each("padded", x, y);
    if (auto const x = double(a.dashing), y = double(b.dashing); std::abs(x - y) > .001) each("dashing", x, y);
    if (auto const x = double(a.onSlope), y = double(b.onSlope); std::abs(x - y) > .001) each("onSlope", x, y);
    if (auto const x = double(a.wasOnSlope), y = double(b.wasOnSlope); std::abs(x - y) > .001) each("wasOnSlope", x, y);
    if (auto const x = double(a.slopeTop), y = double(b.slopeTop); std::abs(x - y) > .001) each("slopeTop", x, y);
    if (auto const x = double(a.slopeFlip), y = double(b.slopeFlip); std::abs(x - y) > .001) each("slopeFlip", x, y);
    if (auto const x = double(a.slopeUnder), y = double(b.slopeUnder); std::abs(x - y) > .001) each("slopeUnder", x, y);
    if (auto const x = double(a.slopeCapped), y = double(b.slopeCapped); std::abs(x - y) > .001) each("slopeCapped", x, y);
    if (auto const x = double(a.slopeEnded), y = double(b.slopeEnded); std::abs(x - y) > .001) each("slopeEnded", x, y);
    if (auto const x = double(a.sticking), y = double(b.sticking); std::abs(x - y) > .001) each("sticking", x, y);
    if (auto const x = double(a.seen), y = double(b.seen); std::abs(x - y) > .001) each("seen", x, y);
    if (auto const x = double(a.teleported), y = double(b.teleported); std::abs(x - y) > .001) each("teleported", x, y);
    if (auto const x = double(a.outside), y = double(b.outside); std::abs(x - y) > .001) each("outside", x, y);
    if (auto const x = double(a.ringReady), y = double(b.ringReady); std::abs(x - y) > .001) each("ringReady", x, y);
    if (auto const x = double(a.hHead), y = double(b.hHead); std::abs(x - y) > .001) each("hHead", x, y);
    if (auto const x = double(a.dSlide), y = double(b.dSlide); std::abs(x - y) > .001) each("dSlide", x, y);
    if (auto const x = double(a.jStop), y = double(b.jStop); std::abs(x - y) > .001) each("jStop", x, y);
    if (auto const x = double(a.fFlip), y = double(b.fFlip); std::abs(x - y) > .001) each("fFlip", x, y);
    if (auto const x = double(a.force), y = double(b.force); std::abs(x - y) > .001) each("force", x, y);
    if (auto const x = double(a.noBoost), y = double(b.noBoost); std::abs(x - y) > .001) each("noBoost", x, y);
    if (auto const x = double(a.speed), y = double(b.speed); std::abs(x - y) > .001) each("speed", x, y);
    if (auto const x = double(a.slopeV), y = double(b.slopeV); std::abs(x - y) > .001) each("slopeV", x, y);
    if (auto const x = double(a.slopeAngle), y = double(b.slopeAngle); std::abs(x - y) > .001) each("slopeAngle", x, y);
    if (auto const x = double(a.slopeV0), y = double(b.slopeV0); std::abs(x - y) > .001) each("slopeV0", x, y);
    if (auto const x = double(a.slopeY), y = double(b.slopeY); std::abs(x - y) > .001) each("slopeY", x, y);
    if (auto const x = double(a.hold), y = double(b.hold); std::abs(x - y) > .001) each("hold", x, y);
    if (auto const x = double(a.dashY), y = double(b.dashY); std::abs(x - y) > .001) each("dashY", x, y);
    if (auto const x = double(a.groundV), y = double(b.groundV); std::abs(x - y) > .001) each("groundV", x, y);
    if (auto const x = double(a.flipAt), y = double(b.flipAt); std::abs(x - y) > .001) each("flipAt", x, y);
    if (auto const x = double(a.modeAt), y = double(b.modeAt); std::abs(x - y) > .001) each("modeAt", x, y);
    if (auto const x = double(a.spiderAt), y = double(b.spiderAt); std::abs(x - y) > .001) each("spiderAt", x, y);
    if (auto const x = double(a.slopeAt), y = double(b.slopeAt); std::abs(x - y) > .001) each("slopeAt", x, y);
    if (auto const x = double(a.snapDist), y = double(b.snapDist); std::abs(x - y) > .001) each("snapDist", x, y);
    if (auto const x = double(a.snapX), y = double(b.snapX); std::abs(x - y) > .001) each("snapX", x, y);
    if (auto const x = double(a.snapY), y = double(b.snapY); std::abs(x - y) > .001) each("snapY", x, y);
    if (auto const x = double(a.snapped), y = double(b.snapped); std::abs(x - y) > .001) each("snapped", x, y);
    if (auto const x = double(a.standing), y = double(b.standing); std::abs(x - y) > .001) each("standing", x, y);
    if (auto const x = double(a.slopeOn), y = double(b.slopeOn); std::abs(x - y) > .001) each("slopeOn", x, y);
    if (auto const x = double(a.slope2), y = double(b.slope2); std::abs(x - y) > .001) each("slope2", x, y);
    if (auto const x = double(a.maybeSlope), y = double(b.maybeSlope); std::abs(x - y) > .001) each("maybeSlope", x, y);
    if (auto const x = double(a.slopeId), y = double(b.slopeId); std::abs(x - y) > .001) each("slopeId", x, y);
    if (auto const x = double(a.lastTop), y = double(b.lastTop); std::abs(x - y) > .001) each("lastTop", x, y);
    if (auto const x = double(a.lastBottom), y = double(b.lastBottom); std::abs(x - y) > .001) each("lastBottom", x, y);
}
// Runs on by itself for as long as it is right, and says which hidden things were different before it went wrong.
static void drift(World const& w, std::vector<State> const& real) {
    State s = real[0];
    s.frame = s.frame2 = 0;
    std::map<std::string, int> since;
    int shown = 0, wrong = 0;
    for (int t = 0; t + 1 < (int)real.size(); t++) {
        if (s.dead || real[t].dead) { s = real[t], s.dead = false, s.frame = s.frame2 = t; since.clear(); }
        s.dead = false;
        Sim(w, s).tick(real[t + 1].hold);
        auto& r = real[t + 1];
        bool off = s.dual != r.dual;
        for (int i = 0; i < 1 + s.dual && !off; i++) off = std::abs(s.p[i].y - r.p[i].y) > .03 || std::abs(s.p[i].x - r.p[i].x) > .03;
        if (off && !real[t].dead && !r.dead) {
            wrong++;
            if (shown++ < 12) {
                std::printf("tick %d, dual %d %d:", t, s.dual, r.dual);
                for (auto& [k, v] : since) std::printf(" %s since %d", k.c_str(), v);
                std::puts("");
                show("sim ", s), show("real", r);
                for (int k = t - 2; k <= t + 1; k++) show("  before", real[k]);
                for (auto u : s.used) if (u) std::printf(" %u%s", u & 0x3fffffff, u >> 30 ? "*" : "");
                std::printf(" | real");
                for (int k = t - 3; k <= t; k++) { std::printf(" rings%d:", k); for (auto r : real[k].p[0].rings) std::printf(" %u", r); }
                for (auto u : real[t].used) if (u) std::printf(" %u%s", u & 0x3fffffff, u >> 30 ? "*" : "");
                std::puts("");
                auto& f = w.frames[t];
                for (uint32_t i = f.at; i < f.at + f.others + f.solids + f.hazards; i++) if (auto& o = w.objects[w.nearby[i]]; std::abs(o.x - r.p[0].x) < 50 && std::abs(o.y - r.p[0].y) < 60)
                    std::printf("     %u type %d box %.2f %.2f %.2f %.2f r %.1f angle %.0f flags %d special %d\n", o.id, o.type, o.box.x0, o.box.y0, o.box.x1, o.box.y1, o.radius, o.angle, o.flags, o.special);
            }
            s = r, s.dead = false, s.frame = s.frame2 = t + 1, since.clear();
            continue;
        }
        std::map<std::string, int> now;
        for (int i = 0; i < 1 + s.dual; i++) differences(s.p[i], r.p[i], [&](char const* k, double x, double y) {
            char text[90];
            std::snprintf(text, sizeof text, "%s%d(%.4g/%.4g)", k, i, x, y);
            std::string const name = std::string(k) + char('0' + i);
            bool had = false;
            for (auto& [o, v] : since) if (o.substr(0, o.find('(')) == name) now[o] = v, had = true;
            if (!had) now[text] = t;
        });
        since = now;
    }
    std::map<std::string, int> how;
    for (int t = 1; t + 1 < (int)real.size(); t++) if (!real[t].dead && !real[t - 1].dead) { // orbs that it touches
        State one = real[t];
        one.frame = one.frame2 = t, one.dead = false;
        Sim(w, one).tick(real[t + 1].hold);
        if (std::abs(one.p[0].y - real[t + 1].p[0].y) > .01) continue;
        auto a = one.p[0].rings, b = real[t + 1].p[0].rings;
        if (a == b) { if (a[0]) how["same"]++; continue; }
        { // when does the game forget them?
            auto& q = real[t].p[0];
            char k[80];
            std::snprintf(k, sizeof k, "| before: now %d of %d, button %d -> %d, sim keeps %d real %d", q.ringsNow, int(std::count_if(q.rings.begin(), q.rings.end(), [](auto r) { return r; })), real[t].hold, real[t + 1].hold, a[0] != 0, b[0] != 0);
            how[k]++;
        }
        bool const sameSet = std::is_permutation(a.begin(), a.end(), b.begin());
        if (how[std::string(sameSet ? "order " : "other ") + names[one.p[0].mode] + (one.p[0].mini ? " mini" : "")]++ < 2) {
            std::printf("  rings at %d y %.2f:", t, one.p[0].y); for (auto r : a) std::printf(" %u", r); std::printf(" | real"); for (auto r : b) std::printf(" %u", r); std::puts("");
        }
    }
    for (auto& [k, v] : how) std::printf("  rings %s: %d\n", k.c_str(), v);
    std::printf("%d times wrong in %zu ticks\n", wrong, real.size());
}
// The score of tests/benchmark.py: every room on its own, how many of the 100 can be solved with that many simulated ticks each.
// Ticks instead of seconds, so a slow or busy pc gets the same score. USUAL=1 without looking for other lanes or more than two clicks at once.   sim_check <tape> bench <score.txt> [million ticks] [seed] [first] [every]
static int bench(World world, std::vector<State> const& real, int argc, char** argv) {
    auto w = std::make_shared<World const>(std::move(world));
    double const budget = (argc > 4 ? std::atof(argv[4]) : 10) * 1e6;
    int const seed = argc > 5 ? std::atoi(argv[5]) : 1, first = argc > 6 ? std::atoi(argv[6]) : 1, every = argc > 7 ? std::atoi(argv[7]) : 1;
    std::ifstream in(argv[3]);
    int solved = 0, rooms = 0, n = 0;
    std::string name;
    for (float from, to; in >> n >> from >> to && std::getline(in, name);) {
        if (n < first || (n - first) % every) continue;
        auto tick = [&](float x) { return static_cast<int>(std::find_if(real.begin(), real.end(), [&](State const& s) { return s.p[0].x >= x; }) - real.begin()); };
        int const at = tick(from);
        State start = real.at(at);
        start.dead = false, start.frame = start.frame2 = at;
        Solver::Options o;
        o.threads = std::getenv("THREADS") ? std::atoi(std::getenv("THREADS")) : 6, o.seed = seed, o.until = tick(to);
        o.aside = o.many = !std::getenv("USUAL");
        if (std::getenv("LOG")) o.log = [](int at, int end) { std::printf("    step %d ends, on from step %d%s\n", std::abs(end), at, end < 0 ? " in another lane" : ""); };
        auto const t0 = std::chrono::steady_clock::now();
        Solver solver(w, start, o);
        while (solver.result() == Solver::Running && solver.ticks() < budget) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        solver.stop();
        bool const good = solver.result() == Solver::Solved;
        rooms++, solved += good;
        std::printf("%s %3d%-26s %5.1f M ticks %5.1f s  got %3.0f %%\n", good ? "yes" : "NO ", n, name.c_str(), solver.ticks() / 1e6, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), good ? 100. : 100. * solver.lasted() / (o.until - at));
        std::fflush(stdout);
    }
    std::printf("SCORE %d/%d\n", solved, rooms);
    return 0;
}
int main(int argc, char** argv) {
    std::vector<State> real;
    World w = load(argv[1], real);
    if (argc > 2 && std::string(argv[2]) == "drift") return drift(w, real), 0;
    if (argc > 4 && std::string(argv[2]) == "show") { for (int t = std::atoi(argv[3]); t <= std::atoi(argv[4]) && t < (int)real.size(); t++) { auto& f = w.frames[t]; std::printf("%d", t), show("", real[t]); for (int i = 0; i < 1 + real[t].dual; i++) if (real[t].p[i].rings[0]) { std::printf("     rings%d", i); for (auto r : real[t].p[i].rings) if (r) std::printf(" %u", r); std::printf(" now %d\n", real[t].p[i].ringsNow); } std::printf("     frame x %.2f lo %.2f hi %.2f zoom %.3f offset %.2f zooming %d gravity %.2f | middle %.2f height %.2f last %.2f\n", f.x, f.lo, f.hi, f.zoom, f.offsetY, f.zooming, f.gravity, real[t].middle, real[t].height, real[t].lastHi); } return 0; }
    if (argc > 3 && std::string(argv[2]) == "bench") return bench(std::move(w), real, argc, argv);
    if (argc > 6 && std::string(argv[2]) == "rates") { // <from tick> <until> <lowest> <step> [highest]: is there a way at each rate (tape at 240), then what leastTps() says. Y=<height of player 1>
        int const from = std::atoi(argv[3]), until = std::atoi(argv[4]);
        State s = real.at(from);
        s.dead = false, s.frame = s.frame2 = from;
        if (auto y = std::getenv("Y")) s.p[0].y = std::atof(y);
        std::atomic<bool> const stop = false;
        Solver::Options o;
        o.threads = 6, o.many = true;
        for (int rate = std::atoi(argv[5]); rate <= (argc > 7 ? std::atoi(argv[7]) : 960); rate += std::atoi(argv[6])) std::printf("%d%s ", rate, fits(w, s, until, 240, rate, o, rate > 1000 ? 6e7 : 2.5e6 * rate / 240, stop) ? "+" : "-"), std::fflush(stdout);
        auto const t0 = std::chrono::steady_clock::now();
        std::printf("\ngaps say %.0f", rateOfGaps(w, s, until, s));
        double const least = leastTps(w, s, until, 240, 1e6, o, stop, &s, until);
        std::printf("\nlowest %.0f, found in %.1f s\n", least, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        return 0;
    }
    if (argc > 6 && std::string(argv[2]) == "map") return map(w, std::atof(argv[3]), std::atof(argv[4]), std::atof(argv[5]), std::atof(argv[6])), 0;
    if (argc > 6 && std::string(argv[2]) == "boxes") { // what is in x0 x1 y0 y1, where it was first
        std::map<uint32_t, bool> seen;
        for (auto& o : w.objects) if (o.id && o.box.x1 >= std::atof(argv[3]) && o.box.x0 <= std::atof(argv[4]) && o.box.y1 >= std::atof(argv[5]) && o.box.y0 <= std::atof(argv[6]) && !std::exchange(seen[o.id], true))
            std::printf("%u type %d box %.2f %.2f %.2f %.2f r %.1f angle %.0f flags %d special %d slope %d top %d\n", o.id, o.type, o.box.x0, o.box.y0, o.box.x1, o.box.y1, o.radius, o.angle, o.flags, o.special, o.slope, o.top());
        return 0;
    }
    if (argc > 2 && std::string(argv[2]) == "solve") { // START=<tick>: from there on
        if (auto more = std::getenv("OTHERS")) { std::vector<State> r; w.others.push_back(std::make_shared<World>(load(more, r))); }
        if (auto top = std::getenv("TOP")) w.ceiling = std::atof(top);
        if (auto shut = std::getenv("SHUT")) { World::Shut s{}; if (std::sscanf(shut, "%d,%f", &s.frame, &s.y) == 2) w.shuts.push_back(s); }
        for (size_t g = 0; g < w.gates.size(); g++) { // what the level asks for
            auto const left = w.ahead(static_cast<int>(g));
            std::printf("gate %zu takes %d from %d%s%s, also %d:", g, w.gates[g].need, w.gates[g].orbs, w.gates[g].must ? ", must" : "", w.gates[g].lane ? ", lane" : "", w.gates[g].also);
            for (size_t t = 0; t < left.size(); t++) if (!t || left[t] != left[t - 1]) std::printf(" %d from tick %zu", left[t], t);
            std::printf("\n");
        }
        int t = std::getenv("START") ? std::atoi(std::getenv("START")) : 0;
        while (t && std::any_of(real.begin() + t, real.begin() + t + 20, [](auto& s) { return s.dead; })) t++;
        if (t) std::printf("from tick %d, x %.0f\n", t, real[t].p[0].x);
        real[t].frame = real[t].frame2 = t;
        if (auto graft = std::getenv("GRAFT")) { // <tape>,<tick>, OFF=<x>: starts like there, where this recording was at the same x, that much further right
            std::string const from = graft;
            std::vector<State> r;
            load(from.substr(0, from.find(',')).c_str(), r);
            auto const s = r[std::atoi(from.c_str() + from.find(',') + 1)];
            for (t = 0; t + 1 < static_cast<int>(real.size()) && real[t].p[0].x < s.p[0].x;) t++;
            real[t].p[0] = s.p[0], real[t].hold = s.hold;
            if (auto off = std::getenv("OFF")) real[t].p[0].x += std::atof(off);
            std::printf("grafted at tick %d, recorded y %.0f\n", t, real[t].p[0].y);
        }
        if (auto pre = std::getenv("PRE")) { // <ticks>,<file from BYTES>: that much of an earlier route first
            std::ifstream in(std::strchr(pre, ',') + 1, std::ios::binary);
            real[t].dead = false;
            for (int n = std::atoi(pre); n-- > 0;) Sim(w, real[t]).tick(static_cast<uint8_t>(in.get()));
            std::printf("then x %.0f y %.0f%s\n", real[t].p[0].x, real[t].p[0].y, real[t].dead ? " DEAD" : "");
        }
        return solve(std::move(w), real[t], argc, argv);
    }
    // the recording only knows if the button was down after a tick. ROUTE=<the inputs, "m tick down second">: also those that go down and up in one
    std::vector<uint8_t> holds;
    for (auto& r : real) holds.push_back(r.hold);
    if (auto const file = std::getenv("ROUTE")) if (auto in = std::fopen(file, "r")) {
        std::map<std::pair<int, int>, int> clicks;
        for (int t, down, two; std::fscanf(in, " m %d %d %d", &t, &down, &two) == 3;) clicks[{t, two}]++;
        std::fclose(in);
        for (auto [at, count] : clicks) if (count > 1 && at.first + 1 < static_cast<int>(holds.size())) holds[at.first + 1] |= ((count / 2 & 1) * Sim::kAgain | (count / 4 & 1) * Sim::kTwice | (count / 8 & 1) * Sim::kFour) << at.second;
    }
    int const print = argc > 2 ? std::atoi(argv[2]) : 12, n = static_cast<int>(real.size()) - 1;
    std::map<std::string, std::pair<int, int>> kinds;
    int compared = 0, shown = 0, falseDeath = 0, missedDeath = 0, deaths = 0;
    for (int t = 0; t < n; t++) {
        State s = real[t];
        s.dead = false;
        s.frame = s.frame2 = t;
        Sim(w, s).tick(holds[t + 1]);
        auto &r = real[t + 1];
        bool const jumped = std::abs(r.p[0].x - real[t].p[0].x - (s.p[0].x - real[t].p[0].x)) > 5 || (t + 1 < n && std::abs(w.frames[t + 1].x - r.p[0].x) > .01f);
        std::string wrong;
        bool const died = real[t].dead;
        if (std::abs(r.p[0].y - real[t].p[0].y) > 25) continue; // moved to a portal
        if (t > 1 && (real[t - 1].dead || real[t - 2].dead || real[t].p[0].x < 30)) continue; // inside of something
        compared++;
        deaths += died;
        if (died != s.dead) wrong = s.dead ? "false death" : "missed death", (s.dead ? falseDeath : missedDeath)++;
        else if (died) continue;
        else if (jumped) continue;
        else if (s.dual != r.dual) wrong = "dual";
        else for (int i = 0; i < 1 + s.dual && wrong.empty(); i++) {
            auto &a = s.p[i], &b = r.p[i];
            if (a.mode != b.mode) wrong = "mode";
            else if (a.down != b.down) wrong = "gravity";
            else if (std::abs(a.y - b.y) > .002f) wrong = "y";
            else if (std::abs(a.x - b.x) > .002f) wrong = "x";
            else if (std::abs(a.vy - b.vy) > .0015) wrong = "vy";
            else if (a.mini != b.mini || a.speed != b.speed) wrong = "size";
            else if (a.ground != b.ground) wrong = "ground";
            else if (a.onSlope != b.onSlope) wrong = "slope";
            else if (a.dashing != b.dashing || a.boosted != b.boosted || a.gravityOff != b.gravityOff) wrong = "flags";
            else if (a.held != b.held || a.fresh != b.fresh) wrong = "button";
            else if (std::abs(std::remainder(a.angle - b.angle, 360.f)) > 1) wrong = "angle";
            if (!wrong.empty()) wrong += std::string(" ") + names[real[t].p[i].mode];
        }
        if (wrong.empty()) continue;
        if (wrong == "missed death" && print < 0) {
            auto& q = r.p[0];
            std::printf("t %d by %u %s%s%s x %.2f y %.2f vy %.2f dual %d slope %d%d:", t, real[t].killer, names[q.mode], q.mini ? " mini" : "", q.down ? " up" : "", q.x, q.y, q.vy, r.dual, q.onSlope, q.wasOnSlope);
            for (uint32_t i = w.frames[t].at, e = i + w.frames[t].others + w.frames[t].solids; i < e; i++)
                if (auto& o = w.objects[w.nearby[i]]; (o.type == 25 || o.type == 0) && w.rects[i].x0 < q.x + 15 && w.rects[i].x1 > q.x - 15 && w.rects[i].y0 < q.y + 15 && w.rects[i].y1 > q.y - 15) std::printf(" [%d %.2f %.2f %.2f %.2f s%d]", o.type, o.box.x0 - q.x, o.box.y0 - q.y, o.box.x1 - q.x, o.box.y1 - q.y, o.slope);
            std::puts("");
        }
        auto& k = kinds[wrong];
        if (k.first++ < 2 && shown++ < print) {
            std::printf("tick %d %s\n", t, wrong.c_str());
            show("was ", real[t]), show("sim ", s), show("real", r);
            for (uint32_t id : {r.killer, s.killer, real[t].killer, r.p[0].standing}) if (id) for (uint32_t i = w.frames[t].at, e = i + w.frames[t].others + w.frames[t].solids + w.frames[t].hazards; i < e; i++)
                if (auto& o = w.objects[w.nearby[i]]; o.id == id) { std::printf("   object %u type %d box %.2f %.2f %.2f %.2f at %.2f %.2f last %.2f %.2f r %.1f angle %.0f flags %d slope %d\n", o.id, o.type, o.box.x0, o.box.y0, o.box.x1, o.box.y1, o.x, o.y, o.lastX, o.lastY, o.radius, o.angle, o.flags, o.slope); break; }
            for (uint32_t i = w.frames[t].at, e = i + w.frames[t].others + w.frames[t].solids; i < e; i++)
                if (auto& o = w.objects[w.nearby[i]]; w.rects[i].x0 < s.p[0].x + 20 && w.rects[i].x1 > s.p[0].x - 20 && w.rects[i].y0 < s.p[0].y + 20 && w.rects[i].y1 > s.p[0].y - 20)
                    std::printf("     near %u type %d box %.2f %.2f %.2f %.2f angle %.0f flags %d slope %d special %d\n", o.id, o.type, o.box.x0, o.box.y0, o.box.x1, o.box.y1, o.angle, o.flags, o.slope, o.special);
        }
    }
    std::printf("%d ticks, %d compared, %d deaths, %d false, %d missed\n", n, compared, deaths, falseDeath, missedDeath);
    for (auto& [k, v] : kinds) std::printf("  %-20s %d\n", k.c_str(), v.first);
    // how long it stays right on its own
    int good = 0, all = 0;
    for (int t = 0; t + 240 < n; t += 120) {
        bool broken = false;
        for (int i = t; i <= t + 240 && !broken; i++) broken = real[i].dead || (i > t && std::abs(w.frames[i].x - real[i].p[0].x) > .01f) || std::abs(real[i + 1].p[0].y - real[i].p[0].y) > 25;
        if (broken) continue;
        State s = real[t];
        s.dead = false, s.frame = s.frame2 = t;
        int i = 0;
        for (; i < 240 && !s.dead; i++) Sim(w, s).tick(holds[t + i + 1]);
        all++;
        good += !s.dead && std::abs(s.p[0].y - real[t + 240].p[0].y) < .5f && std::abs(s.p[0].x - real[t + 240].p[0].x) < .5f;
    }
    std::printf("whole seconds without a death: %d of %d right\n", good, all);
}
