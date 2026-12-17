// 2D's text: the atlas's pages uploaded as textures, coverage as R8 and color as sRGB RGBA8, each
// what's been written since, keyed on the atlas's generation as well as the page's version, as a
// page's version starts again once the atlas is cleared; and text laid out into its glyphs by
// text/'s core, drawn with the canvas at whole pixels, a run of glyphs of one page at a time, and
// an underlined font's line under each of its lines.

#include "text/text.hpp"

#include "2d/canvas.hpp"
#include "2d/fbe_2d.h"
#include "core/engine.hpp"
#include "fbengine.h"
#include "gpu/vulkan.hpp"
#include "texture/texture.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace {

/// A page's texture, its size and format, and the atlas's generation and the page's version it
/// has.
struct page_texture_t {
    std::uint64_t texture = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    fbe::text::page_format_t format = fbe::text::page_format_t::COVERAGE;
    std::uint64_t generation = 0;
    std::uint64_t version = 0;
};

/// The pages' textures, by page.
std::vector<page_texture_t> page_textures;

/// Lets go of a page's texture.
void release(page_texture_t& page) {
    if (page.texture != 0 && fbe::texture::find(page.texture) != nullptr) {
        fbe_texture_release(page.texture);
    }
    page.texture = 0;
}

/// Uploads what's been written into the atlas's pages since they were last uploaded, its dirty
/// rectangle and the transparent pixel around it, which a page emptied in place has its old
/// texels in, though nothing samples them; making a texture for a new page, or a page dropped and
/// made again, or a page's again where it's another size or format
/// or the GPU's started again, and uploading all of it. False, with fbe_error's why, if one can't
/// be made.
bool upload_pages() {
    fbe::text::atlas_t& atlas = fbe::text::atlas();
    const std::span<const fbe::text::page_t> pages = atlas.pages();
    for (std::size_t at = pages.size(); at < page_textures.size(); ++at) {
        release(page_textures[at]);
    }
    page_textures.resize(pages.size());
    for (std::size_t at = 0; at < pages.size(); ++at) {
        fbe::text::page_t& page = atlas.page(at);
        page_texture_t& kept = page_textures[at];
        // Trimmed away, it's nothing to draw; made again, its texture is, from all of it.
        if (page.dropped()) {
            release(kept);
            continue;
        }
        fbe::text::rect_t written = page.dirty;
        if (kept.texture == 0 || fbe::texture::find(kept.texture) == nullptr ||
            kept.width != page.width || kept.height != page.height || kept.format != page.format) {
            release(kept);
            const bool coverage = page.format == fbe::text::page_format_t::COVERAGE;
            kept.texture = fbe::texture::create_engine_texture(
                static_cast<std::uint32_t>(page.width), static_cast<std::uint32_t>(page.height),
                coverage ? FBE_TEXTURE_R8 : FBE_TEXTURE_RGBA8);
            if (kept.texture == 0) {
                return false;
            }
            kept.width = page.width;
            kept.height = page.height;
            kept.format = page.format;
            // Nothing's in it yet, whatever the page's keys are, until it's uploaded.
            kept.generation = UINT64_MAX;
            kept.version = UINT64_MAX;
            written = { .x = 0, .y = 0, .width = page.width, .height = page.height };
        } else if (kept.generation == atlas.generation() && kept.version == page.version) {
            continue;
        } else if (kept.version == UINT64_MAX) {
            // Made, but its first upload failed: all of it, still.
            written = { .x = 0, .y = 0, .width = page.width, .height = page.height };
        } else if (!written.empty()) {
            const std::int32_t left = std::max(written.x - 1, 0);
            const std::int32_t top = std::max(written.y - 1, 0);
            const std::int32_t right = std::min(written.x + written.width + 1, page.width);
            const std::int32_t bottom = std::min(written.y + written.height + 1, page.height);
            written = { .x = left, .y = top, .width = right - left, .height = bottom - top };
        }
        if (!written.empty()) {
            const std::size_t channels = page.format == fbe::text::page_format_t::COLOR ? 4 : 1;
            const std::size_t pitch = static_cast<std::size_t>(page.width) * channels;
            const std::size_t first = (static_cast<std::size_t>(written.y) * pitch) +
                                      (static_cast<std::size_t>(written.x) * channels);
            // In the frame's uploads, so a batch drawing the page isn't sent: what's written is
            // only where no glyph drawn yet is.
            if (!fbe::texture::write_ahead(kept.texture, static_cast<std::uint32_t>(written.x),
                                           static_cast<std::uint32_t>(written.y),
                                           static_cast<std::uint32_t>(written.width),
                                           static_cast<std::uint32_t>(written.height),
                                           page.pixels.data() + first,
                                           static_cast<std::uint32_t>(pitch))) {
                return false;
            }
        }
        page.dirty = {};
        kept.generation = atlas.generation();
        kept.version = page.version;
    }
    return true;
}

