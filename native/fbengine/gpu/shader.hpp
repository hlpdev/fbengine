#pragma once

// A shader, compiled from Slang to SPIR-V as the engine builds and embedded in it: what the headers
// fbengine_add_shaders makes declare, one for each .slang file, by its name.

#include <cstdint>
#include <span>
#include <string_view>

namespace fbe::gpu {

/// A .slang file's SPIR-V, every entry point of it, as slangc made it.
struct shader_t {
    /// The file's name, without .slang.
    std::string_view name;
    std::span<const std::uint32_t> code;
    /// The same file's SPIR-V compiled again with FBE_READS_UINTS (shaders/address.slang), if it
    /// was, which a device that `reads_uints` is given in place of `code`.
    std::span<const std::uint32_t> uints;
    /// Whether such a device can't be given `code`, so with no `uints` it's refused.
    bool needs_uints = false;
    /// What has yet to say `uints` can be given to a driver, false with fbe_error's why if not;
    /// null if nothing has.
    bool (*check_uints)(std::span<const std::uint32_t>) = nullptr;
};

} // namespace fbe::gpu
