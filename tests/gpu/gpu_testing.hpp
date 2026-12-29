#pragma once

// What the GPU's C++ tests share: calls required to work, environment variables, and stopping the
// GPU at a test's end, which has to leave nothing behind.

#include <catch2/catch_test_macros.hpp>
#include <cstdlib>
#include <fbengine.h>
#include <filesystem>
#include <gpu/vulkan.hpp>
#include <SDL3/SDL_stdinc.h>
#include <string>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace fbe::tests {

/// Requires a call that can fail to have worked, saying fbe_error's why if it didn't.
inline void require(bool worked) {
    INFO(fbe_error());
    REQUIRE(worked);
}

/// Flips with nothing drawn, the GPU done with what was, till what the frames left and staging kept
/// for a few Flips is freed.
inline void flip_till_freed() {
    fbe_frame_flip(false);
    fbe::gpu::wait_idle(fbe::gpu::device()->device);
    for (int frame = 0; frame < 8; ++frame) {
        fbe_frame_flip(false);
    }
}

/// Sets an environment variable, as the loader and SDL read them, before they start.
inline void set_variable(const char* name, const char* value) {
#ifdef _WIN32
    REQUIRE(_putenv_s(name, value) == 0);
#else
    REQUIRE(setenv(name, value, 1) == 0);
#endif
}

/// The modules made for Intel's Windows driver, on whatever GPU starts while it lives, as
/// FBE_INTEL_SHADERS=1 has it, and as it was from its end.
class intel_shaders_t {
public:
    intel_shaders_t() {
        set_variable("FBE_INTEL_SHADERS", "1");
    }
    intel_shaders_t(const intel_shaders_t&) = delete;
    intel_shaders_t& operator=(const intel_shaders_t&) = delete;
    intel_shaders_t(intel_shaders_t&&) = delete;
    intel_shaders_t& operator=(intel_shaders_t&&) = delete;
    ~intel_shaders_t() {
        set_variable("FBE_INTEL_SHADERS", m_before.c_str());
    }

private:
    static std::string set_before() {
        const char* before = SDL_getenv_unsafe("FBE_INTEL_SHADERS");
        return before != nullptr ? before : "0";
    }
    std::string m_before = set_before();
};

/// A file of the test's, gone as it's asked for: in the build's test-scratch folder,
/// FBENGINE_TEST_SCRATCH, in one of this process's own, so two runs at once, of one build or
/// several, never share one.
inline std::filesystem::path scratch(const std::string& name) {
#ifdef _WIN32
    const int process = _getpid();
#else
    const int process = getpid();
#endif
    const std::filesystem::path path =
        std::filesystem::path(FBENGINE_TEST_SCRATCH) / std::to_string(process) / name;
    std::filesystem::remove(path);
    return path;
}

/// Stops the GPU, which has to free everything it made: the validation layers find no error
/// (destroying a device with something of it left is one), and VMA has nothing left; and forgets
/// the starts a simulated loss has still to fail, so none fails in a later test.
inline void stop_gpu() {
    fbe_gpu_stop();
    fbe::gpu::forget_failing_starts();
    CHECK(!fbe_gpu_started());
    CHECK(fbe_gpu_validation_errors() == 0);
    CHECK(fbe::gpu::allocations_left() == 0);
}

} // namespace fbe::tests
