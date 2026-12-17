# fbengine_audio's own DLL, which the fbengine_audio package's FB code calls through
# fbengine_audio.h, an area of its C API to a folder: audio/, and the ones each step adds.

# miniaudio, compiled here into a static library of its own, without its warnings, as it ships no
# CMake build fbengine wants: SOURCE_SUBDIR names a folder it doesn't have, so only its sources
# come. The engine loads OGG, WAV, FLAC, and MP3, a player's own music (dr_mp3, in miniaudio), and
# writes no sound files; Ogg Vorbis is stb_vorbis, from miniaudio's extras, which its implementation
# finds declared before it. Its extras' reverb node, verblib's Freeverb, is the buses' reverb.
FetchContent_Declare(
  miniaudio
  GIT_REPOSITORY https://github.com/mackron/miniaudio.git
  GIT_TAG 0.11.26
  GIT_SHALLOW TRUE
  SOURCE_SUBDIR none
  SYSTEM
)
FetchContent_MakeAvailable(miniaudio)

# stb_vorbis 1.22, patched where a corrupt file corrupts the heap, leaks, or shifts a negative:
# - The vendor's and each comment's length and the comment count are read from the file and size
#   allocations, through setup_malloc's int, which a count past 2^28 overflows; a comment that
#   won't read leaves comment_list partly unset, and a count too big to allocate leaves it null,
#   for vorbis_deinit to free what was never allocated either way. The copy refuses a string past
#   16 MB or a count past 2^20, clears comment_list as it's allocated, and frees its comments only
#   when there's a list.
# - A sparse codebook's lengths, up to 16 MB, and its values are temporary allocations, which an
#   error return between their malloc and free leaks. The copy keeps them in the decoder, clears
#   them as they're freed, and frees what's left in vorbis_deinit (a codebook's codewords, which
#   are temporary too, it frees already).
# - get32_packet shifts get8_packet's -1, at a packet's end, left; the copy shifts it as a uint32.
# - Each decoder's start makes the CRC table again, in place, while the mix's thread reads it for a
#   stream it seeks: a data race (ThreadSanitizer), in stb_vorbis itself, v1.22 as nothings/stb and
#   miniaudio 0.11.26's extras have it, whose start_decoder calls crc32_init (line 992) at line
#   3707, "to avoid multithread race conditions". The copy's table is const, its values worked out
#   here as crc32_init does, so nothing makes it and no decoder can start without it.
# - A seek in a stream asserts what a file's pages say, their order and that the last has a
#   sample's place, which a forged Ogg breaks (fuzzing found it): seek_to_sample_coarse, from line
#   4700 of v1.22 as miniaudio 0.11.26's extras have it, at lines 4730, 4743, and 4785. Where
#   asserts are on, that stops the program, and where they're off, the search's unsigned range of
#   bytes wraps. The copy fails the seek instead.
# Each patch's text has to be there, once, or configuring fails.
file(READ "${miniaudio_SOURCE_DIR}/extras/stb_vorbis.c" fbengine_stb_vorbis)
set(fbengine_stb_vorbis_patches
    "   len = get32_packet(f)\;\n   f->vendor ="
    "   len = get32_packet(f)\;\n   if (len < 0 || len > (1 << 24))                 return error(f, VORBIS_invalid_setup)\;\n   f->vendor ="
    "   f->comment_list_length = get32_packet(f)\;\n"
    "   f->comment_list_length = get32_packet(f)\;\n   if (f->comment_list_length < 0 || f->comment_list_length > (1 << 20)) return error(f, VORBIS_invalid_setup)\;\n"
    "      if (f->comment_list == NULL)                  return error(f, VORBIS_outofmem)\;\n"
    "      if (f->comment_list == NULL)                  return error(f, VORBIS_outofmem)\;\n      memset(f->comment_list, 0, sizeof(char*) * (f->comment_list_length))\;\n"
    "      len = get32_packet(f)\;\n      f->comment_list[i] ="
    "      len = get32_packet(f)\;\n      if (len < 0 || len > (1 << 24))              return error(f, VORBIS_invalid_setup)\;\n      f->comment_list[i] ="
    "   for (i=0\; i < p->comment_list_length\; ++i) {\n"
    "   for (i=0\; p->comment_list != NULL && i < p->comment_list_length\; ++i) {\n"
    "   int temp_offset\;\n"
    "   int temp_offset\;\n   void *fbe_temp_lengths, *fbe_temp_values\;\n"
    "         lengths = (uint8 *) setup_temp_malloc(f, c->entries)\;\n"
    "         lengths = (uint8 *) (f->fbe_temp_lengths = setup_temp_malloc(f, c->entries))\;\n"
    "            values = (uint32 *) setup_temp_malloc(f, sizeof(*values) * c->sorted_entries)\;\n"
    "            values = (uint32 *) (f->fbe_temp_values = setup_temp_malloc(f, sizeof(*values) * c->sorted_entries))\;\n"
    "      f->temp_offset += (sz+7)&~7\;\n      return\;\n   }\n   free(p)\;\n"
    "      f->temp_offset += (sz+7)&~7\;\n      return\;\n   }\n   if (p == f->fbe_temp_lengths) f->fbe_temp_lengths = NULL\;\n   if (p == f->fbe_temp_values) f->fbe_temp_values = NULL\;\n   free(p)\;\n"
    "   int i,j\;\n\n   setup_free(p, p->vendor)\;\n"
    "   int i,j\;\n\n   if (!p->alloc.alloc_buffer) {\n      free(p->fbe_temp_lengths)\;\n      free(p->fbe_temp_values)\;\n   }\n   setup_free(p, p->vendor)\;\n"
    "   x += get8_packet(f) << 8\;\n   x += get8_packet(f) << 16\;\n"
    "   x += (uint32) get8_packet(f) << 8\;\n   x += (uint32) get8_packet(f) << 16\;\n"
    "   crc32_init()\; // always init it, to avoid multithread race conditions\n"
    "   // The CRC table is const, worked out by fbengine_audio's CMakeLists.txt.\n"
    "   assert(right.last_decoded_sample != ~0U)\;\n"
    "   if (right.last_decoded_sample == ~0U) goto error\;\n"
    "      assert(left.page_end < right.page_start)\;\n"
    "      if (left.page_end >= right.page_start) goto error\;\n"
    "         assert(mid.page_start < right.page_start)\;\n"
    "         if (mid.page_start >= right.page_start) goto error\;\n")
