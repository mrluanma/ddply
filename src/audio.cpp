#include "audio.hpp"

#include "assets_embed.h"
#include "dr_mp3.h"

#include <algorithm>
#include <cmath>
#include <random>

namespace {

constexpr float kPi = 3.14159265358979323846f;

// White noise in [-1, 1].
struct Noise {
    std::mt19937 rng{12345};
    std::uniform_real_distribution<float> dist{-1.0f, 1.0f};
    float operator()() { return dist(rng); }
};

// One-pole low-pass; `a` in (0,1], smaller = darker.
struct LowPass {
    float y = 0.0f;
    float a;
    explicit LowPass(float alpha) : a(alpha) {}
    float operator()(float x) {
        y += a * (x - y);
        return y;
    }
};

// Add a plucky additive tone (fundamental + harmonics) under an exponential
// decay, with a fast attack and click-free release.
void addNote(std::vector<float>& out, int rate, float startSec, float freq, float durSec,
             float amp, float decay, float tremHz = 0.0f) {
    int start = static_cast<int>(startSec * rate);
    int n = static_cast<int>(durSec * rate);
    for (int i = 0; i < n; ++i) {
        int idx = start + i;
        if (idx < 0 || idx >= static_cast<int>(out.size())) break;
        float t = static_cast<float>(i) / rate;
        const float atk = 0.005f;
        float env = (t < atk) ? (t / atk) : std::exp(-(t - atk) * decay);
        float rem = durSec - t;
        if (rem < 0.03f) env *= rem / 0.03f;
        if (tremHz > 0.0f) env *= 1.0f - 0.08f * (0.5f - 0.5f * std::cos(2.0f * kPi * tremHz * t));
        float ph = 2.0f * kPi * freq * t;
        float s = std::sin(ph) + 0.45f * std::sin(2.0f * ph) + 0.20f * std::sin(3.0f * ph) +
                  0.08f * std::sin(4.0f * ph);
        out[idx] += s * 0.5f * env * amp;
    }
}

// Crisp wooden pop for selecting a tile: short mid-frequency blip + knock.
std::vector<float> makeSelect(int rate) {
    std::vector<float> out(static_cast<size_t>(rate * 0.08f), 0.0f);
    addNote(out, rate, 0.0f, 880.0f, 0.05f, 0.7f, 120.0f);
    addNote(out, rate, 0.0f, 440.0f, 0.06f, 0.3f, 90.0f);
    return out;
}

// Soft whoosh for a swap: filtered noise with a rising-falling envelope.
std::vector<float> makeSwap(int rate) {
    int n = static_cast<int>(rate * 0.18f);
    std::vector<float> out(n);
    Noise noise;
    LowPass lp(0.1f);
    for (int i = 0; i < n; ++i) {
        float p = static_cast<float>(i) / n;
        float env = std::sin(kPi * p);
        lp.a = std::clamp(0.05f + 0.32f * std::sin(kPi * p), 0.02f, 0.5f);
        out[i] = lp(noise()) * env * 0.4f;
    }
    return out;
}

// Low double-thud for an illegal swap.
std::vector<float> makeInvalid(int rate) {
    std::vector<float> out(static_cast<size_t>(rate * 0.22f), 0.0f);
    addNote(out, rate, 0.00f, 160.0f, 0.07f, 0.8f, 60.0f);
    addNote(out, rate, 0.09f, 130.0f, 0.09f, 0.8f, 55.0f);
    return out;
}

// Pentatonic match chime: a bright two-note pluck at the given base frequency,
// with a shimmer octave on the highest tier.
std::vector<float> makeMatch(int rate, float base, bool sparkle) {
    std::vector<float> out(static_cast<size_t>(rate * 0.5f), 0.0f);
    addNote(out, rate, 0.00f, base, 0.30f, 0.6f, 7.0f);
    addNote(out, rate, 0.06f, base * 1.5f, 0.34f, 0.5f, 6.0f);  // fifth above
    if (sparkle) addNote(out, rate, 0.12f, base * 2.0f, 0.30f, 0.3f, 5.0f);
    return out;
}

// Special-effect sweep: a fast rising gliss of bright partials ending in a
// warm low boom.
std::vector<float> makeSpecial(int rate) {
    int n = static_cast<int>(rate * 0.6f);
    std::vector<float> out(n, 0.0f);
    // Rising sparkle sweep (sine chirp, 900 -> 2600 Hz).
    for (int i = 0; i < n * 0.55f; ++i) {
        float t = static_cast<float>(i) / rate;
        float p = t / 0.33f;
        float env = std::sin(kPi * std::min(p, 1.0f));
        out[i] += std::sin(2.0f * kPi * (900.0f * t + 850.0f * t * t / 0.66f)) * env * 0.25f;
    }
    addNote(out, rate, 0.26f, 220.0f, 0.30f, 0.7f, 10.0f);  // landing boom
    addNote(out, rate, 0.26f, 110.0f, 0.32f, 0.5f, 9.0f);
    return out;
}

// Gentle marimba tap for tiles settling after a fall.
std::vector<float> makeDrop(int rate) {
    std::vector<float> out(static_cast<size_t>(rate * 0.14f), 0.0f);
    addNote(out, rate, 0.0f, 620.0f, 0.11f, 0.5f, 55.0f);
    addNote(out, rate, 0.0f, 1240.0f, 0.06f, 0.18f, 70.0f);
    return out;
}

// Rustle for an automatic board shuffle: a train of soft noise ticks.
std::vector<float> makeShuffle(int rate) {
    int n = static_cast<int>(rate * 0.7f);
    std::vector<float> out(n, 0.0f);
    Noise noise;
    const int ticks = 14;
    for (int k = 0; k < ticks; ++k) {
        float center = 0.03f + 0.042f * k;
        int start = static_cast<int>(center * rate);
        int len = static_cast<int>(0.02f * rate);
        float amp = 0.42f * (1.0f - 0.4f * k / ticks);
        for (int j = 0; j < len && start + j < n; ++j) {
            float e = std::exp(-static_cast<float>(j) / len * 4.0f);
            out[start + j] += noise() * e * amp;
        }
    }
    LowPass lp(0.4f);
    for (float& x : out) x = lp(x);
    return out;
}

// Cheerful victory arpeggio: C5 E5 G5 run into a sustained C6-major shimmer.
std::vector<float> makeWin(int rate) {
    std::vector<float> out(static_cast<size_t>(rate * 2.0f), 0.0f);
    addNote(out, rate, 0.00f, 523.25f, 0.16f, 0.55f, 9.0f);
    addNote(out, rate, 0.12f, 659.25f, 0.16f, 0.55f, 9.0f);
    addNote(out, rate, 0.24f, 783.99f, 0.16f, 0.55f, 9.0f);
    const float c = 0.36f, dur = 1.5f;
    addNote(out, rate, c, 523.25f, dur, 0.22f, 1.9f, 5.0f);
    addNote(out, rate, c, 659.25f, dur, 0.20f, 1.9f, 5.0f);
    addNote(out, rate, c, 783.99f, dur, 0.20f, 1.9f, 5.0f);
    addNote(out, rate, c, 1046.50f, dur, 0.28f, 1.7f, 5.0f);
    addNote(out, rate, c + 0.05f, 1567.98f, dur - 0.10f, 0.08f, 2.2f, 6.0f);
    return out;
}

// Gentle descending cadence for running out of moves.
std::vector<float> makeLose(int rate) {
    std::vector<float> out(static_cast<size_t>(rate * 1.1f), 0.0f);
    addNote(out, rate, 0.00f, 392.00f, 0.28f, 0.5f, 5.0f);   // G4
    addNote(out, rate, 0.22f, 329.63f, 0.28f, 0.5f, 5.0f);   // E4
    addNote(out, rate, 0.44f, 261.63f, 0.55f, 0.5f, 3.5f);   // C4, sustained
    return out;
}

}  // namespace


