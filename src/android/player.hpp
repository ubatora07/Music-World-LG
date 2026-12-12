#pragma once
#include "machine.hpp"
#include "audio.hpp"
#include "storage.hpp"
#include <SDL3/SDL.h>
#include <atomic>
#include <memory>
#include <string>

namespace mw {
struct Runtime {
    Runtime();
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
};

class Player {
  public:
    Player(const Assets&, Storage&, bool hidden = false);
    ~Player();
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;
    bool step();
    const Machine& game() const { return *guest; }
    const Audio& mixer() const { return audio; }
    bool paused() const { return frozen; }
    int interruptions() const { return stalls; }
    uint64_t presented() const { return renders; }
    SDL_Window* window() const { return win.get(); }

  private:
    const Assets& assets;
    Storage& store;
    Audio audio;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> win{nullptr, SDL_DestroyWindow};
    std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)> renderer{nullptr, SDL_DestroyRenderer};
    std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)> texture{nullptr, SDL_DestroyTexture};
    std::unique_ptr<Machine> guest;
    std::vector<uint8_t> lcd = std::vector<uint8_t>(240 * 400 * 2);
    uint64_t next{}, lastVideo{}, until{}, renders{};
    int stalls{}, lastX{}, lastY{};
    bool dirty = true, full = false, frozen = false, held = false, done = false, saveError = false;
    uint64_t refreshAfter = 0, refreshUntil = 0;
    int margin = 0;
    bool byTouch = false;
    void controls();
    SDL_FingerID finger{};
    std::atomic_bool background{};
    static bool SDLCALL onEvent(void*, SDL_Event*);
    void start();
    bool playing() const;
    void title(const std::string& info = {});
    void layout();
    void togglePause();
    void draw();
    void pointer(float x, float y, int state);
    void release();
    void key(SDL_Scancode);
    void event(SDL_Event&);
};
} // namespace mw
