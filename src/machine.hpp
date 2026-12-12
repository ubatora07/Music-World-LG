#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>

namespace mw {

// All addresses and timers belong to the LG program. The platform supplies
// verified asset bytes and two synchronous services. No host clock is polled
// after initialization, so the same sequence of ticks and touches is replayable.
class Machine final {
  public:
    using Bytes = std::span<const uint8_t>;
    using Save = std::function<void(Bytes)>;
    using Audio = std::function<uint32_t(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t)>;

    // Empty ruData selects English. An empty save starts a new profile.
    // The constructor copies all three buffers. The span supplied to onSave
    // is borrowed for the duration of that callback.
    Machine(Bytes pxo, Bytes ruData, Bytes save, Save onSave, Audio audio,
            uint32_t testStartSeconds = UINT32_MAX);
    ~Machine();
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;
    Machine(Machine&&) noexcept;
    Machine& operator=(Machine&&) noexcept;

    void boot();
    void frame();
    void touch(int x, int y, int state); // 0 down, 1 up, 2 drag

    int timestep() const;    // next timer tick in milliseconds
    uint64_t frames() const; // ticks, including shorter transition ticks
    uint64_t now() const;    // elapsed game milliseconds
    uint64_t video() const;  // incremented whenever the LCD is presented
    bool exiting() const;

    uint32_t rd(uint32_t addr) const;
    void read(uint32_t addr, std::span<uint8_t> buf) const;
    void readLCD(std::span<uint8_t> buf) const; // 240 x 400 RGB565, little endian

  private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

} // namespace mw
