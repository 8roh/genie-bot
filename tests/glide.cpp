// glide <tape> <from tick> <until tick> <sub> <seconds>: search over which gap to aim at, one aim is kept until another one is chosen. SOLO, TALL, DROP as in walls
#define main main_
#include "sim_check.cpp"
#undef main
#include <queue>
#include <set>
#include <fstream>
int main(int argc, char** argv) {
    std::vector<State> real; World w = load(argv[1], real); int at = atoi(argv[2]); int const until = std::min<int>(atoi(argv[3]), w.ticks() - 3), sub = atoi(argv[4]); State s = real.at(at);
    if (getenv("SOLO")) { if (atoi(getenv("SOLO"))) s.p[0] = s.p[1]; s.dual = false, w.two = false; }
    if (getenv("TALL")) { int id; float lo, hi; sscanf(getenv("TALL"), "%d:%f:%f", &id, &lo, &hi); for (size_t i = 0; i < w.nearby.size(); i++) if (auto& o = w.objects[w.nearby[i]]; (int)o.id == id) o.box = {o.box.x0, lo, o.box.x1, hi}, w.rects[i] = o.box; }
    if (getenv("DROP")) { std::string d = std::string(",") + getenv("DROP") + ","; for (size_t i = 0; i < w.nearby.size(); i++) if (auto& o = w.objects[w.nearby[i]]; d.find("," + std::to_string(o.id) + ",") != d.npos) o.box = {-9999, -9999, -9998, -9998}, o.turned = -1, w.rects[i] = o.box; }
    if (getenv("START")) { std::ifstream f(getenv("START"), std::ios::binary); int head[4]; f.read((char*)head, 16); std::vector<uint8_t> in(head[2]); f.read((char*)in.data(), in.size()); int const n = head[2] / head[1] - (getenv("EARLIER") ? atoi(getenv("EARLIER")) : 200);
        s.frame = s.frame2 = head[0]; auto part = resampled(w, head[0], head[0] + n + 50, 1, head[1]); s.frame = s.frame2 = s.place = s.place2 = s.part = s.world = 0; s.dead = s.done = false; for (int t = 0; t < n * head[1]; t++) Sim(part, s).tick(in[t]); at = head[0] + n; printf("start at tick %d x %.1f y %.1f dead %d\n", at, s.p[0].x, s.p[0].y, s.dead); }
    s.frame = s.frame2 = at; auto part = std::make_shared<World>(resampled(w, at, until, 1, sub)); s.frame = s.frame2 = s.place = s.place2 = s.part = s.world = 0; s.dead = s.done = false;
    Solver::Options o; o.threads = 1; o.unit = 4; Solver v(part, s, o); v.stop();
    struct Node { State s; float goal; int from, frame; uint8_t way; }; // goal < 0: holds the buttons in `way`
    std::vector<Node> all{{s, -1, -1, 0, 0}}; auto less = [&](int a, int b) { return all[a].frame != all[b].frame ? all[a].frame < all[b].frame : a < b; };
    std::priority_queue<int, std::vector<int>, decltype(less)> open(less); open.push(0); std::set<std::array<int, 6>> seen; int const step = getenv("STEP") ? atoi(getenv("STEP")) : 8; int best = 0; long long ticks = 0; auto t0 = std::chrono::steady_clock::now(); auto sec = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    auto run = [&](State& x, float goal, uint8_t way, std::vector<uint8_t>* out) { for (int f = 0; f < step && !x.dead && !x.done && x.frame < part->ticks() - 2; f++) for (int t = 0; t < sub && !x.dead && !x.done; t++) { int n = 1; uint8_t h = goal >= 0 ? v.steer(x, 0, goal, 0, -1, n) : f || t ? way & 1 : way; ticks += n; Sim sim(*part, x); h = sim.allowed(h); sim.tick(h); if (out) out->push_back(h); } };
    double said = 0;
    while (!open.empty() && sec() < atof(argv[5])) {
        int const i = open.top(); open.pop(); Node const n = all[i]; 
        if (n.frame >= part->ticks() - 2 - step || n.s.done) { best = i; break; }
        auto gs = v.goals(n.s.p[0]); std::vector<std::pair<float, uint8_t>> ways; // the last one pushed is tried first
        int const can = Sim::canAgain(n.s.p[0]); for (int way : {4, 5, 1, 0}) if (way < 4 || can) ways.push_back({-1.f, uint8_t(way)});
        std::sort(gs.y.begin(), gs.y.begin() + gs.n, [&](float a, float b) { return std::abs(a - n.s.p[0].y) > std::abs(b - n.s.p[0].y); }); for (size_t k = 0; k < gs.n; k++) ways.push_back({gs.y[k], 0});
        if (n.goal >= 0) ways.push_back({n.goal, 0});
        for (auto [goal, way] : ways) { Node c{n.s, goal, i, n.frame + step, way}; run(c.s, goal, way, nullptr); if (c.s.dead) continue; auto& p = c.s.p[0];
            if (!seen.insert({c.frame, int(std::floor(p.y * 2)), p.mode * 8 + p.down * 4 + p.ground * 2 + p.held, p.mode == Wave ? 0 : int(std::floor(p.vy)), goal >= 0 ? int(goal * 4) : -1, p.mini}).second) continue;
            all.push_back(c); open.push((int)all.size() - 1); if (c.frame > all[best].frame) { best = (int)all.size() - 1; if (sec() > said + 2) said = sec(), printf("%.0f s x %.1f y %.1f, %zu states\n", said, p.x, p.y, all.size()), fflush(stdout); } }
    }
    auto& b = all[best]; printf("%s x %.1f y %.1f in %.1f s, %zu states, %.0fM ticks%s\n", b.frame >= part->ticks() - 2 - step || b.s.done ? "SOLVED" : open.empty() ? "nothing left at" : "time over at", b.s.p[0].x, b.s.p[0].y, sec(), all.size(), ticks / 1e6, b.s.done ? " done" : "");
    std::vector<int> chain; for (int i = best; i > 0; i = all[i].from) chain.push_back(i); std::reverse(chain.begin(), chain.end()); std::vector<uint8_t> in; State q = s; for (int i : chain) run(q, all[i].goal, all[i].way, &in);
    printf("again: x %.1f dead %d, %zu ticks\n", q.p[0].x, q.dead, in.size()); if (getenv("OUT")) { std::ofstream f(getenv("OUT"), std::ios::binary); int head[4]{at, sub, (int)in.size(), 0}; f.write((char*)head, 16); f.write((char*)in.data(), in.size()); }
    if (getenv("SHOW")) { State y = s; float seenX = -1; auto from = atof(getenv("SHOW")); for (auto h : in) { Sim(*part, y).tick(h); auto& p = y.p[0]; if (p.x > from && p.x > seenX + 1) seenX = p.x, printf("x %.2f y %.2f vy %.1f %s h %d\n", p.x, p.y, p.vy, p.down ? "down" : "up", h); } }
}
