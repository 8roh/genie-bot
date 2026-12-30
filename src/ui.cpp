#include "engine.hpp"
#include <Geode/binding/PauseLayer.hpp>
#include <Geode/binding/PlatformToolbox.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/ui/NineSlice.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/SliderNode.hpp>
#include <Geode/ui/TextArea.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/web.hpp>
#include <commctrl.h>
#include <shellapi.h>
#pragma comment(lib, "comctl32")
#pragma comment(lib, "shell32")

using namespace geode::prelude;

namespace genie {

// == saved values and mod settings

static std::string s_name, s_status;

template <class F>
static void eachSetting(F f) {
    f("tps", g.tps); f("speed", g.speed); f("legacy", g.legacy); f("auto-tps", g.autoTps);
    f("noclip", g.noclip); f("hitboxes", g.hitboxes); f("trajectory", g.trajectory); f("labels", g.labels);
    f("autoclick", g.autoclick); f("click-hold", g.clickHold); f("click-release", g.clickRelease);
    f("video-height", g.videoHeight); f("video-fps", g.videoFps); f("video-bitrate", g.videoBitrate);
    f("video-encoder", g.videoEncoder); f("video-args", g.videoArgs);
}
void saveSettings() {
    eachSetting([](char const* key, auto& v) { Mod::get()->setSavedValue(key, v); });
}
static void loadSettings() {
    eachSetting([](char const* key, auto& v) { v = Mod::get()->getSavedValue(key, v); });
    g.tps = std::clamp(g.tps, 1.0, kMaxTps);
    g.speed = std::clamp(g.speed, .05f, 10.f);
}

static void applyTheme();

static void readModSettings() {
    auto mod = Mod::get();
    g.autoLabel = mod->getSettingValue<bool>("auto-label");
    g.autoCamera = mod->getSettingValue<bool>("auto-camera");
    g.cameraSpeed = mod->getSettingValue<double>("auto-camera-speed");
    g.pathColor = mod->getSettingValue<ccColor3B>("path-color");
    g.failedColor = mod->getSettingValue<ccColor3B>("failed-color");
    g.pathWidth = mod->getSettingValue<double>("path-width");
    g.pathGlow = mod->getSettingValue<double>("path-glow");
    g.failedFade = mod->getSettingValue<double>("failed-fade");
    g.sparkles = mod->getSettingValue<bool>("sparkles");
    g.highlights = mod->getSettingValue<bool>("highlights");
    g.autoFps = static_cast<int>(mod->getSettingValue<int64_t>("auto-fps"));
    g.autoShorten = mod->getSettingValue<bool>("auto-shorten");
    g.autoAnyRoute = mod->getSettingValue<bool>("auto-any-route");
    g.autoMemory = static_cast<int>(mod->getSettingValue<int64_t>("auto-memory"));
    applyTheme();
}

static void applyAudio() {
    static float speed = 1;
    static bool paused = false, muted = false;
    bool const inLevel = PlayLayer::get() != nullptr;
    float const s = inLevel && !rendering() ? g.speed : 1.f;
    bool const p = inLevel && g.stepper, m = inLevel && g.mode == Mode::Auto;
    if (s == speed && p == paused && m == muted) return;
    FMOD::ChannelGroup* group = nullptr;
    if (FMODAudioEngine::get()->m_system->getMasterChannelGroup(&group) != FMOD_OK || !group) return;
    group->setPitch(speed = s);
    group->setPaused(paused = p);
    group->setMute(muted = m);
}

// waiting for vsync would eat half of the search time
static void applyVsync() {
    static bool off = false;
    bool const searching = g.mode == Mode::Auto;
    if (searching == off) return;
    auto app = CCApplication::get();
    static bool before = false;
    if (searching) before = app->getVerticalSyncEnabled();
    if (before) app->toggleVerticalSync(!searching);
    off = searching;
}

// == look

static constexpr ccColor3B kGreen{110, 230, 150}, kWhite{255, 255, 255};
// all the others come from the three that can be changed on the "Settings" page
static ccColor3B kBack, kPanel, kCard, kLine, kButton, kOff, kPink, kActive, kYellow, kText;

struct Theme { char const* name; ccColor3B back, button, accent; };
static constexpr Theme kThemes[] = {{"New Year", {16, 18, 58}, {62, 74, 160}, {226, 150, 30}}, {"Genie", {30, 18, 74}, {92, 70, 184}, {232, 78, 150}}, {"Ocean", {8, 34, 58}, {30, 104, 156}, {24, 176, 176}},
                                    {"Forest", {14, 40, 32}, {44, 112, 82}, {120, 176, 50}}, {"Cherry", {54, 14, 30}, {146, 48, 78}, {236, 70, 84}}, {"Midnight", {18, 18, 22}, {66, 66, 80}, {96, 120, 236}}};

static ccColor3B mixed(ccColor3B a, ccColor3B b, float part) {
    auto const m = [part](int x, int y) { return static_cast<GLubyte>(x + (y - x) * part); };
    return {m(a.r, b.r), m(a.g, b.g), m(a.b, b.b)};
}
static void applyTheme() {
    auto const mod = Mod::get();
    kBack = mod->getSettingValue<ccColor3B>("menu-back"), kButton = mod->getSettingValue<ccColor3B>("menu-button"), kActive = mod->getSettingValue<ccColor3B>("menu-accent");
    kPanel = mixed(kBack, {0, 0, 0}, .34f), kCard = mixed(kBack, kButton, .24f), kLine = mixed(kBack, kButton, .78f), kOff = mixed(kButton, {60, 60, 60}, .45f);
    // text has to be readable on every background
    bool const bright = kBack.r * 3 + kBack.g * 6 + kBack.b > 1500;
    kText = bright ? mixed(kBack, {0, 0, 0}, .75f) : mixed(kBack, kWhite, .76f);
    kPink = mixed(kActive, bright ? ccColor3B{0, 0, 0} : kWhite, .45f), kYellow = bright ? ccColor3B{120, 70, 0} : ccColor3B{255, 208, 80};
}

static NineSlice* box(CCSize size, ccColor3B color, GLubyte opacity = 255, float corner = .35f) {
    auto b = NineSlice::create("square02b_001.png");
    b->setScaleMultiplier(corner);
    b->setContentSize(size);
    b->setColor(color);
    b->setOpacity(opacity);
    return b;
}
static ccColor3B shade(ccColor3B c, float by) {
    return {static_cast<GLubyte>(c.r * by), static_cast<GLubyte>(c.g * by), static_cast<GLubyte>(c.b * by)};
}
static CCNode* fitted(CCNode* node, float height) {
    node->setScale(height / node->getContentHeight());
    node->setAnchorPoint({.5f, .5f});
    return node;
}
static CCNode* icon(char const* frame, float height) { return fitted(CCSprite::createWithSpriteFrameName(frame), height); }

// button that sticks out a bit, dark edge below and shiny on top
static CCNode* pill(std::string const& text, CCSize size, ccColor3B color, GLubyte opacity = 255, char const* frame = nullptr) {
    auto node = CCNode::create();
    node->setContentSize(size);
    node->addChildAtPosition(box(size, shade(color, .5f), opacity, .25f), Anchor::Center, {0, -2}, false);
    node->addChildAtPosition(box(size, color, opacity, .25f), Anchor::Center, {0, 0}, false);
    node->addChildAtPosition(box({size.width - 4, size.height / 2 - 1}, kWhite, opacity / 8, .15f), Anchor::Center, {0, size.height / 4 - 1}, false);
    auto label = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
    label->setOpacity(opacity);
    label->limitLabelWidth(size.width - (frame ? 26 : 10), .36f, .1f);
    node->addChildAtPosition(label, Anchor::Center, {frame ? 7.f : 0.f, 1}, false);
    if (frame) node->addChildAtPosition(icon(frame, 13), Anchor::Center, {text.empty() ? 0 : -label->getScaledContentWidth() / 2 - 3, 0}, false);
    return node;
}
static CCNode* switchSprite(bool on) {
    auto node = CCNode::create();
    node->setContentSize({28, 15});
    node->addChildAtPosition(box({28, 15}, on ? kActive : kOff, 255, .45f), Anchor::Center, {0, 0}, false);
    node->addChildAtPosition(box({11, 11}, on ? kWhite : kText, 255, .3f), Anchor::Center, {on ? 6.5f : -6.5f, 0}, false);
    return node;
}

// it plans before it flies, and in hard levels that takes minutes at 0 %
static std::string percentText(float percent) { return autoStats.ahead >= 0 ? fmt::format("{}: {:.1f}%", autoStats.measuring ? "Finding the TPS" : "Planning", autoStats.ahead) : fmt::format("Pathfinder: {:.2f}%", percent); }
static float autoPercent() { return autoStats.trimming ? 100.f : autoStats.best; } // solved: only shortening is left
static std::string autoText() {
    if (autoStats.trimming) return fmt::format("Solved! Removing useless inputs, {} left", autoStats.inputs);
    if (autoStats.verifying) return "Checking the macro from 0%";
    if (autoStats.ahead >= 0) return fmt::format("Best flight {:.2f}%, {:.0f}M steps planned", autoStats.best, autoStats.planTicks / 1e6);
    return fmt::format("{} plans, {:.1f}M steps simulated, looking {:.1f} s back", autoStats.plans, autoStats.planTicks / 1e6, autoStats.lookback);
}

// == on-screen labels

class AutoLabel : public CCNode {
    CCNode* m_logo;
    NineSlice* m_back;
    CCLabelBMFont *m_percent, *m_info;
    float m_shown = 0, m_pulsed = 0;

