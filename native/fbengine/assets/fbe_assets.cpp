// The C API over the engine's loads: each a job, and its hand-over, which marks it done and gives
// the FB side its handle as the ticket. What allocates says it couldn't as a failure, never by
// throwing through extern "C".

#include "assets/loads.hpp"
#include "assets/shared.hpp"
#include "core/engine.hpp"
#include "fbengine.h"
#include "jobs/jobs.hpp"
#include "texture/texture.hpp"
#include "vfs/vfs.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// clang-format off: psapi.h needs windows.h first.
#include <windows.h>
#include <psapi.h>
// clang-format on
#elifdef __APPLE__
#include <mach/mach.h>
#include <malloc/malloc.h>
#else
#include <unistd.h>
#endif

#include <array>
#include <atomic>
#include <cstdio>
#include <exception>
#include <format>
#include <limits>
#include <memory>
#include <utility>

namespace {

namespace assets = fbe::assets;

int32_t failure_of(fbe::vfs::failure_t failure) {
    switch (failure) {
    case fbe::vfs::failure_t::NOT_FOUND:
        return FBE_ASSETS_NOT_FOUND;
    case fbe::vfs::failure_t::IS_A_FOLDER:
        return FBE_ASSETS_IS_A_FOLDER;
    case fbe::vfs::failure_t::NOT_A_FOLDER:
        return FBE_ASSETS_NOT_A_FOLDER;
    case fbe::vfs::failure_t::INVALID_PATH:
        return FBE_ASSETS_INVALID_PATH;
    case fbe::vfs::failure_t::INVALID_DATA:
        return FBE_ASSETS_INVALID_DATA;
    case fbe::vfs::failure_t::OTHER:
        break;
    }
    return FBE_ASSETS_OTHER;
}

// Whether loads read a game's source, as fbe_assets_set_source says.
std::atomic<bool> from_source = false;

// What reads models' URIs, as fbe_assets_set_uri_resolver says.
std::atomic<assets::uri_resolver_t> uri_resolver = nullptr;

// How the last load that gave 0 failed.
thread_local int32_t load_failure = FBE_ASSETS_OTHER;

// What `work` gives, or `failed`, with fbe_error saying so, for want of memory.
template <typename T, typename Work>
T guarded(T failed, Work work) {
    try {
        return work();
    } catch (const std::exception&) {
        load_failure = FBE_ASSETS_OTHER;
        fbe::fail("there isn't the memory for it");
        return failed;
    }
}

// A new load of `path` as `kind`, or none, with fbe_error saying why, which reads the mounts there
// are now.
std::shared_ptr<assets::load_t> made(int32_t kind, const char* path, bool linear, bool settings) {
    if (kind < FBE_ASSETS_BYTES || kind > FBE_ASSETS_MODEL) {
        load_failure = FBE_ASSETS_OTHER;
        fbe::fail(std::format("a load's kind is FBE_ASSETS_BYTES, IMAGE, or MODEL, not {}", kind));
        return nullptr;
    }
    fbe::vfs::result_t<fbe::vfs::path_t> parsed = fbe::vfs::parse(path);
    if (!parsed) {
        load_failure = FBE_ASSETS_INVALID_PATH;
        fbe::fail(parsed.error().message);
        return nullptr;
    }
    auto load = std::make_shared<assets::load_t>();
    load->kind = static_cast<assets::load_kind_t>(kind);
    load->path = std::move(*parsed);
    load->options.linear = linear;
    load->options.settings = settings;
    load->options.source = from_source;
    load->options.resolve = uri_resolver;
    load->options.transcode = fbe::texture::device_transcode();
    load->files = fbe::vfs::files().view();
    return load;
}

// The load a handle is, if it's done and loaded as `kind`.
const assets::load_t* loaded(uint64_t handle, assets::load_kind_t kind) {
    const assets::load_t* load = assets::loads().get(handle);
    return load != nullptr && load->done && !load->error && load->kind == kind ? load : nullptr;
}

// Starts `load` on the workers, and gives its handle, or 0 for one that failed to be made.
uint64_t on_the_workers(std::shared_ptr<assets::load_t> load) {
    if (load == nullptr) {
        return 0;
    }
    const uint64_t handle = assets::loads().add(load);
    fbe::jobs_t& jobs = fbe::jobs();
    assets::load_t& started = *load;
    try {
        started.job = jobs.run([&jobs, load = std::move(load), handle] mutable {
            assets::run_load(*load, &jobs);
            // A load freed meanwhile is done all the same, and its ticket goes to no one.
            jobs.to_main([load = std::move(load), handle] {
                load->done = true;
                fbe::hand_to_fb(handle);
            });
        });
    } catch (const std::exception&) {
        assets::loads().remove(handle);
        throw;
    }
    return handle;
}

} // namespace

