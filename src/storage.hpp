#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace mw {
using Blob = std::span<const uint8_t>;
namespace fs = std::filesystem;

// ID 0 is the original PXO, 1..22 are the phone audio files, 23 is the RU overlay.
class Assets {
  public:
    Assets();
    Assets(const Assets&) = delete;
    Assets& operator=(const Assets&) = delete;
    Blob operator[](int id) const { return views.at(id); }

  private:
    std::array<Blob, 24> views{};
#ifndef _WIN32
    std::array<std::vector<uint8_t>, 24> files;
#endif
};

struct Options {
    bool ru = false;
    bool mute = false;
    float gain = .72f;
};

fs::path homePath();
class Storage {
  public:
    explicit Storage(fs::path folder);
    Options prefs;
    std::vector<uint8_t> profile;
    bool save(Blob bytes);
    bool preferences() const;
    bool screenshot(Blob lcd) const;

  private:
    fs::path directory;
    bool backupMade = false;
};
} // namespace mw
