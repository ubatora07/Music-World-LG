#pragma once

#include <cstdint>
#include <memory>
#include <span>

namespace mw {

// The host owns SDL_INIT_AUDIO and the archive backing the compressed songs.
// Destroy the mixer before SDL_Quit and before releasing the archive.
class Audio final {
  public:
    Audio();
    ~Audio();
    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;

    // IDs 1..12 are MP3 recordings, 13..22 are WAV effects in ROM lookup order.
    // Supply each asset once before running the guest.
    void load(int id, std::span<const std::uint8_t> bytes);
    std::uint32_t command(std::uint32_t cmd, std::uint32_t addr, std::uint32_t size,
                          std::uint32_t repeat, std::uint32_t level);
    void setVolume(float gain, bool muted);
    void freeze(bool state);
    void realign(std::uint32_t positionMs);
    void stop();

    bool enabled() const;
    int track() const;      // 1..12 while playing or paused, otherwise 0.
    int positionMs() const; // Decoded playback clock, before hardware latency.

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace mw
