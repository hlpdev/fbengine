#pragma once

// The window's icon, as the OS wants it.

#include <cstdint>
#include <SDL3/SDL_video.h>
#include <span>
#include <vector>

namespace fbe {

/// A square image of `size` by `size` RGBA8 pixels made `to` by `to`, no bigger than it was, each
/// pixel the average of those it covers, by how much of each and how opaque it is.
std::vector<std::uint8_t> shrunk(std::span<const std::uint8_t> pixels, std::int32_t size,
                                 std::int32_t to);

/// Gives a window its icon, `size` by `size` RGBA8 pixels; false, SDL saying why, where the OS or
/// its desktop takes none.
bool show_icon(SDL_Window* window, std::span<const std::uint8_t> pixels, std::int32_t size);

} // namespace fbe
