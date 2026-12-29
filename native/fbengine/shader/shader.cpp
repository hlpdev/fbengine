// Shaders' C API: cooked files checked and kept, and which of a material's they are. Code is never
// let go of, since a pipeline's description names it and is made whenever it's first asked for; so
// a shader replaced has a new number, and what's kept is bounded by what a key's bits can number,
// which the same bytes loaded again don't add to.

#include "shader/shader.hpp"

#include "core/engine.hpp"
#include "fbengine.h"
#include "gpu/pipeline.hpp"
#include "gpu/vulkan.hpp"
#include "scene/scene.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <format>
#include <new>
#include <optional>
#include <SDL3/SDL.h>
#include <span>
#include <spirv-tools/libspirv.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbe::shaders_own {

namespace {

/// What a cooked file starts with, then its version's length, in 4 bytes, its version, its stamp,
/// its SPIR-V's length, in 4 bytes, and that; and, to its end, unless it's a full-screen pass's,
/// the SPIR-V compiled again with FBE_READS_UINTS, which gpu::shader_t's `uints` are.
constexpr std::string_view magic = "FBESHADR";
constexpr std::string_view stamp = FBE_SHADER_STAMP;

/// The most of a file's version a message says, as it's whatever the file has.
constexpr std::size_t most_said = 32;

/// How many codes a pipeline key's 12 bits can number.
constexpr std::size_t most_codes = 4095;

constexpr std::uint32_t spirv_magic = 0x07230203;
constexpr std::uint32_t op_entry_point = 15;
constexpr std::uint32_t op_decorate = 71;
constexpr std::uint32_t decoration_binding = 33;
constexpr std::uint32_t decoration_set = 34;
constexpr std::uint32_t op_constant = 43;
constexpr std::uint32_t op_type_int = 21;
constexpr std::uint32_t op_type_float = 22;
constexpr std::uint32_t op_type_image = 25;
constexpr std::uint32_t op_type_array = 28;
constexpr std::uint32_t op_type_runtime_array = 29;
constexpr std::uint32_t op_type_pointer = 32;
constexpr std::uint32_t op_type_forward_pointer = 39;
constexpr std::uint32_t storage_physical_buffer = 5349;
constexpr std::uint32_t op_variable = 59;
constexpr std::uint32_t dim_2d = 1;
constexpr std::uint32_t model_vertex = 0;
constexpr std::uint32_t model_fragment = 4;

/// What the scene's pipelines draw by, so one cooked without them is refused here, not at a draw.
struct entry_t {
    std::string_view name;
    std::uint32_t model;
};
constexpr std::array<entry_t, 10> entries{
    {
        { .name = "vertexMain", .model = model_vertex },
        { .name = "fragmentMain", .model = model_fragment },
        { .name = "particleVertex", .model = model_vertex },
        { .name = "shadowVertex", .model = model_vertex },
        { .name = "shadowFragment", .model = model_fragment },
        { .name = "instanceVertex", .model = model_vertex },
        { .name = "shadowInstanceVertex", .model = model_vertex },
        { .name = "prepassVertex", .model = model_vertex },
        { .name = "prepassInstanceVertex", .model = model_vertex },
        { .name = "prepassFragment", .model = model_fragment },
    },
};

/// What a game's full-screen pass runs by, in place of those.
constexpr std::array<entry_t, 2> pass_entries{
    {
        { .name = "passVertex", .model = model_vertex },
        { .name = "passFragment", .model = model_fragment },
    },
};

/// A cooked file's SPIR-V, and what's compiled again of it, empty for a pass or if it has none.
struct modules_t {
    std::vector<std::uint32_t> words;
    std::vector<std::uint32_t> uints;
    bool operator==(const modules_t&) const = default;
};

struct kept_code_t {
    modules_t modules;
    std::string name;
    gpu::shader_t shader;
    bool refused = false;
    /// Whether it's a full-screen pass's, not a material's.
    bool pass = false;
    /// Whether a camera's been told it isn't a pass.
    bool said_not_a_pass = false;
    /// How many shaders have it now: once none do, and the frames that drew with it are done, it
    /// goes, its pipelines with it, and its number is another's.
    std::uint32_t users = 0;
    bool free = false;
    /// How many times it's been let go of by every shader, which a free waits for the last of: one
    /// from before it was had and let go of again would free it while that one's frames are drawn.
    std::uint64_t released = 0;
};

struct shader_t {
    std::uint32_t references = 0;
    std::uint32_t code = 0;
    /// The name it was made with, its own, as the same bytes are one code by whichever name came
    /// first.
    std::string path;
};

/// How many times refuse and not_a_pass have said something.
std::uint32_t said = 0;

struct shaders_t {
    handle_slots_t slots{ SHADER_KIND };
    /// Where none moves as more are made, so the text fbe_shader_path gives of one stays.
    std::deque<shader_t> kept;
    std::deque<kept_code_t> codes;
    /// The numbers of codes gone, which new ones take first.
    std::vector<std::uint32_t> free_codes;
};

shaders_t& all() {
    static shaders_t made;
    return made;
}

std::uint32_t slot_of(std::uint64_t handle) {
    const auto slot = all().slots.find(handle);
    if (!slot) {
        fail("the shader was freed");
        return scene::none;
    }
    return *slot;
}

/// Whether SPIR-V's words are whole instructions, with an entry point of `name` of `model`.
bool has_entry(std::span<const std::uint32_t> words, std::string_view name, std::uint32_t model) {
    std::size_t at = 5;
    while (at < words.size()) {
        const std::uint32_t count = words[at] >> 16U;
        const std::uint32_t code = words[at] & 0xFFFFU;
        if (count == 0 || count > words.size() - at) {
            return false;
        }
        if (code == op_entry_point && count > 3 && words[at + 1] == model) {
            const std::span<const std::uint32_t> named = words.subspan(at + 3, count - 3);
            const std::string_view found(reinterpret_cast<const char*>(named.data()),
                                         named.size_bytes());
            if (found.substr(0, found.find('\0')) == name) {
                return true;
            }
        }
        at += count;
    }
    return false;
}

/// Where the instruction that makes `id` is, of the opcode `code`, and how many words it has, each
/// of them there; 0 for none, or if an instruction before it, or it, runs past the words.
std::pair<std::size_t, std::uint32_t> made_by(std::span<const std::uint32_t> words,
                                              std::uint32_t code, std::uint32_t id) {
    // A variable and a constant say their type first, then themselves; a type says itself first.
    const std::size_t own = code == op_variable || code == op_constant ? 2 : 1;
    std::size_t at = 5;
    while (at < words.size()) {
        const std::uint32_t count = words[at] >> 16U;
        if (count == 0 || count > words.size() - at) {
            return { 0, 0 };
        }
        if ((words[at] & 0xFFFFU) == code && count > own && words[at + own] == id) {
            return { at, count };
        }
        at += count;
    }
    return { 0, 0 };
}

/// Whether the variable `id` is the set's multisampled images: an array of 2D multisampled images
/// of floats, to be sampled, as bindless.slang's is, which the set has at that binding, not a
/// storage image, one of ints, some other image, or a buffer.
bool multisampled_images(std::span<const std::uint32_t> words, std::uint32_t id) {
    const auto [variable, variable_words] = made_by(words, op_variable, id);
    if (variable_words < 4) {
        return false;
    }
    const auto [pointer, pointer_words] = made_by(words, op_type_pointer, words[variable + 1]);
    if (pointer_words < 4) {
        return false;
    }
    std::uint32_t element = words[pointer + 3];
    for (const std::uint32_t code : { op_type_array, op_type_runtime_array }) {
        const auto [array, array_words] = made_by(words, code, element);
        if (array_words >= 3) {
            element = words[array + 2];
            break;
        }
    }
    const auto [image, image_words] = made_by(words, op_type_image, element);
    // Its dimension, depth, arrayed, multisampled, and sampled, 1 as a sampled image is, 2 as a
    // storage one; and what it's of.
    return image_words >= 9 && words[image + 3] == dim_2d && words[image + 5] == 0 &&
           words[image + 6] == 1 && words[image + 7] == 1 &&
           made_by(words, op_type_float, words[image + 2]).second >= 3;
}

/// Whether the variable `id`, if it's an array of a length, is of no more than `most`, as a
/// binding of the set holds: one of more is what no pipeline's layout has, and reads past it. A
/// length that isn't a constant of one word there is counted as too many.
bool holds_no_more(std::span<const std::uint32_t> words, std::uint32_t id, std::uint32_t most) {
    const auto [variable, variable_words] = made_by(words, op_variable, id);
    if (variable_words < 4) {
        return true;
    }
    const auto [pointer, pointer_words] = made_by(words, op_type_pointer, words[variable + 1]);
    if (pointer_words < 4) {
        return true;
    }
    const auto [array, array_words] = made_by(words, op_type_array, words[pointer + 3]);
    if (array_words < 4) {
        return true;
    }
    const auto [length, length_words] = made_by(words, op_constant, words[array + 3]);
    return length_words == 4 && words[length + 3] <= most;
}

/// Whether SPIR-V binds only what the scene's pipelines' layout has: the bindless set, each binding
/// what the set has there, and no more of it than it holds. A game's global that isn't static is
/// one more, or its own texture, which no pipeline could be made with.
bool binds_only_the_scene(std::span<const std::uint32_t> words) {
    std::size_t at = 5;
    while (at < words.size()) {
        const std::uint32_t count = words[at] >> 16U;
        if (count == 0) {
            return false;
        }
        if ((words[at] & 0xFFFFU) == op_decorate && count > 3 && at + 3 < words.size()) {
            const std::uint32_t kind = words[at + 2];
            const std::uint32_t value = words[at + 3];
            if ((kind == decoration_set && value != 0) ||
                (kind == decoration_binding && value != gpu::sampler_binding &&
                 value != gpu::samples_binding && value != gpu::texture_binding) ||
                (kind == decoration_binding && value == gpu::samples_binding &&
                 !multisampled_images(words, words[at + 1]))) {
                return false;
            }
            if (kind == decoration_binding) {
                // How many the set holds at each of its bindings, which `value` is one of.
                std::array<std::uint32_t, 3> held{};
                held.at(gpu::sampler_binding) = gpu::sampler_slots;
                held.at(gpu::samples_binding) = gpu::samples_slots;
                held.at(gpu::texture_binding) = gpu::fewest_textures;
                if (!holds_no_more(words, words[at + 1], held.at(value))) {
                    return false;
                }
            }
        }
        at += count;
    }
    return true;
}

/// Whether SPIR-V has no pointer into the memory an address is of but to a uint, as Intel's Windows
/// driver needs it, which tools/check_spirv.py looks for in the engine's own.
bool reads_only_uints(std::span<const std::uint32_t> words) {
    std::size_t at = 5;
    while (at < words.size()) {
        const std::uint32_t count = words[at] >> 16U;
        const std::uint32_t code = words[at] & 0xFFFFU;
        if (count == 0 || count > words.size() - at) {
            return false;
        }
        if (code == op_type_forward_pointer && count > 2 &&
            words[at + 2] == storage_physical_buffer) {
            return false;
        }
        if (code == op_type_pointer && count > 3 && words[at + 2] == storage_physical_buffer) {
            const auto [made, made_words] = made_by(words, op_type_int, words[at + 3]);
            if (made_words != 4 || words[made + 2] != 32 || words[made + 3] != 0) {
                return false;
            }
        }
        at += count;
    }
    return true;
}

/// Whether what's checked is validated too, as it is unless FBE_SPIRV_VALIDATION is 0, as the
/// scene's tests have it, of the checks before it, whose SPIR-V is made by hand and isn't whole
/// enough for the validator.
bool validates() {
    // The C runtime's, which SDL's own copy allocates to read, as a call that runs out of memory
    // can't.
    const char* setting = SDL_getenv_unsafe("FBE_SPIRV_VALIDATION");
    return setting == nullptr || std::string_view(setting) != "0";
}

/// Whether `words` are SPIR-V that Vulkan takes, as SPIRV-Tools' validator says, for the Vulkan of
/// their SPIR-V's version; false, with fbe_error saying the validator's first error, if not, as a
/// driver's handed what isn't valid does anything.
bool valid(std::span<const std::uint32_t> words) {
    constexpr std::uint32_t spirv_1_6 = 0x00010600;
    spvtools::SpirvTools tools(words[1] >= spirv_1_6 ? SPV_ENV_VULKAN_1_3 : SPV_ENV_VULKAN_1_2);
    std::string why;
    tools.SetMessageConsumer([&why](spv_message_level_t level, const char* /*source*/,
                                    const spv_position_t& /*position*/, const char* message) {
        if (why.empty() && level <= SPV_MSG_ERROR) {
            why = message;
        }
    });
    if (tools.Validate(words.data(), words.size(), spvtools::ValidatorOptions())) {
        return true;
    }
    return fail(
        std::format("the shader isn't valid SPIR-V, as SPIRV-Tools' validator says: {}", why));
}

/// A module's bytes as SPIR-V's words, or nothing, with fbe_error saying why, if they aren't whole.
std::optional<std::vector<std::uint32_t>> whole_words(std::span<const std::uint8_t> code) {
    if (code.size() % sizeof(std::uint32_t) != 0 || code.size() < 5 * sizeof(std::uint32_t)) {
        fail("the cooked shader's SPIR-V isn't whole");
        return std::nullopt;
    }
    std::vector<std::uint32_t> words(code.size() / sizeof(std::uint32_t));
    std::memcpy(words.data(), code.data(), code.size());
    if (words[0] != spirv_magic) {
        fail("the cooked shader's SPIR-V isn't SPIR-V");
        return std::nullopt;
    }
    return words;
}

/// Whether a module has what the scene's pipelines draw by, or a pass's run by, and binds nothing
/// they don't; false, with fbe_error's why, if not.
bool fits_the_scene(std::span<const std::uint32_t> words, bool pass) {
    for (const entry_t& entry :
         pass ? std::span<const entry_t>(pass_entries) : std::span<const entry_t>(entries)) {
        if (!has_entry(words, entry.name, entry.model)) {
            return fail(std::format(
                "the cooked shader's SPIR-V hasn't the scene's {}: cook it again", entry.name));
        }
    }
    if (!binds_only_the_scene(words)) {
        return fail(
            "the shader has what fbengine's pipelines don't bind, a texture or a global that isn't "
            "static, or more of the set's samplers or textures than it holds: it reads only what a "
            "Surface and its material's parameters have");
    }
    return true;
}

/// `valid`, unless what's checked isn't validated.
bool valid_uints(std::span<const std::uint32_t> words) {
    return !validates() || valid(words);
}

/// Whether the GPU that's started is given `uints`.
bool gives_uints() {
    return gpu::device() != nullptr && gpu::device()->reads_uints;
}

/// A cooked file's modules, or nothing, with fbe_error saying why. The validator takes a tenth of a
/// second over the second, which only one driver's given, so it's looked at if `both`, as it's
/// cooked, or that driver has it now; else as it's first given it, by its shader_t's check_uints.
std::optional<modules_t> modules_of(const std::uint8_t* bytes, std::int64_t size, bool both) {
    if (bytes == nullptr || size < 0) {
        fail("a shader's bytes are given");
        return std::nullopt;
    }
    const std::span<const std::uint8_t> file(bytes, static_cast<std::size_t>(size));
    const std::size_t header = magic.size() + sizeof(std::uint32_t);
    if (file.size() < header || std::memcmp(file.data(), magic.data(), magic.size()) != 0) {
        fail("that isn't a cooked shader: a .slang file goes through fbengine_tools' CookShader, "
             "which a game's build step does");
        return std::nullopt;
    }
    std::uint32_t length = 0;
    std::memcpy(&length, file.subspan(magic.size()).data(), sizeof(length));
    if (length > file.size() - header) {
        fail("the cooked shader is cut short");
        return std::nullopt;
    }
    const std::string_view version(reinterpret_cast<const char*>(file.subspan(header).data()),
                                   length);
    if (version != FBE_VERSION) {
        fail(std::format("the shader is cooked for fbengine {}, and this is {}: cook it again",
                         version.substr(0, most_said), FBE_VERSION));
        return std::nullopt;
    }
    const std::span<const std::uint8_t> rest = file.subspan(header + length);
    if (rest.size() < stamp.size()) {
        fail("the cooked shader is cut short");
        return std::nullopt;
    }
    if (std::memcmp(rest.data(), stamp.data(), stamp.size()) != 0) {
        fail("the shader is cooked with other sources of fbengine's shaders: cook it again");
        return std::nullopt;
    }
    const std::span<const std::uint8_t> sized = rest.subspan(stamp.size());
    if (sized.size() < sizeof(length)) {
        fail("the cooked shader is cut short");
        return std::nullopt;
    }
    std::memcpy(&length, sized.data(), sizeof(length));
    const std::span<const std::uint8_t> code = sized.subspan(sizeof(length));
    if (length > code.size()) {
        fail("the cooked shader is cut short");
        return std::nullopt;
    }
    auto words = whole_words(code.first(length));
    if (!words) {
        return std::nullopt;
    }
    const bool pass = has_entry(*words, pass_entries[1].name, pass_entries[1].model);
    if (!fits_the_scene(*words, pass)) {
        return std::nullopt;
    }
    modules_t modules{ .words = std::move(*words), .uints = {} };
    if (length != code.size()) {
        auto uints = whole_words(code.subspan(length));
        if (!uints || !fits_the_scene(*uints, pass)) {
            return std::nullopt;
        }
        if (!reads_only_uints(*uints)) {
            fail("the shader reads memory through a pointer of its own, which crashes Intel's "
                 "Windows driver: it reads only what a Surface and its material's parameters have");
            return std::nullopt;
        }
        modules.uints = std::move(*uints);
    } else if (!pass && gives_uints()) {
        fail("the cooked shader has no module for Intel's Windows driver, which crashes compiling "
             "the one it has: cook it again");
        return std::nullopt;
    }
    // Once a code: modules a shader has already were valid when it was made.
    const bool kept = std::ranges::any_of(all().codes, [&modules](const kept_code_t& other) {
        return !other.free && other.modules == modules;
    });
    if (!kept && validates() && !valid(modules.words)) {
        return std::nullopt;
    }
    if ((both || (!kept && gives_uints())) && !modules.uints.empty() &&
        !valid_uints(modules.uints)) {
        return std::nullopt;
    }
    return modules;
}

/// The number of a checked file's modules, kept unless they already are, or 0, with fbe_error
/// saying why.
std::uint32_t keep(modules_t modules, const char* name) {
    shaders_t& shaders = all();
    // One no shader has, waiting for its frames to be done, is had again.
    const auto found = std::ranges::find_if(shaders.codes, [&modules](const kept_code_t& kept) {
        return !kept.free && kept.modules == modules;
    });
    if (found != shaders.codes.end()) {
        return static_cast<std::uint32_t>(found - shaders.codes.begin()) + 1;
    }
    if (shaders.free_codes.empty() && shaders.codes.size() >= most_codes) {
        fail("there are more different shaders than a pipeline's key can number");
        return 0;
    }
    std::string named = name != nullptr ? name : "a game's shader";
    // Room first, so nothing's taken from the free list unless it's kept.
    shaders.free_codes.reserve(shaders.free_codes.size() + 1);
    if (shaders.free_codes.empty()) {
        shaders.codes.emplace_back();
        shaders.free_codes.push_back(static_cast<std::uint32_t>(shaders.codes.size()));
    }
    const std::uint32_t code = shaders.free_codes.back();
    shaders.free_codes.pop_back();
    kept_code_t& kept = shaders.codes[code - 1];
    kept.modules = std::move(modules);
    kept.name = std::move(named);
    kept.pass = has_entry(kept.modules.words, pass_entries[1].name, pass_entries[1].model);
    kept.shader = {
        .name = kept.name,
        .code = kept.modules.words,
        .uints = kept.modules.uints,
        .needs_uints = !kept.pass,
        .check_uints = gives_uints() ? nullptr : &valid_uints,
    };
    kept.said_not_a_pass = false;
    kept.refused = false;
    kept.users = 0;
    kept.free = false;
    return code;
}

/// Frees a code no shader has, its pipelines and module with it, once the frames that could have
/// drawn with it are done, unless a shader's had it again by then.
void forget(std::uint32_t code) {
    const std::uint64_t release = ++all().codes[code - 1].released;
    const auto gone = [code, release] {
        shaders_t& shaders = all();
        kept_code_t& kept = shaders.codes[code - 1];
        if (kept.users != 0 || kept.free || kept.released != release) {
            return;
        }
        gpu::forget_pipelines_of(&kept.shader);
        kept.modules = {};
        kept.name = {};
        kept.shader = {};
        kept.free = true;
        shaders.free_codes.push_back(code);
    };
    if (gpu::device() != nullptr) {
        gpu::after_next_frame(gone);
    } else {
        gone();
    }
}

/// A shader has `code`, or has it no longer.
void use(std::uint32_t code) {
    ++all().codes[code - 1].users;
}

void stop_using(std::uint32_t code) {
    if (code != 0 && --all().codes[code - 1].users == 0) {
        forget(code);
    }
}

std::uint32_t any_code_of(std::uint64_t shader) {
    if (shader == 0) {
        return 0;
    }
    const auto slot = all().slots.find(shader);
    return slot ? all().kept[*slot].code : 0;
}

} // namespace