/// How many of a target's pixels a unit of a font's size is: the screen's, its render size's
/// pixels for each of the window's units; a texture's, 1.
float scale_of(std::uint64_t target) {
    if (target != 0 || fbe_window_width() <= 0) {
        return 1.0F;
    }
    const fbe::texture::texture_t* screen = fbe::texture::find(fbe::gpu::screen_handle());
    return screen != nullptr
               ? static_cast<float>(screen->width) / static_cast<float>(fbe_window_width())
               : 1.0F;
}

/// Whether text can be drawn into `target`, the screen for 0, which starts the GPU for a window's
/// screen, before the pages' textures are made; false, with fbe_error's why, if not, lost or not.
bool drawable(std::uint64_t target) {
    const std::uint64_t handle = target != 0 ? target : fbe_gpu_screen();
    if (handle == 0) {
        return fbe::fail("there's no screen, as there's no window");
    }
    return fbe::texture::find(handle) != nullptr;
}

/// The scale text's drawn into `target` at, without starting the GPU: a texture's 1; the screen's
/// its render size over the window's, as it is, or as it'll be made, the render size set or the
/// window's in pixels. 0, with fbe_error's why, for no window, or a texture that isn't a target.
float scale_without_starting(std::uint64_t target) {
    if (target != 0) {
        const fbe::texture::texture_t* found = fbe::texture::find(target);
        if (found == nullptr) {
            return 0.0F;
        }
        if (!found->target) {
            fbe::fail("the texture isn't a target, which draws");
            return 0.0F;
        }
        return 1.0F;
    }
    if (fbe_window_width() <= 0) {
        fbe::fail("there's no screen, as there's no window");
        return 0.0F;
    }
    if (fbe_gpu_started()) {
        return scale_of(0);
    }
    const std::int32_t wide =
        fbe_gpu_render_width() != 0 ? fbe_gpu_render_width() : fbe_window_pixel_width();
    return static_cast<float>(wide) / static_cast<float>(fbe_window_width());
}

} // namespace

namespace fbe::canvas {

std::size_t page_textures_made() {
    return static_cast<std::size_t>(std::ranges::count_if(
        page_textures, [](const page_texture_t& page) { return page.texture != 0; }));
}

bool draw_text(std::uint64_t target, const fbe_2d_pen_t* pen, const fbe::text::layout_t& layout,
               std::int32_t x, std::int32_t y) {
    if (pen == nullptr) {
        return fbe::fail("no pen was given");
    }
    if (!drawable(target)) {
        return false;
    }
    // A lost GPU draws nothing, as the canvas's other draws, and makes no page's texture; what's
    // drawn into is still changed, so its pixels on the CPU from before aren't what it has.
    if (fbe::gpu::lost()) {
        fbe::texture::changed_on_gpu(target != 0 ? target : fbe_gpu_screen());
        return true;
    }
    if (!upload_pages()) {
        return false;
    }
    // Its top left at x, y, so its first line's baseline below it by its ascent, in whole pixels.
    const std::int64_t left = x;
    const std::int64_t baseline = std::int64_t{ y } + std::lround(layout.ascent);
    // A run of glyphs of one page at a time, those with nothing to draw, as a space, left out.
    std::vector<glyph_t> run;
    std::uint32_t run_page = 0;
    const std::span<const fbe::text::page_t> pages = fbe::text::atlas().pages();
    const auto draw_run = [&] {
        if (run.empty()) {
            return true;
        }
        if (run_page >= pages.size() || run_page >= page_textures.size()) {
            return fbe::fail("a glyph's page isn't the atlas's");
        }
        const bool coverage = pages[run_page].format == fbe::text::page_format_t::COVERAGE;
        const bool drawn = draw_glyphs(target, pen, page_textures[run_page].texture, coverage, run);
        run.clear();
        return drawn;
    };
    for (const fbe::text::placed_glyph_t& glyph : layout.glyphs) {
        if (glyph.source.empty()) {
            continue;
        }
        if (!run.empty() && glyph.page != run_page && !draw_run()) {
            return false;
        }
        run_page = glyph.page;
        run.push_back({
            .source_x = glyph.source.x,
            .source_y = glyph.source.y,
            .source_width = glyph.source.width,
            .source_height = glyph.source.height,
            .x = left + glyph.x,
            .y = baseline + glyph.y,
            .width = glyph.width,
            .height = glyph.height,
        });
    }
    return draw_run();
}

} // namespace fbe::canvas

