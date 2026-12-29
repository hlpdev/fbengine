// Graphics pipelines, their layout and shader modules, and the pipeline cache, which is read as the
// GPU starts and written at the Flip after new pipelines are made.

#include "gpu/pipeline.hpp"

#include "core/engine.hpp"
#include "fbengine.h"
#include "jobs/jobs.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <SDL3/SDL.h>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace {

using fbe::gpu::flag;

/// What fbe::gpu::refuse_pipelines_of said, for a test.
std::string refused_name;
VkSampleCountFlagBits refused_samples = VK_SAMPLE_COUNT_FLAG_BITS_MAX_ENUM;
std::uint32_t refused_count = 0;

struct hash_t {
    std::size_t operator()(const fbe::gpu::pipeline_desc_t& desc) const {
        std::size_t hash = std::hash<const void*>{}(desc.shader);
        const auto mix = [&hash](std::size_t value) {
            hash ^= value + 0x9e3779b97f4a7c15ULL + (hash << 6U) + (hash >> 2U);
        };
        mix(std::hash<std::string_view>{}(desc.vertex));
        mix(std::hash<std::string_view>{}(desc.fragment));
        mix(static_cast<std::size_t>(desc.color));
        mix(static_cast<std::size_t>(desc.depth));
        mix(static_cast<std::size_t>(desc.samples));
        mix(static_cast<std::size_t>(desc.topology));
        mix(static_cast<std::size_t>(desc.polygon));
        mix(static_cast<std::size_t>(desc.cull));
        mix(static_cast<std::size_t>(desc.front));
        mix(static_cast<std::size_t>(std::to_underlying(desc.blend)));
        mix(static_cast<std::size_t>(desc.depth_test) | (std::size_t{ desc.depth_write } << 1U));
        mix(static_cast<std::size_t>(desc.depth_compare));
        mix(static_cast<std::size_t>(desc.depth_clamp));
        for (std::uint32_t i = 0; i < desc.constant_count; ++i) {
            mix(static_cast<std::size_t>(desc.constants[i]));
        }
        return hash;
    }
};

VkPipelineLayout layout = VK_NULL_HANDLE;

/// The shader modules made, by shader, and the pipelines, by what they are; made as they're first
/// used, as making a map can throw.
std::unordered_map<const fbe::gpu::shader_t*, VkShaderModule>& modules() {
    static std::unordered_map<const fbe::gpu::shader_t*, VkShaderModule> made;
    return made;
}

std::unordered_map<fbe::gpu::pipeline_desc_t, VkPipeline, hash_t>& pipelines() {
    static std::unordered_map<fbe::gpu::pipeline_desc_t, VkPipeline, hash_t> made;
    return made;
}

/// A pipeline a worker's making, and what came of it, which the main thread takes once it's done.
struct making_t {
    fbe::job_t job = 0;
    VkPipeline made = VK_NULL_HANDLE;
    VkResult result = VK_SUCCESS;
};

/// The pipelines workers are making, or have made and no one's asked for yet: the main thread's.
std::unordered_map<fbe::gpu::pipeline_desc_t, std::shared_ptr<making_t>, hash_t>& making() {
    static std::unordered_map<fbe::gpu::pipeline_desc_t, std::shared_ptr<making_t>, hash_t> made;
    return made;
}

VkPipelineCache cache = VK_NULL_HANDLE;
/// Held by a look, one at a time, from asking the cache's data's size to taking it: a pipeline made
/// into the cache between makes the size wrong, and MoltenVK then writes none, and says so. While
/// one's held, `looking_now`, a pipeline made on any thread goes beside the cache; and a look waits
/// for those being made into it, which `making_into` counts, each counted before it looks at
/// `looking_now`, so either it sees the look or the look sees it. (Not a shared_mutex: MinGW's
/// asserts in try_lock_shared on winpthreads.)
std::mutex cache_lock;
std::atomic<bool> looking_now = false;
std::atomic<std::int32_t> making_into = 0;
/// The cache a pipeline is made into while a look holds the cache, so it never waits for one, which
/// the next save merges into the cache; VK_NULL_HANDLE for none. And how many were made into it,
/// and what's held while one is, or it's merged.
VkPipelineCache beside = VK_NULL_HANDLE;
std::atomic<std::int32_t> made_beside = 0;
std::mutex beside_lock;
std::string cache_path;
bool cache_path_set = false;
/// How many pipelines have been made since the GPU started, which forgetting a shader's doesn't
/// take back, and how many had when the cache's data was last looked at.
std::size_t made_count = 0;
std::size_t cached = 0;
/// The size and checksum of the cache's data as it was read or last written, which it's written
/// again only once it differs from; and how many bytes were read, and looks and writes made.
/// Only a look touches the size and checksum, and looks are one at a time.
std::size_t saved_size = 0;
std::uint64_t saved_sum = 0;
std::size_t loaded = 0;
std::atomic<std::int32_t> looks = 0;
std::atomic<std::int32_t> writes = 0;
/// Whether the last look was on the thread that asked for it, as only stopping's is.
std::atomic<bool> looked_here = false;
/// When the cache was last looked at, and how long it waits to be looked at again while the GPU
/// runs, written or not, so a game making pipelines as it loads looks once, not at every Flip.
std::uint64_t last_look = 0;
bool looked_yet = false;
std::uint64_t interval = 2'000'000'000;
/// set_pipeline_cache_between's.
std::function<void()> between_size_and_data;
/// The job looking at the cache's data, which a Flip leaves to a worker: a cache of tens of
/// megabytes takes tens of milliseconds to take from the driver and hash. 0 is none.
fbe::job_t looking = 0;