# Replaces `from` in stb_vorbis.c's text with `to`, where it's there once, or fails.
function(fbengine_patch_stb_vorbis from to)
  string(FIND "${fbengine_stb_vorbis}" "${from}" first)
  string(FIND "${fbengine_stb_vorbis}" "${from}" last REVERSE)
  if(first EQUAL -1 OR NOT first EQUAL last)
    message(FATAL_ERROR "stb_vorbis.c doesn't have, once, what a patch expects: ${from}")
  endif()
  string(REPLACE "${from}" "${to}" patched "${fbengine_stb_vorbis}")
  set(fbengine_stb_vorbis "${patched}" PARENT_SCOPE)
endfunction()
list(LENGTH fbengine_stb_vorbis_patches fbengine_patch_count)
math(EXPR fbengine_patch_last "${fbengine_patch_count} - 1")
foreach(fbengine_patch RANGE 0 ${fbengine_patch_last} 2)
  math(EXPR fbengine_patched "${fbengine_patch} + 1")
  list(GET fbengine_stb_vorbis_patches ${fbengine_patch} fbengine_from)
  list(GET fbengine_stb_vorbis_patches ${fbengine_patched} fbengine_to)
  fbengine_patch_stb_vorbis("${fbengine_from}" "${fbengine_to}")
endforeach()
# The CRC table, worked out as crc32_init does: each byte shifted through the Ogg spec's
# polynomial, 0x04C11DB7, a bit at a time, kept to 32 bits.
set(fbengine_crc_table "")
foreach(fbengine_byte RANGE 0 255)
  math(EXPR fbengine_crc "${fbengine_byte} << 24")
  foreach(fbengine_bit RANGE 1 8)
    math(EXPR fbengine_crc
         "((${fbengine_crc} << 1) & 0xFFFFFFFF) ^ (((${fbengine_crc} >> 31) & 1) * 0x04C11DB7)")
  endforeach()
  math(EXPR fbengine_crc "${fbengine_crc}" OUTPUT_FORMAT HEXADECIMAL)
  string(APPEND fbengine_crc_table "   ${fbengine_crc}U,\n")
