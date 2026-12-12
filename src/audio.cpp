#include "audio.hpp"

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_init.h>

#define DR_MP3_NO_STDIO
#define DR_MP3_IMPLEMENTATION
#include <dr_mp3.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <vector>

namespace mw {
namespace {

// Keys are the ROM addresses the PXO passes to the phone media service.
// File numbers start at 1 and follow the order below.
constexpr std::array<std::uint32_t, 22> addresses{
    0x61DA7,                                     // Title
    0x1CE90, 0x22CBD, 0x29A50, 0x30B90, 0x36865, // Levels 1..5
    0x3E3C0, 0x46134, 0x4B4A2, 0x52ECB, 0x5992E, // Levels 6..10
    0x6283B,                                     // Fanfare
    0x625D0, 0xC5E5F, 0x63C17, 0x8387D, 0x932D5, // Loss, attack, score, warning, bang
    0x76C29, 0x6B49F, 0x63FF1, 0x72A5D, 0xAA693  // Rank, back, select, switch, unlock
};
constexpr int songCount = 12;
constexpr int rate = 44100;
constexpr int channels = 2;
constexpr int frameBytes = channels * sizeof(float);
constexpr SDL_AudioSpec mixFormat{SDL_AUDIO_F32, channels, rate};
using Bytes = std::span<const std::uint8_t>;

// The callback runs with the stream lock already held. The game thread takes
// that same lock for small state changes only, never while opening or seeking.
struct StreamLock {
    SDL_AudioStream* stream;
    explicit StreamLock(SDL_AudioStream* s) : stream(s) {
        if (stream)
            SDL_LockAudioStream(stream);
    }
    ~StreamLock() {
        if (stream)
            SDL_UnlockAudioStream(stream);
    }
    StreamLock(const StreamLock&) = delete;
    StreamLock& operator=(const StreamLock&) = delete;
};

struct Song {
    drmp3 decoder{};
    std::uint64_t frames = 0;
    bool initialized = false;
    bool ended = false;

    ~Song() {
        if (initialized)
            drmp3_uninit(&decoder);
    }

    static std::unique_ptr<Song> begin(Bytes data, std::uint32_t startMs = 0) {
        if (data.empty())
            return {};
        std::unique_ptr<Song> song(new (std::nothrow) Song);
        if (!song || !drmp3_init_memory(&song->decoder, data.data(), data.size(), nullptr))
            return {};
        song->initialized = true;
        // All 12 bundled LG phone recordings have this format. SDL handles
        // conversion from the mix format to the physical device if needed.
        if (song->decoder.sampleRate != rate || song->decoder.channels != channels)
            return {};
        song->frames = std::uint64_t(startMs) * rate / 1000;
        if (song->frames && !drmp3_seek_to_pcm_frame(&song->decoder, song->frames))
            return {};
        return song;
    }
};

std::vector<float> decodeEffect(Bytes source) {
    SDL_IOStream* io = SDL_IOFromConstMem(source.data(), source.size());
    if (!io)
        throw std::runtime_error(SDL_GetError());
    SDL_AudioSpec format{};
    Uint8* raw = nullptr;
    Uint32 size = 0;
    if (!SDL_LoadWAV_IO(io, true, &format, &raw, &size))
        throw std::runtime_error(SDL_GetError());
    using Buffer = std::unique_ptr<Uint8, decltype(&SDL_free)>;
    Buffer input(raw, SDL_free);
    if (size == 0 || size > std::numeric_limits<int>::max())
        throw std::runtime_error("Bad LG WAV size");
    // The archive includes both 44.1 kHz mono PCM16 and 48 kHz stereo U8.
    Uint8* pcm = nullptr;
    int length = 0;
    if (!SDL_ConvertAudioSamples(&format, raw, static_cast<int>(size), &mixFormat, &pcm, &length))
        throw std::runtime_error(SDL_GetError());
    Buffer converted(pcm, SDL_free);
    if (length <= 0 || length % frameBytes != 0)
        throw std::runtime_error("Bad LG effect length");
    std::vector<float> samples(static_cast<std::size_t>(length) / sizeof(float));
    std::memcpy(samples.data(), pcm, static_cast<std::size_t>(length));
    return samples;
}

} // namespace

struct Audio::Impl {
    SDL_AudioStream* stream = nullptr;
    std::array<Bytes, songCount> recordings{};
    std::array<std::vector<float>, addresses.size() - songCount> effects{};
    std::unique_ptr<Song> song;
    int songId = 0;
    std::span<const float> effect;
    bool guestPaused = false;
    bool frozen = false;
    float userGain = 0.72f;
    float phoneGain = 1.0f;
    std::array<float, 1024 * channels> buffer{};

