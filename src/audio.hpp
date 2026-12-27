// Asset-free sound effects: short PCM buffers synthesized at startup and mixed
// into a single SDL audio stream. All effects are mono, summed onto both
// channels at output time. Mixing happens on demand in the stream callback, so
// sound plays out even while the main loop sits idle.
#pragma once

#include <SDL3/SDL.h>

#include <vector>

enum class Sfx {
    Select,   // crisp wooden pop
    Swap,     // soft whoosh
    Invalid,  // low double-thud
    Match1,   // pentatonic chimes, rising per cascade depth
    Match2,
    Match3,
    Match4,
    Special,  // sparkly sweep + boom
    Drop,     // gentle marimba tap
    Shuffle,  // rustle
    Win,      // victory arpeggio
    Lose,     // gentle descending cadence
    Count
};

class Audio {
public:
    bool init();
    void shutdown();

    void play(Sfx s);

    // 打板同步纯音（录屏对齐用）：frequency Hz, duration 秒
    void playTone(float freq, float dur);

    // 离线渲染（DDPLY_AUDIO_OFFLINE）：不开音频设备，混音由主循环按游戏
    // 时钟逐帧驱动，写入 DDPLY_AUDIO_WAV——音视频天然逐帧对齐。
    void renderOffline(int frames);
    bool offline() const { return offline_; }

    void setMuted(bool m);  // muting also cuts off anything playing
    bool muted() const { return muted_; }

private:
    static constexpr int kRate = 44100;

    struct Voice {
        const std::vector<float>* buf = nullptr;
        size_t pos = 0;
    };

    // Runs on the audio thread (the main thread on the web) with the stream
    // locked, whenever the device wants `need` more bytes.
    static void SDLCALL feed(void* self, SDL_AudioStream* stream, int need, int total);

    std::vector<float> clips_[static_cast<int>(Sfx::Count)];  // one per Sfx
    std::vector<Voice> voices_;  // shared with feed(): guarded by the stream lock
    std::vector<float> mix_;     // feed() scratch
    SDL_AudioStream* stream_ = nullptr;
    bool muted_ = false;
    std::vector<float> bgmBuf_;  // decoded looping background music
    size_t bgmPos_ = 0;
    bool bgmOn_ = false;

    // 录屏用：混音结果实时分流到原始 f32le 文件（DDPLY_AUDIO_WAV 指定路径）
    FILE* wavTap_ = nullptr;
    bool offline_ = false;
    std::vector<float> toneBuf_;  // playTone 的持久缓冲
};