    bool init() override {
        if (!CCNode::init()) return false;
        setID("auto-bot-label"_spr);
        m_back = box({100, 40}, kPanel, 190);
        addChild(m_back);
        m_logo = createModLogo(Mod::get());
        m_logo->setScale(24 / m_logo->getContentHeight());
        m_logo->setAnchorPoint({.5f, .5f});
        m_percent = CCLabelBMFont::create("", "bigFont.fnt");
        m_percent->setScale(.5f);
        m_percent->setAnchorPoint({0, .5f});
        m_info = CCLabelBMFont::create("", "chatFont.fnt");
        m_info->setScale(.55f);
        m_info->setColor(kText);
        m_info->setPositionY(-17);
        for (CCNode* n : {m_logo, static_cast<CCNode*>(m_percent), static_cast<CCNode*>(m_info)}) addChild(n);
        auto win = CCDirector::get()->getWinSize();
        setPosition({win.width / 2, win.height - 19});
        scheduleUpdate();
        return true;
    }
    void update(float dt) override {
        bool const on = g.mode == Mode::Auto;
        setVisible(on && g.autoLabel);
        // gds own bar shows whatever try is running, which jumps around like crazy
        static bool hidden = false;
        if (auto pl = PlayLayer::get(); pl && (on || hidden)) {
            if (pl->m_progressBar) pl->m_progressBar->setVisible(!on && GameManager::get()->m_showProgressBar);
            if (pl->m_percentageLabel) pl->m_percentageLabel->setVisible(!on && GameManager::get()->getGameVariable(GameVar::ShowPercentage));
            if (pl->m_attemptLabel) pl->m_attemptLabel->setVisible(!on);
            hidden = on;
        }
        if (!isVisible()) { m_shown = m_pulsed = 0; return; }

        float const target = autoPercent();
        if (target < m_shown) m_shown = m_pulsed = target;
        m_shown += (target - m_shown) * (1 - std::exp(-dt * 5));
        if (target >= m_pulsed + 1) { // one more percent
            m_pulsed = target;
            m_logo->stopAllActions();
            float const size = 24 / m_logo->getContentHeight();
            m_logo->runAction(CCSequence::create(CCEaseOut::create(CCScaleTo::create(.1f, size * 1.25f), 2), CCEaseBounceOut::create(CCScaleTo::create(.4f, size)), nullptr));
        }
        m_percent->setString(percentText(m_shown).c_str());
        m_percent->setColor(autoStats.trimming ? kYellow : kWhite);
        m_info->setString(autoText().c_str());
        float const width = m_percent->getScaledContentWidth();
        m_percent->setPositionX(14 - width / 2);
        m_logo->setPosition({-width / 2 - 4, 0});
        m_back->setContentSize({std::max(width + 42, m_info->getScaledContentWidth() + 16), 42});
        m_back->setPositionY(-6);
    }

public:
    static AutoLabel* create() {
        auto ret = new AutoLabel();
        ret->init();
        ret->autorelease();
        return ret;
    }
};

static void updateLabels() {
    auto pl = PlayLayer::get();
    if (!pl || !pl->m_uiLayer) return;
    if (!pl->m_uiLayer->getChildByID("auto-bot-label"_spr)) pl->m_uiLayer->addChild(AutoLabel::create(), 100);
    auto label = static_cast<CCLabelBMFont*>(pl->m_uiLayer->getChildByID("status-label"_spr));
    if (!label) {
        label = CCLabelBMFont::create("", "chatFont.fnt");
        label->setID("status-label"_spr);
        label->setAnchorPoint({0, 1});
        label->setScale(.55f);
        label->setOpacity(200);
        label->setPosition({5, CCDirector::get()->getWinSize().height - 5});
        pl->m_uiLayer->addChild(label, 100);
    }
    label->setVisible(g.labels && (g.active() || g.trajectory) && g.mode != Mode::Auto && !rendering());
    if (!label->isVisible()) return;
    static char const* const modes[] = {"off", "REC", "PLAY", "AUTO"};
    auto p = pl->m_player1;
    label->setString(fmt::format("Genie {} | {:.0f} TPS{}\ntick {}  {:.2f}%\nx {:.2f}  y {:.2f}  vy {:.3f}\n{} inputs",
        modes[static_cast<int>(g.mode)], g.tps, g.legacy ? " 2.1" : "", g.frame, pl->getCurrentPercent(),
        p->getPositionX(), p->getPositionY(), p->m_yVelocity, g.macro.inputs.size()).c_str());
}

// == menu

int openTab = -1; // set by the self test

class Menu : public Popup {
    static constexpr float kWidth = 338, kHeight = 228; // of the tab's content
    static constexpr float kLeft = 10, kRight = 178, kColumn = 150; // two columns inside a card
    static inline Menu* s_menu = nullptr;
    static inline std::string s_ending = Mod::get()->getSavedValue<std::string>("macro-ending", ".gdr2"); // what Save writes
    static inline bool s_look = false;  // the look settings are unfolded
    static inline int s_tab = 0, s_macroPage = 0, s_inputPage = 0;

    CCMenu* m_tabs = nullptr;
    CCNode* m_body = nullptr;
    CCMenu* m_menu = nullptr;           // the tab's buttons
    CCLabelBMFont* m_state = nullptr;
    NineSlice* m_dot = nullptr;
    float m_top = 0, m_y = 0;           // of the next card, of the row being built
    std::vector<std::function<void()>> m_live; // refresh texts every frame
    bool m_dirty = true;                // rebuild the tab, but not from inside of its own buttons (crash)
    bool m_sort = false, m_cursor = false;
    float m_nextRocket = .3f;
    int m_built = -1;                   // the tab on screen
    std::array<bool, 4> m_shape{};

    ~Menu() override { s_menu = nullptr; }

