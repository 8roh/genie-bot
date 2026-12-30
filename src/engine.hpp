#pragma once
#include "core.hpp"
#include <Geode/Geode.hpp>
#include <filesystem>
#include <string>

namespace genie {

inline constexpr char const* kVersionName = "v0.1.0-beta-new-years"; // mod.json can only say beta

enum class Mode { Off, Record, Play, Auto };

struct Engine {
    // settings (ui.cpp saves them)
    double tps = 240;
    float speed = 1;
    bool legacy = false;        // 2.1 physics
    bool autoTps = true;         // only while the bot is on, normal play still counts
    bool noclip = false, hitboxes = false, trajectory = false, labels = true;
    bool autoclick = false;
    int clickHold = 4, clickRelease = 4;
    int videoHeight = 1080, videoFps = 60, videoBitrate = 30, videoEncoder = 0;
    std::string videoArgs;
    int overdub = -1;           // -1 record both players, 0 only P1, 1 only P2 (the other one plays back)

    // mod settings, see mod.json
    bool autoLabel = true, autoCamera = true, autoShorten = true, autoAnyRoute = true;
    double cameraSpeed = 3;
    cocos2d::ccColor3B pathColor{255, 150, 185}, failedColor{200, 175, 255};
    double pathWidth = 1, pathGlow = 1, failedFade = 1; // failedFade in seconds
    bool sparkles = true, highlights = true;
    int autoFps = 60, autoMemory = 1536;

    // whats going on right now
    Mode mode = Mode::Off;
    Macro macro;
    int frame = 0;              // next tick to process
    bool injecting = false;     // our own input, not the user's
    bool simulating = false;    // trajectory preview is running
    bool stepper = false;
    int stepRequests = 0;
    bool cheated = false;       // this attempt must not count
    std::string tpsReason;
    std::string conflict;

    // 2.1 did at least 4 physics steps per frame, 2.2 just does 240 a second
    int substeps() const {
        return legacy ? std::max(4, static_cast<int>(std::lround(240 / tps))) : 1;
    }
    bool active() const {
        return mode != Mode::Off || tps != 240 || legacy || speed != 1.f || stepper || autoclick;
    }
    bool cheating() const {
        return mode == Mode::Play || mode == Mode::Auto || noclip || autoclick || legacy || stepper || speed != 1.f || tps != 240 || trajectory;
    }
};
inline Engine g;

inline constexpr char const* kEncoders[] = {"libx264", "h264_nvenc", "h264_amf", "h264_qsv"};

struct AutoStats { bool measuring = false; /* looks for the TPS a gap needs */ std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now(); float best = 0, ahead = -1 /* % that the simulation got to, while it runs */; int tries = 0; double lookback = 0; bool verifying = false, trimming = false; size_t inputs = 0, trimAt = 0; std::string result, lastDeath; int plans = 0, planDead = 0, skipped = 0, planRight = 0, planWrong = 0; double planMs = 0; long long planTicks = 0; double restMs = 0, drawMs = 0, restoreMs = 0, tickMs = 0, saveMs = 0; long long ticks = 0; };
inline AutoStats autoStats;

void setMode(Mode mode);        // restarts the level when one is open
void shortenMacro();            // drops inputs of the loaded macro that change nothing
void finishTrimming();          // verifies what is left so far instead of looking for more
void pickTps(bool forSearch = false); // auto TPS for the open level
void restartLevel();
geode::Mod* runningCbf();       // Click Between Frames if its on, it crashes together with our tick loop
std::filesystem::path macroDir();
std::vector<std::filesystem::path> macroFiles();
// puts a copy of it into the folder, never over another one. returns where it is now
geode::Result<std::filesystem::path> addMacro(std::filesystem::path const& from);
geode::Result<> saveMacro(std::string const& name, std::string const& ending = ".gdr2"); // or .gdr, .gdr.json
geode::Result<> loadMacro(std::filesystem::path const& path);
void startRender();             // plays the macro from 0% into a video file
void stopRender();
bool rendering();
std::string renderStatus();
std::filesystem::path findFfmpeg(); // empty when missing
std::filesystem::path videoDir();
void setupUI();
void saveSettings();

} // namespace genie