extern "C" {

FBE_API float fbe_2d_text_scale(uint64_t target) {
    return scale_without_starting(target);
}

FBE_API bool fbe_2d_measure_text(uint64_t target, uint64_t font, const char* text, float* width,
                                 float* height) {
    if (text == nullptr) {
        return fbe::fail("no text was given");
    }
    if (width == nullptr || height == nullptr) {
        return fbe::fail("nowhere to put the size was given");
    }
    const float scale = scale_without_starting(target);
    if (scale <= 0.0F) {
        return false;
    }
    // What the frame's first canvas draw does, before the atlas takes this text's glyphs.
    fbe::canvas::trim_atlas();
    fbe::text::layout_t layout;
    if (!fbe::text::lay_out(font, text, scale, layout)) {
        return false;
    }
    *width = layout.width;
    *height = layout.height;
    return true;
}

FBE_API bool fbe_2d_text(uint64_t target, const fbe_2d_pen_t* pen, uint64_t font, const char* text,
                         int32_t x, int32_t y) {
    if (text == nullptr) {
        return fbe::fail("no text was given");
    }
    if (pen == nullptr) {
        return fbe::fail("no pen was given");
    }
    if (!drawable(target)) {
        return false;
    }
    // What the frame's first canvas draw does, before the atlas takes this text's glyphs.
    fbe::canvas::trim_atlas();
    const std::string_view written(text);
    const float scale = scale_of(target);
    fbe::text::layout_t layout;
    if (!fbe::text::lay_out(font, written, scale, layout) ||
        !fbe::canvas::draw_text(target, pen, layout, x, y)) {
        return false;
    }
    // An underlined font's line under each of its lines, at its place below the baseline, as
    // thick as it says but a pixel at least, as long as the line's advance.
    fbe_text_metrics_t metrics{};
    const std::int32_t style = fbe_text_font_style(font);
    const bool underlined = style >= 0 && (static_cast<std::uint32_t>(style) &
                                           std::uint32_t{ FBE_TEXT_UNDERLINE }) != 0;
    if (!underlined || !fbe_text_font_metrics(font, &metrics)) {
        return true;
    }
    const std::int64_t baseline = std::int64_t{ y } + std::lround(layout.ascent);
    const std::int64_t below = std::lround(metrics.underline_position * scale);
    const std::int64_t thick =
        std::max<std::int64_t>(std::lround(metrics.underline_thickness * scale), 1);
    // The lines the core broke it into, each measured on its own.
    const std::vector<std::string_view> lines = fbe::text::split_lines(written);
    for (std::size_t line = 0; line < lines.size(); ++line) {
        float width = 0.0F;
        float height = 0.0F;
        if (!fbe::text::measure(font, lines[line], width, height)) {
            return false;
        }
        const std::int64_t across = std::lround(width * scale);
        const std::int64_t at =
            baseline + std::llround(static_cast<double>(line) * metrics.line_height * scale);
        if (across > 0 && !fbe::canvas::draw_over(target, pen, x, at + below, across, thick)) {
            return false;
        }
    }
    return true;
}

} // extern "C"