/// The first bytes of fbengine's pipeline cache files, and the version of what follows.
constexpr std::array<char, 8> magic{ 'F', 'B', 'E', 'P', 'I', 'P', 'E', '\0' };
constexpr std::uint32_t format_version = 1;
/// The header: magic, version, vendor, device, driver, the cache's UUID, size, and checksum.
constexpr std::size_t header_size =
    magic.size() + (4 * sizeof(std::uint32_t)) + VK_UUID_SIZE + (2 * sizeof(std::uint64_t));

/// FNV-1a's 64-bit hash, which says a file came back as it was written.
std::uint64_t checksum(std::span<const std::byte> data) {
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    for (const std::byte byte : data) {
        hash = (hash ^ std::to_integer<std::uint64_t>(byte)) * 0x100000001b3ULL;
    }
    return hash;
}

template <typename Value>
void put(std::vector<std::byte>& bytes, const Value& value) {
    const auto* from = reinterpret_cast<const std::byte*>(&value);
    bytes.insert(bytes.end(), from, from + sizeof(Value));
}

template <typename Value>
Value take(std::span<const std::byte> bytes, std::size_t& at) {
    Value value{};
    std::memcpy(&value, bytes.data() + at, sizeof(Value));
    at += sizeof(Value);
    return value;
}

/// The running executable's name, without its folder or extension, in UTF-8; "" if it can't be
/// found.
std::string program_name() {
    std::string executable;
#ifdef _WIN32
    std::wstring name(MAX_PATH, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    const int size = WideCharToMultiByte(CP_UTF8, 0, name.data(), static_cast<int>(length), nullptr,
                                         0, nullptr, nullptr);
    executable.resize(static_cast<std::size_t>(std::max(size, 0)));
    WideCharToMultiByte(CP_UTF8, 0, name.data(), static_cast<int>(length), executable.data(), size,
                        nullptr, nullptr);
#elifdef __APPLE__
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string name(size, '\0');
    if (_NSGetExecutablePath(name.data(), &size) == 0) {
        executable = name.c_str();
    }
#else
    std::error_code error;
    executable = std::filesystem::read_symlink("/proc/self/exe", error).string();
#endif
    const std::size_t slash = executable.find_last_of("/\\");
    std::string stem = slash == std::string::npos ? executable : executable.substr(slash + 1);
    const std::size_t dot = stem.rfind('.');
    if (dot != std::string::npos && dot > 0) {
        stem.resize(dot);
    }
    return stem;
}

/// The user's folder for caches: LOCALAPPDATA on Windows, ~/Library/Caches on macOS, and
/// XDG_CACHE_HOME or ~/.cache elsewhere; "" if the environment doesn't say.
std::string user_cache_folder() {
#ifdef _WIN32
    const char* local = SDL_getenv("LOCALAPPDATA");
    return local != nullptr ? local : "";
#else
    const char* home = SDL_getenv("HOME");
#ifdef __APPLE__
    return home != nullptr ? std::string(home) + "/Library/Caches" : "";
#else
    const char* xdg = SDL_getenv("XDG_CACHE_HOME");
    if (xdg != nullptr && *xdg != '\0') {
        return xdg;
    }
    return home != nullptr ? std::string(home) + "/.cache" : "";
#endif
#endif
}

const std::string& the_cache_path() {
    if (!cache_path_set) {
        cache_path = fbe::gpu::default_pipeline_cache();
        cache_path_set = true;
    }
    return cache_path;
}

std::vector<std::byte> read_file(const std::string& path) {
    std::size_t size = 0;
    void* data = SDL_LoadFile(path.c_str(), &size);
    if (data == nullptr) {
        return {};
    }
    std::vector<std::byte> bytes(size);
    std::memcpy(bytes.data(), data, size);
    SDL_free(data);
    return bytes;
}

/// Writes `bytes` to `path` whole or not at all, through a file beside it that takes its place.
bool write_file(const std::string& path, std::span<const std::byte> bytes) {
    const std::size_t slash = path.find_last_of("/\\");
    if (slash != std::string::npos && !SDL_CreateDirectory(path.substr(0, slash).c_str())) {
        return false;
    }
    const std::string partial = path + ".partial";
    return SDL_SaveFile(partial.c_str(), bytes.data(), bytes.size()) &&
           SDL_RenamePath(partial.c_str(), path.c_str());
}

VkShaderModule module_of(const fbe::gpu::device_t& gpu, const fbe::gpu::shader_t& shader) {
    const auto found = modules().find(&shader);
    if (found != modules().end()) {
        return found->second;
    }
    if (gpu.reads_uints && shader.needs_uints && shader.uints.empty()) {
        fbe::fail(std::format("the shader {} has no module for Intel's Windows driver, which "
                              "crashes compiling the one it has: cook it again",
                              shader.name));
        return VK_NULL_HANDLE;
    }
    const bool uints = gpu.reads_uints && !shader.uints.empty();
    if (uints && shader.check_uints != nullptr && !shader.check_uints(shader.uints)) {
        return VK_NULL_HANDLE;
    }
    const std::span<const std::uint32_t> code = uints ? shader.uints : shader.code;
    const VkShaderModuleCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = code.size_bytes(),
        .pCode = code.data(),
    };
    VkShaderModule module = VK_NULL_HANDLE;
    ++fbe::gpu::reached().pipelines;
    const VkResult result = vkCreateShaderModule(gpu.device, &info, nullptr, &module);
    if (result != VK_SUCCESS) {
        fbe::gpu::fail_vulkan(std::format("couldn't load the shader {}", shader.name), result);
        return VK_NULL_HANDLE;
    }
    modules().emplace(&shader, module);
    return module;
}

