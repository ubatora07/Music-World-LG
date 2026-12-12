#include "storage.hpp"
#include <SDL3/SDL.h>
#include <zlib.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace mw {
using Bytes = std::vector<uint8_t>;
Assets::Assets() {
    for (int i = 0; i < 24; ++i) {
#ifdef _WIN32
        const auto block = FindResourceW(nullptr, MAKEINTRESOURCEW(i + 100), MAKEINTRESOURCEW(10));
        auto handle = block ? LoadResource(nullptr, block) : nullptr;
        auto* p = handle ? static_cast<const uint8_t*>(LockResource(handle)) : nullptr;
        if (!p)
            throw std::runtime_error("Missing embedded game resource " + std::to_string(i));
        views[i] = {p, SizeofResource(nullptr, block)};
#else
        // SDL's file API also accepts paths relative to an Android APK's assets root.
        const auto name = i == 0    ? std::string("game.pxo")
                          : i == 23 ? std::string("russian.bin")
                                    : std::to_string(i) + (i <= 12 ? ".mp3" : ".wav");
#ifdef __ANDROID__
        const auto path = name;
#else
        const auto path = "assets/" + name;
#endif
        size_t size{};
        std::unique_ptr<void, decltype(&SDL_free)> mem(SDL_LoadFile(path.c_str(), &size), SDL_free);
        if (!mem)
            throw std::runtime_error("Missing game asset " + name);
        auto* data = static_cast<const uint8_t*>(mem.get());
        files[i].assign(data, data + size);
        views[i] = files[i];
#endif
    }
}
fs::path homePath() {
#ifdef _WIN32
    // Match the first desktop build, including redirected AppData profiles.
    DWORD length = GetEnvironmentVariableW(L"APPDATA", nullptr, 0);
    if (length > 1) {
        std::wstring dir(length, L'\0');
        auto count = GetEnvironmentVariableW(L"APPDATA", dir.data(), length);
        if (count > 0 && count < length) {
            dir.resize(count);
            if (fs::path(dir).is_absolute())
                return fs::path(dir) / "MusicWorld-LG";
        }
    }
#endif
    std::unique_ptr<char, decltype(&SDL_free)> p(SDL_GetPrefPath("", "MusicWorld-LG"), SDL_free);
    if (!p)
        throw std::runtime_error("No writable profile directory");
    std::u8string name(std::strlen(p.get()), char8_t{});
    std::memcpy(name.data(), p.get(), name.size());
    return fs::path(name);
}
namespace {
bool atomicWrite(const fs::path& path, Blob data) {
    auto temp = path;
    temp += ".tmp";
    std::ofstream f(temp, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    f.close();
    if (!f)
        return false;
    std::error_code error;
    fs::rename(temp, path, error);
    return !error;
}

void network32(Bytes& out, uint32_t v) {
    for (int shift : {24, 16, 8, 0})
        out.push_back(static_cast<uint8_t>(v >> shift));
}
void chunk(Bytes& out, const char* tag, Blob payload) {
    network32(out, static_cast<uint32_t>(payload.size()));
    const size_t start = out.size();
    out.insert(out.end(), tag, tag + 4);
    out.insert(out.end(), payload.begin(), payload.end());
    network32(out, crc32(0, out.data() + start, static_cast<uInt>(out.size() - start)));
}
// Preserve the exact 240 x 400 phone pixels, without window scaling or the desktop pause icon.
Bytes png(Blob pixels) {
    Bytes raw;
    raw.reserve(400 * 721);
    for (int y = 0; y < 400; ++y) {
        raw.push_back(0);
        for (int x = 0; x < 240; ++x) {
            const int i = (240 * y + x) * 2;
            const int p = pixels[i] + 256 * pixels[i + 1];
            raw.push_back((p >> 11) * 255 / 31);
            raw.push_back(((p >> 5) & 63) * 255 / 63);
            raw.push_back((p & 31) * 255 / 31);
        }
    }
    uLongf len = compressBound(static_cast<uLong>(raw.size()));
    Bytes zip(len);
    if (compress2(zip.data(), &len, raw.data(), static_cast<uLong>(raw.size()), 3) != Z_OK)
        throw std::runtime_error("PNG compression failed");
    zip.resize(len);
    Bytes out{137, 80, 78, 71, 13, 10, 26, 10};
    const Bytes header{0, 0, 0, 240, 0, 0, 1, 144, 8, 2, 0, 0, 0};
    chunk(out, "IHDR", header);
    chunk(out, "IDAT", zip);
    chunk(out, "IEND", {});
    return out;
}
} // namespace

Storage::Storage(fs::path path) : directory(std::move(path)) {
    fs::create_directories(directory);
    auto file = directory / "MusicWorld.bin";
    if (fs::exists(file)) {
        if (fs::file_size(file) != 4096)
            throw std::runtime_error("Unexpected MusicWorld.bin size. Existing save left untouched.");
        profile.resize(4096);
        if (!std::ifstream(file, std::ios::binary).read(reinterpret_cast<char*>(profile.data()), 4096))
            throw std::runtime_error("Cannot read MusicWorld.bin");
    }
    // Keep preferences compatible with earlier releases.
    std::ifstream f(directory / "desktop.json");
    std::string text(4096, '\0');
    f.read(text.data(), 4096);
    text.resize(static_cast<size_t>(f.gcount()));
    auto field = [&](const char* key) -> std::string_view {
        auto loc = text.find(key);
        if (loc == std::string::npos)
            return {};
        loc = text.find(':', loc);
        if (loc == std::string::npos)
            return {};
        loc = text.find_first_not_of(" \n\t\r", loc + 1);
        if (loc == std::string::npos)
            return {};
        return std::string_view(text).substr(loc);
    };
#ifdef __ANDROID__
    prefs.ru = !field("\"ru\"").starts_with("false");
#else
    prefs.ru = field("\"ru\"").starts_with("true");
#endif
    prefs.mute = field("\"mute\"").starts_with("true");
    auto g = field("\"gain\"");
    if (!g.empty()) {
#ifdef __ANDROID__
        char* end = nullptr;
        const float value = std::strtof(g.data(), &end);
        if (end != g.data() && value >= 0 && value <= 1)
            prefs.gain = value;
#else
        float value{};
        if (std::from_chars(g.data(), g.data() + g.size(), value).ec == std::errc{} && value >= 0 &&
            value <= 1)
            prefs.gain = value;
#endif
    }
}
bool Storage::preferences() const {
    std::ostringstream s;
    s << std::boolalpha << "{\n  \"ru\": " << prefs.ru << ",\n  \"gain\": " << prefs.gain
      << ",\n  \"mute\": " << prefs.mute << "\n}\n";
    auto text = s.str();
    return atomicWrite(directory / "desktop.json",
                       {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
}
bool Storage::save(Blob bytes) {
    if (bytes.size() != 4096)
        return false;
    const auto path = directory / "MusicWorld.bin";
    if (!backupMade && !profile.empty()) {
        std::error_code ec;
        fs::copy_file(path, directory / "MusicWorld.before-cpp.bak", fs::copy_options::skip_existing,
                      ec);
        if (ec)
            return false;
    }
    backupMade = true;
    profile.assign(bytes.begin(), bytes.end());
    return atomicWrite(path, bytes);
}
bool Storage::screenshot(Blob lcd) const {
    if (lcd.size() != 192000)
        return false;
    try {
        const auto folder = directory / "Screenshots";
        fs::create_directories(folder);
        auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
        return atomicWrite(folder / ("MusicWorld-" + std::to_string(stamp) + ".png"), png(lcd));
    } catch (const std::exception&) {
        return false;
    }
}
} // namespace mw