std::uint32_t code_of(std::uint64_t shader) {
    const std::uint32_t code = any_code_of(shader);
    return code != 0 && !all().codes[code - 1].pass ? code : 0;
}

std::uint32_t pass_code_of(std::uint64_t shader) {
    const std::uint32_t code = any_code_of(shader);
    return code != 0 && all().codes[code - 1].pass ? code : 0;
}

const gpu::shader_t* shader_of(std::uint32_t code) {
    return code != 0 && code <= all().codes.size() && !all().codes[code - 1].refused &&
                   !all().codes[code - 1].free
               ? &all().codes[code - 1].shader
               : nullptr;
}

std::string refusal(std::uint32_t code) {
    if (code == 0 || code > all().codes.size()) {
        return "";
    }
    const kept_code_t& kept = all().codes[code - 1];
    return kept.pass
               ? std::format("no pipeline could be made of {}, so the camera's pass is left out",
                             kept.name)
               : std::format("no pipeline could be made of {}, so what draws with it draws as "
                             "a material with no shader of its own does",
                             kept.name);
}

void refuse(std::uint32_t code) {
    if (code != 0 && code <= all().codes.size() && !all().codes[code - 1].refused) {
        all().codes[code - 1].refused = true;
        ++said;
        // NOLINTNEXTLINE(modernize-use-std-print): that allocates, and needs MinGW's libstdc++exp.
        std::fprintf(stderr, "fbengine: %s: %s\n", refusal(code).c_str(), fbe_error());
    }
}