endforeach()
fbengine_patch_stb_vorbis([=[static uint32 crc_table[256];
static void crc32_init(void)
{
   int i,j;
   uint32 s;
   for(i=0; i < 256; i++) {
      for (s=(uint32) i << 24, j=0; j < 8; ++j)
         s = (s << 1) ^ (s >= (1U<<31) ? CRC32_POLY : 0);
      crc_table[i] = s;
   }
}
]=] "static const uint32 crc_table[256] = {\n${fbengine_crc_table}};\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/stb_vorbis.c.in" "${fbengine_stb_vorbis}")
configure_file("${CMAKE_CURRENT_BINARY_DIR}/stb_vorbis.c.in" "${CMAKE_CURRENT_BINARY_DIR}/stb_vorbis.c"
               COPYONLY)

# miniaudio 0.11.26, patched where a decoder over memory seeks past the end of its bytes: it went
# as far as the end, and said it went all the way (ma_decoder__on_seek_memory, from line 66628 of
# miniaudio.h, at lines 66637 and 66663). So dr_wav stepped over a chunk that says it's 2^64 bytes,
# in a corrupt W64 of 17 KB (fuzzing found it), in 2^33 seeks of 2 GB: a load of minutes. The copy
# fails such a seek, and dr_wav stops reading chunks there. miniaudio.c, beside it, includes the
# copy; what's compiled against miniaudio.h elsewhere only declares what it changes. Each patch's
# text has to be there, once, or configuring fails.
file(READ "${miniaudio_SOURCE_DIR}/miniaudio.h" fbengine_miniaudio_header)
set(fbengine_miniaudio_patches
    "                byteOffset = (ma_int64)(pDecoder->data.memory.dataSize - pDecoder->data.memory.currentReadPos)\;  /* Trying to seek too far forward. */\n"
    "                return MA_BAD_SEEK\;  /* Past the end: fbengine_audio's patch. */\n"
    "                pDecoder->data.memory.currentReadPos = pDecoder->data.memory.dataSize\;  /* Trying to seek too far forward. */\n"
    "                return MA_BAD_SEEK\;  /* Past the end: fbengine_audio's patch. */\n")
list(LENGTH fbengine_miniaudio_patches fbengine_patch_count)
math(EXPR fbengine_patch_last "${fbengine_patch_count} - 1")
foreach(fbengine_patch RANGE 0 ${fbengine_patch_last} 2)
  math(EXPR fbengine_patched "${fbengine_patch} + 1")
  list(GET fbengine_miniaudio_patches ${fbengine_patch} fbengine_from)
  list(GET fbengine_miniaudio_patches ${fbengine_patched} fbengine_to)
  string(FIND "${fbengine_miniaudio_header}" "${fbengine_from}" fbengine_first)
  string(FIND "${fbengine_miniaudio_header}" "${fbengine_from}" fbengine_last REVERSE)
  if(fbengine_first EQUAL -1 OR NOT fbengine_first EQUAL fbengine_last)
    message(FATAL_ERROR "miniaudio.h doesn't have, once, what a patch expects: ${fbengine_from}")
  endif()
  string(REPLACE "${fbengine_from}" "${fbengine_to}" fbengine_miniaudio_header
                 "${fbengine_miniaudio_header}")
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/miniaudio.h.in" "${fbengine_miniaudio_header}")
configure_file("${CMAKE_CURRENT_BINARY_DIR}/miniaudio.h.in" "${CMAKE_CURRENT_BINARY_DIR}/miniaudio.h"
               COPYONLY)