namespace {

// Decode an embedded mp3 to mono float PCM at `rate` (linear resample).
std::vector<float> loadMp3(const unsigned char* data, unsigned int len, int rate, float gain = 1.0f) {
    drmp3 mp3;
    if (!drmp3_init_memory(&mp3, data, len, nullptr)) return {};
    drmp3_uint64 frames = drmp3_get_pcm_frame_count(&mp3);
    if (frames == 0) { drmp3_uninit(&mp3); return {}; }
    std::vector<float> raw(frames * mp3.channels);
    drmp3_read_pcm_frames_f32(&mp3, frames, raw.data());
    unsigned srcRate = mp3.sampleRate;
    unsigned ch = mp3.channels;
    drmp3_uninit(&mp3);

    // mono mixdown
    std::vector<float> mono(frames);
    for (drmp3_uint64 i = 0; i < frames; ++i) {
        float acc = 0;
        for (unsigned c = 0; c < ch; ++c) acc += raw[i * ch + c];
        mono[i] = acc / (float)ch;
    }
    // linear resample to target rate
    if (srcRate != (unsigned)rate) {
        double ratio = (double)srcRate / rate;
        size_t outN = (size_t)(frames / ratio);
        std::vector<float> out(outN);
        for (size_t i = 0; i < outN; ++i) {
            double pos = i * ratio;
            size_t p0 = (size_t)pos;
            size_t p1 = std::min(p0 + 1, (size_t)frames - 1);
            double frac = pos - p0;
            out[i] = (float)(mono[p0] * (1 - frac) + mono[p1] * frac);
        }
        mono = std::move(out);
    }
    for (float& x : mono) x *= gain;
    return mono;
}

}  // namespace