VkPipelineColorBlendAttachmentState blend_state(fbe::gpu::blend_t blend) {
    using fbe::gpu::blend_t;
    VkPipelineColorBlendAttachmentState state{
        .blendEnable = blend == blend_t::NONE ? VK_FALSE : VK_TRUE,
        .colorBlendOp = VK_BLEND_OP_ADD,
        .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask = flag<VkColorComponentFlags>(VK_COLOR_COMPONENT_R_BIT) |
                          flag<VkColorComponentFlags>(VK_COLOR_COMPONENT_G_BIT) |
                          flag<VkColorComponentFlags>(VK_COLOR_COMPONENT_B_BIT) |
                          flag<VkColorComponentFlags>(VK_COLOR_COMPONENT_A_BIT),
    };
    const auto factors = [&state](VkBlendFactor source, VkBlendFactor target,
                                  VkBlendFactor source_alpha, VkBlendFactor target_alpha) {
        state.srcColorBlendFactor = source;
        state.dstColorBlendFactor = target;
        state.srcAlphaBlendFactor = source_alpha;
        state.dstAlphaBlendFactor = target_alpha;
    };
    switch (blend) {
    case blend_t::NONE:
        break;
    case blend_t::ALPHA:
        factors(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
                VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
        break;
    case blend_t::PREMULTIPLIED:
        factors(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
                VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
        break;
    case blend_t::ADD:
        factors(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO,
                VK_BLEND_FACTOR_ONE);
        break;
    case blend_t::MULTIPLY:
        factors(VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ZERO,
                VK_BLEND_FACTOR_ONE);
        break;
    }
    return state;
}

/// Whether refuse_pipelines_of has a pipeline refused.
bool refused(const fbe::gpu::pipeline_desc_t& desc) {
    return !refused_name.empty() && desc.shader->name == refused_name &&
           (refused_samples == VK_SAMPLE_COUNT_FLAG_BITS_MAX_ENUM ||
            desc.samples == refused_samples);
}

/// Makes a pipeline of a module, on any thread: into the cache, or, while a look holds the cache,
/// into the one beside it.
VkResult create_pipeline(VkDevice device, VkPipelineLayout pipeline_layout, VkShaderModule module,
                         const fbe::gpu::pipeline_desc_t& desc, VkPipeline& made) {
    const std::string vertex(desc.vertex);
    const std::string fragment(desc.fragment);
    std::array<VkSpecializationMapEntry, 16> entries{};
    for (std::uint32_t i = 0; i < desc.constant_count; ++i) {
        entries[i] = {
            .constantID = i,
            .offset = i * static_cast<std::uint32_t>(sizeof(std::uint32_t)),
            .size = sizeof(std::uint32_t),
        };
    }
    const VkSpecializationInfo specialization{
        .mapEntryCount = desc.constant_count,
        .pMapEntries = entries.data(),
        .dataSize = desc.constant_count * sizeof(std::uint32_t),
        .pData = desc.constants.data(),
    };
    const VkSpecializationInfo* constants = desc.constant_count > 0 ? &specialization : nullptr;
    const std::array stages{
        VkPipelineShaderStageCreateInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = module,
            .pName = vertex.c_str(),
            .pSpecializationInfo = constants,
        },
        VkPipelineShaderStageCreateInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = module,
            .pName = fragment.c_str(),
            .pSpecializationInfo = constants,
        },
    };
    const VkPipelineVertexInputStateCreateInfo vertex_input{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
    };
    const VkPipelineInputAssemblyStateCreateInfo assembly{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = desc.topology,
    };
    const VkPipelineViewportStateCreateInfo viewport{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1,
    };
    const VkPipelineRasterizationStateCreateInfo rasterization{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .depthClampEnable = desc.depth_clamp ? VK_TRUE : VK_FALSE,
        .polygonMode = desc.polygon,
        .cullMode = desc.cull,
        .frontFace = desc.front,
        .lineWidth = 1.0F,
    };
    const VkPipelineMultisampleStateCreateInfo multisample{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = desc.samples,
    };
    const VkPipelineDepthStencilStateCreateInfo depth{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = desc.depth_test ? VK_TRUE : VK_FALSE,
        .depthWriteEnable = desc.depth_write ? VK_TRUE : VK_FALSE,
        .depthCompareOp = desc.depth_compare,
    };
    const VkPipelineColorBlendAttachmentState attachment = blend_state(desc.blend);
    const bool has_color = desc.color != VK_FORMAT_UNDEFINED;
    const VkPipelineColorBlendStateCreateInfo blending{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = has_color ? 1U : 0U,
        .pAttachments = &attachment,
    };
    const std::array dynamic_states{ VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    const VkPipelineDynamicStateCreateInfo dynamic{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = static_cast<std::uint32_t>(dynamic_states.size()),
        .pDynamicStates = dynamic_states.data(),
    };
    const VkPipelineRenderingCreateInfo rendering{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = has_color ? 1U : 0U,
        .pColorAttachmentFormats = &desc.color,
        .depthAttachmentFormat = desc.depth,
    };
    const VkGraphicsPipelineCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering,
        .stageCount = desc.fragment.empty() ? 1U : 2U,
        .pStages = stages.data(),
        .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &assembly,
        .pViewportState = &viewport,
        .pRasterizationState = &rasterization,
        .pMultisampleState = &multisample,
        .pDepthStencilState = &depth,
        .pColorBlendState = &blending,
        .pDynamicState = &dynamic,
        .layout = pipeline_layout,
    };
    ++making_into;
    if (!looking_now || cache == VK_NULL_HANDLE) {
        const VkResult result = vkCreateGraphicsPipelines(device, cache, 1, &info, nullptr, &made);
        --making_into;
        return result;
    }
    --making_into;
    const std::scoped_lock held_beside(beside_lock);
    const VkPipelineCacheCreateInfo empty{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
    };
    // One the driver won't make is none: the pipeline is made without a cache.
    if (beside == VK_NULL_HANDLE &&
        vkCreatePipelineCache(device, &empty, nullptr, &beside) != VK_SUCCESS) {
        beside = VK_NULL_HANDLE;
    }
    ++made_beside;
    return vkCreateGraphicsPipelines(device, beside, 1, &info, nullptr, &made);
}