    bool init() {
        applyTheme(); // the settings may have changed just now
        CCSize const size{460, 290};
        if (!Popup::init(size, "square02b_001.png")) return false;
        s_menu = this;
        setID("menu"_spr);
        auto win = CCDirector::get()->getWinSize();
        m_mainLayer->setScale(std::min({1.f, (win.width - 16) / size.width, (win.height - 16) / size.height}));
        m_bgSprite->setScaleMultiplier(.6f);
        m_bgSprite->setColor(kBack);
        m_bgSprite->setID("back"_spr);
        int const behind = m_bgSprite->getZOrder() - 1;
        for (auto [grow, color, opacity] : {std::tuple{22.f, kActive, 22}, {14.f, kActive, 40}, {4.f, kPink, 255}}) { // glow and border
            auto border = box({size.width + grow, size.height + grow}, color, static_cast<GLubyte>(opacity), .6f + grow / 60);
            m_mainLayer->addChildAtPosition(border, Anchor::Center, {0, 0}, false);
            border->setZOrder(behind);
        }
        auto light = CCLayerGradient::create({kButton.r, kButton.g, kButton.b, 130}, {kButton.r, kButton.g, kButton.b, 0}); // falls from the top
        light->setContentSize({size.width - 4, 150});
        light->ignoreAnchorPointForPosition(false);
        light->setAnchorPoint({.5f, 1});
        light->setPosition({size.width / 2, size.height - 2});
        m_mainLayer->addChild(light);

        m_closeBtn->setScale(.7f);
        m_closeBtn->m_baseScale = .7f;
        auto logo = fitted(createModLogo(Mod::get()), 36);
        logo->setPosition({36, 264});
        m_mainLayer->addChild(logo);
        logo->runAction(CCRepeatForever::create(CCSequence::create( // breathes
            CCEaseSineInOut::create(CCScaleTo::create(1.6f, logo->getScale() * 1.07f)), CCEaseSineInOut::create(CCScaleTo::create(1.6f, logo->getScale())), nullptr)));
        auto title = CCLabelBMFont::create("Genie", "bigFont.fnt");
        title->setScale(.66f);
        title->setAnchorPoint({0, .5f});
        bool const party = kBack == kThemes[0].back; // the New Year one
        title->setPosition({60, party ? 270.f : 266.f});
        m_mainLayer->addChild(title);
        if (party) {
            auto wish = CCLabelBMFont::create("Happy New Year!", "goldFont.fnt");
            wish->setScale(.32f);
            wish->setAnchorPoint({0, .5f});
            wish->setPosition({61, 253});
            m_mainLayer->addChild(wish);
        }
        auto version = CCLabelBMFont::create(kVersionName, "chatFont.fnt");
        version->setID("version");
        version->setScale(.55f);
        version->setColor(kPink);
        float const chip = version->getScaledContentWidth() + 12;
        auto versionBack = box({chip, 14}, kPanel, 200, .3f);
        versionBack->setPosition({68 + title->getScaledContentWidth() + chip / 2, title->getPositionY() - 1});
        version->setPosition(versionBack->getPosition() + CCPoint{0, .5f});
        m_mainLayer->addChild(versionBack);
        m_mainLayer->addChild(version);

        auto stateBack = box({112, 20}, kPanel, 220, .4f);
        stateBack->setPosition({364, 265});
        m_mainLayer->addChild(stateBack);
        m_dot = box({8, 8}, kGreen, 255, .2f);
        m_dot->setPosition({318, 265});
        m_mainLayer->addChild(m_dot);
        m_state = CCLabelBMFont::create("", "bigFont.fnt");
        m_state->setAnchorPoint({0, .5f});
        m_state->setPosition({327, 266});
        m_mainLayer->addChild(m_state);
        auto gear = CCMenuItemExt::createSpriteExtra(icon("GJ_optionsBtn_001.png", 24), [](auto) { openSettingsPopup(Mod::get(), false); });
        gear->setPosition({437, 265});
        m_buttonMenu->addChild(gear);

        auto side = box({96, kHeight}, kPanel, 200);
        side->setPosition({10 + 48, 10 + kHeight / 2});
        m_mainLayer->addChild(side);
        m_tabs = CCMenu::create();
        m_tabs->setPosition({0, 0});
        m_mainLayer->addChild(m_tabs);

        if (auto pl = PlayLayer::get(); pl && !pl->m_isPaused) { // the pathfinder goes on behind the menu
            PlatformToolbox::showCursor();
            m_cursor = true;
        }
        scheduleUpdate();
        return true;
    }

    void onClose(CCObject* sender) override {
        tidy();
        saveSettings();
        if (auto pl = PlayLayer::get(); m_cursor && pl && !pl->m_isPaused) PlatformToolbox::hideCursor();
        Popup::onClose(sender);
    }

    // if you type a different tick it might have to move in the list
    void tidy() { if (std::exchange(m_sort, false)) g.macro.sort(); }

    void update(float dt) override {
        if (openTab >= 0 && openTab != s_tab) { s_tab = openTab; m_dirty = true; }
        std::array<bool, 4> const shape{g.mode == Mode::Auto, autoStats.trimming, rendering(), runningCbf() != nullptr};
        if (m_dirty || shape != m_shape) {
            m_shape = shape;
            m_dirty = false;
            build();
        }
        for (auto& f : m_live) f();
        watch(dt);
        if (m_nextRocket -= dt; m_nextRocket <= 0) {
            m_nextRocket = .5f + CCRANDOM_0_1() * .7f;
            if (Mod::get()->getSettingValue<bool>("fireworks")) rocket();
        }
        weather(std::min(dt, .1f));

        auto [name, color] = rendering() ? std::pair{std::string("Rendering"), kPink}
            : g.mode == Mode::Record ? std::pair{std::string("Recording"), ccColor3B{255, 90, 90}}
            : g.mode == Mode::Play ? std::pair{std::string("Playing"), kGreen}
            : g.mode == Mode::Auto ? std::pair{fmt::format("Auto {:.1f}%", autoPercent()), kYellow}
            : std::pair{std::string("Ready"), kText};
        m_state->setString(name.c_str());
        m_state->limitLabelWidth(86, .34f, .1f);
        m_dot->setColor(color);
    }

    // snow and rain, also in front of the menu but faint there, so everything stays readable
    void weather(float dt) {
        auto const win = CCDirector::get()->getWinSize();
        auto const part = [] { return CCRANDOM_0_1(); };
        auto drops = [&](char const* key, float& due, float each, float lasts, auto const& make) {
            if (!Mod::get()->getSettingValue<bool>(key)) return void(due = -1);
            bool const start = due < 0; // there are some already when it begins
            int n = start ? static_cast<int>(lasts / each) : 0;
            for (due = std::max(due, 0.f) + dt; due >= each; due -= each) n++;
            for (int i = 0; i < std::min(n, 150); i++) make(start);
        };
        auto fall = [&](CCSprite* it, bool start, float seconds, float sideways, bool front) {
            float const from = start ? part() : 1; // of the way down
            it->setPosition({part() * (win.width + std::abs(sideways)) - std::max(0.f, sideways), from * (win.height + 20) - 10});
            addChild(it, front ? 100 : -1);
            it->runAction(CCSequence::create(CCMoveBy::create(seconds * from, {sideways * from, -(win.height + 20) * from}), CCRemoveSelf::create(), nullptr));
        };
        drops("snow", m_snow, .045f, 7, [&](bool start) {
            auto flake = CCSprite::create("smallDot.png");
            if (!flake) return;
            bool const front = part() < .35f;
            flake->setScale((2.2f + 3.3f * part()) / flake->getContentHeight());
            flake->setOpacity(front ? 125 : 240);
            fall(flake, start, 5 + 4 * part(), 30 * part() - 15, front);
            float const sway = 6 + 8 * part(), time = 1 + part();
            flake->runAction(CCRepeatForever::create(CCSequence::create(CCEaseSineInOut::create(CCMoveBy::create(time, {sway, 0})), CCEaseSineInOut::create(CCMoveBy::create(time, {-sway, 0})), nullptr)));
        });
        drops("rain", m_rain, .02f, .9f, [&](bool start) {
            auto drop = CCSprite::create("square.png");
            if (!drop) return;
            bool const front = part() < .35f;
            drop->setScaleX(.8f / drop->getContentWidth());
            drop->setScaleY((9 + 8 * part()) / drop->getContentHeight());
            drop->setRotation(8);
            drop->setColor({150, 195, 255});
            drop->setOpacity(front ? 75 : 190);
            fall(drop, start, .7f + .4f * part(), -45, front);
        });
    }

    // one goes off beside the menu
    void rocket() {
        auto const win = CCDirector::get()->getWinSize();
        static constexpr ccColor3B colors[] = {{255, 208, 80}, {255, 120, 150}, {120, 200, 255}, {150, 255, 170}, {230, 160, 255}, {255, 255, 255}};
        auto const color = colors[rand() % std::size(colors)];
        CCPoint const at{win.width * (rand() % 2 ? .02f + .13f * CCRANDOM_0_1() : .98f - .13f * CCRANDOM_0_1()), win.height * (.35f + .6f * CCRANDOM_0_1())};
        for (int i = 0; i < 22; i++) {
            auto spark = CCSprite::create("square.png");
            if (!spark) return;
            float const angle = i * 6.2832f / 22, reach = (i % 2 ? 46.f : 30.f) * (.85f + .3f * CCRANDOM_0_1());
            spark->setScale(3 / spark->getContentHeight());
            spark->setRotation(45);
            spark->setColor(i % 3 ? color : kWhite);
            spark->setBlendFunc({GL_SRC_ALPHA, GL_ONE});
            spark->setPosition(at);
            addChild(spark, -1);
            spark->runAction(CCEaseExponentialOut::create(CCMoveBy::create(1.3f, {std::cos(angle) * reach, std::sin(angle) * reach - 12})));
            spark->runAction(CCSequence::create(CCDelayTime::create(.45f), CCFadeOut::create(.85f), CCRemoveSelf::create(), nullptr));
        }
    }