bool Audio::init() {
    {
        auto v = loadMp3(kSfx_Click, kSfx_Click_len, kRate);
        clips_[static_cast<int>(Sfx::Select)] = v.empty() ? makeSelect(kRate) : v;
    }
    clips_[static_cast<int>(Sfx::Swap)] = makeSwap(kRate);
    {
        auto v = loadMp3(kSfx_Huanyuanweizhi, kSfx_Huanyuanweizhi_len, kRate);
        clips_[static_cast<int>(Sfx::Invalid)] = v.empty() ? makeInvalid(kRate) : v;
    }
    // Pentatonic ladder: C5, D5, E5, G5(+C6 sparkle) so cascades feel rewarding.
    clips_[static_cast<int>(Sfx::Match1)] = makeMatch(kRate, 523.25f, false);
    clips_[static_cast<int>(Sfx::Match2)] = makeMatch(kRate, 587.33f, false);
    clips_[static_cast<int>(Sfx::Match3)] = makeMatch(kRate, 659.25f, false);
    clips_[static_cast<int>(Sfx::Match4)] = makeMatch(kRate, 783.99f, true);
    {
        auto v = loadMp3(kSfx_Compose, kSfx_Compose_len, kRate);
        clips_[static_cast<int>(Sfx::Special)] = v.empty() ? makeSpecial(kRate) : v;
    }
    clips_[static_cast<int>(Sfx::Drop)] = makeDrop(kRate);
    {
        auto v = loadMp3(kSfx_Chongpai, kSfx_Chongpai_len, kRate);
        clips_[static_cast<int>(Sfx::Shuffle)] = v.empty() ? makeShuffle(kRate) : v;
    }
    {
        auto v = loadMp3(kSfx_Challengewin, kSfx_Challengewin_len, kRate);
        clips_[static_cast<int>(Sfx::Win)] = v.empty() ? makeWin(kRate) : v;
    }
    {
        auto v = loadMp3(kSfx_Challengeend, kSfx_Challengeend_len, kRate);
        clips_[static_cast<int>(Sfx::Lose)] = v.empty() ? makeLose(kRate) : v;
    }

    if (SDL_getenv("DDPLY_AUDIO_OFFLINE")) {
        offline_ = true;
    }
    SDL_AudioSpec spec{};
    spec.freq = kRate;
    spec.format = SDL_AUDIO_F32;
    spec.channels = 2;
    if (!offline_) {
        stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, feed, this);
        if (!stream_) {
            SDL_Log("audio: %s", SDL_GetError());
            return false;
        }
    }
    // Until a stream has held data, SDL's requests leave out the resampler's
    // lookahead, so the first sound would come up a few frames short (an
    // audible tick). A little silence up front avoids that.
    if (stream_) {
        float primer[16] = {};
        SDL_PutAudioStreamData(stream_, primer, sizeof(primer));
        SDL_ResumeAudioStreamDevice(stream_);
    }

    if (const char* wavPath = SDL_getenv("DDPLY_AUDIO_WAV")) {
        wavTap_ = fopen(wavPath, "wb");
    }

    // 原版背景音乐，循环低音量混音
    bgmBuf_ = loadMp3(kSfx_Bgm, kSfx_Bgm_len, kRate, 0.35f);
    if (!bgmBuf_.empty()) {
        bgmPos_ = 0;
        bgmOn_ = true;
    }
    return true;
}

void Audio::shutdown() {
    if (stream_) {
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
    }
    if (wavTap_) {
        fclose(wavTap_);
        wavTap_ = nullptr;
    }
}

void Audio::play(Sfx s) {
    if (muted_) return;
    if (!stream_ && !offline_) return;
    if (stream_) SDL_LockAudioStream(stream_);
    voices_.push_back(Voice{&clips_[static_cast<int>(s)], 0});
    if (stream_) SDL_UnlockAudioStream(stream_);
}