/// What a pipeline's made of, made on the main thread: false, with fbe_error's why, if it can't be,
/// as refuse_pipelines_of has it.
bool parts_of(const fbe::gpu::device_t& gpu, const fbe::gpu::pipeline_desc_t& desc,
              VkPipelineLayout& pipeline_layout, VkShaderModule& module) {
    if (refused(desc)) {
        ++refused_count;
        return fbe::fail(std::format("couldn't make a pipeline of {}", desc.shader->name));
    }
    pipeline_layout = fbe::gpu::pipeline_layout();
    if (pipeline_layout == VK_NULL_HANDLE) {
        return false;
    }
    module = module_of(gpu, *desc.shader);
    return module != VK_NULL_HANDLE;
}

VkPipeline make_pipeline(const fbe::gpu::device_t& gpu, const fbe::gpu::pipeline_desc_t& desc) {
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkShaderModule module = VK_NULL_HANDLE;
    if (!parts_of(gpu, desc, pipeline_layout, module)) {
        return VK_NULL_HANDLE;
    }
    ++fbe::gpu::reached().pipelines;
    VkPipeline made = VK_NULL_HANDLE;
    const VkResult result = create_pipeline(gpu.device, pipeline_layout, module, desc, made);
    if (result != VK_SUCCESS) {
        fbe::gpu::fail_vulkan(std::format("couldn't make a pipeline of {}", desc.shader->name),
                              result);
        return VK_NULL_HANDLE;
    }
    return made;
}