extern "C" {

FBE_API uint64_t fbe_assets_load(int32_t kind, const char* path, bool linear, bool settings) {
    return guarded<uint64_t>(0, [&] -> uint64_t {
        const std::shared_ptr<assets::load_t> load = made(kind, path, linear, settings);
        if (load == nullptr) {
            return 0;
        }
        assets::run_load(*load, &fbe::jobs());
        load->done = true;
        return assets::loads().add(load);
    });
}

FBE_API uint64_t fbe_assets_load_async(int32_t kind, const char* path, bool linear, bool settings) {
    return guarded<uint64_t>(
        0, [&] -> uint64_t { return on_the_workers(made(kind, path, linear, settings)); });
}

FBE_API void fbe_assets_set_source(bool source) {
    from_source = source;
}

FBE_API void fbe_assets_set_uri_resolver(fbe_assets_uri_resolver_t resolve) {
    uri_resolver = resolve;
}

FBE_API uint64_t fbe_assets_read_async(const char* path) {
    return guarded<uint64_t>(0, [&] -> uint64_t {
        std::shared_ptr<assets::load_t> load = made(FBE_ASSETS_BYTES, path, false, false);
        if (load != nullptr) {
            load->options.most = std::numeric_limits<int32_t>::max();
        }
        return on_the_workers(std::move(load));
    });
}

FBE_API int32_t fbe_assets_load_failure(void) {
    return load_failure;
}

FBE_API bool fbe_assets_done(uint64_t load) {
    const assets::load_t* found = assets::loads().get(load);
    return found != nullptr && found->done;
}

FBE_API float fbe_assets_progress(uint64_t load) {
    const assets::load_t* found = assets::loads().get(load);
    return found != nullptr ? found->progress.load() : -1;
}

FBE_API bool fbe_assets_failed(uint64_t load) {
    const assets::load_t* found = assets::loads().get(load);
    return found != nullptr && found->done && found->error;
}

FBE_API int32_t fbe_assets_failure(uint64_t load) {
    const assets::load_t* found = assets::loads().get(load);
    return found != nullptr && found->done && found->error ? failure_of(found->error->failure) : -1;
}

FBE_API const char* fbe_assets_error(uint64_t load) {
    const assets::load_t* found = assets::loads().get(load);
    return found != nullptr && found->done && found->error ? found->error->message.c_str() : "";
}

FBE_API const char* fbe_assets_path(uint64_t load) {
    static thread_local std::string path;
    return guarded<const char*>("", [&] {
        const assets::load_t* found = assets::loads().get(load);
        path = found != nullptr ? found->path.key() : "";
        return path.c_str();
    });
}

FBE_API bool fbe_assets_has_settings(uint64_t load) {
    const assets::load_t* found = assets::loads().get(load);
    return found != nullptr && found->done &&
           (found->settings.has_value() || found->settings_error.has_value());
}

FBE_API const char* fbe_assets_settings(uint64_t load) {
    const assets::load_t* found = assets::loads().get(load);
    return found != nullptr && found->done && found->settings ? found->settings->c_str() : "";
}

FBE_API int32_t fbe_assets_settings_failure(uint64_t load) {
    const assets::load_t* found = assets::loads().get(load);
    return found != nullptr && found->done && found->settings_error
               ? failure_of(found->settings_error->failure)
               : -1;
}

FBE_API const char* fbe_assets_settings_error(uint64_t load) {
    const assets::load_t* found = assets::loads().get(load);
    return found != nullptr && found->done && found->settings_error
               ? found->settings_error->message.c_str()
               : "";
}

FBE_API int32_t fbe_assets_reads(uint64_t load) {
    const assets::load_t* found = assets::loads().get(load);
    return found != nullptr && found->done ? static_cast<int32_t>(found->reads.size()) : -1;
}

FBE_API const char* fbe_assets_read(uint64_t load, int32_t index) {
    const assets::load_t* found = assets::loads().get(load);
    if (found == nullptr || !found->done || index < 0 ||
        std::cmp_greater_equal(index, found->reads.size())) {
        return "";
    }
    return found->reads[static_cast<std::size_t>(index)].c_str();
}

FBE_API int32_t fbe_assets_stamps(uint64_t load) {
    const assets::load_t* found = assets::loads().get(load);
    return found != nullptr && found->done ? static_cast<int32_t>(found->stamps.size()) : -1;
}

FBE_API const char* fbe_assets_stamp(uint64_t load, int32_t index, int64_t* size,
                                     int64_t* written) {
    const assets::load_t* found = assets::loads().get(load);
    if (found == nullptr || !found->done || index < 0 || size == nullptr || written == nullptr ||
        std::cmp_greater_equal(index, found->stamps.size())) {
        return "";
    }
    const auto& [path, stamp] = found->stamps[static_cast<std::size_t>(index)];
    *size = static_cast<int64_t>(stamp.size);
    *written = stamp.written;
    return path.c_str();
}

FBE_API bool fbe_assets_wait(uint64_t load) {
    return guarded(false, [&] {
        const assets::load_t* found = assets::loads().get(load);
        if (found == nullptr) {
            return false;
        }
        if (!found->done) {
            fbe::jobs().wait(found->job);
            // Its work for the main thread is queued now, and marks it done.
            fbe::hand_over_jobs();
        }
        return true;
    });
}

FBE_API bool fbe_assets_free(uint64_t load) {
    return assets::loads().remove(load);
}

FBE_API int64_t fbe_assets_count(void) {
    return static_cast<int64_t>(assets::loads().count());
}

FBE_API int64_t fbe_assets_shared_count(void) {
    return static_cast<int64_t>(assets::shared_count());
}

FBE_API int64_t fbe_assets_heap_blocks(void) {
#ifdef _WIN32
    std::array<HANDLE, 256> heaps{};
    const DWORD count = GetProcessHeaps(static_cast<DWORD>(heaps.size()), heaps.data());
    if (count == 0 || count > heaps.size()) {
        return -1;
    }
    int64_t blocks = 0;
    for (DWORD at = 0; at < count; ++at) {
        if (HeapLock(heaps[at]) == 0) {
            continue;
        }
        PROCESS_HEAP_ENTRY entry{};
        while (HeapWalk(heaps[at], &entry) != 0) {
            if ((entry.wFlags & PROCESS_HEAP_ENTRY_BUSY) != 0) {
                ++blocks;
            }
        }
        HeapUnlock(heaps[at]);
    }
    return blocks;
#elifdef __APPLE__
    // Each zone's blocks in use, walked, as `heap` counts them: a zone's own count of them,
    // malloc_zone_statistics', goes up with what's freed and kept for the next of its size.
    vm_address_t* zones = nullptr;
    unsigned count = 0;
    if (malloc_get_all_zones(mach_task_self(), nullptr, &zones, &count) != KERN_SUCCESS) {
        return -1;
    }
    int64_t blocks = 0;
    for (unsigned at = 0; at < count; ++at) {
        auto* zone = reinterpret_cast<malloc_zone_t*>(zones[at]);
        if (zone == nullptr || zone->introspect == nullptr ||
            zone->introspect->enumerator == nullptr) {
            continue;
        }
        zone->introspect->force_lock(zone);
        zone->introspect->enumerator(
            mach_task_self(), &blocks, MALLOC_PTR_IN_USE_RANGE_TYPE, zones[at], nullptr,
            [](task_t, void* counted, unsigned, vm_range_t*, unsigned ranges) {
                *static_cast<int64_t*>(counted) += ranges;
            });
        zone->introspect->force_unlock(zone);
    }
    return blocks;
#else
    return -1;
#endif
}

FBE_API int64_t fbe_assets_resident_bytes(void) {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(),
                                reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                sizeof(counters)) == 0) {
        return 0;
    }
    return static_cast<int64_t>(counters.PrivateUsage);