    // == parts

    // closes the menu and unpauses
    void go() {
        auto pause = CCScene::get()->getChildByType<PauseLayer>(0);
        onClose(nullptr);
        if (pause) pause->onResume(nullptr);
    }

    // next group of rows. the note is on the right of the title
    void card(float height, char const* title = nullptr, std::function<std::string()> note = {}) {
        for (auto [grow, color] : {std::pair{2.f, kLine}, {0.f, kCard}}) {
            auto back = box({kWidth + grow, height + grow}, color);
            back->setPosition({kWidth / 2, m_top - height / 2});
            m_body->addChild(back, -1);
        }
        m_y = m_top - (title ? 11 : height / 2);
        if (title) {
            float const end = kLeft + text(title, kLeft, kPink, .32f)->getScaledContentWidth() + 12;
            if (note) {
                auto label = text("", kWidth - 10, kYellow, .56f, "chatFont.fnt");
                label->setAnchorPoint({1, .5f});
                m_live.push_back([label, note, end] {
                    label->setString(note().c_str());
                    label->limitLabelWidth(kWidth - 10 - end, .56f, .1f);
                });
            }
            m_y -= 21;
        }
        m_top -= height + 6;
    }
    CCMenuItemSpriteExtra* add(CCNode* sprite, float x, std::function<void()> f) {
        auto item = CCMenuItemExt::createSpriteExtra(sprite, [f](auto) { f(); });
        item->setPosition({x, m_y});
        m_menu->addChild(item);
        return item;
    }
    void button(std::string const& text, float x, float width, std::function<void()> f, bool enabled = true, bool strong = false, char const* frame = nullptr) {
        add(pill(text, {width, 21}, strong ? kActive : kButton, enabled ? 255 : 80, frame), x + width / 2, std::move(f))->setEnabled(enabled);
    }
    CCLabelBMFont* text(std::string const& str, float x, ccColor3B color = kWhite, float scale = .64f, char const* font = nullptr) {
        auto label = CCLabelBMFont::create(str.c_str(), font ? font : scale < .5f ? "bigFont.fnt" : "chatFont.fnt");
        label->setAnchorPoint({0, .5f});
        label->setScale(scale);
        label->setColor(color);
        label->setPosition({x, m_y});
        m_body->addChild(label);
        return label;
    }
    void live(std::function<std::string()> f, float x, ccColor3B color = kText, float scale = .6f, char const* font = nullptr) {
        auto label = text("", x, color, scale, font);
        m_live.push_back([label, f, x, scale] {
            label->setString(f().c_str());
            label->limitLabelWidth(kWidth - x - 10, scale, .1f);
        });
    }
    // first line goes in the current row
    void wrapped(std::string const& str, float x = kLeft, ccColor3B color = kText) {
        if (str.empty()) return;
        auto area = SimpleTextArea::create(str, "chatFont.fnt", .58f, kWidth - x - 10);
        area->setColor({color.r, color.g, color.b, 255});
        area->setAnchorPoint({0, 1});
        area->setPosition({x, m_y + 6});
        m_body->addChild(area);
        m_y -= area->getScaledContentHeight();
    }
    void nothing(char const* str) { // in an empty list
        auto label = text(str, kWidth / 2, kText, .62f);
        label->setAnchorPoint({.5f, .5f});
        label->limitLabelWidth(kWidth - 20, .62f, .1f);
    }
    void toggle(char const* name, float x, bool on, std::function<void(bool)> f, bool enabled = true, float width = kColumn) {
        auto item = CCMenuItemExt::createToggler(switchSprite(true), switchSprite(false), [f](CCMenuItemToggler* t) { f(!t->isToggled()); });
        item->toggle(on);
        item->setEnabled(enabled);
        item->setPosition({x + width - 14, m_y});
        m_menu->addChild(item);
        text(name, x, enabled ? kWhite : kText)->limitLabelWidth(width - 34, .64f, .1f);
    }
    void toggle(char const* name, float x, bool& value, bool enabled = true) {
        toggle(name, x, value, [&value](bool on) { value = on; }, enabled);
    }
    void setting(char const* name, float x, char const* key) {
        toggle(name, x, Mod::get()->getSettingValue<bool>(key), [key](bool on) { Mod::get()->setSettingValue<bool>(key, on); });
    }
    template <class T>
    void slider(char const* name, T& value, float min, float max, float step, std::function<std::string(T)> show, char const* key = nullptr) { // key: of the mod setting it belongs to
        text(name, kLeft);
        auto label = text(show(value), kWidth - 10, kYellow);
        label->setAnchorPoint({1, .5f});
        auto thumb = [](ccColor3B color) {
            auto s = CCSprite::create("square02b_001.png");
            s->setScale(14 / s->getContentHeight());
            s->setColor(color);
            return s;
        };
        auto back = box({170, 9}, kPanel, 255, .2f);
        back->setPosition({92 + 85, m_y});
        m_body->addChild(back, -1);
        // gds grooves are frames that go ON TOP of the bar. ok
        auto node = SliderNode::createCustom(thumb(kPink), thumb(kWhite), box({170, 9}, kPanel, 0, .2f), "square.png", [&value, label, show, key](SliderNode*, float v) {
            value = static_cast<T>(std::is_integral_v<T> ? std::lround(v) : v);
            label->setString(show(value).c_str());
            if (key) Mod::get()->setSettingValue<double>(key, value);
        });
        node->getBar()->setColor(kActive);
        node->setContentSize({170, 9});
        node->setMin(min);
        node->setMax(max);
        node->setSnapStep(step);
        node->setValue(static_cast<float>(value));
        node->setAnchorPoint({0, .5f});
        node->setPosition({92, m_y});
        m_body->addChild(node);
    }
    void arrow(bool left, float x, std::function<void()> f) {
        auto sprite = CCSprite::createWithSpriteFrameName("navArrowBtn_001.png");
        sprite->setScale(.3f);
        sprite->setFlipX(left);
        sprite->setColor(kPink);
        sprite->setID(left ? "back" : "next");
        add(sprite, x, std::move(f));
    }
    void choice(char const* name, std::vector<std::string> const& options, int at, std::function<void(int)> f) {
        text(name, kLeft);
        int const n = static_cast<int>(options.size());
        auto back = box({kWidth - 102, 18}, kPanel, 255, .3f);
        back->setPosition({(92 + kWidth - 10) / 2, m_y});
        m_body->addChild(back, -1);
        arrow(true, 102, [=, this] { f((at + n - 1) % n); m_dirty = true; });
        arrow(false, kWidth - 20, [=, this] { f((at + 1) % n); m_dirty = true; });
        auto label = text(options[at], (92 + kWidth - 10) / 2, kYellow);
        label->setAnchorPoint({.5f, .5f});
    }
    void color(char const* name, float x, char const* key, void (*then)() = [] { if (s_menu) s_menu->m_dirty = true; }) {
        auto const now = Mod::get()->getSettingValue<ccColor3B>(key);
        text(name, x)->limitLabelWidth(kColumn - 40, .64f, .1f);
        auto swatch = CCNode::create();
        swatch->setContentSize({30, 15});
        for (auto [size, c] : {std::pair{CCSize{30, 15}, kWhite}, {CCSize{27, 12}, now}}) swatch->addChildAtPosition(box(size, c, 255, .25f), Anchor::Center, {0, 0}, false);
        swatch->setID(key);
        add(swatch, x + kColumn - 15, [key, now, then] {
            auto popup = ColorPickPopup::create(now);
            popup->setCallback([key, then](ccColor4B const& c) {
                Mod::get()->setSettingValue<ccColor3B>(key, {c.r, c.g, c.b});
                then();
            });
            popup->show();
        });
    }
    TextInput* input(float x, float width, std::string const& value, char const* hint, CommonFilter filter, std::function<void(std::string const&)> f) {
        auto node = TextInput::create(width / .7f, hint, "chatFont.fnt");
        node->setScale(.7f);
        node->setCommonFilter(filter);
        node->setString(value);
        node->setCallback([f](std::string const& s) { f(s); });
        node->setPosition({x + width / 2, m_y});
        m_body->addChild(node);
        return node;
    }
    void pager(int& page, int pages, float x) {
        page = std::clamp(page, 0, std::max(0, pages - 1));
        if (pages < 2) return;
        text(fmt::format("{}/{}", page + 1, pages), x + 32, kText)->setAnchorPoint({.5f, .5f});
        arrow(true, x + 6, [&page, this] { page--; m_dirty = true; });
        arrow(false, x + 58, [&page, pages, this] { page = page + 1 < pages ? page + 1 : 0; m_dirty = true; });
    }
    void row(float height = 24) { m_y -= height; }

