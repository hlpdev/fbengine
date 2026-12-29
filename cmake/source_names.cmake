# What a game ships has the packages' native libraries, whose asserts and logs, and the libraries' in
# them, as Opus's, name their source files with __FILE__: by their paths from the checkout, the build
# folder, or the compiler's, so none has a folder of the machine it was built on. Of two options that
# fit a path, the last is used. Debug info keeps the whole paths, which a debugger finds the files by,
# and a release's libraries have none. As FutureBlitz's own cmake/source_names.cmake.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH fbengine_compiler)
  cmake_path(GET fbengine_compiler PARENT_PATH fbengine_compiler)
  foreach(fbengine_folder IN ITEMS "${fbengine_compiler}" "${PROJECT_SOURCE_DIR}" "${PROJECT_BINARY_DIR}"
                                   "${PROJECT_BINARY_DIR}/_deps")
    # A compiler in /bin has no folder to leave out.
    if(fbengine_folder STREQUAL "/")
      continue()
    endif()
    file(TO_NATIVE_PATH "${fbengine_folder}/" fbengine_native_folder)
    set(fbengine_spellings "${fbengine_folder}/" "${fbengine_native_folder}")
    list(REMOVE_DUPLICATES fbengine_spellings)
    foreach(fbengine_spelling IN LISTS fbengine_spellings)
      add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>:-fmacro-prefix-map=${fbengine_spelling}=>")
    endforeach()
  endforeach()
endif()
