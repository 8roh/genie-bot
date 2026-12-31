// In-game self test, only built with -DGENIE_SELFTEST=ON. Runs the auto bot on a main level, then plays the
// macro back at normal speed. Launch: GeometryDash.exe --geode:genie.bot.selftest=<level id>
//   --geode:genie.bot.record  re-records the macro of an earlier run in practice mode, dying once after a checkpoint
//   --geode:genie.bot.queue   records random presses with noclip and compares the played path tick by tick
//   --geode:genie.bot.file=<path> uses the level string in that file instead of a main level
//   --geode:genie.bot.seed=<search.txt> [.seedx=<x>] starts with the furthest attempt of an earlier run, up to x
//   --geode:genie.bot.shorten shortens the macro of an earlier run instead of searching
//   --geode:genie.bot.soak=1 --geode:genie.bot.look=<s> solves it once and shows the way in the editor for that long
//   --geode:genie.bot.soak=<rounds> starts, stops, plays, leaves for the menu and for the editor, over and over
//   --geode:genie.bot.render renders the macro of an earlier run (.height=<n>, .encoder=<index>)
//   --geode:genie.bot.tape=<file> records the level for tests/sim_check.cpp, with random input (.dice=<n>) or the route in
//                             .seed=<file> ("m <tick> <down> <p2>" lines). Every auto bot run writes its route to route.txt
//   --geode:genie.bot.drive=<rooms> flies through the empty rooms of tests/benchmark.py and writes where it went to drive.txt
//   optional: --geode:genie.bot.legacy  --geode:genie.bot.tps=<n>  --geode:genie.bot.limit=<seconds>
#include "../src/engine.hpp"
#include "profiler.hpp"
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <chrono>
#include <fstream>
#include <random>
#include <Psapi.h>

#include <shlobj.h>

using namespace geode::prelude;
using namespace genie;

static int s_level = 0;
static double s_limit = 60;
static std::chrono::steady_clock::time_point s_start;
static int intArg(char const* name, int fallback) {
    auto v = Mod::get()->getLaunchArgument(name);
    return v ? std::atoi(v->c_str()) : fallback;
}
static double elapsed() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - s_start).count(); }

static Profiler s_profiler;

static void report(std::string const& line) {
    log::info("selftest: {}", line);
    std::ofstream(fromGeode(Mod::get()->getSaveDir()) / "selftest.txt", std::ios::app) << fmt::format("[{:.1f}s] level {}: {}\n", elapsed(), s_level, line);
}
[[noreturn]] static void finish(std::string const& line) {
    report(line + (s_profiler.samples ? s_profiler.result() : ""));
    TerminateProcess(GetCurrentProcess(), 0); // 2.2091 crashes in _Exit
}

namespace genie { std::string dumpSearch(std::filesystem::path const&); }
static CCScene* levelScene(GJGameLevel* level) {
#if GEODE_COMP_GD_VERSION < 22090
    return PlayLayer::scene(level, false, false);
#else
    return PlayLayer::scene(level, false);
#endif
}
static size_t megabytes() {
    PROCESS_MEMORY_COUNTERS m{};
    K32GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m);
    return m.PagefileUsage >> 20;
}

// flies around at random inside of the rooms of the benchmark. what it did goes into drive.txt, the obstacles get built around that
static void drive(GJBaseGameLayer* layer) {
    struct Room { float from, to; int seed; struct { float lo, hi, pace; } side[2]; }; // pace: seconds between two ideas, 0 = nobody steers that one
    static std::vector<Room> rooms;
    static std::ofstream out;
    struct Hand { std::minstd_rand dice; bool held = false, up = false; float target = 0; int next = 0; size_t in = 1u << 30; };
    static Hand hands[2];
    static size_t at = 0;
    if (rooms.empty()) {
        std::ifstream in(*Mod::get()->getLaunchArgument("drive"));
        for (Room r{}; in >> r.from >> r.to >> r.seed >> r.side[0].lo >> r.side[0].hi >> r.side[0].pace >> r.side[1].lo >> r.side[1].hi >> r.side[1].pace;) rooms.push_back(r);
        rooms.push_back({1e9f, 1e9f, 0, {}});
    }
    if (g.frame == 1) out = std::ofstream(fromGeode(Mod::get()->getSaveDir()) / "drive.txt"), out.precision(10), at = 0, hands[0] = hands[1] = {};
    auto one = layer->m_player1, two = layer->m_gameState.m_isDualMode ? layer->m_player2 : one;
    float const x = one->getPositionX();
    if (x > rooms[at].to) at++;
    for (int i : {0, 1}) {
        auto p = i ? two : one;
        auto& h = hands[i];
        auto& side = rooms[at].side[i];
        bool want = false;
        if (x >= rooms[at].from && side.pace > 0 && (!i || two != one)) {
            float const y = p->getPositionY(), vy = static_cast<float>(p->m_yVelocity), turned = p->m_isUpsideDown ? -1.f : 1.f;
            auto chance = [&] { return static_cast<float>(h.dice() % 10000) / 10000; };
            if (std::exchange(h.in, at) != at) h.dice.seed(rooms[at].seed + 1000 * i), h.next = 0;
            bool const idea = g.frame >= h.next;
            if (idea) h.next = g.frame + std::max(1, static_cast<int>(240 * side.pace * (.5f + chance()))), h.target = side.lo + (side.hi - side.lo) * chance();
            want = h.held;
            if (p->m_isShip) want = (y + vy * 6 - h.target) * turned < 0;
            else if (p->m_isDart) {
                if (idea) h.up = !h.up;
                if (y < side.lo) h.up = true;
                if (y > side.hi) h.up = false;
                want = h.up != p->m_isUpsideDown;
            }
            else if (p->m_isBird) want = !h.held && (y - h.target) * turned < 0 && vy * turned < 2;
            else if (p->m_isSwing) want = !h.held && (y + vy * 8 - h.target) * turned < -15;
            else if (p->m_isRobot) {
                if (idea) h.up = !h.up;
                want = h.up && (h.held || p->m_isOnGround);
            }
            else want = idea && !h.held && p->m_isOnGround;
        }
        if (want != h.held) g.macro.inputs.push_back({g.frame, 1, i == 1, h.held = want});
    }
    auto kind = [](PlayerObject* p) { return p->m_isShip ? 1 : p->m_isBall ? 2 : p->m_isBird ? 3 : p->m_isDart ? 4 : p->m_isRobot ? 5 : p->m_isSpider ? 6 : p->m_isSwing ? 7 : 0; };
    for (auto p : {one, two}) out << p->getPositionX() << ' ' << p->getPositionY() << ' ' << kind(p) << ' ' << (p->m_vehicleSize < 1) << ' ' << p->m_isUpsideDown << ' ';
    out << std::endl;
}