    // == tabs

    void build() {
        tidy();
        m_live.clear();
        if (m_body) m_body->removeFromParent();
        m_body = CCNode::create();
        m_mainLayer->addChild(m_body);
        m_menu = CCMenu::create();
        m_menu->setPosition({0, 0});
        m_body->addChild(m_menu);
        CCPoint const at{460 - 10 - kWidth, 10};
        m_body->setPosition(at);
        if (std::exchange(m_built, s_tab) != s_tab) { // slides in
            m_body->setPositionX(at.x + 16);
            m_body->runAction(CCEaseExponentialOut::create(CCMoveTo::create(.3f, at)));
        }

        static constexpr std::pair<char const*, char const*> tabs[] = {{"Bot", "gj_robotBtn_on_001.png"}, {"Pathfinder", nullptr}, {"Physics", "GJ_timeIcon_001.png"},
            {"Render", "GJ_adVideoBtn_001.png"}, {"Hacks", "GJ_hammerIcon_001.png"}, {"Editor", "GJ_sortIcon_001.png"}, {"Settings", "GJ_optionsBtn_001.png"}};
        m_tabs->removeAllChildren();
        for (int i = 0; i < static_cast<int>(std::size(tabs)); i++) {
            bool const on = i == s_tab;
            auto node = CCNode::create();
            node->setContentSize({88, 28});
            if (on) {
                node->addChildAtPosition(box({88, 28}, shade(kActive, .55f), 255, .3f), Anchor::Center, {0, -2}, false);
                node->addChildAtPosition(box({88, 28}, kActive, 255, .3f), Anchor::Center, {0, 0}, false);
                node->addChildAtPosition(box({84, 12}, kWhite, 32, .2f), Anchor::Center, {0, 6}, false);
            }
            node->addChildAtPosition(tabs[i].second ? icon(tabs[i].second, tabs[i].second[3] == 'a' ? 14 : 18) : fitted(createModLogo(Mod::get()), 20), Anchor::Left, {16, 0}, false);
            auto label = CCLabelBMFont::create(tabs[i].first, "bigFont.fnt");
            label->setAnchorPoint({0, .5f});
            label->setColor(on ? kWhite : kText);
            label->limitLabelWidth(54, .36f, .1f);
            node->addChildAtPosition(label, Anchor::Left, {30, 1}, false);
            auto item = CCMenuItemExt::createSpriteExtra(node, [this, i](auto) { s_tab = i; m_dirty = true; });
            item->m_scaleMultiplier = 1.08f;
            item->setPosition({58, 219 - i * 31.4f});
            m_tabs->addChild(item);
        }

        m_top = kHeight;
        if (s_tab < 3 && !g.conflict.empty()) {
            card(80, "Genie is blocked");
            wrapped(g.conflict, kLeft, kYellow);
        }
        else if (auto cbf = runningCbf(); cbf && s_tab < 3) {
            card(108, "Click Between Frames is on");
            wrapped("It crashes the game together with a bot, so Genie stays off until you turn it off.", kLeft, kYellow);
            row(20);
            button("Turn it off", kLeft, 120, [cbf] { cbf->setSettingValue<bool>("soft-toggle", true); }, true, true);
        }
        else switch (s_tab) {
            case 0: botTab(); break;
            case 1: autoTab(); break;
            case 2: physicsTab(); break;
            case 3: renderTab(); break;
            case 4: hacksTab(); break;
            case 5: editorTab(); break;
            case 6: menuTab(); break;
        }
    }

    std::vector<std::filesystem::path> m_files; // see watch()
    float m_nextLook = 0, m_snow = -1, m_rain = -1;
    bool m_looked = false;
    static inline std::filesystem::path s_newest, s_shown; // the last one that came in, and the one it turned the page for

    void save() {
        auto r = saveMacro(s_name, s_ending);
        s_status = r ? "Saved " + s_name + s_ending + (s_ending == ".gdr" ? ", Mega Hack has to convert it first" : "") : r.unwrapErr();
        m_dirty = true;
    }

    void botTab() {
        card(82, "Mode", [] { return fmt::format("{} inputs, {:.0f} TPS{}", g.macro.inputs.size(), g.macro.tps, g.macro.legacy ? ", 2.1 physics" : ""); });
        auto mode = [&](char const* name, float x, Mode m) {
            button(name, x, 102, [this, m] {
                if (g.mode == m) return;
                setMode(m);
                m_dirty = true;
                if (m != Mode::Off && PlayLayer::get()) go();
            }, m != Mode::Play || !g.macro.inputs.empty(), g.mode == m);
        };
        mode("Off", 10, Mode::Off); mode("Record", 118, Mode::Record); mode("Play", 226, Mode::Play);
        row(27);
        choice("Players", {"Record both", "Record P1, P2 plays back", "Record P2, P1 plays back"}, g.overdub + 1, [](int i) { g.overdub = i - 1; });

        card(52, "Macro", [] { return s_status; });
        if (s_name.empty()) s_name = g.macro.level;
        input(kLeft, 124, s_name, "Name of the macro", CommonFilter::Name, [](std::string const& s) { s_name = s; });
        button(s_ending.c_str(), 141, 62, [this] {
            Mod::get()->setSavedValue("macro-ending", s_ending = s_ending == ".gdr2" ? ".gdr" : s_ending == ".gdr" ? ".gdr.json" : ".gdr2");
            m_dirty = true;
        });
        button("Save", 209, 58, [this] {
            if (!std::filesystem::exists(macroDir() / (s_name + s_ending))) return save();
            createQuickPopup("Overwrite", fmt::format("<cy>{}{}</c> exists already. Replace it?", s_name, s_ending), "Cancel", "Replace", [this](auto, bool yes) { if (yes && s_menu == this) save(); });
        }, !g.macro.inputs.empty(), true);
        button("Folder", 273, 55, [] { file::openFolder(macroDir()); });

        auto const& files = m_files;
        card(82, "Saved macros");
        if (files.empty()) {
            row(8);
            return nothing("Nothing here yet. Record a level, let the Pathfinder beat it, or drop a macro onto the game.");
        }
        m_y += 21;
        pager(s_macroPage, (static_cast<int>(files.size()) + 3) / 4, kWidth - 74);
        m_y -= 21;
        for (int i = s_macroPage * 4; i < std::min<int>(files.size(), s_macroPage * 4 + 4); i++) {
            auto name = utils::string::pathToString(files[i].filename());
            auto base = name.substr(0, name.rfind(name.ends_with(".gdr.json") ? ".gdr.json" : name.ends_with(".json") ? ".json" : ".gdr"));
            if (name.ends_with(".gdr2")) name = base; // the usual ones without the ending
            button(name, i % 2 ? 173 : kLeft, 155, [this, name, base, path = files[i]] {
                if (g.mode != Mode::Off) setMode(Mode::Off);
                auto r = loadMacro(path);
                s_status = r ? "Loaded " + name + (g.macro.path.empty() ? ", play it once to see its path in the editor" : "") : r.unwrapErr();
                if (r) s_name = base;
                m_dirty = true;
            }, true, files[i] == s_newest);
            if (i % 2) row(26);
        }
    }

