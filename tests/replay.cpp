// Deterministic end-to-end test of the LG machine without a window or sound device.
// Touches are issued before the next tick. LCD checks run immediately after a tick.
#include "../src/machine.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
using Bytes = std::vector<uint8_t>;

struct Touch {
    uint64_t frame;
    int x, y, state;
};

struct Check {
    uint64_t frame;
    std::string tag;
    uint64_t ms;
    // Screen, subscreen, stage, difficulty, good, perfect, combo, best combo, score.
    std::array<uint32_t, 9> fields;
    uint32_t crc;
};

constexpr std::array<uint32_t, 9> addresses{0x17064c8, 0x17064cc, 0x173a924, 0x173a92c, 0x173a8cc,
                                            0x173a8d0, 0x173a8d4, 0x173a8d8, 0x173a8dc};

Bytes load(const fs::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw std::runtime_error("Cannot open " + path.string());
    const auto size = file.tellg();
    if (size <= 0)
        throw std::runtime_error("Empty or unreadable file " + path.string());
    Bytes data(static_cast<size_t>(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size)))
        throw std::runtime_error("Read failed for " + path.string());
    return data;
}

std::vector<Touch> readTouches(const fs::path& path) {
    std::ifstream file(path);
    std::vector<Touch> out;
    Touch t{};
    while (file >> std::ws && file.peek() != std::char_traits<char>::eof()) {
        if (!(file >> t.frame >> t.x >> t.y >> t.state) ||
            (!out.empty() && t.frame < out.back().frame) || t.x < 0 || t.x >= 240 || t.y < 0 ||
            t.y >= 400 || t.state < 0 || t.state > 2)
            throw std::runtime_error("Invalid touch in " + path.string());
        out.push_back(t);
    }
    if (out.empty())
        throw std::runtime_error("Missing touch data " + path.string());
    return out;
}

std::vector<Check> readChecks(const fs::path& path, unsigned limit, unsigned difficulty) {
    std::ifstream file(path);
    std::vector<Check> out;
    unsigned results = 0;
    Check c{};
    while (file >> std::ws && file.peek() != std::char_traits<char>::eof()) {
        file >> c.frame >> c.tag >> c.ms;
        for (auto& n : c.fields)
            file >> n;
        if (!(file >> std::hex >> c.crc >> std::dec) || !c.frame ||
            (!out.empty() && c.frame <= out.back().frame))
            throw std::runtime_error("Invalid checkpoint in " + path.string());
        if (c.tag == "result") {
            ++results;
            if (c.fields[0] != 10 || c.fields[1] != 2 || c.fields[2] != results ||
                c.fields[3] != difficulty)
                throw std::runtime_error("Unexpected result order in " + path.string());
            if (results > limit)
                break;
        }
        out.push_back(c);
        if ((limit == 0 && c.tag == "play-4") || (limit && limit < 10 && results == limit))
            break;
    }
    if (out.empty() || results < limit || (limit == 10 && out.back().tag != "unlocked") ||
        (limit == 0 && out.back().tag != "play-4"))
        throw std::runtime_error("Missing reference frames in " + path.string());
    return out;
}