static std::vector<Input> s_typed; // "typed by the user" while recording
static std::vector<std::pair<double, double>> s_path[2]; // position at every tick: while recording, while playing
static int s_tracing = -1;
struct $modify(GJBaseGameLayer) {
    void processQueuedButtons(float dt, bool clear) {
        GJBaseGameLayer::processQueuedButtons(dt, clear); // first: the game queues releases when a level starts
        static bool const drives = Mod::get()->getLaunchArgument("drive").has_value();
        static int driven = 0;
        if (drives && g.mode == Mode::Play && g.frame > 0 && std::exchange(driven, g.frame) != g.frame) drive(this);
        if (s_tracing >= 0 && g.frame > 0) {
            auto& path = s_path[s_tracing];
            if (g.frame == 1) path.clear();
            if (path.size() == static_cast<size_t>(g.frame - 1)) path.emplace_back(m_player1->getPositionX(), m_player1->getPositionY());
        }
        // the macro's check from 0% and its playback must be the same run
        struct Tick { double x, y, vy, y2, vy2; int mode; bool up, flipped; float flip, warp; bool operator==(Tick const&) const = default; };
        static std::vector<Tick> checked;
        static int compared = 0;
        bool const checking = g.mode == Mode::Auto && autoStats.verifying;
        if (s_level && g.frame > 0 && (checking || (g.mode == Mode::Play && compared >= 0))) {
            auto p = m_player1;
            Tick t{p->getPositionX(), p->getPositionY(), p->m_yVelocity, m_gameState.m_isDualMode ? m_player2->getPositionY() : 0., m_gameState.m_isDualMode ? m_player2->m_yVelocity : 0., static_cast<int>(p->getActiveMode()), p->m_isUpsideDown, m_gameState.m_isFlipped, 0, m_gameState.m_timeWarp};
            size_t const i = g.frame - 1;
            if (checking) {
                if (!i) checked.clear();
                if (i == checked.size()) checked.push_back(t);
            }
            else if (i < checked.size() && !(checked[i] == t)) {
                auto& c = checked[i];
                std::ofstream(fromGeode(Mod::get()->getSaveDir()) / "died.txt", std::ios::app) << fmt::format("playback differs from the check at tick {}: x {} / {}, y {} / {}, vy {} / {}, second y {} / {} vy {} / {}, mode {} / {}, up {} / {}, flipped {} / {}\n", i, c.x, t.x, c.y, t.y, c.vy, t.vy, c.y2, t.y2, c.vy2, t.vy2, c.mode, t.mode, c.up, t.up, c.flipped, t.flipped);
                if (++compared > 3) compared = -1;
            }
        }
        static int last = -1; // 2.1 physics gets here 4 times per tick, a key is pressed once
        if (g.mode == Mode::Record && std::exchange(last, g.frame) != g.frame)
            for (auto& i : s_typed) if (i.frame == g.frame - 1) this->handleButton(i.down, i.button, !i.p2);
    }
};

static int s_stats = 0;
static int stats() { return GameStatsManager::get()->getStat("1") + GameStatsManager::get()->getStat("2"); } // jumps + attempts

namespace genie { extern int openTab, s_playDeaths; }