    // macros that get put into the folder show up at once, on the page that has them
    void watch(float dt) {
        if (m_nextLook -= dt; m_nextLook > 0) return;
        m_nextLook = .5f;
        auto files = macroFiles();
        if (files == m_files && s_newest == s_shown) return;
        bool const first = std::exchange(m_looked, true) == false;
        if (!first) for (auto& file : files) if (std::ranges::find(m_files, file) == m_files.end()) s_newest = file;
        m_files = std::move(files);
        if (auto const it = std::ranges::find(m_files, s_newest); it != m_files.end() && s_newest != s_shown) s_macroPage = static_cast<int>(it - m_files.begin()) / 4;
        s_shown = s_newest;
        m_dirty = true;
    }

    // reopens it, the frame around the pages has colors too
    static void reopen() {
        Loader::get()->queueInMainThread([] {
            if (!s_menu) return;
            s_menu->onClose(nullptr);
            toggleOpen();
        });
    }
    void menuTab() {
        auto mod = Mod::get();
        card(106, "Colors");
        std::vector<std::string> names;
        int const count = static_cast<int>(std::size(kThemes));
        int at = count;
        for (auto& t : kThemes) {
            if (t.back == kBack && t.button == kButton && t.accent == kActive) at = static_cast<int>(names.size());
            names.push_back(t.name);
        }
        if (at == count) names.push_back("Custom");
        choice("Theme", names, at, [mod, count](int i) {
            auto& t = kThemes[i % count];
            mod->setSettingValue<ccColor3B>("menu-back", t.back);
            mod->setSettingValue<ccColor3B>("menu-button", t.button);
            mod->setSettingValue<ccColor3B>("menu-accent", t.accent);
            reopen();
        });
        row(27);
        color("Background", kLeft, "menu-back", reopen);
        color("Buttons", kRight, "menu-button", reopen);
        row(24);
        color("Highlights", kLeft, "menu-accent", reopen);

        card(106, "Menu");
        setting("Fireworks", kLeft, "fireworks");
        setting("Snow", kRight, "snow");
        row(24);
        setting("Rain", kLeft, "rain");
        setting("Pause menu button", kRight, "pause-button");
        row(27);
        button("Keys and everything else", kLeft, 190, [mod] { openSettingsPopup(mod, false); });
    }

    void look() {
        struct Preset { char const* name; ccColor3B path, failed; };
        static constexpr Preset presets[] = {{"Rose gold", {255, 150, 185}, {200, 175, 255}}, {"Bubblegum", {255, 115, 205}, {165, 205, 255}}, {"Peach", {255, 175, 130}, {255, 165, 200}},
                                             {"Mint", {140, 245, 200}, {175, 190, 255}}, {"Sky", {130, 205, 255}, {200, 175, 255}}, {"Gold", {255, 208, 80}, {150, 105, 235}}};
        auto mod = Mod::get();
        std::vector<std::string> names;
        int const count = static_cast<int>(std::size(presets));
        int at = count;
        for (auto& p : presets) {
            if (p.path == mod->getSettingValue<ccColor3B>("path-color") && p.failed == mod->getSettingValue<ccColor3B>("failed-color")) at = static_cast<int>(names.size());
            names.push_back(p.name);
        }
        if (at == count) names.push_back("Custom");
        choice("Colors", names, at, [mod, count](int i) {
            auto& p = presets[i % count];
            mod->setSettingValue<ccColor3B>("path-color", p.path);
            mod->setSettingValue<ccColor3B>("failed-color", p.failed);
        });
        row(21);
        color("Best path", kLeft, "path-color");
        color("Failed paths", kRight, "failed-color");
        row(21);
        auto times = [](double v) { return fmt::format("{:.1f}x", v); };
        slider<double>("Thickness", g.pathWidth, .5f, 3, .1f, times, "path-width");
        row(21);
        slider<double>("Glow", g.pathGlow, 0, 3, .1f, times, "path-glow");
        row(21);
        slider<double>("Failed fade", g.failedFade, .3f, 4, .1f, [](double v) { return fmt::format("{:.1f} s", v); }, "failed-fade");
        row(21);
        slider<double>("Camera", g.cameraSpeed, .5f, 15, .5f, times, "auto-camera-speed");
        row(21);
        setting("Sparkles", kLeft, "sparkles");
        setting("Target highlights", kRight, "highlights");
    }

    void autoTab() {
        static constexpr float kText0 = 92;
        bool const on = g.mode == Mode::Auto;
        if (!s_look) status(on, kText0);
        card(s_look ? kHeight : 84, "Options");
        float const first = std::exchange(m_y, m_y + 21);
        add(pill(s_look ? "Less" : "Look", {62, 16}, kButton, 255, "GJ_optionsBtn_001.png"), kWidth - 41, [this] { s_look = !s_look; m_dirty = true; });
        m_y = first;
        setting("Smooth camera", kLeft, "auto-camera");
        if (s_look) setting("Percent label", kRight, "auto-label");
        else setting("Any route if stuck", kRight, "auto-any-route");
        row(s_look ? 21 : 26);
        setting("Shorten when solved", kLeft, "auto-shorten");
        toggle("Auto TPS", kRight, g.autoTps, !on);
        if (s_look) { row(25); look(); }
    }

    void status(bool on, float kText0) {
        card(138);
        float const middle = m_y;
        auto logo = fitted(createModLogo(Mod::get()), 66);
        logo->setPosition({46, middle});
        m_body->addChild(logo);
        if (on) logo->runAction(CCRepeatForever::create(CCSequence::create( // thinks
            CCEaseSineInOut::create(CCScaleTo::create(.5f, logo->getScale() * 1.08f)), CCEaseSineInOut::create(CCScaleTo::create(.5f, logo->getScale())), nullptr)));
        if (on) {
            m_y = middle + 48;
            live([] { return percentText(autoPercent()); }, kText0, kWhite, .56f, "bigFont.fnt");
            row(25);
            float const width = kWidth - kText0 - 12;
            for (bool full : {true, false}) {
                auto bar = box({full ? width : 12, 12}, full ? kPanel : kActive, 255, .25f);
                bar->setAnchorPoint({0, .5f});
                bar->setPosition({kText0, m_y});
                m_body->addChild(bar);
                if (!full) m_live.push_back([bar, width] {
                    float const part = autoStats.trimming ? static_cast<float>(autoStats.trimAt) / std::max<size_t>(1, autoStats.inputs) : autoStats.best / 100;
                    bar->setContentWidth(std::max(12.f, width * std::min(1.f, part)));
                });
            }
            row(20);
            live(autoText, kText0, kWhite);
            row(15);
            live([] { return autoStats.trimming ? std::string("Stop keeps the last macro that was checked") : autoStats.lastDeath.empty() ? "" : "Last death: " + autoStats.lastDeath; }, kText0);
            m_y = middle - 48;
            button("Stop", kText0, 74, [this] { setMode(Mode::Off); m_dirty = true; }, true, true);
            if (autoStats.trimming) button("Finish now", 172, 154, finishTrimming);
        }
        else {
            bool const inLevel = PlayLayer::get() != nullptr;
            m_y = middle + 48;
            text(inLevel ? "Let Genie beat this level" : "Open a level first", kText0, kWhite, .42f);
            row(25);
            if (autoStats.result.empty()) wrapped("It plays the level over and over, keeps what survives and writes the macro for you. Nothing is saved to your progress.", kText0);
            else wrapped(autoStats.result, kText0, kYellow);
            m_y = middle - 48;
            button("Start Pathfinder", kText0, 128, [this] {
                auto start = [this] { setMode(Mode::Auto); m_dirty = true; if (g.mode == Mode::Auto) go(); };
                if (g.macro.inputs.empty()) return start();
                createQuickPopup("Start Pathfinder", "This replaces the <cy>current macro</c>. Save it first if you want to keep it.", "Cancel", "Start", [this, start](auto, bool yes) { if (yes && s_menu == this) start(); });
            }, inLevel, true);
            button("Shorten macro", 226, 102, [this] { shortenMacro(); m_dirty = true; if (g.mode == Mode::Auto) go(); }, inLevel && !g.macro.inputs.empty());
        }
    }