    // SDL pulls just enough data for each device period. No file access or
    // whole-track allocations take place on the audio thread.
    static void SDLCALL supply(void* userdata, SDL_AudioStream* output, int additionalBytes,
                               int) noexcept {
        auto& self = *static_cast<Impl*>(userdata);
        if (self.guestPaused || self.frozen || additionalBytes <= 0)
            return;
        std::size_t remaining = (std::size_t(additionalBytes) + frameBytes - 1) / frameBytes;
        const float gain = self.userGain * self.phoneGain;
        while (remaining) {
            const bool music = self.song && !self.song->ended;
            if (!music && self.effect.empty())
                break;
            const auto frames = std::min(remaining, self.buffer.size() / channels);
            const auto samples = frames * channels;
            float* mix = self.buffer.data();
            std::size_t decoded = 0;
            if (music) {
                decoded = static_cast<std::size_t>(
                    drmp3_read_pcm_frames_f32(&self.song->decoder, frames, mix));
                self.song->frames += decoded;
                self.song->ended = decoded < frames;
            }
            std::fill(mix + decoded * channels, mix + samples, 0.0f);
            const auto n = std::min(self.effect.size(), samples);
            for (std::size_t i = 0; i < n; ++i)
                mix[i] += 0.78f * self.effect[i];
            self.effect = self.effect.subspan(n);
            for (std::size_t i = 0; i < samples; ++i)
                mix[i] = std::clamp(mix[i] * gain, -1.0f, 1.0f);
            if (!SDL_PutAudioStreamData(output, mix, static_cast<int>(frames * frameBytes)))
                break;
            remaining -= frames;
        }
    }

    ~Impl() {
        // Destroying this convenience stream closes its associated device
        // and quiesces the callback before any backing storage goes away.
        if (stream)
            SDL_DestroyAudioStream(stream);
    }
};

Audio::Audio() : impl_(std::make_unique<Impl>()) {
    if (!SDL_WasInit(SDL_INIT_AUDIO))
        return;
    auto& a = *impl_;
    a.stream =
        SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &mixFormat, &Impl::supply, &a);
    if (a.stream && !SDL_ResumeAudioStreamDevice(a.stream)) {
        SDL_DestroyAudioStream(a.stream);
        a.stream = nullptr;
    }
}

Audio::~Audio() = default;

void Audio::load(int id, Bytes bytes) {
    if (id < 1 || id > static_cast<int>(addresses.size()) || bytes.empty())
        throw std::invalid_argument("Missing LG audio asset or invalid index");
    if (!enabled())
        return;
    if (id <= songCount)
        impl_->recordings[id - 1] = bytes;
    else
        impl_->effects[id - songCount - 1] = decodeEffect(bytes);
}

std::uint32_t Audio::command(std::uint32_t cmd, std::uint32_t addr, std::uint32_t, std::uint32_t,
                             std::uint32_t level) {
    if (!enabled())
        return cmd == 0x38 ? 1u : 0u;
    auto& a = *impl_;
    std::unique_ptr<Song> next;
    if (cmd == 0x38) {
        const auto it = std::find(addresses.begin(), addresses.end(), addr);
        if (it == addresses.end())
            return 1;
        const int id = static_cast<int>(it - addresses.begin()) + 1;
        if (id <= songCount)
            next = Song::begin(a.recordings[id - 1]);
        StreamLock lock(a.stream);
        a.phoneGain = static_cast<float>(std::min(level, 7u)) / 7.0f;
        if (id <= songCount) {
            a.songId = next ? id : 0;
            a.song.swap(next);
        } else {
            a.effect = a.effects[id - songCount - 1];
        }
        return 1;
    }
    StreamLock lock(a.stream);
    if (cmd == 0x3C) {
        // Game Over starts its effect and stops the song in the same tick.
        // Only a complete host reset should stop both channels.
        a.songId = 0;
        a.song.swap(next);
    } else if (cmd == 0x40 || cmd == 0x44) {
        a.guestPaused = cmd == 0x40;
    }
    return 0;
}

void Audio::setVolume(float gain, bool muted) {
    StreamLock lock(impl_->stream);
    impl_->userGain = muted ? 0.0f : std::clamp(gain, 0.0f, 1.0f);
}

void Audio::freeze(bool state) {
    StreamLock lock(impl_->stream);
    impl_->frozen = state;
}

void Audio::realign(std::uint32_t positionMs) {
    auto& a = *impl_;
    if (!enabled() || positionMs >= 120000)
        return;
    int id;
    {
        StreamLock lock(a.stream);
        id = a.songId;
        if (id < 2 || id > 11 || a.guestPaused || a.frozen)
            return;
    }
    // Seek using a second decoder so the driver is not blocked during a
    // potentially long scan. Some songs have a little trailing silence.
    auto next = Song::begin(a.recordings[id - 1], positionMs);
    if (!next)
        return;
    StreamLock lock(a.stream);
    if (a.songId == id && !a.guestPaused && !a.frozen) {
        SDL_ClearAudioStream(a.stream);
        a.song.swap(next);
    }
}

void Audio::stop() {
    auto& a = *impl_;
    std::unique_ptr<Song> old;
    StreamLock lock(a.stream);
    a.song.swap(old);
    a.songId = 0;
    a.guestPaused = a.frozen = false;
    a.effect = {};
    if (a.stream)
        SDL_ClearAudioStream(a.stream);
}

bool Audio::enabled() const {
    return impl_->stream != nullptr;
}

int Audio::track() const {
    StreamLock lock(impl_->stream);
    return impl_->song && !impl_->song->ended ? impl_->songId : 0;
}

int Audio::positionMs() const {
    const auto& a = *impl_;
    StreamLock lock(a.stream);
    if (!a.song || a.song->ended)
        return 0;
    const auto queued =
        static_cast<std::uint64_t>(std::max(0, SDL_GetAudioStreamQueued(a.stream)) / frameBytes);
    const auto played = a.song->frames - std::min(queued, a.song->frames);
    return static_cast<int>(played * 1000 / rate);
}

} // namespace mw