set(fbengine_miniaudio_source "${CMAKE_CURRENT_BINARY_DIR}/miniaudio.c")
file(WRITE "${fbengine_miniaudio_source}.in" [=[
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
#undef STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
#include "extras/nodes/ma_reverb_node/ma_reverb_node.c"
]=])
configure_file("${fbengine_miniaudio_source}.in" "${fbengine_miniaudio_source}" COPYONLY)
add_library(fbengine_miniaudio STATIC "${fbengine_miniaudio_source}")
target_include_directories(fbengine_miniaudio SYSTEM PUBLIC "${miniaudio_SOURCE_DIR}")
target_compile_definitions(fbengine_miniaudio PUBLIC MA_NO_ENCODING)
# miniaudio's COM on Windows is apartment-threaded, as SDL's OLE, which a window's drag and drop
# needs, is on the same thread; multithreaded, miniaudio's default, would make OleInitialize fail.
target_compile_definitions(fbengine_miniaudio PRIVATE MA_COINIT_VALUE=2)
set_target_properties(fbengine_miniaudio PROPERTIES POSITION_INDEPENDENT_CODE ON)
# Its decoders add and multiply a file's samples and coefficients in signed ints, which a corrupt
# file overflows: dr_flac's prediction does, which is undefined, so they're made to wrap, as the
# code takes them to (tests/audio/fuzz_tests.cpp, and tools.miniaudio_wraps).
if(NOT MSVC)
  target_compile_options(fbengine_miniaudio PRIVATE -fwrapv)
endif()
find_package(Threads REQUIRED)
target_link_libraries(fbengine_miniaudio PUBLIC Threads::Threads)
if(APPLE)
  target_link_libraries(fbengine_miniaudio PUBLIC "-framework CoreFoundation"
                        "-framework CoreAudio" "-framework AudioToolbox")
elseif(UNIX)
  # Linux's backends (ALSA, PulseAudio, JACK) are loaded as it starts, so it needs only dlopen.
  target_link_libraries(fbengine_miniaudio PUBLIC ${CMAKE_DL_LIBS} m)
endif()

# Opus, voice's codec, from its release's archive, as its repository leaves out the files the
# archive makes; only its library, static, without its deep-learning extras.
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  opus
  URL https://github.com/xiph/opus/releases/download/v1.5.2/opus-1.5.2.tar.gz
  URL_HASH SHA256=65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1
  SYSTEM
)
FetchContent_MakeAvailable(opus)
set_target_properties(opus PROPERTIES POSITION_INDEPENDENT_CODE ON)

# RNNoise, voice's noise suppression, from its release's archive, which has its model's weights
# (its repository downloads them as it builds); it ships no CMake build, so its library's sources,
# as its Makefile.am lists them, are built here. On x86-64 it picks its SSE4.1 or AVX2 code as it
# runs, each file compiled for its own.
FetchContent_Declare(
  rnnoise
  URL https://github.com/xiph/rnnoise/releases/download/v0.2/rnnoise-0.2.tar.gz
  URL_HASH SHA256=90fce4b00b9ff24c08dbfe31b82ffd43bae383d85c5535676d28b0a2b11c0d37
  SOURCE_SUBDIR none
  SYSTEM
)
FetchContent_MakeAvailable(rnnoise)
# Its sources are built from a copy, patched as its repository's next commit, 372f7b4b ("Fix
# compilation errors"), patched them: 0.2's NEON code, which arm64 builds, and its plain C code
# include os_support.h, which the archive doesn't have, for OPUS_CLEAR, which common.h has as
# RNN_CLEAR. Each patch's text has to be there, or configuring fails.
set(fbengine_rnnoise_src "${CMAKE_CURRENT_BINARY_DIR}/rnnoise")
file(COPY "${rnnoise_SOURCE_DIR}/src/" DESTINATION "${fbengine_rnnoise_src}" PATTERN "vec.h" EXCLUDE
     PATTERN "vec_neon.h" EXCLUDE PATTERN "common.h" EXCLUDE)
# Copies RNNoise's src/`name` beside the rest with each `from` in it, in the pairs after it, made
# its `to`: a pair whose `from` it doesn't have fails. They're each ARGV<n>, not a list, which
# would drop an empty `to`.
function(fbengine_patch_rnnoise name)
  file(READ "${rnnoise_SOURCE_DIR}/src/${name}" text)
  math(EXPR last "${ARGC} - 2")
  foreach(at RANGE 1 ${last} 2)
    math(EXPR next "${at} + 1")
    set(from "${ARGV${at}}")
    set(to "${ARGV${next}}")
    string(FIND "${text}" "${from}" found)
    if(found EQUAL -1)
      message(FATAL_ERROR "RNNoise's ${name} doesn't have what a patch expects: ${from}")
    endif()
    string(REPLACE "${from}" "${to}" text "${text}")
  endforeach()
  file(WRITE "${fbengine_rnnoise_src}/${name}.in" "${text}")
  configure_file("${fbengine_rnnoise_src}/${name}.in" "${fbengine_rnnoise_src}/${name}" COPYONLY)