    void physicsTab() {
        bool const free = g.mode == Mode::Off; // a macro is only valid for the physics it was made with
        card(126, "Tick rate", [free] { return free ? g.tpsReason : std::string("Turn the bot off to change this"); });
        text("TPS", kLeft);
        if (free) input(48, 112, fmt::format("{:.0f}", g.tps), "240", CommonFilter::Uint, [](std::string const& s) {
            g.tps = std::clamp(numFromString<double>(s).unwrapOr(240), 1.0, kMaxTps);
            g.tpsReason.clear();
        });
        else text(fmt::format("{:.0f}", g.tps), 48, kYellow);
        button("Pick for this level", kRight, kColumn, [this] { pickTps(); m_dirty = true; }, free && PlayLayer::get());
        row(28);
        toggle("Auto TPS", kLeft, g.autoTps, free);
        row(22);
        wrapped("Picks the rate when you record or start the Pathfinder. It reads the level's description first, then its tightest gaps.");

        card(96, "Game version");
        toggle("2.1 physics", kLeft, g.legacy, [](bool on) { g.legacy = on; restartLevel(); }, free);
        row(22);
        wrapped("For old levels. Turns off the 2.2 changes and steps like 2.1 did, at least 4 times per frame with the TPS as frame rate.");
    }

    void hacksTab() {
        card(34);
        slider<float>("Speed", g.speed, .05f, 4, .05f, [](float v) { return fmt::format("{:.2f}x", v); });

        card(100, "Tools");
        toggle("Noclip", kLeft, g.noclip);
        toggle("Frame stepper", kRight, g.stepper);
        row();
        toggle("Trajectory", kLeft, g.trajectory);
        toggle("Hitboxes", kRight, g.hitboxes);
        row();
        toggle("Status label", kLeft, g.labels);
        setting("Path in the editor", kRight, "editor-path");

        card(82, "Autoclicker");
        m_y += 21;
        toggle("", kRight, g.autoclick);
        m_y -= 21;
        auto ticks = [](int v) { return fmt::format("{} ticks", v); };
        slider<int>("Hold", g.clickHold, 1, 240, 1, ticks);
        row();
        slider<int>("Release", g.clickRelease, 1, 240, 1, ticks);
    }

    void renderTab() {
        if (rendering()) {
            card(100);
            row(-28);
            live([] { return fmt::format("Rendering {:.1f}%", PlayLayer::get() ? PlayLayer::get()->getCurrentPercent() : 0.f); }, kLeft, kWhite, .5f, "bigFont.fnt");
            row(26);
            live(renderStatus, kLeft);
            row(28);
            return button("Stop and keep the video", kLeft, 180, stopRender, true, true);
        }
        static auto ffmpeg = findFfmpeg();
        if (ffmpeg.empty()) {
            card(110, "Rendering needs ffmpeg");
            wrapped("Download a build, put ffmpeg.exe from its bin folder into Genie's folder and check again.");
            row(22);
            button("Download page", kLeft, 104, [] { web::openLinkInBrowser("https://www.gyan.dev/ffmpeg/builds/"); });
            button("Genie's folder", 120, 104, [] { file::openFolder(Mod::get()->getConfigDir()); });
            return button("Check again", 230, 98, [this] { ffmpeg = findFfmpeg(); m_dirty = true; }, true, true);
        }
        card(148, "Video");
        static constexpr int heights[] = {720, 1080, 1440, 2160};
        choice("Resolution", {"720p", "1080p", "1440p", "2160p (4K)"}, static_cast<int>(std::find(heights, std::end(heights) - 1, g.videoHeight) - heights), [](int i) { g.videoHeight = heights[i]; });
        row();
        slider<int>("FPS", g.videoFps, 30, 240, 10, [](int v) { return fmt::format("{}", v); });
        row();
        slider<int>("Bitrate", g.videoBitrate, 5, 150, 5, [](int v) { return fmt::format("{} Mbit", v); });
        row();
        choice("Encoder", {"H.264, processor", "H.264, NVIDIA", "H.264, AMD", "H.264, Intel"}, std::clamp(g.videoEncoder, 0, 3), [](int i) { g.videoEncoder = i; });
        row();
        text("ffmpeg args", kLeft);
        input(92, kWidth - 102, g.videoArgs, "optional", CommonFilter::Any, [](std::string const& s) { g.videoArgs = s; });

        card(74);
        row(-19);
        button("Render the macro", kLeft, 156, [this] { startRender(); m_dirty = true; if (rendering()) go(); }, PlayLayer::get() && !g.macro.inputs.empty() && g.mode != Mode::Auto, true);
        button("Open videos", 172, 156, [] { file::openFolder(videoDir()); });
        row(24);
        wrapped(renderStatus().empty() ? "Plays the macro from 0% into an MP4 with sound. The picture has the shape of the game window." : renderStatus());
    }

