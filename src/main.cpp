#include "player.hpp"
#include <SDL3/SDL_main.h>
#include <stdexcept>

int main(int, char**) {
    try {
        mw::Runtime runtime;
        mw::Assets assets;
        mw::Storage storage(mw::homePath());
        mw::Player game(assets, storage);
        while (game.step()) {
        }
        return 0;
    } catch (const std::exception& e) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Music World LG", e.what(), nullptr);
        return 1;
    }
}
