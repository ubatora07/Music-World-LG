// Drive the actual renderer, SDL input and audio in real time without touching a player profile.
#include "player.hpp"
#include <SDL3/SDL_main.h>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool ok, const char* msg) {
    if (!ok)
        throw std::runtime_error(msg);
}
void key(SDL_Scancode code) {
    SDL_Event e{};
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.scancode = code;
    require(SDL_PushEvent(&e), "Cannot enqueue key");
}
void pointer(mw::Player& game, int x, int y, int state, bool touch) {
    SDL_Event e{};
    int w = 0, h = 0;
    SDL_GetWindowSize(game.window(), &w, &h);
    float u = (x + .5f) / 240, v = (y + .5f) / 400;
    const auto id = SDL_GetWindowID(game.window());
    if (touch) {
        e.tfinger.windowID = id;
        e.type = state == 0   ? SDL_EVENT_FINGER_DOWN
                 : state == 1 ? SDL_EVENT_FINGER_UP
                              : SDL_EVENT_FINGER_MOTION;
        e.tfinger.fingerID = 1;
        e.tfinger.touchID = 2;
        e.tfinger.x = u;
        e.tfinger.y = v;
    } else if (state == 2) {
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.windowID = id;
        e.motion.x = u * w;
        e.motion.y = v * h;
    } else {
        e.type = state == 0 ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.windowID = id;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.x = u * w;
        e.button.y = v * h;
    }
    require(SDL_PushEvent(&e), "Cannot enqueue pointer");
}
void testAudio(const mw::Assets& data) {
    mw::Audio audio;
    require(audio.enabled(), "Missing SDL audio output");
    audio.setVolume(0, true);
    for (int id = 1; id <= 22; ++id)
        audio.load(id, data[id]);
    const uint32_t addr[] = {0x61DA7, 0x1CE90, 0x22CBD, 0x29A50, 0x30B90, 0x36865, 0x3E3C0, 0x46134,
                             0x4B4A2, 0x52ECB, 0x5992E, 0x6283B, 0x625D0, 0xC5E5F, 0x63C17, 0x8387D,
                             0x932D5, 0x76C29, 0x6B49F, 0x63FF1, 0x72A5D, 0xAA693};
    for (int i = 0; i < 22; ++i) {
        require(audio.command(0x38, addr[i], 1, 1, 6) == 1, "Audio request");
        SDL_Delay(85);
        if (i < 12) {
            require(audio.track() == i + 1 && audio.positionMs() > 0, "Track did not advance");
            if (i > 0 && i < 11) {
                audio.realign(2300);
                require(audio.positionMs() >= 2300, "Cannot seek track");
            }
        }
        audio.stop();
    }
    std::cout << "12 tracks and 10 effects loaded. Track advance and seeking passed." << std::endl;
}
} // namespace
int main(int argc, char** argv) try {
    if (argc < 2)
        throw std::runtime_error("Use desktop_test tests/easy.tsv [en|ru] [audio|failure]");
    const bool ru = argc > 2 && std::string(argv[2]) == "ru";
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    const std::string mode = argc > 3 ? argv[3] : "live";
    // Use the real playback clock at zero gain. Set SDL_AUDIO_DRIVER=dummy for headless runs.
    // The dummy backend rounds its period down to milliseconds, so its drift is not device latency.
    mw::Runtime runtime;
    mw::Assets data;
    testAudio(data);
    if (mode == "audio")
        return 0;
    const auto home =
        mw::fs::temp_directory_path() /
        ("mw-qa-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    mw::Storage store(home);
    std::ifstream input(argv[1]);
    int eventFrame, x, y, k;
    require(bool(input >> eventFrame >> x >> y >> k), "No test input");
    {
        mw::Player p(data, store, true);
        if (ru)
            key(SDL_SCANCODE_F2);
        key(SDL_SCANCODE_M);
        key(SDL_SCANCODE_MINUS);
        key(SDL_SCANCODE_EQUALS);
        p.step();
        require(store.prefs.ru == ru && !store.prefs.mute && std::abs(store.prefs.gain - .72f) < .001f,
                "Settings mismatch");
        key(SDL_SCANCODE_M);
        p.step();
        require(store.prefs.mute, "Silent test playback");
        auto begin = SDL_GetTicksNS();
        int previous = -1, latencySamples = 0, maxAbs = 0;
        int64_t sum = 0;
        uint64_t first = 0, presents = 0;
        while (p.game().frames() < (mode == "failure" ? 2100u : 2069u)) {
            const auto& m = p.game();
            int n = static_cast<int>(m.frames());
            require((SDL_GetTicksNS() - begin) < 145000000000ULL, "Timeout");
            if (n != previous) {
                previous = n;
                if (n == 219 || n == 830 || n == 2040)
                    key(SDL_SCANCODE_F12);
                if (n == 500) {
                    first = SDL_GetTicksNS();
                    presents = p.presented();
                }
                if (mode == "failure" && n >= 500) {
                    if (n == 500) {
                        SDL_Event focus{};
                        focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
                        SDL_PushEvent(&focus);
                        p.step();
                        require(p.paused(), "Focus pause failed");
                        SDL_Delay(300);
                        require(p.game().frames() == 500, "Tick during pause");
                        key(SDL_SCANCODE_SPACE);
                        p.step();
                    }
                    if (n == 1100 || n == 2000) {
                        require(m.rd(0x17064cc) == 3, "Game over menu");
                        const int button = n == 1100 ? 48 : 194;
                        pointer(p, button, 335, 0, ru);
                        pointer(p, button, 335, 1, ru);
                    }
                    if (n == 1200)
                        require(m.rd(0x17064cc) == 1 && p.mixer().track() == 2, "Retry failed");
                    require(p.step(), "Exited unexpectedly");
                    continue;
                }
                if (n >= 500 && n <= 1900) {
                    require(m.timestep() == 50, "Bad gameplay timer");
                    require(p.mixer().track() == 2, "Song inactive");
                    int offset = p.mixer().positionMs() - int(m.rd(0x173cd38)) * 10;
                    sum += offset;
                    maxAbs = std::max(maxAbs, std::abs(offset));
                    ++latencySamples;
                }
                if (n == 1900) {
                    double duration = (SDL_GetTicksNS() - first) * 1e-9;
                    std::cout << "1400 ticks in " << duration << " s, " << 1400 / duration
                              << " ticks/s, " << (p.presented() - presents) / duration
                              << " presented frames/s; audio-clock difference mean "
                              << (double(sum) / latencySamples) << " ms, max abs " << maxAbs << " ms"
                              << std::endl;
                    require(std::abs(duration - 70) < .35, "Game clock outside tolerance");
                }
                if (n % 250 == 0)
                    std::cout << n << " time " << m.now() << " song " << p.mixer().track() << " pos "
                              << p.mixer().positionMs() << " scene " << m.rd(0x17064c8) << "/"
                              << m.rd(0x17064cc) << std::endl;
                while (n == eventFrame) {
                    pointer(p, x, y, k, ru);
                    if (!(input >> eventFrame >> x >> y >> k)) {
                        eventFrame = -1;
                        break;
                    }
                }
            }
            require(p.step(), "Guest exited");
        }
        const auto& m = p.game();
        if (mode == "failure") {
            require(m.rd(0x17064c8) == 2, "No main menu after No");
            std::cout << "PASS focus, game over, retry, game over, return to menu" << std::endl;
            return 0;
        }
        require(m.rd(0x17064c8) == 10 && m.rd(0x17064cc) == 2, "No results");
        require(m.rd(0x173a8dc) == 6785 && m.rd(0x173a8d0) == 49, "Score mismatch");
        require(p.interruptions() == 0, "Stalls");
        require(store.profile.size() == 4096, "Save not created");
        key(SDL_SCANCODE_SPACE);
        p.step();
        require(p.paused(), "Pause failed");
        key(SDL_SCANCODE_SPACE);
        p.step();
        require(!p.paused(), "Resume failed");
        std::cout << "Result 6785, 49 Perfect. No stalls. Profile path " << home << std::endl;
    }
    mw::Storage restored(home);
    require(restored.profile == store.profile && restored.prefs.ru == ru, "Restore failed");
    require(restored.save(store.profile), "Atomic save failed");
    require(mw::fs::file_size(home / "MusicWorld.before-cpp.bak") == 4096, "Backup missing");
    std::cout << "PASS" << std::endl;
    return 0;
} catch (const std::exception& e) {
    std::cerr << "FAIL " << e.what() << ": " << SDL_GetError() << std::endl;
    return 1;
}
