// glide <tape> <tps> <clicks out> [seconds]: Solver::glide on the recording of a whole level, then plays its clicks. UNLOCK=x turns the controls back on from there,
// DROP=id,id takes objects out, OLD=clicks goes on from an earlier way. the clicks file is what .proof of ingame_test wants
#define main main_
#include "sim_check.cpp"
#undef main
#include <fstream>
int main(int argc, char** argv) {
    std::vector<State> real;
    World w = load(argv[1], real);
    double const tps = atof(argv[2]);
    if (getenv("UNLOCK")) for (auto frames : {&w.frames, &w.second}) for (auto& f : *frames) if (f.x >= atof(getenv("UNLOCK"))) f.locked = 0;
    if (getenv("DROP")) for (std::string d = "," + std::string(getenv("DROP")) + ","; auto& r : w.nearby)
        if (d.find("," + std::to_string(w.objects[r].id) + ",") != d.npos) w.rects[&r - w.nearby.data()] = w.objects[r].box = {-9999, -9999, -9998, -9998};
    int const sub = subOf(tps);
    auto part = std::make_shared<World>(resampled(w, 0, w.ticks() - 2, tps / sub / (60 / w.frames[0].dt), sub));
    State s = real[0];
    s.frame = s.frame2 = s.place = s.place2 = s.part = s.world = 0, s.dead = s.done = false;
    Solver::Options o;
    o.threads = 6, o.unit = static_cast<float>(tps / sub / 240);
    if (getenv("OLD")) { // a clicks file to go on from
        std::ifstream old(getenv("OLD"));
        double rate;
        old >> rate;
        std::map<int, std::array<int, 4>> at;
        int last = 0;
        for (int t, d, p; old >> t >> d >> p; last = t) at[t][p]++, at[t][2 + p] = d;
        o.old.resize(last + 1);
        for (int t = 0, held[2]{}; t <= last; t++) {
            auto const it = at.find(t);
            for (int p : {0, 1}) {
                int const n = it == at.end() ? 0 : it->second[p], more = n / 2;
                if (n) held[p] = it->second[2 + p];
                o.old[t] |= static_cast<uint8_t>((held[p] | (more & 1) * Sim::kAgain | (more >> 1 & 1) * Sim::kTwice | (more >> 2) * Sim::kFour) << p);
            }
        }
    }
    auto const t0 = std::chrono::steady_clock::now();
    auto sec = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    Solver v(part, s, o);
    while (v.result() == Solver::Running && v.gliding() | (sec() < 1) && sec() < (argc > 4 ? atof(argv[4]) : 200)) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    v.stop();
    auto const in = v.inputs();
    printf("%s x %.1f after %.1f s, %.0fM ticks\n", v.result() == Solver::Solved ? "SOLVED" : "stuck", v.reached(), sec(), v.ticks() / 1e6);
    std::ofstream out(argv[3]);
    out << tps << '\n';
    bool held[2]{};
    float next = 0;
    for (size_t t = 0; t < in.size() && !s.dead && !s.done; t++) {
        if (s.p[0].x >= next) printf("x %.0f: y %.1f mode %d mini %d | y %.1f mode %d mini %d\n", next, s.p[0].y, s.p[0].mode, s.p[0].mini, s.p[1].y, s.p[1].mode, s.p[1].mini), next += 400;
        for (int p : {0, 1}) for (int n = ((in[t] >> p & 1) != held[p]) + 2 * Sim::extra(in[t], p); n-- > 0;) out << t << ' ' << ((in[t] >> p & 1) != (n & 1)) << ' ' << p << '\n';
        for (int p : {0, 1}) held[p] = in[t] >> p & 1;
        Sim(*part, s).tick(in[t]);
    }
    printf("played: x %.1f, %s\n", s.p[0].x, s.dead ? "DEAD" : "alive");
}