#elifdef __APPLE__
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info),
                  &count) != KERN_SUCCESS) {
        return 0;
    }
    return static_cast<int64_t>(info.resident_size);
#else
    // Its pages in all, then those resident, by C's stdio, as a DLL here has no iostreams.
    std::FILE* statm = std::fopen("/proc/self/statm", "r");
    if (statm == nullptr) {
        return 0;
    }
    unsigned long all = 0;
    unsigned long resident = 0;
    // NOLINTNEXTLINE(cert-err34-c): what it read is checked by how many it read.
    const int read = std::fscanf(statm, "%lu %lu", &all, &resident);
    std::fclose(statm);
    return read == 2 ? static_cast<int64_t>(resident) * sysconf(_SC_PAGESIZE) : 0;
#endif
}

FBE_API bool fbe_assets_address_sanitized(void) {
#ifdef __SANITIZE_ADDRESS__
    return true;
#elifdef __has_feature
#if __has_feature(address_sanitizer)
    return true;
#else
    return false;
#endif
#else
    return false;
#endif
}

FBE_API int64_t fbe_assets_size(uint64_t load) {
    const assets::load_t* found = loaded(load, assets::load_kind_t::BYTES);
    return found != nullptr ? static_cast<int64_t>(found->bytes.size()) : -1;
}