/// Takes a pipeline a worker's making in among those made, waiting for it if it's not done yet:
/// VK_NULL_HANDLE, with fbe_error's why, if it couldn't be made.
/// Whether pipelines made at a draw are logged, and the lines logged since they were last taken,
/// and the text the last take gave.
bool logging = false;
std::string logged;
std::string taken;

/// A format's name, as Vulkan spells it without VK_FORMAT_; its number for one fbengine never
/// draws into.
std::string format_name(VkFormat format) {
    switch (format) {
    case VK_FORMAT_UNDEFINED:
        return "none";
    case VK_FORMAT_R8_UNORM:
        return "R8_UNORM";
    case VK_FORMAT_R8G8B8A8_UNORM:
        return "R8G8B8A8_UNORM";
    case VK_FORMAT_R8G8B8A8_SRGB:
        return "R8G8B8A8_SRGB";
    case VK_FORMAT_B8G8R8A8_UNORM:
        return "B8G8R8A8_UNORM";
    case VK_FORMAT_B8G8R8A8_SRGB:
        return "B8G8R8A8_SRGB";
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        return "A2B10G10R10_UNORM_PACK32";
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
        return "B10G11R11_UFLOAT_PACK32";
    case VK_FORMAT_R16_SFLOAT:
        return "R16_SFLOAT";
    case VK_FORMAT_R16G16_SFLOAT:
        return "R16G16_SFLOAT";
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        return "R16G16B16A16_SFLOAT";
    case VK_FORMAT_R32_SFLOAT:
        return "R32_SFLOAT";
    case VK_FORMAT_R32G32B32A32_SFLOAT:
        return "R32G32B32A32_SFLOAT";
    case VK_FORMAT_D16_UNORM:
        return "D16_UNORM";
    case VK_FORMAT_D32_SFLOAT:
        return "D32_SFLOAT";
    case VK_FORMAT_D24_UNORM_S8_UINT:
        return "D24_UNORM_S8_UINT";
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
        return "D32_SFLOAT_S8_UINT";
    default:
        return std::format("format {}", static_cast<std::int32_t>(format));
    }
}

std::string_view blend_name(fbe::gpu::blend_t blend) {
    switch (blend) {
    case fbe::gpu::blend_t::ALPHA:
        return "alpha";
    case fbe::gpu::blend_t::PREMULTIPLIED:
        return "premultiplied";
    case fbe::gpu::blend_t::ADD:
        return "add";
    case fbe::gpu::blend_t::MULTIPLY:
        return "multiply";
    default:
        return "none";
    }
}

std::string_view cull_name(VkCullModeFlags cull) {
    switch (cull) {
    case VK_CULL_MODE_NONE:
        return "none";
    case VK_CULL_MODE_FRONT_BIT:
        return "front";
    case VK_CULL_MODE_BACK_BIT:
        return "back";
    default:
        return "both";
    }
}

/// Logs, if it's asked for, a pipeline that a draw `waited` for, `spent` in all, as it was made
/// at the draw or as one started before wasn't done.
void log_drawn(const fbe::gpu::pipeline_desc_t& desc, bool started,
               std::chrono::steady_clock::duration spent) {
    if (!logging) {
        return;
    }
    const double milliseconds = std::chrono::duration<double, std::milli>(spent).count();
    std::string line = std::format("{:.1f} ms {}: shader {}", milliseconds,
                                   started ? "waiting for a pipeline compiling since before the "
                                             "draw"
                                           : "compiling a pipeline at a draw",
                                   desc.shader != nullptr ? desc.shader->name : "none");
    if (desc.vertex != "vertexMain" || desc.fragment != "fragmentMain") {
        line += std::format(" ({}, {})", desc.vertex, desc.fragment);
    }
    line += std::format(", color {}, depth {}, {} sample{}", format_name(desc.color),
                        format_name(desc.depth), static_cast<std::uint32_t>(desc.samples),
                        desc.samples == VK_SAMPLE_COUNT_1_BIT ? "" : "s");
    if (desc.topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST) {
        line += std::format(", topology {}", static_cast<std::int32_t>(desc.topology));
    }
    if (desc.polygon != VK_POLYGON_MODE_FILL) {
        line += ", wireframe";
    }
    line += std::format(", cull {}", cull_name(desc.cull));
    if (desc.cull != VK_CULL_MODE_NONE && desc.front != VK_FRONT_FACE_COUNTER_CLOCKWISE) {
        line += ", clockwise";
    }
    line += std::format(", blend {}", blend_name(desc.blend));
    if (desc.depth_test || desc.depth_write) {
        line += std::format(", depth {}{}{}", desc.depth_test ? "tested" : "",
                            desc.depth_test && desc.depth_write ? " and " : "",
                            desc.depth_write ? "written" : "");
    }
    if (desc.depth_clamp) {
        line += ", depth clamped";
    }
    if (desc.constant_count > 0) {
        line += ", constants";
        for (std::uint32_t index = 0; index < desc.constant_count; ++index) {
            line += std::format(" {}", desc.constants.at(index));
        }
    }
    logged += line;
    logged += '\n';
}