// --geode:genie.bot.shots=<ms> saves what is on screen that often, also when the window is hidden
static void shots() {
    static int const every = intArg("shots", 0);
    static double last = 0;
    static int n = 0;
    static auto const begin = std::chrono::steady_clock::now();
    double const now = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    if (!every || now - last < every || n >= 60) return;
    last = now;
    auto size = CCDirector::get()->getWinSize();
    auto target = CCRenderTexture::create(static_cast<int>(size.width), static_cast<int>(size.height), kCCTexture2DPixelFormat_RGBA8888, GL_DEPTH24_STENCIL8);
    target->beginWithClear(0, 0, 0, 1);
    CCScene::get()->visit();
    target->end();
    auto image = target->newCCImage(true);
    image->saveToFile(utf8(fromGeode(Mod::get()->getSaveDir()) / fmt::format("shot{:02}.png", n++)).c_str(), true);
    image->release();
}
static void showMenu() { // through the real keybind, one tab every 2 seconds
    static bool opened = false;
    static bool const idle = Mod::get()->getLaunchFlag("idle"); // look at the tabs without a running search
    static int frames = 0;
    if (idle ? ++frames < 60 : g.mode != Mode::Auto || elapsed() < intArg("menuat", 6)) return;
    if (!opened) {
        if (idle) s_start = std::chrono::steady_clock::now();
        if (idle) (void)loadMacro(macroDir() / fmt::format("selftest {}.gdr.json", s_level));
        opened = true;
        KeyboardInputData d(KEY_F8, KeyboardInputData::Action::Press, {0, 0}, 0, {});
        KeyboardInputEvent(KEY_F8).send(d);
    }
    genie::openTab = intArg("tab", static_cast<int>(elapsed() / 2) % 7);
}

// --geode:genie.bot.click: uses the menu's own buttons, as a player would.
static CCMenuItem* findItem(CCNode* in, std::string const& caption) {
    std::function<bool(CCNode*)> const says = [&](CCNode* n) {
        if (auto label = typeinfo_cast<CCLabelBMFont*>(n); label && label->getString() == caption) return true;
        for (auto c : CCArrayExt<CCNode*>(n->getChildren())) if (says(c)) return true;
        return false;
    };
    for (auto c : CCArrayExt<CCNode*>(in->getChildren())) {
        if (auto item = typeinfo_cast<CCMenuItem*>(c)) { if (says(item)) return item; }
        else if (auto found = findItem(c, caption)) return found;
    }
    return nullptr;
}
// what Windows does when somebody drops a copy of that file onto the game
static void dropFile(std::filesystem::path const& from, char const* name) {
    auto const file = fromGeode(Mod::get()->getSaveDir()) / name;
    std::error_code ec;
    if (!std::filesystem::copy_file(from, file, std::filesystem::copy_options::overwrite_existing, ec)) std::ofstream(file) << "GDR nonsense";
    auto const path = file.wstring();
    auto const size = sizeof(DROPFILES) + (path.size() + 2) * sizeof(wchar_t);
    auto const memory = GlobalAlloc(GHND, size);
    auto const to = static_cast<DROPFILES*>(GlobalLock(memory));
    to->pFiles = sizeof(DROPFILES), to->fWide = TRUE;
    std::memcpy(to + 1, path.c_str(), path.size() * sizeof(wchar_t));
    GlobalUnlock(memory);
    PostMessageW(WindowFromDC(wglGetCurrentDC()), WM_DROPFILES, reinterpret_cast<WPARAM>(memory), 0);
}
static CCNode* menuNode() { return CCScene::get()->getChildByID("menu"_spr); }
static void clickStep(PlayLayer* pl) {
    static int frames = 0, step = 0;
    if (++frames % 40) return; // about 0.7 s each
    if (!step) {
        s_start = std::chrono::steady_clock::now();
        std::error_code ec;
        for (auto end : {".gdr2", ".gdr.json", ".gdr"}) std::filesystem::remove(macroDir() / fmt::format("Stereo Madness{}", end), ec); // of an earlier test
    }
    auto key = [] {
        KeyboardInputData d(KEY_F8, KeyboardInputData::Action::Press, {0, 0}, 0, {});
        KeyboardInputEvent(KEY_F8).send(d);
    };
    auto click = [&](char const* caption) {
        auto item = findItem(CCScene::get(), caption);
        if (!item || !item->isEnabled()) finish(fmt::format("FAIL: no button {}", caption));
        item->activate();
    };
    auto press = [&](char const* id) { // those without a caption
        auto at = CCScene::get()->getChildByIDRecursive(id);
        auto item = at ? typeinfo_cast<CCMenuItem*>(at->getParent()) : nullptr;
        if (!item) return finish(fmt::format("FAIL: no {}", id));
        item->activate();
    };
    auto color = [](char const* key) { return Mod::get()->getSettingValue<ccColor3B>(key); };
    static ccColor3B s_was = color("menu-back");
    auto saved = [] { return std::ranges::any_of(std::array{".gdr2", ".gdr", ".gdr.json"}, [](auto end) { return std::filesystem::exists(macroDir() / fmt::format("Stereo Madness{}", end)); }); };
    auto check = [&](bool ok, char const* what) {
        if (!ok) finish(fmt::format("FAIL: {} (step {}, mode {}, paused {}, tick {})", what, step, static_cast<int>(g.mode), pl->m_isPaused, g.frame));
        report(fmt::format("ok: {}", what));
    };
    std::vector<std::function<void()>> const steps{
        key, [&] { check(menuNode() && pl->m_isPaused, "the key opens the menu and pauses"); click("Pathfinder"); },
        [&] { click("Start Pathfinder"); }, [] {},
        [&] { check(!menuNode() && !pl->m_isPaused && g.mode == Mode::Auto && (autoStats.tries > 0 || g.frame > 0), "Start closes the menu and searches"); },
        key, [&] { check(menuNode() && !pl->m_isPaused, "the search goes on behind the menu"); click("Stop"); },
        [&] { check(g.mode == Mode::Off, "Stop"); click("Bot"); },
        [&] { click("Record"); }, [] {},
        [&] { check(!menuNode() && !pl->m_isPaused && g.mode == Mode::Record && g.frame > 0, "Record starts"); },
        key, [&] { click("Off"); }, [&] { click("Editor"); }, [&] { click("Add input"); }, [&] { click("Add input"); }, [&] { click("Add input"); },
        [&] { check(g.macro.inputs.size() == 3, "the editor adds inputs"); click("Jump"); },
        [&] { check(std::ranges::count(g.macro.inputs, 2, &Input::button) == 1, "the editor changes a button"); click("Bot"); },
        [&] { click("Save"); },
        [&] { check(saved(), "Save"); std::error_code ec; std::filesystem::copy_file(macroDir() / "Stereo Madness.gdr2", macroDir() / "zz put here.gdr2", std::filesystem::copy_options::overwrite_existing, ec); }, [] {},
        [&] { check(findItem(CCScene::get(), "zz put here"), "a file in the folder shows up"); dropFile(macroDir() / "Stereo Madness.gdr2", "zz dropped.gdr2"); }, [] {},
        [&] { check(findItem(CCScene::get(), "zz dropped") && g.macro.inputs.size() == 3, "a dropped one too, the macro stays"); dropFile("nothing", "zz broken.gdr2"); }, [] {},
        [&] {
            check(!std::filesystem::exists(macroDir() / "zz broken.gdr2"), "a broken one does not");
            std::error_code ec;
            for (auto name : {"zz put here.gdr2", "zz dropped.gdr2"}) std::filesystem::remove(macroDir() / name, ec);
        }, [] {},
        [&] { check(!findItem(CCScene::get(), "zz dropped"), "and gone again"); },
        [&] { openSettingsPopup(Mod::get(), false); }, [] {},
        [&] { for (auto c : CCArrayExt<CCNode*>(CCScene::get()->getChildren())) if (auto p = typeinfo_cast<Popup*>(c); p && c != menuNode()) { p->removeFromParent(); break; } },
        [&] { click("Settings"); }, [] { Mod::get()->setSettingValue<bool>("rain", true); }, [] {}, [] { Mod::get()->setSettingValue<bool>("rain", false); }, [&] { press("next"); }, [] {},
        [&] { auto back = typeinfo_cast<CCNodeRGBA*>(CCScene::get()->getChildByIDRecursive("back"_spr)); check(menuNode() && color("menu-back") != s_was && back && back->getColor() == color("menu-back"), "another theme, all of the menu has it"); s_was = color("menu-back"); press("back"); }, [] {},
        [&] { check(menuNode() && color("menu-back") != s_was, "and back"); press("menu-back"); }, [] {},
        [&] { for (auto c : CCArrayExt<CCNode*>(CCScene::get()->getChildren())) if (auto p = typeinfo_cast<ColorPickPopup*>(c)) { p->removeFromParent(); s_was = {}; break; } check(s_was == ccColor3B{}, "the color picker opens"); },
        key, [&] { check(!menuNode() && pl->m_isPaused, "the key closes the menu"); }, [] {},
    };
    if (step == static_cast<int>(steps.size())) finish("PASS: menu");
    steps[step++]();
}