// CRC-32/ISO-HDLC over all 240 x 400 pairs of LCD bytes, in display order.
uint32_t crc32(const Bytes& bytes) {
    uint32_t crc = 0xffffffffu;
    for (uint8_t b : bytes) {
        crc ^= b;
        for (int i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
    }
    return ~crc;
}

std::string row(const Check& c) {
    std::ostringstream out;
    out << c.frame << '\t' << c.tag << '\t' << c.ms;
    for (auto n : c.fields)
        out << '\t' << n;
    out << '\t' << std::hex << std::setw(8) << std::setfill('0') << c.crc;
    return out.str();
}

void dumpLCD(const fs::path& prefix, const Bytes& lcd) {
    auto rawName = prefix, imageName = prefix;
    std::ofstream raw(rawName += ".rgb565", std::ios::binary);
    std::ofstream ppm(imageName += ".ppm", std::ios::binary);
    raw.write(reinterpret_cast<const char*>(lcd.data()), static_cast<std::streamsize>(lcd.size()));
    ppm << "P6\n240 400\n255\n";
    for (size_t i = 0; i < lcd.size(); i += 2) {
        const unsigned p = lcd[i] | (unsigned(lcd[i + 1]) << 8);
        ppm.put(static_cast<char>((p >> 11) * 255 / 31));
        ppm.put(static_cast<char>(((p >> 5) & 63) * 255 / 63));
        ppm.put(static_cast<char>((p & 31) * 255 / 31));
    }
    if (!raw || !ppm)
        throw std::runtime_error("Could not write LCD dump");
}

bool replay(const Bytes& pxo, const fs::path& dir, const fs::path& dump, const std::string& mode,
            unsigned difficulty, unsigned limit) {
    const auto touches = readTouches(dir / (mode + ".tsv"));
    const auto checks = readChecks(dir / (mode + ".checks.tsv"), limit, difficulty);
    const auto fixture = dir / "hard-start.test-save";
    Bytes save;
    if (difficulty == 2) {
        save = load(fixture);
        if (save.size() != 4096)
            throw std::runtime_error("Expected a 4096-byte Hard fixture");
    }
    std::ofstream report;
    if (!dump.empty()) {
        fs::create_directories(dump);
        report.open(dump / (mode + ".actual.tsv"));
        if (!report)
            throw std::runtime_error("Could not create replay report");
    }
    Bytes lastSave(4096);
    bool badSave = false;
    size_t commits = 0;
    // The handset clock affects the mine patterns during "space invader".
    // Easy and Normal were recorded at 22:06:39, Hard at 22:12:32.
    const uint32_t testStartSeconds = difficulty == 2 ? 79952u : 79599u;
    mw::Machine game(
        pxo, {}, save,
        [&](std::span<const uint8_t> data) {
            if (data.size() != lastSave.size()) {
                badSave = true;
                return;
            }
            std::copy(data.begin(), data.end(), lastSave.begin());
            ++commits;
        },
        [](uint32_t command, uint32_t, uint32_t, uint32_t, uint32_t) -> uint32_t {
            return command == 0x38 ? 1u : 0u;
        },
        testStartSeconds);
    game.boot();
    Bytes lcd(240 * 400 * 2);
    size_t i = 0, errors = 0;
    for (const auto& ref : checks) {
        while (game.frames() < ref.frame) {
            const auto frame = game.frames();
            while (i < touches.size() && touches[i].frame == frame) {
                const auto& t = touches[i++];
                game.touch(t.x, t.y, t.state);
            }
            game.frame();
            if (game.exiting() || game.frames() != frame + 1)
                throw std::runtime_error("Unexpected stop at frame " + std::to_string(frame));
        }
        Check got{game.frames(), ref.tag, game.now(), {}, 0};
        for (size_t j = 0; j < addresses.size(); ++j)
            got.fields[j] = game.rd(addresses[j]);
        ++got.fields[2]; // Native stage indices start at zero.
        game.readLCD(lcd);
        got.crc = crc32(lcd);
        if (!dump.empty())
            report << row(got) << '\n';
        const bool ok =
            got.frame == ref.frame && got.ms == ref.ms && got.fields == ref.fields && got.crc == ref.crc;
        std::cout << mode << '\t' << (ok ? "PASS" : "FAIL") << '\t' << row(got) << std::endl;
        if (!ok) {
            ++errors;
            std::cerr << mode << "\tEXPECTED\t" << row(ref) << std::endl;
            if (!dump.empty())
                dumpLCD(dump / (mode + "-" + std::to_string(ref.frame)), lcd);
        }
    }
    if (badSave || (limit == 10 && (!commits || i != touches.size()))) {
        ++errors;
        std::cerr << mode << " invalid save size, missing save, or unconsumed touches\n";
    }
    if (difficulty == 1 && limit == 10 && lastSave != load(fixture)) {
        ++errors;
        std::cerr << "Completed Normal profile differs from the Hard start fixture\n";
    }
    std::cout << mode << " " << checks.size() << " checkpoints, " << i << " touches, " << commits
              << " saves, " << errors << " errors" << std::endl;
    return errors == 0;
}
} // namespace

int main(int argc, char** argv) try {
    if (argc < 3 || argc > 6) {
        std::cerr << "Usage: replay <uncompressed.pxo> <tests-dir> [easy|normal|hard|all]"
                     " [0..10 stages] [dump-dir]\n";
        return 2;
    }
    const auto pxo = load(argv[1]);
    const std::string selected = argc > 3 ? argv[3] : "all";
    unsigned limit = 10;
    if (argc > 4) {
        const std::string n(argv[4]);
        const auto [end, ec] = std::from_chars(n.data(), n.data() + n.size(), limit);
        if (ec != std::errc() || end != n.data() + n.size() || limit > 10)
            throw std::runtime_error("Choose a stage count from 0 to 10");
    }
    const fs::path dump = argc > 5 ? fs::path(argv[5]) : fs::path();
    constexpr std::array modes{"easy", "normal", "hard"};
    bool matched = false;
    bool passed = true;
    for (unsigned i = 0; i < modes.size(); ++i) {
        if (selected != "all" && selected != modes[i])
            continue;
        matched = true;
        if (!replay(pxo, argv[2], dump, modes[i], i, limit))
            passed = false;
    }
    if (!matched)
        throw std::runtime_error("Expected easy, normal, hard, or all");
    return passed ? 0 : 1;
} catch (const std::exception& e) {
    std::cerr << "Replay error: " << e.what() << '\n';
    return 2;
}
