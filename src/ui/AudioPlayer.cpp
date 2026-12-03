#include "AudioPlayer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <thread>

#include "core/Comp.h"
#include "miniaudio.h"

namespace strata::ui {

namespace {
constexpr int kRate = 48000, kChannels = 2;

// What a background load hands back (shared with the loading thread, which may outlive the player).
struct LoadState {
    std::mutex m;
    uint64_t gen = 0;  // the newest load asked for
    std::shared_ptr<const AudioPlayer::Track> track;
    std::string error;
    bool loading = false;
};
}  // namespace

struct AudioPlayer::Impl {
    std::shared_ptr<LoadState> load = std::make_shared<LoadState>();
    std::string wantPath;  // resolved path asked for ("" none)
    std::filesystem::file_time_type wantTime{};
    double lastStat = -1;

    // Playback state, shared with the audio thread (which only ever try-locks).
    std::mutex m;
    std::shared_ptr<const Track> cur;
    int64_t pos = 0;           // the next sample frame of the track to play (negative: silence first)
    int64_t stopAt = INT64_MAX;
    float gain = 1;
    bool running = false;

    ma_device device{};
    bool deviceOk = false, deviceTried = false;
    std::string deviceError;

    double lastFrame = NAN;
    bool wasForward = false;

    static void callback(ma_device* dev, void* out, const void*, ma_uint32 frames) {
        auto* d = (Impl*)dev->pUserData;
        float* o = (float*)out;
        std::fill(o, o + (size_t)frames * kChannels, 0.0f);
        std::unique_lock<std::mutex> l(d->m, std::try_to_lock);
        if (!l.owns_lock() || !d->running || !d->cur || !d->cur->audio) return;
        const movie::Audio& a = *d->cur->audio;
        const int ch = std::max(1, a.channels);
        const int64_t n = (int64_t)(a.samples.size() / ch);
        for (ma_uint32 i = 0; i < frames; ++i) {
            const int64_t p = d->pos + i;
            if (p >= d->stopAt) break;
            if (p < 0 || p >= n) continue;
            const float* s = &a.samples[(size_t)p * ch];
            o[i * kChannels] = s[0] * d->gain;
            o[i * kChannels + 1] = (ch > 1 ? s[1] : s[0]) * d->gain;
        }
        d->pos += frames;
        if (d->pos >= d->stopAt) d->running = false;
    }

    void openDevice() {
        if (deviceTried) return;
        deviceTried = true;
        ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
        cfg.playback.format = ma_format_f32;
        cfg.playback.channels = kChannels;
        cfg.sampleRate = kRate;
        cfg.dataCallback = &Impl::callback;
        cfg.pUserData = this;
        cfg.performanceProfile = ma_performance_profile_low_latency;
        if (ma_device_init(nullptr, &cfg, &device) != MA_SUCCESS) {
            deviceError = "no audio output device";
            return;
        }
        if (ma_device_start(&device) != MA_SUCCESS) {
            ma_device_uninit(&device);
            deviceError = "the audio output device didn't start";
            return;
        }
        deviceOk = true;
    }

    void startLoad(const std::string& path) {
        uint64_t gen;
        {
            std::lock_guard<std::mutex> l(load->m);
            gen = ++load->gen;
            load->track.reset();
            load->error.clear();
            load->loading = !path.empty();
        }
        if (path.empty()) return;
        std::thread([st = load, gen, path] {
            auto t = std::make_shared<Track>();
            std::string err;
            try {
                t->path = path;
                t->audio = movie::readAudio(path, kRate, kChannels);
                const auto& s = t->audio->samples;
                const size_t per = (size_t)kRate / Track::kPeaksPerSecond * kChannels;
                t->peaks.reserve(s.size() / per + 1);
                for (size_t i = 0; i < s.size(); i += per) {
                    float pk = 0;
                    for (size_t k = i, e = std::min(s.size(), i + per); k < e; ++k) pk = std::max(pk, std::fabs(s[k]));
                    t->peaks.push_back(std::min(1.0f, pk));
                }
            } catch (const std::exception& e) {
                err = e.what();
                t.reset();
            }
            std::lock_guard<std::mutex> l(st->m);
            if (st->gen != gen) return;  // a newer file was asked for meanwhile
            st->track = std::move(t);
            st->error = std::move(err);
            st->loading = false;
        }).detach();
    }
};

AudioPlayer::AudioPlayer() : d_(std::make_unique<Impl>()) {}

AudioPlayer::~AudioPlayer() {
    if (d_->deviceOk) ma_device_uninit(&d_->device);
}

std::shared_ptr<const AudioPlayer::Track> AudioPlayer::track() const {
    std::lock_guard<std::mutex> l(d_->load->m);
    return d_->load->track;
}

std::string AudioPlayer::error() const {
    std::lock_guard<std::mutex> l(d_->load->m);
    if (!d_->load->error.empty()) return d_->load->error;
    return d_->load->track ? d_->deviceError : std::string();
}

bool AudioPlayer::loading() const {
    std::lock_guard<std::mutex> l(d_->load->m);
    return d_->load->loading;
}

bool AudioPlayer::deviceOpen() const { return d_->deviceOk; }

void AudioPlayer::update(const Comp& c, double frame, bool playing, int dir) {
    Impl& d = *d_;
    // which file: reload when it changes, or (checked every second or so) is written again
    const std::string path = c.project.audioFile.empty() ? std::string() : c.resolvePath(c.project.audioFile);
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    bool reload = path != d.wantPath;
    if (!reload && !path.empty() && now - d.lastStat > 1.0) {
        d.lastStat = now;
        std::error_code ec;
        const auto t = std::filesystem::last_write_time(path, ec);
        reload = !ec && t != d.wantTime;
    }
    if (reload) {
        d.wantPath = path;
        std::error_code ec;
        d.wantTime = path.empty() ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(path, ec);
        d.lastStat = now;
        d.startLoad(path);
    }
    auto t = track();
    if (t && !c.project.audioMute) d.openDevice();

    const double fps = std::max(1.0, c.fps);
    const int64_t expected = std::llround((frame - c.project.audioStart) / fps * kRate);
    const bool forward = playing && dir >= 0;
    std::lock_guard<std::mutex> l(d.m);
    d.cur = t;
    d.gain = c.project.audioMute ? 0.0f : (float)std::pow(10.0, c.project.audioGainDb / 20.0);
    if (!t || c.project.audioMute || !d.deviceOk) {
        d.running = false;
    } else if (forward) {
        // started playing, or the picture jumped (looped, or fell more than a few frames behind): follow it
        if (!d.wasForward || std::llabs(d.pos - expected) > (int64_t)(3 * kRate / fps)) {
            d.pos = expected;
            d.stopAt = INT64_MAX;
            d.running = true;
        }
    } else if (playing) {
        d.running = false;  // backwards: silent
    } else if (frame != d.lastFrame && !std::isnan(d.lastFrame)) {
        // scrubbing / stepping: this frame's sound
        d.pos = expected;
        d.stopAt = expected + (int64_t)(kRate / fps);
        d.running = true;
    } else if (d.wasForward) {
        d.running = false;  // stopped
    }
    d.lastFrame = frame;
    d.wasForward = forward;
}

AudioPlayer& audioPlayer() {
    static AudioPlayer p;
    return p;
}

}  // namespace strata::ui