VkPipeline take_made(fbe::gpu::pipeline_desc_t desc) {
    const auto found = making().find(desc);
    const std::shared_ptr<making_t> job = found->second;
    making().erase(found);
    if (logging && !fbe::jobs().finished(job->job)) {
        const auto began = std::chrono::steady_clock::now();
        fbe::jobs().wait(job->job);
        log_drawn(desc, true, std::chrono::steady_clock::now() - began);
    }
    fbe::jobs().wait(job->job);
    if (job->result != VK_SUCCESS) {
        fbe::gpu::fail_vulkan(std::format("couldn't make a pipeline of {}", desc.shader->name),
                              job->result);
        return VK_NULL_HANDLE;
    }
    pipelines().emplace(desc, job->made);
    ++made_count;
    return job->made;
}

} // namespace

namespace fbe::gpu {

VkPipelineLayout pipeline_layout() {
    const device_t* gpu = device();
    if (layout != VK_NULL_HANDLE || gpu == nullptr) {
        return layout;
    }
    const VkPushConstantRange constants{
        .stageFlags = flag<VkShaderStageFlags>(VK_SHADER_STAGE_ALL),
        .size = push_constant_size,
    };
    VkDescriptorSetLayout bindless = bindless_layout();
    const VkPipelineLayoutCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &bindless,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &constants,
    };
    const VkResult result = vkCreatePipelineLayout(gpu->device, &info, nullptr, &layout);
    if (result != VK_SUCCESS) {
        layout = VK_NULL_HANDLE;
        fail_vulkan("couldn't make the pipelines' layout", result);
    }
    return layout;
}

void refuse_pipelines_of(std::string_view name, VkSampleCountFlagBits samples) {
    refused_name = name;
    refused_samples = samples;
    refused_count = 0;
}

std::uint32_t pipelines_refused() {
    return refused_count;
}

VkPipeline pipeline(const pipeline_desc_t& desc) {
    const auto found = pipelines().find(desc);
    if (found != pipelines().end()) {
        return found->second;
    }
    if (making().contains(desc)) {
        return take_made(desc);
    }
    const device_t* gpu = device();
    if (gpu == nullptr) {
        fail("the GPU hasn't started");
        return VK_NULL_HANDLE;
    }
    const auto began = std::chrono::steady_clock::now();
    VkPipeline made = make_pipeline(*gpu, desc);
    if (made != VK_NULL_HANDLE) {
        pipelines().emplace(desc, made);
        ++made_count;
        log_drawn(desc, false, std::chrono::steady_clock::now() - began);
    }
    return made;
}

bool start_pipeline(const pipeline_desc_t& desc) {
    if (pipelines().contains(desc) || making().contains(desc)) {
        return true;
    }
    const device_t* gpu = device();
    if (gpu == nullptr) {
        return fail("the GPU hasn't started");
    }
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkShaderModule module = VK_NULL_HANDLE;
    // One refused is refused as it's asked for.
    if (refused(desc) || !parts_of(*gpu, desc, pipeline_layout, module)) {
        return false;
    }
    ++reached().pipelines;
    auto job = std::make_shared<making_t>();
    // The shader outlives it: forgetting a shader's pipelines, and stopping, wait for it first.
    job->job = jobs().run([device = gpu->device, pipeline_layout, module, desc, job] {
        job->result = create_pipeline(device, pipeline_layout, module, desc, job->made);
    });
    making().emplace(desc, std::move(job));
    return true;
}

void after_pipelines_made(work_t work) {
    std::vector<job_t> after;
    after.reserve(making().size());
    for (const auto& [desc, job] : making()) {
        if (!jobs().finished(job->job)) {
            after.push_back(job->job);
        }
    }
    jobs().run(std::move(work), after);
}

std::size_t pipelines_making() {
    return making().size();
}

void take_pipelines_made() {
    std::vector<pipeline_desc_t> done;
    for (const auto& [desc, job] : making()) {
        if (jobs().finished(job->job)) {
            done.push_back(desc);
        }
    }
    for (const pipeline_desc_t& desc : done) {
        // One that couldn't be made is made again as it's asked for, which says why.
        static_cast<void>(take_made(desc));
    }
}

