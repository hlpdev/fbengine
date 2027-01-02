cmake_minimum_required(VERSION 3.28)

# The oldest macOS the DLLs run on, which is the oldest fb's programs do: the C++ library's
# std::format needs 13.3. tools/check-exports.sh checks each DLL is for it.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
  set(CMAKE_OSX_DEPLOYMENT_TARGET 13.3 CACHE STRING "The oldest macOS the DLLs run on")
endif()

# fbengine's version is its packages', which are released together: the fbengine package's
# project.toml says it, and the others' say the same. A prerelease, as 1.0.0-rc.1, is the whole of
# FBENGINE_VERSION, which the DLLs and tests say; CMake's project version takes its numbers alone.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/packages/fbengine/project.toml" fbengine_version_line
     REGEX "^version = \"[0-9]+\\.[0-9]+\\.[0-9]+(-[0-9A-Za-z.-]+)?\"$" LIMIT_COUNT 1)
if(NOT fbengine_version_line MATCHES "\"(([0-9]+\\.[0-9]+\\.[0-9]+)(-[0-9A-Za-z.-]+)?)\"")
  message(FATAL_ERROR "packages/fbengine/project.toml has no version like \"0.1.0\" or \"1.0.0-rc.1\"")
endif()
set(FBENGINE_VERSION "${CMAKE_MATCH_1}")
project(fbengine VERSION ${CMAKE_MATCH_2} LANGUAGES C CXX)
# A new version there configures again, so the DLLs say it.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             "${CMAKE_CURRENT_SOURCE_DIR}/packages/fbengine/project.toml")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# No C++ modules here; scanning adds GCC-only flags that break clang-tidy and clangd.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

option(FBENGINE_BUILD_TESTS "Build the test suite" ON)

# A sanitizer's build, as .github/workflows/sanitizers.yml makes: -fsanitize's list, such as
# address,undefined or thread, for every target compiled here, the fetched ones too, as
# ThreadSanitizer needs all of what runs built with it. Empty, as every other build has it, it's
# none.
set(FBENGINE_SANITIZE "" CACHE STRING "-fsanitize's list for every target, or empty for none")
if(FBENGINE_SANITIZE)
  if(MSVC)
    message(FATAL_ERROR "FBENGINE_SANITIZE is for GCC and Clang")
  endif()
  # A sanitizer's finding stops the test, rather than only being printed.
  add_compile_options(-fsanitize=${FBENGINE_SANITIZE} -fno-sanitize-recover=all
                      -fno-omit-frame-pointer)
  add_link_options(-fsanitize=${FBENGINE_SANITIZE})
  # UndefinedBehaviorSanitizer's vptr check reads a class's RTTI, which Jolt is built without.
  if(FBENGINE_SANITIZE MATCHES "undefined")
    add_compile_options(-fno-sanitize=vptr)
    add_link_options(-fno-sanitize=vptr)
  endif()
endif()

# MSVC otherwise reads source files in the ANSI code page.
if(MSVC)
  add_compile_options(/utf-8)
endif()

include(FetchContent)
include(cmake/source_names.cmake)
include(cmake/warnings.cmake)
include(cmake/native.cmake)
include(cmake/sdl.cmake)
include(cmake/vulkan.cmake)
include(cmake/spirv.cmake)
include(cmake/slang.cmake)
include(cmake/assets.cmake)
include(cmake/text.cmake)
include(cmake/crypto.cmake)

add_subdirectory(native/fbengine)
add_subdirectory(native/fbengine_physics)
add_subdirectory(native/fbengine_video)
add_subdirectory(native/fbengine_tools)
add_subdirectory(native/fbengine_audio)

if(FBENGINE_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
