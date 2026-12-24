// The window's icon: a big one averaged down to the size Windows shows, not point sampled, and
// what fbe_window_set_icon takes and keeps.

#include "fbengine.h"
#include "window/icon.hpp"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <vector>

TEST_CASE("an icon made smaller is the average of what each pixel covers", "[window]") {
    // Black and white in turn, 8 across: gray at any size half or less.
    std::vector<std::uint8_t> pixels;
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const std::uint8_t value = (x + y) % 2 == 0 ? 255 : 0;
            pixels.insert(pixels.end(), { value, value, value, 255 });
        }
    }
    for (const std::int32_t to : { 1, 2, 4 }) {
        const std::vector<std::uint8_t> made = fbe::shrunk(pixels, 8, to);
        REQUIRE(made.size() == static_cast<std::size_t>(to * to) * 4);
        for (std::size_t i = 0; i < made.size(); ++i) {
            CHECK(made[i] == (i % 4 == 3 ? 255 : 128));
        }
    }
    CHECK(fbe::shrunk(pixels, 8, 8) == pixels);
}

TEST_CASE("what an icon doesn't show isn't in its average's color", "[window]") {
    // Red beside a green that's clear: half as opaque, and as red.
    const std::vector<std::uint8_t> pixels{
        200, 0, 0, 255, 0, 200, 0, 0, 200, 0, 0, 255, 0, 200, 0, 0,
    };
    CHECK(fbe::shrunk(pixels, 2, 1) == std::vector<std::uint8_t>{ 200, 0, 0, 128 });
    CHECK(fbe::shrunk(std::vector<std::uint8_t>(16, 0), 2, 1) == std::vector<std::uint8_t>(4, 0));
}

TEST_CASE("an icon made a size that doesn't divide it counts each pixel by how much it covers",
          "[window]") {
    // 3 across to 2: a pixel is one whole and half of the next.
    std::vector<std::uint8_t> pixels;
    for (int y = 0; y < 3; ++y) {
        for (const std::uint8_t value : std::array<std::uint8_t, 3>{ 30, 90, 240 }) {
            pixels.insert(pixels.end(), { value, 0, 0, 255 });
        }
    }
    const std::vector<std::uint8_t> made = fbe::shrunk(pixels, 3, 2);
    CHECK(made == std::vector<std::uint8_t>{ 50, 0, 0, 255, 190, 0, 0, 255, 50, 0, 0, 255, 190, 0,
                                             0, 255 });
}

TEST_CASE("an icon is copied, and one of no size, or too big, is refused", "[window]") {
    std::int32_t size = -1;
    CHECK(fbe_window_icon(&size) == nullptr);
    CHECK(size == 0);
    std::vector<std::uint8_t> pixels(16, 7);
    REQUIRE(fbe_window_set_icon(pixels.data(), 2));
    pixels.assign(16, 9);
    CHECK_FALSE(fbe_window_set_icon(pixels.data(), 0));
    CHECK_FALSE(fbe_window_set_icon(pixels.data(), FBE_WINDOW_ICON_MOST + 1));
    CHECK_FALSE(fbe_window_set_icon(nullptr, 2));
    // Refused, it has the one it had.
    const std::uint8_t* kept = fbe_window_icon(&size);
    REQUIRE(size == 2);
    CHECK(std::vector<std::uint8_t>(kept, kept + 16) == std::vector<std::uint8_t>(16, 7));
}