void not_a_pass(std::uint32_t code) {
    if (code != 0 && code <= all().codes.size() && !all().codes[code - 1].said_not_a_pass) {
        all().codes[code - 1].said_not_a_pass = true;
        ++said;
        // NOLINTNEXTLINE(modernize-use-std-print): that allocates, and needs MinGW's libstdc++exp.
        std::fprintf(stderr,
                     "fbengine: %s is a camera's pass, and doesn't say FBE_PASS now, so it's left "
                     "out\n",
                     all().codes[code - 1].name.c_str());
    }
}

std::uint32_t times_said() {
    return said;
}

void release(std::uint64_t shader) {
    const auto slot = all().slots.find(shader);
    if (slot && --all().kept[*slot].references == 0) {
        all().slots.free(*slot);
        stop_using(all().kept[*slot].code);
    }
}

void retain(std::uint64_t shader) {
    const auto slot = all().slots.find(shader);
    if (slot) {
        ++all().kept[*slot].references;
    }
}

} // namespace fbe::shaders_own

using fbe::fail;
using fbe::scene::none;

namespace own = fbe::shaders_own;

extern "C" {

FBE_API const char* fbe_shader_stamp(void) {
    return FBE_SHADER_STAMP;
}

FBE_API bool fbe_shader_check(const uint8_t* bytes, int64_t size) try {
    return own::modules_of(bytes, size, true).has_value();
} catch (const std::bad_alloc&) {
    return fail("out of memory");
}

FBE_API uint64_t fbe_shader_create(const uint8_t* bytes, int64_t size, const char* name) try {
    auto modules = own::modules_of(bytes, size, false);
    if (!modules) {
        return 0;
    }
    const std::uint32_t code = own::keep(std::move(*modules), name);
    if (code == 0) {
        return 0;
    }
    own::shaders_t& shaders = own::all();
    // Its name, and a place for a new slot, first: a slot made with no place left the next one
    // made past the end of them, as a deque that allocates its first block as it's first added to,
    // libc++'s, did out of memory.
    std::string path = name != nullptr ? name : "";
    if (shaders.kept.size() <= shaders.slots.size()) {
        shaders.kept.emplace_back();
    }
    const std::uint32_t slot = shaders.slots.make();
    shaders.kept[slot] = { .references = 1, .code = code, .path = std::move(path) };
    own::use(code);
    return shaders.slots.handle(slot);
} catch (const std::bad_alloc&) {
    fail("out of memory");
    return 0;
}

FBE_API bool fbe_shader_retain(uint64_t shader) {
    const std::uint32_t slot = own::slot_of(shader);
    if (slot == none) {
        return false;
    }
    ++own::all().kept[slot].references;
    return true;
}

FBE_API bool fbe_shader_release(uint64_t shader) {
    if (own::slot_of(shader) == none) {
        return false;
    }
    own::release(shader);
    return true;
}

FBE_API bool fbe_shader_is_pass(uint64_t shader) {
    return fbe::shaders_own::pass_code_of(shader) != 0;
}

FBE_API const char* fbe_shader_path(uint64_t shader) {
    const std::uint32_t slot = own::slot_of(shader);
    return slot != none ? own::all().kept[slot].path.c_str() : "";
}

FBE_API bool fbe_shader_alive(uint64_t shader) {
    return own::all().slots.find(shader).has_value();
}

FBE_API bool fbe_shader_replace(uint64_t shader, const uint8_t* bytes, int64_t size,
                                const char* name) try {
    const std::uint32_t slot = own::slot_of(shader);
    if (slot == none) {
        return false;
    }
    auto modules = own::modules_of(bytes, size, false);
    if (!modules) {
        return false;
    }
    const std::uint32_t code = own::keep(std::move(*modules), name);
    if (code == 0) {
        return false;
    }
    // Its name first, so running out of memory leaves the shader as it was; and had first, so one
    // replaced by itself isn't let go of.
    std::string path = name != nullptr ? name : "";
    own::use(code);
    own::stop_using(std::exchange(own::all().kept[slot].code, code));
    own::all().kept[slot].path = std::move(path);
    return true;
} catch (const std::bad_alloc&) {
    return fail("out of memory");
}

FBE_API bool fbe_material_set_shader(uint64_t material, uint64_t shader) {
    const std::uint32_t found = fbe::scene::material_slot(material);
    if (found == none || (shader != 0 && own::slot_of(shader) == none)) {
        return false;
    }
    fbe::scene::material_t& drawn = fbe::scene::scene().materials[found];
    if (shader != 0) {
        own::retain(shader);
    }
    if (drawn.shader != 0) {
        own::release(drawn.shader);
    }
    drawn.shader = shader;
    return true;
}

FBE_API uint64_t fbe_material_shader(uint64_t material) {
    const std::uint32_t found = fbe::scene::material_slot(material);
    return found != none ? fbe::scene::scene().materials[found].shader : 0;
}

FBE_API bool fbe_material_set_parameter(uint64_t material, int32_t index, float x, float y, float z,
                                        float w) {
    const std::uint32_t found = fbe::scene::material_slot(material);
    if (found == none) {
        return false;
    }
    if (index < 0 || index >= FBE_MATERIAL_PARAMETERS) {
        return fail("a material's parameters are 0 to 7");
    }
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(w)) {
        return fail("a material's parameters are numbers");
    }
    const std::array<float, 4> value{ x, y, z, w };
    fbe::scene::scene().materials[found].parameters.at(static_cast<std::size_t>(index)) = value;
    return true;
}

FBE_API bool fbe_material_parameter(uint64_t material, int32_t index, float* values) {
    const std::uint32_t found = fbe::scene::material_slot(material);
    if (found == none) {
        return false;
    }
    if (index < 0 || index >= FBE_MATERIAL_PARAMETERS || values == nullptr) {
        return fail("a material's parameters are 0 to 7");
    }
    std::ranges::copy(
        fbe::scene::scene().materials[found].parameters.at(static_cast<std::size_t>(index)),
        values);
    return true;
}

} // extern "C"