// Renders the macro of an earlier run to a video. ffprobe checks the file afterwards.
static void renderStep(PlayLayer* pl) {
    static int phase = 0;
    if (phase == 0) {
        s_start = std::chrono::steady_clock::now();
        if (Mod::get()->getLaunchFlag("noclip")) { // no macro needed: look at any level, stop early
            g.noclip = true;
            g.macro.inputs = {{0, 1, false, false}};
            g.macro.tps = intArg("tps", 240);
        }
        else if (auto const name = fmt::format("selftest {}.gdr", s_level); !loadMacro(macroDir() / name) && !loadMacro(macroDir() / (name + ".json"))) finish("FAIL: run the search first");
        g.trajectory = false;
        g.videoHeight = intArg("height", 720);
        g.videoEncoder = intArg("encoder", 0);
        startRender();
        if (!rendering()) finish("FAIL: " + renderStatus());
        phase = 1;
    }
    static std::string last;
    if (rendering()) {
        last = renderStatus() + fmt::format(", tick {}", g.frame);
        if (g.noclip && elapsed() > s_limit - 12) return stopRender();
        if (static int beat = 0; ++beat % 50 == 0) report(last + fmt::format(", at {:.1f}%", pl->getCurrentPercent()));
    }
    else if (renderStatus().starts_with("Saved")) finish("PASS: " + last + ", " + renderStatus());
    else if (renderStatus().starts_with("ffmpeg failed")) finish("FAIL: " + renderStatus());
    if (elapsed() > s_limit) finish("TIMEOUT rendering " + renderStatus());
}

