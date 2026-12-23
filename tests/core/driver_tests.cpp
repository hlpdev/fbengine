// The video driver the engine has SDL start, read back from SDL's hint; nothing here starts one.

#include "core/driver.hpp"

#include <catch2/catch_test_macros.hpp>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_stdinc.h>
#include <string>

namespace {

/// SDL's video driver hint, "" when it's not set.
std::string driver() {
    const char* hint = SDL_GetHint(SDL_HINT_VIDEO_DRIVER);
    return hint != nullptr ? hint : "";
}

/// Takes away the environment's video driver, which a test run sets to "offscreen", and any hint.
void forget_driver() {
    SDL_UnsetEnvironmentVariable(SDL_GetEnvironment(), "SDL_VIDEO_DRIVER");
    SDL_UnsetEnvironmentVariable(SDL_GetEnvironment(), "SDL_VIDEODRIVER");
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
}

} // namespace

TEST_CASE("on Linux, X11 is tried before Wayland, and elsewhere SDL chooses") {
    forget_driver();
    fbe::choose_driver(false);
#ifdef __linux__
    CHECK(driver() == "x11,wayland,kmsdrm");
#else
    CHECK(driver().empty());
#endif
}

TEST_CASE("headless, the video driver is offscreen, after one chosen for a screen too") {
    forget_driver();
    fbe::choose_driver(false);
    fbe::choose_driver(true);
    CHECK(driver() == "offscreen");
}

TEST_CASE("the environment's video driver is kept over the engine's") {
    forget_driver();
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "SDL_VIDEO_DRIVER", "wayland", true);
    fbe::choose_driver(false);
    CHECK(driver() == "wayland");
    forget_driver();
    // SDL 2's name for it, which players still set.
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "SDL_VIDEODRIVER", "wayland", true);
    fbe::choose_driver(false);
    CHECK(driver() == "wayland");
    forget_driver();
}