// 离线混音：与 feed() 同一逻辑，但由主循环按游戏时钟调用，帧数精确。
void Audio::renderOffline(int frames) {
    if (!offline_ || !wavTap_ || frames <= 0) return;
    std::vector<float>& out = mix_;
    out.assign(static_cast<size_t>(frames) * 2, 0.0f);
    for (auto& v : voices_) {
        int avail = static_cast<int>(v.buf->size() - v.pos);
        int n = std::min(frames, avail);
        for (int i = 0; i < n; ++i) {
            float sample = (*v.buf)[v.pos + i];
            out[i * 2 + 0] += sample;
            out[i * 2 + 1] += sample;
        }
        v.pos += n;
    }
    if (bgmOn_ && !muted_ && !bgmBuf_.empty()) {
        const std::vector<float>& b = bgmBuf_;
        for (int i = 0; i < frames; ++i) {
            float sample = b[bgmPos_];
            out[i * 2 + 0] += sample;
            out[i * 2 + 1] += sample;
            bgmPos_ = (bgmPos_ + 1) % b.size();
        }
    }
    for (float& x : out) x = std::tanh(x);
    voices_.erase(std::remove_if(voices_.begin(), voices_.end(),
                                 [](const Voice& v) { return v.pos >= v.buf->size(); }),
                  voices_.end());
    fwrite(out.data(), sizeof(float), out.size(), wavTap_);
}

void Audio::playTone(float freq, float dur) {
    if (muted_ || (!stream_ && !offline_)) return;
    if (stream_) SDL_LockAudioStream(stream_);
    int n = static_cast<int>(kRate * dur);
    toneBuf_.assign(static_cast<size_t>(n), 0.0f);
    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / kRate;
        float env = std::min(1.0f, std::min(i, n - i) / (kRate * 0.01f));  // 10ms 起落防爆音
        toneBuf_[i] = 0.9f * env * SDL_sinf(2.0f * SDL_PI_F * freq * t);
    }
    voices_.push_back(Voice{&toneBuf_, 0});
    if (stream_) SDL_UnlockAudioStream(stream_);
}

void Audio::setMuted(bool m) {
    muted_ = m;
    if (m && stream_) {
        SDL_LockAudioStream(stream_);
        voices_.clear();
        SDL_UnlockAudioStream(stream_);
    }
}

void SDLCALL Audio::feed(void* self, SDL_AudioStream* stream, int need, int) {
    Audio* a = static_cast<Audio*>(self);
    int frames = need / static_cast<int>(2 * sizeof(float));
    if (frames <= 0) return;
    if (a->voices_.empty() && (!a->bgmOn_ || a->bgmBuf_.empty())) {
        if (a->wavTap_) {
            std::vector<float> zeros(static_cast<size_t>(frames) * 2, 0.0f);
            fwrite(zeros.data(), sizeof(float), zeros.size(), a->wavTap_);
        }
        return;  // SDL pads any shortfall with silence
    }

    std::vector<float>& out = a->mix_;
    out.assign(static_cast<size_t>(frames) * 2, 0.0f);
    for (auto& v : a->voices_) {
        int avail = static_cast<int>(v.buf->size() - v.pos);
        int n = std::min(frames, avail);
        for (int i = 0; i < n; ++i) {
            float sample = (*v.buf)[v.pos + i];
            out[i * 2 + 0] += sample;
            out[i * 2 + 1] += sample;
        }
        v.pos += n;
    }
    // Loop the background music underneath the effects.
    if (a->bgmOn_ && !a->muted_ && !a->bgmBuf_.empty()) {
        const std::vector<float>& b = a->bgmBuf_;
        for (int i = 0; i < frames; ++i) {
            float sample = b[a->bgmPos_];
            out[i * 2 + 0] += sample;
            out[i * 2 + 1] += sample;
            a->bgmPos_ = (a->bgmPos_ + 1) % b.size();
        }
    }
    // Soft clip so overlapping effects never crack the output.
    for (float& x : out) x = std::tanh(x);
    a->voices_.erase(std::remove_if(a->voices_.begin(), a->voices_.end(),
                                    [](const Voice& v) { return v.pos >= v.buf->size(); }),
                     a->voices_.end());

    if (a->wavTap_) fwrite(out.data(), sizeof(float), out.size(), a->wavTap_);
    SDL_PutAudioStreamData(stream, out.data(), static_cast<int>(out.size() * sizeof(float)));
}
