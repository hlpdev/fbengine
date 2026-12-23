#pragma once

// Which of SDL's video drivers the engine starts, apart from the engine, so its tests can check it
// without starting any.

namespace fbe {

/// Says which video driver SDL starts, before it does: "offscreen" if `headless`, and on Linux
/// X11, through XWayland on a Wayland desktop, as Steam's overlay doesn't draw over a Wayland
/// window, then Wayland itself where there's no X11. SDL would choose Wayland first on a desktop
/// that has its fifo-v1 protocol. The SDL_VIDEO_DRIVER environment variable, set, is kept.
void choose_driver(bool headless);

} // namespace fbe