    void editorTab() {
        static constexpr int kRows = 6;
        auto& v = g.macro.inputs;
        bool const free = g.mode != Mode::Auto && g.mode != Mode::Record;
        card(34);
        button("Add input", kLeft, 84, [this, &v] {
            v.push_back({v.empty() ? 0 : v.back().frame + 1, 1, false, v.empty() || !v.back().down});
            s_inputPage = static_cast<int>(v.size() - 1) / kRows;
            m_dirty = true;
        }, free, true);
        button("Clear all", 100, 78, [this, &v] {
            createQuickPopup("Clear all", "Remove <cr>every input</c> of the current macro?", "Cancel", "Clear", [this, &v](auto, bool yes) { if (yes && s_menu == this) { v.clear(); m_dirty = true; } });
        }, free && !v.empty());
        text(fmt::format("{} inputs", v.size()), 188, kYellow)->limitLabelWidth(70, .64f, .1f);
        pager(s_inputPage, (static_cast<int>(v.size()) + kRows - 1) / kRows, kWidth - 74);

        card(188, "Tick");
        if (!free || v.empty()) {
            row(66);
            return nothing(free ? "No inputs. Load a macro, record one or add an input." : "Stop the bot to edit the macro.");
        }
        m_y += 21;
        for (auto [name, x] : {std::pair{"Button", 108.f}, {"Player 2", 184.f}, {"Down", 246.f}}) text(name, x, kPink, .32f);
        m_y -= 20;
        for (size_t i = s_inputPage * kRows; i < std::min<size_t>(v.size(), (s_inputPage + 1) * kRows); i++) {
            input(kLeft, 86, fmt::format("{}", v[i].frame), "0", CommonFilter::Uint, [this, &v, i](std::string const& s) {
                if (i >= v.size()) return;
                v[i].frame = numFromString<int>(s).unwrapOr(0);
                m_sort = true;
            });
            static constexpr char const* names[] = {"Jump", "Left", "Right"};
            button(names[v[i].button - 1], 108, 62, [this, &v, i] { v[i].button = v[i].button % 3 + 1; m_dirty = true; });
            toggle("", 184, v[i].p2, [&v, i](bool on) { v[i].p2 = on; }, true, 34);
            toggle("", 246, v[i].down, [&v, i](bool on) { v[i].down = on; }, true, 34);
            add(icon("GJ_deleteIcon_001.png", 14), 312, [this, &v, i] { v.erase(v.begin() + i); m_dirty = true; });
            row(26.5f);
        }
    }

public:
    // somebody dropped files onto the game
    static void drop(std::vector<std::filesystem::path> const& files) {
        for (auto& file : files) {
            auto const name = utils::string::pathToString(file.filename());
            // it has to be one that opens. shortcut: while something runs it is just copied, the list says so when it is broken
            bool const idle = g.mode == Mode::Off && !rendering();
            if (idle) {
                auto keep = g.macro;
                if (auto const r = loadMacro(file); !r) { Notification::create(name + ": " + r.unwrapErr(), NotificationIcon::Error)->show(); continue; }
                if (!keep.inputs.empty()) g.macro = std::move(keep); // that one may not be saved
                else s_name = utils::string::pathToString(file.extension() == ".json" ? file.stem().stem() : file.stem());
            }
            auto const added = addMacro(file);
            if (!added) { Notification::create(added.unwrapErr(), NotificationIcon::Error)->show(); continue; }
            s_newest = added.unwrap(), s_shown.clear();
            s_status = "Added " + utils::string::pathToString(added.unwrap().filename());
            Notification::create(s_status, NotificationIcon::Success)->show();
            if (s_menu) s_menu->m_nextLook = 0;
        }
    }
    static void toggleOpen() {
        if (s_menu) return s_menu->onClose(nullptr);
        if (auto pl = PlayLayer::get(); pl && !pl->m_isPaused && g.mode != Mode::Auto && !rendering()) pl->pauseGame(false);
        auto menu = new Menu();
        if (!menu->init()) { delete menu; return; }
        menu->autorelease();
        menu->show();
    }
};

// == setup

// where the loaded macro flies, over the level in the editor
static void updateEditorPath() {
    auto editor = LevelEditorLayer::get();
    if (!editor || !editor->m_objectLayer) return;
    auto const& macro = g.macro;
    bool const on = Mod::get()->getSettingValue<bool>("editor-path");
    auto const now = std::tuple(on, macro.path.data(), macro.path.size(), macro.inputs.size(), g.pathColor.r, g.pathColor.g, g.pathColor.b);
    static std::remove_const_t<decltype(now)> drawn;
    auto draw = static_cast<CCDrawNode*>(editor->getUserObject("macro-path"_spr));
    if (draw && now == drawn) return;
    drawn = now;
    if (!draw) {
        draw = CCDrawNode::create();
        draw->setID("macro-path"_spr);
        draw->m_bUseArea = false;
        draw->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
        editor->m_objectLayer->addChild(draw, 10000);
        editor->setUserObject("macro-path"_spr, draw);
    }
    draw->clear();
    if (!on || macro.inputs.empty()) return;
    if (macro.path.empty()) {
        Notification::create("Play this macro once and its path shows up here", NotificationIcon::Info)->show();
        return;
    }
    for (int k : {2, 0}) { // player 1 on top
        auto const color = ccc4FFromccc3B(k ? g.failedColor : g.pathColor);
        auto const at = [&](size_t i) { return CCPoint{macro.path[i][k], macro.path[i][k + 1]}; };
        auto const there = [&](size_t i) { return macro.path[i][k] > Macro::kNobody / 2; };
        bool const second = k && std::any_of(macro.inputs.begin(), macro.inputs.end(), [](auto& i) { return i.p2; }); // or the first one moves both
        std::vector<CCPoint> clicks;
        size_t next = 0;
        bool held = false;
        CCPoint from;
        for (size_t i = 0, started = 0; i < macro.path.size(); i++) {
            bool const was = held;
            for (; next < macro.inputs.size() && macro.inputs[next].frame <= static_cast<int>(i) * macro.pathStep(); next++) {
                auto& in = macro.inputs[next];
                if (in.button != 1 || in.p2 != second) continue;
                if (held = in.down; held && there(i)) clicks.push_back(at(i));
            }
            if (!there(i)) { started = i + 1; continue; }
            if (i == started) { from = at(i); continue; }
            auto const a = at(i - 1), b = at(i);
            if (ccpDistance(a, b) > 90) { from = b; continue; } // a teleport
            // straight parts are one line
            if (i + 1 < macro.path.size() && was == held && there(i + 1) && ccpDistance(from, b) < 300) {
                auto const one = b - from, two = at(i + 1) - b;
                if (std::abs(one.x * two.y - one.y * two.x) < .02f * one.getLength() * two.getLength() && one.x * two.x + one.y * two.y > 0) continue;
            }
            draw->drawSegment(from, b, 1.9f, {0, 0, 0, .55f});
            draw->drawSegment(from, b, was ? 1.5f : 1.f, was ? color : ccColor4F{color.r * .75f, color.g * .75f, color.b * .75f, .85f});
            from = b;
        }
        for (auto& click : clicks) draw->drawDot(click, 3.2f, {0, 0, 0, .7f}), draw->drawDot(click, 2.2f, {1, 1, 1, 1});
    }
}

static LRESULT CALLBACK dropProc(HWND window, UINT message, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (message == WM_DROPFILES) { // the game gets it too, in case another mod wants something
        std::vector<std::filesystem::path> files;
        auto const drop = reinterpret_cast<HDROP>(w);
        for (UINT i = 0, n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); i < n; i++) {
            std::wstring name(DragQueryFileW(drop, i, nullptr, 0), L'\0');
            DragQueryFileW(drop, i, name.data(), static_cast<UINT>(name.size() + 1));
            auto const lower = utils::string::toLower(utils::string::pathToString(name));
            if (lower.ends_with(".gdr2") || lower.ends_with(".gdr") || lower.ends_with(".gdr.json")) files.emplace_back(name);
        }
        if (!files.empty()) Loader::get()->queueInMainThread([files] { Menu::drop(files); });
    }
    return DefSubclassProc(window, message, w, l);
}
static void watchDrops() {
    static HWND watched = nullptr; // it is another one after changing to fullscreen
    HWND const window = WindowFromDC(wglGetCurrentDC());
    if (!window || window == watched) return;
    watched = window;
    DragAcceptFiles(window, TRUE);
    SetWindowSubclass(window, dropProc, 1, 0);
}

// every frame, everywhere
class Ticker : public CCObject {
public:
    void update(float) override {
        readModSettings();
        watchDrops();
        applyAudio();
        applyVsync();
        updateLabels();
        updateEditorPath();
        // 8ro's editor utils asks for this and then opens the level
        if (auto pl = PlayLayer::get(); pl && pl->m_started && !pl->m_isPaused && Mod::get()->getSavedValue<bool>("find-path")) {
            Mod::get()->setSavedValue("find-path", false);
            g.autoTps = true;
            setMode(Mode::Auto);
        }
    }
};

void setupUI() {
    loadSettings();
    auto bind = [](char const* key, auto action) {
        KeybindSettingPressedEventV3(Mod::get(), key).listen([action](Keybind const&, bool down, bool repeat, double) {
            if (down) action(repeat);
            return ListenerResult::Propagate;
        }, -900).leak(); // before the editor, which keeps some keys for itself
    };
    bind("key-menu", [](bool repeat) { if (!repeat) Menu::toggleOpen(); });
    bind("key-stepper", [](bool repeat) { if (!repeat) g.stepper = !g.stepper; });
    bind("key-step", [](bool) { if (g.stepper) g.stepRequests++; });
    Loader::get()->queueInMainThread([] { CCScheduler::get()->scheduleUpdateForTarget(new Ticker(), 0, false); });
}

// in the editor the menu is behind its pause button too
struct $modify(EditorPauseLayer) {
    static void onModify(auto& self) { (void)self.setHookPriorityAfterPost("EditorPauseLayer::init", "geode.node-ids"); }

    bool init(LevelEditorLayer* editor) {
        if (!EditorPauseLayer::init(editor)) return false;
        if (!Mod::get()->getSettingValue<bool>("pause-button")) return true;
        auto logo = createModLogo(Mod::get());
        logo->setScale(32 / logo->getContentHeight());
        auto item = CCMenuItemExt::createSpriteExtra(logo, [](auto) { Menu::toggleOpen(); });
        item->setID("menu-button"_spr);
        if (auto menu = getChildByID("settings-menu")) {
            menu->addChild(item);
            menu->updateLayout();
            return true;
        }
        auto menu = CCMenu::createWithItem(item);
        menu->setPosition({CCDirector::get()->getWinSize().width - 70, CCDirector::get()->getWinSize().height - 28});
        addChild(menu, 10);
        return true;
    }
};

struct $modify(PauseLayer) {
    static void onModify(auto& self) { (void)self.setHookPriorityAfterPost("PauseLayer::customSetup", "geode.node-ids"); }

    void customSetup() {
        PauseLayer::customSetup();
        if (!Mod::get()->getSettingValue<bool>("pause-button")) return;
        auto logo = createModLogo(Mod::get());
        logo->setScale(32 / logo->getContentHeight());
        auto item = CCMenuItemExt::createSpriteExtra(logo, [](auto) { Menu::toggleOpen(); });
        item->setID("menu-button"_spr);
        if (auto menu = getChildByID("right-button-menu")) {
            menu->addChild(item);
            menu->updateLayout();
            return;
        }
        auto menu = CCMenu::createWithItem(item);
        menu->setPosition({CCDirector::get()->getWinSize().width - 28, 60});
        addChild(menu, 10);
    }
};

} // namespace genie

$on_mod(Loaded) { genie::setupUI(); }