static void recordStep(PlayLayer* pl) {
    static int phase = 0, checkpoint = 0;
    if (phase == 0) {
        s_start = std::chrono::steady_clock::now();
        if (!loadMacro(macroDir() / fmt::format("selftest {}.gdr.json", s_level))) finish("FAIL: run the search first");
        GameManager::get()->setGameVariable("0027", false); // GD's auto-checkpoints would move the respawn point
        s_typed = g.macro.inputs;
        g.tps = g.macro.tps;
        g.legacy = g.macro.legacy;
        g.autoTps = false;
        g.speed = 10;
        setMode(Mode::Record);
        pl->togglePracticeMode(true);
        phase = 1;
    }
    else if (phase == 1 && g.frame > 2000 && !g.macro.heldBefore(g.frame, 1, false)) {
        pl->markCheckpoint();
        checkpoint = g.frame;
        phase = 2;
    }
    else if (phase == 2 && g.frame > 100 && pl->m_player1->m_isDead)
        finish(fmt::format("FAIL: died at tick {} (checkpoint {})", g.frame, checkpoint));
    else if (phase == 2 && g.frame > checkpoint + 700) {
        pl->resetLevel();
        report(fmt::format("respawned at tick {} (checkpoint {}), {} inputs kept", g.frame, checkpoint, g.macro.inputs.size()));
        if (g.frame != checkpoint) finish("FAIL: wrong tick after respawn");
        phase = 3;
    }
    else if (phase == 3) {
        if (pl->m_player1->m_isDead) finish(fmt::format("FAIL: died at {:.1f}% while recording", pl->getCurrentPercent()));
        if (pl->m_hasCompletedLevel) {
            report(fmt::format("recorded {} inputs ({} typed), playing them from 0%", g.macro.inputs.size(), s_typed.size()));
            setMode(Mode::Play);
            phase = 4;
        }
    }
    else if (phase == 4 && g.frame > 100) {
        if (pl->m_player1->m_isDead) finish(fmt::format("FAIL: playback of the recording died at {:.1f}%", pl->getCurrentPercent()));
        if (pl->m_hasCompletedLevel && !pl->m_isPracticeMode) finish("PASS: the recording plays back to the end");
    }
    if (elapsed() > s_limit) finish(fmt::format("TIMEOUT recording, phase {} at {:.1f}%", phase, pl->getCurrentPercent()));
}

// Random presses through the game's own input queue, with noclip. Playback must follow the same path at every tick.
static void queueStep(PlayLayer* pl) {
    static int phase = 0, calls = 0;
    static bool down = false;
    if (phase == 0) {
        s_start = std::chrono::steady_clock::now();
        g.noclip = true;
        g.speed = 3;
        setMode(Mode::Record);
        s_tracing = 0;
        phase = 1;
    }
    else if (phase == 1) {
        if (++calls % 5 == 0 && rand() % 2) pl->queueButton(1, down = !down, false, 0);
        if (g.frame > 8000) {
            report(fmt::format("recorded {} inputs at {:.0f} TPS{}", g.macro.inputs.size(), g.tps, g.legacy ? ", 2.1 physics" : ""));
            s_tracing = 1;
            setMode(Mode::Play);
            phase = 2;
        }
    }
    else if (phase == 2 && g.frame > 7900 && s_path[1].size() > 7900 && s_path[1].size() < 8100) {
        for (size_t i = 0; i < 7900; i++)
            if (s_path[0][i] != s_path[1][i])
                finish(fmt::format("FAIL: paths differ from tick {}: y {} recorded, {} played", i, s_path[0][i].second, s_path[1][i].second));
        finish(g.macro.inputs.size() > 20 && s_path[0][7899].first > 1000 && s_path[0][100].second != s_path[0][3000].second ? "PASS: identical path for 7900 ticks" : "FAIL: presses were not recorded or the player never moved");
    }
    if (elapsed() > s_limit) finish(fmt::format("TIMEOUT queue, phase {} tick {}", phase, g.frame));
}

