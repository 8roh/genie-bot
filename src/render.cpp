// video renderer. the game moves exactly one video frame at a time off screen and ffmpeg gets the pictures.
// fmod mixes without a sound card, only as much as the video needs, so sound cant drift
#include "engine.hpp"
#include <Geode/fmod/fmod.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/utils/file.hpp>
#include <Windows.h>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>

using namespace geode::prelude;
using namespace genie;

namespace {

struct Job { // shared with the writer thread
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::vector<uint8_t>> frames;
    bool finished = false, failed = false, closed = false; // closed: the game let go of the audio file
    HANDLE pipe = nullptr, process = nullptr;
    std::filesystem::path ffmpeg, video, audio, output, log;
    int rate = 48000;
};

struct Render {
    std::shared_ptr<Job> job;
    int width = 0, height = 0, fps = 60;
    int64_t frames = 0, samples = 0;
    int tail = -1;                  // video frames left after the level ended
    GLuint fbo = 0, texture = 0, depth = 0;
    FMOD::DSP* dsp = nullptr;
    FMOD_OUTPUTTYPE output = FMOD_OUTPUTTYPE_AUTODETECT;
    std::ofstream audio;
    std::chrono::steady_clock::time_point started;
} r;

bool s_mixing = false;
std::string s_status;

FMOD::System* fmodSystem() { return FMODAudioEngine::get()->m_system; }

FMOD_RESULT F_CALL onAudio(FMOD_DSP_STATE*, float* in, float* out, unsigned int length, int channels, int* outChannels) {
    std::memcpy(out, in, sizeof(float) * length * channels);
    *outChannels = channels;
    if (r.job && channels > 0) for (unsigned int i = 0; i < length; i++) {
        float const lr[2] = {in[i * channels], in[i * channels + (channels > 1)]};
        r.audio.write(reinterpret_cast<char const*>(lr), sizeof lr);
        r.samples++;
    }
    return FMOD_OK;
}

// while rendering the sound only moves when the video wants it
FMOD_RESULT onSystemUpdate(FMOD::System* system) {
    if (r.job && !s_mixing) return FMOD_OK;
    return system->update();
}

void mixAudio() {
    unsigned int block = 1024;
    fmodSystem()->getDSPBufferSize(&block, nullptr);
    auto const need = r.frames * r.job->rate / r.fps;
    while (r.samples < need) {
        auto const before = r.samples;
        s_mixing = true;
        fmodSystem()->update();
        s_mixing = false;
        if (r.samples == before) { // nothing plays, so FMOD skipped the mixer
            std::vector<float> const silence(block * 2);
            r.audio.write(reinterpret_cast<char const*>(silence.data()), silence.size() * sizeof(float));
            r.samples += block;
        }
    }
}

std::wstring quoted(std::filesystem::path const& p) { return L"\"" + p.wstring() + L"\""; }

// starts ffmpeg without that ugly window, it logs to a file. with `input` you get a pipe to its stdin
HANDLE run(Job& job, std::wstring const& arguments, HANDLE* input) {
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    HANDLE read = nullptr, write = nullptr;
    if (!input) read = CreateFileW(L"NUL", GENERIC_READ, 0, &inherit, OPEN_EXISTING, 0, nullptr);
    else {
        if (!CreatePipe(&read, &write, &inherit, 1 << 20)) return nullptr;
        SetHandleInformation(write, HANDLE_FLAG_INHERIT, 0);
    }
    auto log = CreateFileW(job.log.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, &inherit, OPEN_ALWAYS, 0, nullptr);
    STARTUPINFOW si{sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = read;
    si.hStdOutput = si.hStdError = log;
    PROCESS_INFORMATION pi{};
    auto command = quoted(job.ffmpeg) + L" -hide_banner -loglevel error -y " + arguments;
    bool const ok = CreateProcessW(job.ffmpeg.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(read);
    CloseHandle(log);
    if (!ok) {
        if (write) CloseHandle(write);
        return nullptr;
    }
    CloseHandle(pi.hThread);
    if (input) *input = write;
    return pi.hProcess;
}

bool wait(HANDLE process) {
    if (!process) return false;
    DWORD code = 1;
    WaitForSingleObject(process, INFINITE);
    GetExitCodeProcess(process, &code);
    CloseHandle(process);
    return code == 0;
}

void writer(std::shared_ptr<Job> job) {
    while (true) {
        std::unique_lock lock(job->mutex);
        job->changed.wait(lock, [&] { return job->finished || !job->frames.empty(); });
        if (job->frames.empty()) break;
        auto frame = std::move(job->frames.front());
        job->frames.pop_front();
        lock.unlock();
        job->changed.notify_all();
        for (size_t at = 0; at < frame.size();) {
            DWORD n = 0;
            if (!WriteFile(job->pipe, frame.data() + at, static_cast<DWORD>(frame.size() - at), &n, nullptr)) {
                lock.lock(); // ffmpeg gave up, probably your gpu doesnt have that encoder
                job->failed = job->finished = true;
                job->frames.clear();
                lock.unlock();
                job->changed.notify_all();
                break;
            }
            at += n;
        }
    }
    CloseHandle(job->pipe);
    {
        std::unique_lock lock(job->mutex);
        job->changed.wait(lock, [&] { return job->closed; });
    }
    bool ok = wait(job->process) && !job->failed;
    if (ok) ok = wait(run(*job, L"-i " + quoted(job->video) + L" -f f32le -ar " + std::to_wstring(job->rate) + L" -ac 2 -i " + quoted(job->audio)
        + L" -map 0:v -map 1:a -c:v copy -c:a aac -b:a 320k -shortest -movflags +faststart " + quoted(job->output), nullptr));
    std::error_code ec;
    std::filesystem::remove(job->video, ec);
    std::filesystem::remove(job->audio, ec);
    std::string message = "Saved " + utf8(job->output.filename());
    if (!ok) {
        std::filesystem::remove(job->output, ec);
        message = "ffmpeg failed: " + file::readString(toGeode(job->log)).unwrapOr("no details").substr(0, 400);
    }
    Loader::get()->queueInMainThread([message, ok] {
        s_status = message;
        log::info("render: {}", message);
        Notification::create(ok ? message : "Rendering failed, see the Render tab", ok ? NotificationIcon::Success : NotificationIcon::Error)->show();
    });
}

bool createTarget() {
    GLint oldFbo = 0, oldRbo = 0, oldTexture = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &oldRbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &oldTexture);
    glGenTextures(1, &r.texture);
    glBindTexture(GL_TEXTURE_2D, r.texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, r.width, r.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glGenRenderbuffers(1, &r.depth);
    glBindRenderbuffer(GL_RENDERBUFFER, r.depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, r.width, r.height);
    glGenFramebuffers(1, &r.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, r.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r.texture, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, r.depth);
    bool const ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, oldFbo);
    glBindRenderbuffer(GL_RENDERBUFFER, oldRbo);
    glBindTexture(GL_TEXTURE_2D, oldTexture);
    return ok;
}

void capture(PlayLayer* pl) {
    auto view = CCDirector::get()->getOpenGLView();
    auto const win = CCDirector::get()->getWinSize();
    GLint oldFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);
    // shader layers ask the view for its size when they are done, so it has to say ours
    auto const oldScreen = view->m_obScreenSize;
    auto const oldRect = view->m_obViewPortRect;
    auto const oldX = view->m_fScaleX, oldY = view->m_fScaleY;
    view->m_obScreenSize = CCSize(r.width, r.height);
    view->m_obViewPortRect = CCRect(0, 0, r.width, r.height);
    view->m_fScaleX = r.width / win.width;
    view->m_fScaleY = r.height / win.height;

    glBindFramebuffer(GL_FRAMEBUFFER, r.fbo);
    glViewport(0, 0, r.width, r.height);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    pl->visit();
    std::vector<uint8_t> pixels(static_cast<size_t>(r.width) * r.height * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, r.fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, r.width, r.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());

    view->m_obScreenSize = oldScreen;
    view->m_obViewPortRect = oldRect;
    view->m_fScaleX = oldX;
    view->m_fScaleY = oldY;
    glBindFramebuffer(GL_FRAMEBUFFER, oldFbo);
    CCDirector::get()->setViewport();

    std::unique_lock lock(r.job->mutex);
    r.job->changed.wait(lock, [] { return r.job->frames.size() < 4 || r.job->failed; });
    if (!r.job->failed) r.job->frames.push_back(std::move(pixels));
    lock.unlock();
    r.job->changed.notify_all();
    r.frames++;
}

} // namespace