void forget_pipelines_of(const shader_t* shader) {
    const device_t* gpu = device();
    if (gpu == nullptr) {
        return;
    }
    // Those being made of it first, as they're made of its module.
    std::vector<pipeline_desc_t> its;
    for (const auto& [desc, job] : making()) {
        if (desc.shader == shader) {
            its.push_back(desc);
        }
    }
    for (const pipeline_desc_t& desc : its) {
        static_cast<void>(take_made(desc));
    }
    std::erase_if(pipelines(), [gpu, shader](const auto& made) {
        if (made.first.shader != shader) {
            return false;
        }
        vkDestroyPipeline(gpu->device, made.second, nullptr);
        return true;
    });
    const auto module = modules().find(shader);
    if (module != modules().end()) {
        vkDestroyShaderModule(gpu->device, module->second, nullptr);
        modules().erase(module);
    }
}

std::vector<std::byte> pipeline_cache_from(const std::string& path,
                                           const VkPhysicalDeviceProperties& properties) {
    return path.empty() ? std::vector<std::byte>{}
                        : unpack_pipeline_cache(read_file(path), properties);
}

void start_pipeline_cache() {
    const device_t* gpu = device();
    const std::vector<std::byte> data = pipeline_cache_from(the_cache_path(), gpu->properties);
    loaded = data.size();
    saved_size = data.size();
    saved_sum = checksum(data);
    looked_yet = false;
    const VkPipelineCacheCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
        .initialDataSize = data.size(),
        .pInitialData = data.data(),
    };
    // A cache the driver won't take is no cache: pipelines are made without one.
    if (vkCreatePipelineCache(gpu->device, &info, nullptr, &cache) != VK_SUCCESS) {
        cache = VK_NULL_HANDLE;
    }
    cached = made_count;
}

namespace {

/// The cache's data, taken as no pipeline's made into it; empty if the driver won't give it. Any
/// thread's.
std::vector<std::byte> cache_data(VkDevice device, VkPipelineCache from) {
    const std::scoped_lock held(cache_lock);
    looking_now = true;
    while (making_into > 0) {
        std::this_thread::yield();
    }
    std::size_t size = 0;
    std::vector<std::byte> data;
    try {
        if (vkGetPipelineCacheData(device, from, &size, nullptr) == VK_SUCCESS) {
            if (between_size_and_data) {
                between_size_and_data();
            }
            data.resize(size);
            if (vkGetPipelineCacheData(device, from, &size, data.data()) == VK_SUCCESS) {
                data.resize(size);
            } else {
                data.clear();
            }
        }
    } catch (...) {
        looking_now = false;
        throw;
    }
    looking_now = false;
    return data;
}

/// Merges the pipelines made beside the cache into it, as no look runs.
void merge_beside(VkDevice device) {
    const std::scoped_lock held(beside_lock);
    if (beside == VK_NULL_HANDLE) {
        return;
    }
    // Merged or not, they were made; a cache that won't take them is only slower next time.
    static_cast<void>(vkMergePipelineCaches(device, cache, 1, &beside));
    vkDestroyPipelineCache(device, beside, nullptr);
    beside = VK_NULL_HANDLE;
}

} // namespace

std::vector<std::byte> pipeline_cache_data() {
    const device_t* gpu = device();
    if (gpu == nullptr || cache == VK_NULL_HANDLE) {
        return {};
    }
    return cache_data(gpu->device, cache);
}

void save_pipeline_cache(bool now) {
    // What workers have made is counted as made, so the cache's looked at for it.
    take_pipelines_made();
    // One look at a time: a Flip leaves one still running be, and stopping waits for it.
    if (looking != 0) {
        if (!now && !jobs().finished(looking)) {
            return;
        }
        wait_for_pipeline_cache();
    }
    const device_t* gpu = device();
    if (gpu == nullptr || cache == VK_NULL_HANDLE) {
        return;
    }
    merge_beside(gpu->device);
    if (made_count == cached) {
        return;
    }
    const std::uint64_t time = SDL_GetTicksNS();
    if (!now && looked_yet && time - last_look < interval) {
        return;
    }
    cached = made_count;
    last_look = time;
    looked_yet = true;
    std::string path = the_cache_path();
    if (path.empty()) {
        return;
    }
    // The device and cache last until stopping, which waits for the look first.
    auto look = [device = gpu->device, held = cache, properties = gpu->properties,
                 path = std::move(path), asker = std::this_thread::get_id()] {
        looked_here = std::this_thread::get_id() == asker;
        ++looks;
        const std::vector<std::byte> data = cache_data(device, held);
        if (data.empty()) {
            return;
        }
        const std::uint64_t sum = checksum(data);
        if (data.size() == saved_size && sum == saved_sum) {
            return;
        }
        // A cache that can't be written is only slower next time.
        if (write_file(path, pack_pipeline_cache(data, properties))) {
            saved_size = data.size();
            saved_sum = sum;
            ++writes;
        }
    };
    if (now) {
        look();
    } else {
        looking = jobs().run(std::move(look));
    }
}