static Ref<GJGameLevel> s_soaked;
// What people do between two runs. Every kind of leaving must work in the middle of a search, and nothing may be left over.
static void soakStep(PlayLayer* pl) {
    using clock = std::chrono::steady_clock;
    static int round = 0, phase = 0, done = 0, failed = 0;
    static auto since = clock::now();
    double const waited = std::chrono::duration<double>(clock::now() - since).count();
    auto next = [&](int to) { phase = to, since = clock::now(); };
    auto enter = [] { CCDirector::get()->replaceScene(levelScene(s_soaked)); };
    static int const rounds = intArg("soak", 20), patience = intArg("patience", 40);
    if (phase == 0) { // in the level
        if (!pl || !pl->m_started || waited < 1) return;
        if (!s_soaked) s_soaked = pl->m_level, s_start = clock::now();
        for (double broken : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(), 1e30}) { // crashed the game
            auto o = static_cast<GameObject*>(pl->m_objects->lastObject());
            pl->removeObjectFromSection(o);
            o->m_positionX = broken;
            pl->addToSection(o);
        }
        if (++round > rounds) finish(fmt::format("PASS: {} rounds, {} solved, {} not, {} MB", rounds, done, failed, megabytes()));
        report(fmt::format("round {}, {} MB, last: {}", round, megabytes(), autoStats.result));
        g.autoTps = true;
        setMode(Mode::Auto);
        return next(1);
    }
    if (phase == 1) { // searching
        bool const over = g.mode != Mode::Auto;
        double const early = .2 + round % 7 * .7;
        if (round % 5 == 0 || round % 5 == 1) { // to the end, then watch it for a moment
            if (!over && waited < patience) return;
            (over && g.mode == Mode::Play ? done : failed)++;
            if (intArg("look", 0)) {
                if (g.mode != Mode::Play) finish("FAIL: not solved");
                auto const path = g.macro.path;
                if (path.empty() || !saveMacro("selftest look", ".gdr.json") || !loadMacro(macroDir() / "selftest look.gdr.json") || g.macro.path.size() != path.size()) finish("FAIL: the path got lost");
                report(fmt::format("path: {} points", path.size()));
                pl->pauseGame(false);
                for (auto c : CCArrayExt<CCNode*>(pl->getParent()->getChildren())) if (auto pause = typeinfo_cast<PauseLayer*>(c)) { pause->goEdit(); return next(6); }
                finish("FAIL: no pause menu");
            }
            if (!over) setMode(Mode::Off);
            return next(2);
        }
        if (waited < early && !over) return;
        if (round % 5 == 2) { setMode(Mode::Off); return next(2); }
        if (round % 5 == 3) {
            pl->pauseGame(false);
            pl->onQuit();
            return next(3);
        }
        pl->pauseGame(false);
        for (auto c : CCArrayExt<CCNode*>(pl->getParent()->getChildren())) if (auto pause = typeinfo_cast<PauseLayer*>(c)) { pause->goEdit(); return next(4); }
        finish("FAIL: no pause menu");
    }
    if (phase == 2) return waited > 1.5 ? next(0) : void();
    if (waited < 2) return;
    if (phase == 3 && !pl) return enter(), next(0);
    if (phase == 4 && !pl) {
        auto editor = LevelEditorLayer::get();
        if (!editor) finish("FAIL: no editor");
        report(fmt::format("editor open, mode {}", static_cast<int>(g.mode)));
        if (g.mode == Mode::Auto) finish("FAIL: still searching in the editor");
        editor->m_editorUI->onPlaytest(nullptr);
        return next(5);
    }
    if (phase == 5) return enter(), next(0);
    if (phase == 6 && LevelEditorLayer::get()) if (auto view = LevelEditorLayer::get()->m_objectLayer; view->getScale() == 1) view->setScale(.7f), view->setPosition({-200, 40});
    static bool paused = false, pressed = false;
    if (phase == 6 && !paused && waited > intArg("look", 0) * .4) if (auto editor = LevelEditorLayer::get()) paused = true, editor->m_editorUI->onPause(nullptr);
    if (phase == 6 && !pressed && waited > intArg("look", 0) * .7) if (auto editor = LevelEditorLayer::get()) { // the menu from there
        pressed = true;
        CCMenuItem* button = nullptr;
        for (auto c : CCArrayExt<CCNode*>(editor->getChildren())) if (typeinfo_cast<EditorPauseLayer*>(c)) button = typeinfo_cast<CCMenuItem*>(c->querySelector("menu-button"_spr));
        if (!button) finish("FAIL: no button in the pause menu of the editor");
        button->activate();
    }
    if (phase == 6 && waited > intArg("look", 0)) {
        auto editor = LevelEditorLayer::get();
        finish(editor && editor->getUserObject("macro-path"_spr) ? "PASS: path in the editor" : "FAIL: no path in the editor");
    }
}

struct $modify(MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        if (Mod::get()->getLaunchFlag("windowed")) { // fullscreen instances minimize each other, which freezes loading
            auto gm = GameManager::get();
            gm->setGameVariable("0025", true);
            gm->m_resolution = 1;
#if GEODE_COMP_GD_VERSION < 22090
            gm->save();
#else
            gm->save(false);
#endif
            TerminateProcess(GetCurrentProcess(), 0); // 2.2091 crashes in _Exit
        }
        s_level = intArg("selftest", 0);
        static bool ran = false;
        if (!s_level || ran) return true;
        ran = true;
        s_limit = intArg("limit", 60);
        g.legacy = Mod::get()->getLaunchFlag("legacy");
        g.tps = intArg("tps", 240);
        g.trajectory = g.tps < 10000; // predicts that many ticks in every frame
        g.autoTps = !Mod::get()->getLaunchArgument("tps");
        Loader::get()->queueInMainThread([] {
            auto level = GameLevelManager::get()->getMainLevel(s_level, false);
            if (auto file = Mod::get()->getLaunchArgument("file")) { // <id>.lvl: a downloaded level string
                level = GJGameLevel::create();
                level->m_levelType = Mod::get()->getLaunchArgument("soak") ? GJLevelType::Editor : GJLevelType::Saved;
                level->m_levelID = s_level;
                level->m_levelName = "selftest";
                level->m_songID = intArg("song", 0);
                level->m_levelString = file::readString(*file).unwrapOr("");
                if (std::string(level->m_levelString).find("kA22,1") != std::string::npos) level->m_levelLength = 5; // platformer
                level->retain();
            }
            CCDirector::get()->replaceScene(levelScene(level));
        });
        return true;
    }
};

