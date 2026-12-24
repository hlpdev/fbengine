// The window's icon, made the size the OS shows it at and handed to SDL.

#include "window/icon.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <SDL3/SDL.h>
#include <span>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fbe {

std::vector<std::uint8_t> shrunk(std::span<const std::uint8_t> pixels, std::int32_t size,
                                 std::int32_t to) {
    std::vector<std::uint8_t> made;
    made.reserve(static_cast<std::size_t>(to) * static_cast<std::size_t>(to) * 4);
    const double step = static_cast<double>(size) / to;
    // How much of the source's pixel `at` a pixel from `begin` to `end` covers.
    const auto covered = [](std::int32_t at, double begin, double end) {
        return std::fmin(end, at + 1.0) - std::fmax(begin, at);
    };
    for (std::int32_t y = 0; y < to; ++y) {
        const double top = y * step;
        const double bottom = std::fmin((y + 1) * step, size);
        for (std::int32_t x = 0; x < to; ++x) {
            const double left = x * step;
            const double right = std::fmin((x + 1) * step, size);
            std::array<double, 3> color{};
            double alpha = 0.0;
            double area = 0.0;
            for (auto from_y = static_cast<std::int32_t>(top); from_y < bottom; ++from_y) {
                for (auto from_x = static_cast<std::int32_t>(left); from_x < right; ++from_x) {
                    const double part = covered(from_x, left, right) * covered(from_y, top, bottom);
                    const std::span<const std::uint8_t> pixel = pixels.subspan(
                        ((static_cast<std::size_t>(from_y) * static_cast<std::size_t>(size)) +
                         static_cast<std::size_t>(from_x)) *
                            4,
                        4);
                    const double opaque = part * pixel[3];
                    for (std::size_t channel = 0; channel < color.size(); ++channel) {
                        color[channel] += opaque * pixel[channel];
                    }
                    alpha += opaque;
                    area += part;
                }
            }
            for (const double channel : color) {
                made.push_back(alpha > 0.0 ? static_cast<std::uint8_t>(std::lround(channel / alpha))
                                           : std::uint8_t{ 0 });
            }
            made.push_back(static_cast<std::uint8_t>(std::lround(alpha / area)));
        }
    }
    return made;
}

bool show_icon(SDL_Window* window, std::span<const std::uint8_t> pixels, std::int32_t size) {
    std::int32_t shown = size;
    std::vector<std::uint8_t> bytes(pixels.begin(), pixels.end());
#ifdef _WIN32
    // Windows makes any icon this size, taking one pixel of many, which leaves a big one jagged.
    const auto wanted = static_cast<std::int32_t>(GetSystemMetrics(SM_CXICON));
    if (wanted > 0 && wanted < size) {
        bytes = shrunk(pixels, size, wanted);
        shown = wanted;
    }
#endif
    SDL_Surface* surface = SDL_CreateSurfaceFrom(shown, shown, SDL_PIXELFORMAT_RGBA32, bytes.data(),
                                                 static_cast<int>(shown) * 4);
    if (surface == nullptr) {
        return false;
    }
    const bool taken = SDL_SetWindowIcon(window, surface);
    SDL_DestroySurface(surface);
    return taken;
}

} // namespace fbe