void wait_for_pipeline_cache() {
    if (looking != 0) {
        jobs().wait(looking);
        looking = 0;
    }
}

bool pipeline_cache_pending() {
    return made_count != cached;
}

std::size_t pipeline_cache_loaded() {
    return loaded;
}

std::int32_t pipeline_cache_writes() {
    return writes;
}

std::int32_t pipeline_cache_looks() {
    return looks;
}

bool pipeline_cache_looked_here() {
    return looked_here;
}

void set_pipeline_cache_between(std::function<void()> between) {
    between_size_and_data = std::move(between);
}

std::int32_t pipelines_made_beside() {
    return made_beside;
}

void set_pipeline_cache_interval(double seconds) {
    interval = static_cast<std::uint64_t>(seconds * 1e9);
}

void stop_pipelines() {
    const device_t* gpu = device();
    // Those being made first, which stopping can't leave to make into what's gone.
    while (!making().empty()) {
        static_cast<void>(take_made(making().begin()->first));
    }
    save_pipeline_cache(true);
    for (const auto& [desc, made] : pipelines()) {
        vkDestroyPipeline(gpu->device, made, nullptr);
    }
    for (const auto& [shader, module] : modules()) {
        vkDestroyShaderModule(gpu->device, module, nullptr);
    }
    pipelines().clear();
    modules().clear();
    vkDestroyPipelineLayout(gpu->device, layout, nullptr);
    vkDestroyPipelineCache(gpu->device, cache, nullptr);
    layout = VK_NULL_HANDLE;
    cache = VK_NULL_HANDLE;
    cached = 0;
    made_count = 0;
}

std::vector<std::byte> pack_pipeline_cache(std::span<const std::byte> data,
                                           const VkPhysicalDeviceProperties& properties) {
    std::vector<std::byte> bytes;
    bytes.reserve(header_size + data.size());
    put(bytes, magic);
    put(bytes, format_version);
    put(bytes, properties.vendorID);
    put(bytes, properties.deviceID);
    put(bytes, properties.driverVersion);
    put(bytes, properties.pipelineCacheUUID);
    put(bytes, static_cast<std::uint64_t>(data.size()));
    put(bytes, checksum(data));
    bytes.insert(bytes.end(), data.begin(), data.end());
    return bytes;
}

std::vector<std::byte> unpack_pipeline_cache(std::span<const std::byte> file,
                                             const VkPhysicalDeviceProperties& properties) {
    if (file.size() < header_size) {
        return {};
    }
    std::size_t at = 0;
    const auto found_magic = take<std::array<char, 8>>(file, at);
    const auto version = take<std::uint32_t>(file, at);
    const auto vendor = take<std::uint32_t>(file, at);
    const auto device = take<std::uint32_t>(file, at);
    const auto driver = take<std::uint32_t>(file, at);
    const auto uuid = take<std::array<std::uint8_t, VK_UUID_SIZE>>(file, at);
    const auto size = take<std::uint64_t>(file, at);
    const auto sum = take<std::uint64_t>(file, at);
    const std::span<const std::byte> data = file.subspan(at);
    if (found_magic != magic || version != format_version || vendor != properties.vendorID ||
        device != properties.deviceID || driver != properties.driverVersion ||
        std::memcmp(uuid.data(), static_cast<const void*>(properties.pipelineCacheUUID),
                    VK_UUID_SIZE) != 0 ||
        size != data.size() || sum != checksum(data)) {
        return {};
    }
    return { data.begin(), data.end() };
}

std::string default_pipeline_cache() {
    const std::string folder = user_cache_folder();
    const std::string program = program_name();
    if (folder.empty() || program.empty()) {
        return "";
    }
    return std::format("{}/fbengine/{}/pipelines.bin", folder, program);
}

} // namespace fbe::gpu

extern "C" {

FBE_API void fbe_gpu_set_pipeline_cache(const char* path) {
    cache_path = path != nullptr ? path : "";
    cache_path_set = true;
}

FBE_API const char* fbe_gpu_pipeline_cache(void) {
    return the_cache_path().c_str();
}

FBE_API int32_t fbe_gpu_pipelines(void) {
    return static_cast<std::int32_t>(pipelines().size());
}

FBE_API void fbe_gpu_set_pipeline_log(bool on) {
    logging = on;
    if (!on) {
        logged.clear();
    }
}

FBE_API bool fbe_gpu_pipeline_log(void) {
    return logging;
}

FBE_API const char* fbe_gpu_take_pipeline_log(void) {
    taken = std::move(logged);
    logged.clear();
    return taken.c_str();
}

} // extern "C"