FBE_API const uint8_t* fbe_assets_bytes(uint64_t load) {
    const assets::load_t* found = loaded(load, assets::load_kind_t::BYTES);
    return found != nullptr ? found->bytes.data() : nullptr;
}

FBE_API bool fbe_assets_image(uint64_t load, fbe_image_info_t* info) {
    const assets::load_t* found = loaded(load, assets::load_kind_t::IMAGE);
    if (found == nullptr) {
        return false;
    }
    const assets::image_t& image = found->image;
    *info = {
        .format = image.format,
        .width = image.width,
        .height = image.height,
        .depth = image.depth,
        .layers = image.layers,
        .faces = image.faces,
        .levels = static_cast<uint32_t>(image.levels.size()),
    };
    return true;
}

FBE_API bool fbe_assets_model(uint64_t load, fbe_model_info_t* info) {
    const assets::load_t* found = loaded(load, assets::load_kind_t::MODEL);
    if (found == nullptr) {
        return false;
    }
    const assets::model_t& model = found->model;
    int32_t primitives = 0;
    for (const assets::mesh_t& mesh : model.meshes) {
        primitives += static_cast<int32_t>(mesh.primitives.size());
    }
    *info = {
        .meshes = static_cast<int32_t>(model.meshes.size()),
        .primitives = primitives,
        .materials = static_cast<int32_t>(model.materials.size()),
        .images = static_cast<int32_t>(model.images.size()),
        .nodes = static_cast<int32_t>(model.nodes.size()),
        .scenes = static_cast<int32_t>(model.scenes.size()),
        .skins = static_cast<int32_t>(model.skins.size()),
        .clips = static_cast<int32_t>(model.clips.size()),
        .cameras = static_cast<int32_t>(model.cameras.size()),
        .lights = static_cast<int32_t>(model.lights.size()),
    };
    return true;
}

} // extern "C"
