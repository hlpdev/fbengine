#include "core/driver.hpp"

#include <SDL3/SDL_hints.h>

namespace fbe {

void choose_driver(bool headless) {
    if (headless) {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
        return;
    }
#ifdef __linux__
    // SDL starts only what a list names, so it ends with the last SDL would try by itself, for a
    // console with no desktop.
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11,wayland,kmsdrm");
#endif
}

} // namespace fbe