namespace genie {

std::filesystem::path videoDir() {
    auto dir = fromGeode(Mod::get()->getSettingValue<GeodePath>("videos-folder"));
    (void)file::createDirectoryAll(toGeode(dir));
    return dir;
}

std::filesystem::path findFfmpeg() {
    std::error_code ec;
    if (auto own = fromGeode(Mod::get()->getConfigDir()) / "ffmpeg.exe"; std::filesystem::exists(own, ec)) return own;
    wchar_t found[MAX_PATH];
    if (auto n = SearchPathW(nullptr, L"ffmpeg.exe", nullptr, MAX_PATH, found, nullptr); n && n < MAX_PATH) return found;
    return {};
}

bool rendering() { return r.job != nullptr; }
std::string renderStatus() {
    if (!r.job) return s_status;
    double const real = std::chrono::duration<double>(std::chrono::steady_clock::now() - r.started).count();
    double const video = static_cast<double>(r.frames) / r.fps;
    return fmt::format("{}x{}, {:.1f} s of video, {:.2f}x real time", r.width, r.height, video, video / std::max(real, .001));
}

void startRender() {
    auto pl = PlayLayer::get();
    if (r.job) return;
    if (!pl || g.macro.inputs.empty()) { s_status = "Open the level and load its macro first"; return; }
    if (runningCbf()) { s_status = "Turn off Click Between Frames first"; return; }
    auto job = std::make_shared<Job>();
    job->ffmpeg = findFfmpeg();
    if (job->ffmpeg.empty()) { s_status = "ffmpeg.exe was not found"; return; }

    std::string name;
    for (char c : std::string(pl->m_level->m_levelName)) name += std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '-' ? c : '_';
    if (name.empty()) name = "level";
    std::error_code ec;
    job->output = videoDir() / (name + ".mp4");
    for (int i = 2; std::filesystem::exists(job->output, ec); i++) job->output = videoDir() / fmt::format("{} {}.mp4", name, i);
    job->video = videoDir() / "render.tmp.mp4";
    job->audio = videoDir() / "render.tmp.f32";
    job->log = videoDir() / "ffmpeg.log";
    std::filesystem::remove(job->log, ec);

    auto const win = CCDirector::get()->getWinSize();
    r = {};
    r.fps = std::clamp(g.videoFps, 1, 480);
    r.height = std::clamp(g.videoHeight, 144, 4320) / 2 * 2;
    r.width = static_cast<int>(std::lround(r.height * win.width / win.height / 2)) * 2; // the window's shape
    fmodSystem()->getSoftwareFormat(&job->rate, nullptr, nullptr);
    r.audio.open(job->audio, std::ios::binary);
    if (!r.audio || !createTarget()) { s_status = "Could not create the video buffers"; r = {}; return; }

    auto const encoder = std::string(kEncoders[std::clamp(g.videoEncoder, 0, static_cast<int>(std::size(kEncoders)) - 1)]);
    auto const arguments = fmt::format("-f rawvideo -pix_fmt rgba -s {}x{} -r {} -i - -vf vflip,scale=out_color_matrix=bt709:out_range=tv,format={} "
        "-c:v {} {} -b:v {}M -colorspace bt709 -color_primaries bt709 -color_trc bt709 {} ", r.width, r.height, r.fps,
        encoder == "h264_qsv" ? "nv12" : "yuv420p", encoder, encoder == "libx264" ? "-preset veryfast" : "", std::clamp(g.videoBitrate, 1, 500), g.videoArgs);
    job->process = run(*job, utils::string::utf8ToWide(arguments) + quoted(job->video), &job->pipe);
    if (!job->process) { s_status = "Could not start ffmpeg.exe"; r = {}; return; }

    static bool const hooked = [] {
        auto address = GetProcAddress(GetModuleHandleW(L"fmod.dll"), "?update@System@FMOD@@QEAA?AW4FMOD_RESULT@@XZ");
        return address && Mod::get()->hook(reinterpret_cast<void*>(address), &onSystemUpdate, "FMOD::System::update").isOk();
    }();
    if (!hooked) log::warn("render: could not hook FMOD, sound may drift");
    fmodSystem()->getOutput(&r.output);
    fmodSystem()->setOutput(FMOD_OUTPUTTYPE_NOSOUND_NRT);
    FMOD_DSP_DESCRIPTION description{};
    description.pluginsdkversion = FMOD_PLUGIN_SDK_VERSION;
    std::strcpy(description.name, "genie");
    description.numinputbuffers = description.numoutputbuffers = 1;
    description.read = onAudio;
    FMOD::ChannelGroup* master = nullptr;
    if (fmodSystem()->createDSP(&description, &r.dsp) == FMOD_OK && fmodSystem()->getMasterChannelGroup(&master) == FMOD_OK)
        master->addDSP(FMOD_CHANNELCONTROL_DSP_HEAD, r.dsp);

    g.speed = 1;
    g.stepper = false;
    r.started = std::chrono::steady_clock::now();
    r.job = job;
    std::thread(writer, job).detach();
    setMode(Mode::Play);
}

void stopRender() {
    if (!r.job) return;
    s_status = "Finishing the file...";
    FMOD::ChannelGroup* master = nullptr;
    if (r.dsp && fmodSystem()->getMasterChannelGroup(&master) == FMOD_OK) {
        master->removeDSP(r.dsp);
        r.dsp->release();
    }
    fmodSystem()->setOutput(r.output);
    glDeleteFramebuffers(1, &r.fbo);
    glDeleteTextures(1, &r.texture);
    glDeleteRenderbuffers(1, &r.depth);
    r.audio.close(); // before the writer thread reads it
    auto job = std::exchange(r.job, nullptr);
    {
        std::lock_guard lock(job->mutex);
        job->finished = job->closed = true;
    }
    job->changed.notify_all();
}

} // namespace genie

struct $modify(CCScheduler) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (!r.job || (pl && pl->m_isPaused)) return CCScheduler::update(dt);
        auto const end = std::chrono::steady_clock::now() + std::chrono::milliseconds(60);
        do {
            CCScheduler::update(1.f / r.fps);
            if (!r.job) return; // stopped by something in that step
            pl = PlayLayer::get();
            if (!pl || g.mode != Mode::Play || r.job->failed) return stopRender();
            if (g.frame == 0) continue; // the restart that starts the macro is still queued
            capture(pl);
            mixAudio();
            if (r.tail < 0 && (pl->m_hasCompletedLevel || pl->m_player1->m_isDead)) r.tail = r.fps * (pl->m_hasCompletedLevel ? 4 : 1);
            if (r.tail >= 0 && r.tail-- == 0) return stopRender();
        } while (std::chrono::steady_clock::now() < end);
    }
};