struct $modify(CCScheduler) {
    void update(float dt) {
        CCScheduler::update(dt);
        auto pl = PlayLayer::get();
        if (static bool const soak = Mod::get()->getLaunchArgument("soak").has_value(); soak && s_level) return soakStep(pl);
        if (!s_level || !pl || !pl->m_started) return;
        shots();
        static int drawn = 0;
        drawn++;
        static bool const click = Mod::get()->getLaunchFlag("click");
        if (click) return clickStep(pl);
        static bool const menu = Mod::get()->getLaunchFlag("menu");
        if (menu) showMenu();
        if (menu && Mod::get()->getLaunchFlag("idle")) return;
        static bool const record = Mod::get()->getLaunchFlag("record");
        if (record) return recordStep(pl);
        static bool const render = Mod::get()->getLaunchFlag("render");
        if (render) return renderStep(pl);
        // empty rooms: writes a macro. later: plays that one in the finished level, it has to survive all of it
        static bool const drives = Mod::get()->getLaunchArgument("drive").has_value();
        static auto const proof = Mod::get()->getLaunchArgument("proof");
        if (drives || proof) {
            static int state = 0;
            if (state == 0) {
                state = 1, s_start = std::chrono::steady_clock::now();
                g.macro = {};
                if (proof && proof->ends_with(".txt")) { // millions of inputs, too slow as json: the tps, then "<frame> <down> <player 2>"
                    std::ifstream in(*proof);
                    in >> g.macro.tps;
                    for (int frame, down, second; in >> frame >> down >> second;) g.macro.inputs.push_back({frame, 1, second != 0, down != 0});
                    if (g.macro.inputs.empty()) finish("FAIL: no macro");
                } else if (proof && !loadMacro(std::filesystem::path(*proof))) finish("FAIL: no macro");
                g.speed = intArg("speed", 6);
                if (Mod::get()->getLaunchFlag("profile")) s_profiler.start();
                setMode(Mode::Play);
                pl->resetLevel();
                return;
            }
            static float furthest = 0;
            float const x = pl->m_player1->getPositionX();
            if (pl->m_player1->m_isDead) finish(fmt::format("FAIL: died at x {:.0f} y {:.0f}, tick {}", x, pl->m_player1->getPositionY(), g.frame));
            if (pl->m_hasCompletedLevel || x > pl->m_levelLength || (furthest > 1000 && x < 100)) {
                auto const r = saveMacro("benchmark way", proof && proof->ends_with(".txt") ? ".gdr2" : ".gdr.json"); // json takes minutes for those
                finish(fmt::format("PASS: got to x {:.0f} of {:.0f}, {} inputs", std::max(x, furthest), pl->m_levelLength, g.macro.inputs.size()));
            }
            furthest = std::max(furthest, x);
            if (static int said = 0; proof && static_cast<int>(elapsed() / 5) != said) {
                said = static_cast<int>(elapsed() / 5);
                log::info("proof: {:.0f} s, tick {}, x {:.0f}", elapsed(), g.frame, x);
                std::function<void(CCNode*, int)> most = [&](CCNode* n, int depth) { // who collects children
                    if (n->getChildrenCount() > 3000) log::info("  {} children in a {} at depth {}, object layer {}, last {} z {}", n->getChildrenCount(), typeid(*n).name(), depth, n == pl->m_objectLayer, typeid(*n->getChildren()->lastObject()).name(), static_cast<CCNode*>(n->getChildren()->lastObject())->getZOrder());
                    if (depth < 5) for (auto c : CCArrayExt<CCNode*>(n->getChildren())) most(c, depth + 1);
                };
                most(pl, 0);
                if (Mod::get()->getLaunchFlag("profile")) { // what those are
                    std::map<std::string, int> kinds;
                    for (auto c : CCArrayExt<CCNode*>(pl->m_objectLayer->getChildren())) kinds[fmt::format("{} z {} actions {}", typeid(*c).name(), c->getZOrder(), c->numberOfRunningActions())]++;
                    for (auto& [kind, n] : kinds) if (n > 100) log::info("    {} x {}", n, kind);
                }
            }
            if (elapsed() > s_limit) finish(fmt::format("TIMEOUT at x {:.0f}", x));
            return;
        }
        static bool const queue = Mod::get()->getLaunchFlag("queue");
        if (queue) return queueStep(pl);
        static int phase = 0;
        static double lastLog = 0;
        if (phase == 0) {
            s_start = std::chrono::steady_clock::now();
            s_stats = stats();
            Mod::get()->setSettingValue<bool>("auto-camera", !Mod::get()->getLaunchFlag("nocam"));
            Mod::get()->setSettingValue<int64_t>("auto-fps", intArg("fps", 60));
            Mod::get()->setSettingValue<bool>("auto-shorten", !Mod::get()->getLaunchFlag("noshorten"));
            if (Mod::get()->getLaunchFlag("profile")) s_profiler.start();
            if (Mod::get()->getLaunchFlag("shorten")) {
                if (!loadMacro(macroDir() / fmt::format("selftest {}.gdr.json", s_level))) finish("FAIL: run the search first");
                shortenMacro();
            }
            else setMode(Mode::Auto);
            if (auto cbf = runningCbf()) {
                g.tps = 480; // must not reach the physics loop either
                static int frames = 0;
                if (g.mode != Mode::Off) finish("FAIL: started with Click Between Frames on");
                if (frames++ < 120) return;
                g.tps = 240;
                report("stayed off for 120 frames with Click Between Frames on, turning that off");
                cbf->setSettingValue<bool>("soft-toggle", true);
                return;
            }
            report(fmt::format("{:.0f} TPS, auto: {}", g.tps, g.tpsReason));
            phase = 1;
        }
        else if (phase == 1) {
            if (elapsed() - lastLog > 5) {
                double const fps = std::exchange(drawn, 0) / std::max(.001, elapsed() - lastLog);
                lastLog = elapsed();
                report(fmt::format("{:.0f} fps, best {:.1f}%, {} tries, back {:.1f}s, {} MB{}, death {}, mode {} | restore {:.0f}ms, {} ticks {:.0f}ms, save {:.0f}ms, draw {:.0f}ms, rest {:.1f}ms, plan {:.0f}ms {} ticks {} plans {} dead {} skipped, {} right {} wrong", fps, autoStats.best, autoStats.tries, autoStats.lookback, megabytes(), autoStats.trimming ? fmt::format(", trimming {}/{}", autoStats.trimAt, autoStats.inputs) : autoStats.verifying ? ", verifying" : "",
                    autoStats.lastDeath, static_cast<int>(pl->m_player1->getActiveMode()), autoStats.restoreMs, autoStats.ticks, autoStats.tickMs, autoStats.saveMs, autoStats.drawMs, autoStats.restMs, autoStats.planMs, autoStats.planTicks, autoStats.plans, autoStats.planDead, autoStats.skipped, autoStats.planRight, autoStats.planWrong));
            }
            static bool trimming = false;
            if (!trimming && autoStats.trimming) { trimming = true; report("solved, trimming"); }
            if (trimming && intArg("finish", 0) && elapsed() > intArg("finish", 0)) finishTrimming();
            if (g.mode == Mode::Play) {
                report(autoStats.result);
                bool const shorten = Mod::get()->getLaunchFlag("shorten"); // keeps the input macro for the next run
                auto r = saveMacro(fmt::format("selftest {}{}", s_level, shorten ? " short" : ""), ".gdr.json");
                auto before = g.macro.inputs;
                if (!r || !loadMacro(macroDir() / fmt::format("selftest {}{}.gdr.json", s_level, shorten ? " short" : "")) || before != g.macro.inputs)
                    finish("FAIL: macro did not survive save and load");
                auto const packed = fmt::format("packed {}", s_level);
                for (std::string const ending : {".gdr2", ".gdr"}) if (!saveMacro(packed, ending) || !loadMacro(macroDir() / (packed + ending)) || before != g.macro.inputs) finish("FAIL: the same as " + ending);
                auto const bytes = file::readBinary(toGeode(macroDir() / (packed + ".gdr"))).unwrapOrDefault();
                for (size_t n : {size_t(0), size_t(1), bytes.size() / 3, bytes.size() - 1}) { // cut off files
                    (void)file::writeBinary(toGeode(macroDir() / "cut.gdr"), ByteVector(bytes.begin(), bytes.begin() + n));
                    if (loadMacro(macroDir() / "cut.gdr")) finish("FAIL: loaded a broken .gdr");
                }
                if (auto other = macroDir() / "other.gdr"; std::filesystem::exists(other)) { // one from another bot
                    auto const mine = g.macro;
                    auto l = loadMacro(other);
                    log::info("selftest: other.gdr: {}, {} inputs, {} TPS", l ? "ok" : l.unwrapErr(), g.macro.inputs.size(), g.macro.tps);
                    g.macro = mine;
                }
                g.speed = intArg("speed", 10); // variable frame time, unlike the search
                phase = 2;
            }
            else if (g.mode == Mode::Off) finish("FAIL: " + autoStats.result);
        }
        else if (phase == 2) {
            static bool ran = false;
            ran |= g.frame > 100;
            static float top = 0;
            top = std::max(top, pl->m_player1->getPositionY());
            if (pl->m_hasCompletedLevel && stats() != s_stats) finish(fmt::format("FAIL: jumps + attempts went from {} to {}", s_stats, stats()));
            if (pl->m_hasCompletedLevel) finish(fmt::format("PASS: playback finished, highest point {:.0f}, saved progress {}%", top, pl->m_level->m_normalPercent.value()));
            if (ran && pl->m_player1->m_isDead && s_playDeaths) finish(fmt::format("FAIL: playback died at tick {} ({:.1f}%)", g.frame, pl->getCurrentPercent()));
        }
        if (elapsed() > s_limit && phase == 1 && !autoStats.trimming) report(dumpSearch(fromGeode(Mod::get()->getSaveDir()) / "search.txt"));
        if (elapsed() > s_limit) finish(fmt::format("TIMEOUT in phase {} at best {:.1f}%", phase, autoStats.best));
    }
};