endfunction()
fbengine_patch_rnnoise(vec.h
  "#include \"opus_types.h\"\n#include <math.h>"
  "#include \"opus_types.h\"\n#include \"common.h\"\n#include <math.h>"
  "#include \"os_support.h\"\n" ""
  "OPUS_CLEAR(" "RNN_CLEAR(")
fbengine_patch_rnnoise(vec_neon.h
  "#include \"os_support.h\"\n" "#include \"opus_types.h\"\n#include \"common.h\"\n"
  "OPUS_CLEAR(" "RNN_CLEAR(")
fbengine_patch_rnnoise(common.h
  "#define RNN_CLEAR(dst, n) (memset((dst), 0, (n)*sizeof(*(dst))))\n#endif\n"
  "#define RNN_CLEAR(dst, n) (memset((dst), 0, (n)*sizeof(*(dst))))\n#endif\n
# if !defined(OPUS_GNUC_PREREQ)
#  if defined(__GNUC__)&&defined(__GNUC_MINOR__)
#   define OPUS_GNUC_PREREQ(_maj,_min) ((__GNUC__<<16)+__GNUC_MINOR__>=((_maj)<<16)+(_min))
#  else
#   define OPUS_GNUC_PREREQ(_maj,_min) 0
#  endif
# endif
")
set(fbengine_rnnoise_sources denoise.c rnn.c pitch.c kiss_fft.c celt_lpc.c nnet.c nnet_default.c
                             parse_lpcnet_weights.c rnnoise_data.c rnnoise_tables.c)
list(TRANSFORM fbengine_rnnoise_sources PREPEND "${fbengine_rnnoise_src}/")
add_library(fbengine_rnnoise STATIC ${fbengine_rnnoise_sources})
target_include_directories(fbengine_rnnoise SYSTEM PUBLIC "${rnnoise_SOURCE_DIR}/include")
target_include_directories(fbengine_rnnoise PRIVATE "${fbengine_rnnoise_src}")
set_target_properties(fbengine_rnnoise PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND NOT MSVC)
  set(fbengine_rnnoise_x86 "${fbengine_rnnoise_src}/x86")
  target_sources(fbengine_rnnoise PRIVATE "${fbengine_rnnoise_x86}/x86_dnn_map.c"
                 "${fbengine_rnnoise_x86}/x86cpu.c" "${fbengine_rnnoise_x86}/nnet_sse4_1.c"
                 "${fbengine_rnnoise_x86}/nnet_avx2.c")
  target_compile_definitions(fbengine_rnnoise PRIVATE RNN_ENABLE_X86_RTCD CPU_INFO_BY_ASM)
  set_source_files_properties("${fbengine_rnnoise_x86}/nnet_sse4_1.c" PROPERTIES
                              COMPILE_OPTIONS "-msse4.1")
  set_source_files_properties("${fbengine_rnnoise_x86}/nnet_avx2.c" PROPERTIES
                              COMPILE_OPTIONS "-mavx;-mfma;-mavx2")
endif()
if(UNIX)
  target_link_libraries(fbengine_rnnoise PRIVATE m)
endif()

file(GLOB fbengine_audio_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*/*.cpp")
fbengine_add_native(fbengine_audio_native fbengine_audio fbe_ ${fbengine_audio_sources})
target_include_directories(fbengine_audio_native PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(fbengine_audio_native PRIVATE FBE_AUDIO_BUILDING
                           FBE_VERSION="${FBENGINE_VERSION}")
target_link_libraries(fbengine_audio_native PRIVATE fbengine_miniaudio opus fbengine_rnnoise)
# Its float arithmetic as written, never fused: a multiply-subtract fused near the speed of sound
# rounds once where the Doppler effect's tests of it round twice.
if(NOT MSVC)
  target_compile_options(fbengine_audio_native PRIVATE -ffp-contract=off)
endif()
