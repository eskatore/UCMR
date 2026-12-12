# gow3 GPU library: shadPS4 video core + shader recompiler + Gnm/VideoOut
# drivers, adapted to the native_probe runtime through shims in shim/.
cmake_minimum_required(VERSION 3.24)
project(gow3gpu LANGUAGES C CXX)
include("${CMAKE_CURRENT_LIST_DIR}/../../tools/maintainer_key.cmake")   # official with the maintainer key, else a test build
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
# Frame pointers keep the loader's thread dumps (watchdog, SIGUSR2 sampling) walkable.
add_compile_options(-fno-omit-frame-pointer)
# macOS: gettid, std::jthread (Apple's C++ library lacks it) and <exception> for every C++ file: the GPU library, the
# runtime and the tests that include their headers (shim/gow3_mac_compat.h)
if (APPLE)
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/shim/gow3_mac_compat.h>")
endif()

# gow3: link-time optimization (GOW3_LTO, default on) and profile-guided optimization
# (GOW3_PGO: off, generate = instrumented build writing into GOW3_PGO_DIR, use = build with that
# profile). Covers gow3gpu and the static libraries linked into it. No -march: the same build
# runs on the Steam Deck.
option(GOW3_LTO "Link-time optimization of gow3gpu" ON)
set(GOW3_PGO "off" CACHE STRING "Profile-guided optimization: off, generate, use")
get_filename_component(GOW3_PGO_DEFAULT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../pgo" ABSOLUTE)
set(GOW3_PGO_DIR "${GOW3_PGO_DEFAULT_DIR}" CACHE PATH "Profile directory")
if (GOW3_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT gow3_ipo_ok OUTPUT gow3_ipo_error)
    if (gow3_ipo_ok)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
    else()
        message(WARNING "LTO unavailable: ${gow3_ipo_error}")
    endif()
endif()
if (GOW3_PGO STREQUAL "generate")
    # Atomic counters: the GPU, recording, preparation and copy threads run the same code.
    add_compile_options(-fprofile-generate=${GOW3_PGO_DIR} -fprofile-update=atomic)
    add_link_options(-fprofile-generate=${GOW3_PGO_DIR})
    # The folder the running game writes its profile into (shim/gow3gpu.cpp; GOW3_PGO_DIR in the environment replaces it).
    add_compile_definitions(GOW3_PGO_GENERATE "GOW3_PGO_DIR=\"${GOW3_PGO_DIR}\"")
elseif (GOW3_PGO STREQUAL "use" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # clang: the merged profile, default.profdata (build.sh makes it from the runs' files with llvm-profdata). A
    # function without counts is optimized as without a profile; one changed since the profile was recorded drops its
    # counts (clang reports that as a warning per function, silenced here).
    if (EXISTS "${GOW3_PGO_DIR}/default.profdata")
        add_compile_options(-fprofile-use=${GOW3_PGO_DIR}/default.profdata -Wno-profile-instr-unprofiled
                            -Wno-profile-instr-out-of-date -Wno-backend-plugin)
        # The profile's content is part of every compile command: a new profile rebuilds what an unchanged command
        # line would leave as it is.
        file(SHA256 "${GOW3_PGO_DIR}/default.profdata" GOW3_PGO_PROFILE_HASH)
        string(SUBSTRING "${GOW3_PGO_PROFILE_HASH}" 0 16 GOW3_PGO_PROFILE_HASH)
        add_compile_definitions(GOW3_PGO_PROFILE=0x${GOW3_PGO_PROFILE_HASH})
    else()
        message(WARNING "GOW3_PGO=use: no ${GOW3_PGO_DIR}/default.profdata, built without a profile")
    endif()
elseif (GOW3_PGO STREQUAL "use")
    # GCC. Partial training keeps unprofiled code optimized normally; counters from concurrent
    # threads can be slightly inconsistent (correction). Functions changed since the profile
    # (or built differently for it, gow3gpu_init) are compiled without it.
    add_compile_options(-fprofile-use=${GOW3_PGO_DIR} -fprofile-partial-training
                        -fprofile-correction -Wno-missing-profile -Wno-coverage-mismatch)
endif()

find_package(Vulkan REQUIRED)
if (APPLE)
    # macOS: what runs from the build folder (the tests, gow3-probe in CI) finds the Vulkan loader and SDL3 where they
    # were found (tools/package_macos.sh gives the packaged runtime only @executable_path)
    get_filename_component(GOW3_DEPS_LIB_DIR "${Vulkan_LIBRARY}" DIRECTORY)
    set(CMAKE_BUILD_RPATH "${GOW3_DEPS_LIB_DIR}")
endif()
find_package(fmt REQUIRED)
find_package(Boost REQUIRED)
# gow3 (Windows): MSYS2 has no magic_enum/miniz packages; the submodules are used instead.
find_package(magic_enum QUIET)
if (NOT magic_enum_FOUND)
    add_library(magic_enum INTERFACE)
    add_library(magic_enum::magic_enum ALIAS magic_enum)
    target_include_directories(magic_enum INTERFACE third_party/magic_enum/include
                                                    third_party/magic_enum/include/magic_enum)
endif()
find_package(tsl-robin-map REQUIRED)
find_package(VulkanMemoryAllocator CONFIG QUIET)
if (NOT VulkanMemoryAllocator_FOUND)
    # MSYS2 ships the header (include/vma/vk_mem_alloc.h) without a CMake package.
    find_path(VMA_INCLUDE_DIR vk_mem_alloc.h PATH_SUFFIXES vma REQUIRED)
    add_library(VulkanMemoryAllocator INTERFACE)
    add_library(GPUOpen::VulkanMemoryAllocator ALIAS VulkanMemoryAllocator)
    target_include_directories(VulkanMemoryAllocator INTERFACE ${VMA_INCLUDE_DIR})
endif()
find_package(PkgConfig REQUIRED)
pkg_check_modules(XXHASH REQUIRED IMPORTED_TARGET libxxhash)
pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
if (NOT WIN32 AND NOT APPLE)
    pkg_check_modules(X11 REQUIRED IMPORTED_TARGET x11)
endif()
find_package(miniz QUIET)
if (NOT miniz_FOUND)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
    add_subdirectory(third_party/miniz EXCLUDE_FROM_ALL)
    unset(CMAKE_POLICY_VERSION_MINIMUM)
    add_library(miniz::miniz ALIAS miniz)
endif()
find_package(Zydis REQUIRED)
find_program(GLSLANG_COMPILER NAMES glslang glslangValidator REQUIRED)

set(SIRIT_USE_SYSTEM_SPIRV_HEADERS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/sirit EXCLUDE_FROM_ALL)

# gow3: FSR 3.1 temporal upscaling / frame generation, native Vulkan (MIT, FireBurn/FSR-Vulkan).
set(FFX_VK_PORTABLE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FFX_VK_PORTABLE_BUILD_PROBE OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/fsr-vulkan EXCLUDE_FROM_ALL)

# Host shaders -> headers (same scheme as shadPS4's host_shaders/CMakeLists.txt).
set(SHADER_SRC ${CMAKE_CURRENT_SOURCE_DIR}/shadps4/video_core/host_shaders)
set(SHADER_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/include)
set(SHADER_DIR ${SHADER_INCLUDE}/video_core/host_shaders)
set(SHADER_HEADERS "")
function(add_host_shader FILENAME SHADER_NAME)
    set(OUT ${SHADER_DIR}/${SHADER_NAME}.h)
    string(TOUPPER ${SHADER_NAME} SYMBOL)
    set(DEFINES ${ARGN})
    list(TRANSFORM DEFINES PREPEND "-D")
    add_custom_command(OUTPUT ${OUT}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_DIR}
        COMMAND ${GLSLANG_COMPILER} --target-env vulkan1.3 -o ${OUT} --vn ${SYMBOL} ${DEFINES} ${SHADER_SRC}/${FILENAME}
        COMMAND ${CMAKE_COMMAND} "-DHEADER_FILE=${OUT}" -P ${SHADER_SRC}/AddShaderHeaderInclude.cmake
        DEPENDS ${SHADER_SRC}/${FILENAME} VERBATIM)
    set(SHADER_HEADERS ${SHADER_HEADERS} ${OUT} PARENT_SCOPE)
endfunction()
add_host_shader(color_to_ms_depth.frag color_to_ms_depth_frag)
add_host_shader(ms_image_blit.frag ms_image_blit_frag)
add_host_shader(ms_image_blit.frag ms_image_blit_msaa_frag SRC_MSAA=1)
add_host_shader(fault_buffer_process.comp fault_buffer_process_comp)
add_host_shader(fs_tri.vert fs_tri_vert)
add_host_shader(fsr.comp fsr_easu_comp SAMPLE_EASU=1)
add_host_shader(fsr.comp fsr_rcas_comp SAMPLE_RCAS=1)
add_host_shader(post_process.frag post_process_frag)
add_host_shader(camera_motion.comp camera_motion_comp)
add_host_shader(upscale_merge.comp upscale_merge_comp)
add_host_shader(upscale_reactive.comp upscale_reactive_comp)
add_host_shader(taa.comp taa_comp)
add_host_shader(taa_sharpen.comp taa_sharpen_comp)
add_host_shader(taa_sharpen.comp taa_sharpen_ldr_comp LDR_OUTPUT=1)
add_host_shader(buffer_multi_copy.comp buffer_multi_copy_comp)
add_host_shader(depth_resample.frag depth_resample_frag)
add_host_shader(depth_resample.frag depth_stencil_resample_frag HAS_STENCIL=1)
add_host_shader(depth_resample.frag depth_stencil_bits_frag STENCIL_BITS=1)
add_host_shader(camera_motion.comp camera_motion_debug_comp DEBUG_OVERLAY=1)
foreach(BPP IN ITEMS 8 16 32 64 96 128)
    add_host_shader(tiling.comp tiling_micro_${BPP}_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=0)
    add_host_shader(tiling.comp tiling_macro_${BPP}_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=1)
endforeach()
add_custom_target(host_shaders DEPENDS ${SHADER_HEADERS})

file(GLOB_RECURSE VIDEO_CORE CONFIGURE_DEPENDS shadps4/video_core/*.cpp)
file(GLOB_RECURSE RECOMPILER CONFIGURE_DEPENDS shadps4/shader_recompiler/*.cpp)
list(FILTER VIDEO_CORE EXCLUDE REGEX "renderdoc\\.cpp$")
set(COMMON
    shadps4/common/decoder.cpp shadps4/common/error.cpp
    shadps4/common/io_file.cpp shadps4/common/native_clock.cpp shadps4/common/number_utils.cpp
    shadps4/common/path_util.cpp shadps4/common/rdtsc.cpp shadps4/common/spin_lock.cpp shadps4/common/recursive_lock.cpp
    shadps4/common/string_util.cpp shadps4/common/thread.cpp shadps4/common/signal_context.cpp
    shim/common/logging/log.cpp)
file(GLOB AVPLAYER CONFIGURE_DEPENDS shadps4/core/libraries/avplayer/*.cpp)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswscale libswresample)
file(GLOB SHIM_SOURCES CONFIGURE_DEPENDS shim/*.cpp shim/*/*.cpp)
# The GPU library is static on both systems and linked into gow3-probe (one link model): a Windows DLL cannot leave
# the runtime_* symbols for the executable to resolve, and on Linux nothing has to be found at run time.
add_library(gow3gpu STATIC ${VIDEO_CORE} ${RECOMPILER} ${COMMON} ${SHIM_SOURCES}
    shadps4/core/libraries/gnmdriver/gnmdriver.cpp
    shadps4/core/libraries/videoout/driver.cpp shadps4/core/libraries/videoout/video_out.cpp
    shadps4/core/libraries/kernel/equeue.cpp ${AVPLAYER}
    shadps4/core/libraries/videodec/video_utils.cpp)
add_dependencies(gow3gpu host_shaders)
# In-game settings menu: Dear ImGui (third_party/imgui, MIT) with its Vulkan backend, and an
# embedded Cyrillic font (third_party/fonts).
target_sources(gow3gpu PRIVATE third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_vulkan.cpp)
target_include_directories(gow3gpu PRIVATE third_party/imgui third_party/imgui/backends)
target_compile_definitions(gow3gpu PRIVATE IMGUI_IMPL_VULKAN_NO_PROTOTYPES
    GOW3_FONT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/DejaVuSans.ttf")
set_source_files_properties(shim/gow3_overlay.cpp PROPERTIES
    OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/DejaVuSans.ttf)
target_include_directories(gow3gpu PRIVATE shim shadps4 ${SHADER_INCLUDE} third_party/gcn/include third_party/half/include)
target_compile_definitions(gow3gpu PRIVATE BOOST_ASIO_STANDALONE NDEBUG)
target_compile_options(gow3gpu PRIVATE -Wno-deprecated-declarations -Wno-missing-field-initializers)
target_link_libraries(gow3gpu PRIVATE ffx-vulkan::portable ffx-vulkan::fsr4-v07-vulkan)
target_link_libraries(gow3gpu PUBLIC Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum
    tsl::robin_map GPUOpen::VulkanMemoryAllocator PkgConfig::XXHASH PkgConfig::SDL3 PkgConfig::FFMPEG miniz::miniz Zydis::Zydis sirit)
target_include_directories(gow3gpu PRIVATE third_party/xbyak)
if (WIN32)
    # Guest code is entered with the System V ABI; NOMINMAX/WIN32_LEAN_AND_MEAN keep
    # <windows.h> out of the way of std::min/max and the Vulkan/SDL headers.
    target_compile_definitions(gow3gpu PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(gow3gpu PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/shim/gow3_win_compat.h)
    target_link_libraries(gow3gpu PUBLIC Vulkan::Vulkan ws2_32 bcrypt ntdll synchronization winmm pdh)
elseif (APPLE)
    # macOS: SDL3 brings the window system; Vulkan is the loader the package ships beside MoltenVK
    target_link_libraries(gow3gpu PUBLIC Vulkan::Vulkan z m -pthread)
else()
    # z and m: what the small static FFmpeg of tools/build_ffmpeg.sh needs in turn (harmless with shared FFmpeg)
    target_link_libraries(gow3gpu PUBLIC Vulkan::Vulkan PkgConfig::X11 z m ${CMAKE_DL_LIBS} -pthread)
endif()

# gow3: the loader and the HLE runtime (gow3-probe) and their unit tests, on both systems; build.sh builds them with
# ninja. The few OS calls without a portable form sit in one file per system: compat_win.cpp (Windows: the POSIX calls
# the runtime makes, timers, fault recovery) and host_linux.cpp (Linux: signal handlers, restart, near-image memory,
# case-insensitive game folder lookups). The tests that use them get the same file and libraries.
file(GLOB GOW3_RUNTIME CONFIGURE_DEPENDS ../src/runtime*.cpp)
# u2mp: Uncharted 2 multiplayer restoration, C++ (u2mp/README.md)
file(GLOB GOW3_U2MP CONFIGURE_DEPENDS ../src/u2mp/*.cpp)
# u3fix: Uncharted 3 fixes, C++ (src/u3fix/u3fix.h)
file(GLOB GOW3_U3FIX CONFIGURE_DEPENDS ../src/u3fix/*.cpp)
# its stub pages come from the near-image reserve (src/near_reserve.h), so every program with u3fix has it
list(APPEND GOW3_U3FIX ../src/near_reserve.cpp)
# the PS3 colour table bake runs in round toward zero with its own fused multiply-adds: no contraction, no folding in
# the default rounding mode (clang and GCC)
set_source_files_properties(../src/u3fix/lut_grading.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off;-frounding-math")
# u3voice: Uncharted 3 voice chat, C++ (src/u3voice/u3voice.h; the codec of src/u2mp/voice.cpp)
file(GLOB GOW3_U3VOICE CONFIGURE_DEPENDS ../src/u3voice/*.cpp)
if (WIN32)
    enable_language(RC)
    set(GOW3_HOST ../src/compat_win.cpp)
    set(GOW3_TEST_HOST ../src/compat_win.cpp)
    set(GOW3_TEST_LIBS onecore bcrypt winmm)
    set(GOW3_LIBM)
else()
    set(GOW3_HOST ../src/host_linux.cpp ../src/host_linux_shared.cpp)
    if (APPLE)
        # macOS shares the POSIX bodies; its low heap (malloc zone) is its own
        list(APPEND GOW3_HOST ../src/host_macos.cpp)
    endif()
    set(GOW3_TEST_HOST ../src/host_linux_shared.cpp)
    set(GOW3_TEST_LIBS m)
    set(GOW3_LIBM m)
endif()
file(GLOB GOW3_ATRAC9 CONFIGURE_DEPENDS ../third_party/LibAtrac9/C/src/*.c)
add_library(atrac9 STATIC ${GOW3_ATRAC9})
target_compile_options(atrac9 PRIVATE -w)
set_target_properties(atrac9 PROPERTIES C_STANDARD 99 INTERPROCEDURAL_OPTIMIZATION OFF)
add_executable(gow3-probe ../src/probe.cpp ${GOW3_RUNTIME} ${GOW3_U2MP} ${GOW3_U3FIX} ${GOW3_U3VOICE} ../src/pokes.cpp ../src/debug_menus.cpp ../src/sid_names.cpp ../src/name_dictionary.cpp ${GOW3_HOST} ../src/cpu_check.cpp ../src/cpu_selftest.cpp ../src/vulkan_smoke.cpp)
if (WIN32)
    # version information (tools/VERSION), the runtime's own manifest and its icon (tools/winres)
    include(../../tools/winres/ucmr.cmake)
    ucmr_winres(gow3-probe "UCMR game runtime" ICON 1 ../packaging/windows/UCMR.ico
        MANIFEST ../packaging/windows/gow3-probe.manifest)
endif()
# the runtime files that were C (ported to C++ in December 2026) keep the warnings as errors they had as C; designated
# initializers that leave the other fields zero are intended
set(GOW3_STRICT_SOURCES ../src/compat_win.cpp ../src/cpu_check.cpp ../src/runtime.cpp ../src/runtime_content.cpp
    ../src/runtime_gamesettings.cpp ../src/runtime_mouselook.cpp ../src/runtime_mp3.cpp ../src/runtime_rtc.cpp
    ../src/runtime_savedata.cpp ../src/runtime_time.cpp ../src/runtime_videodec.cpp)
set_source_files_properties(${GOW3_STRICT_SOURCES} PROPERTIES
    COMPILE_OPTIONS "-Wall;-Wextra;-Werror;-Wno-missing-field-initializers")
target_include_directories(gow3-probe PRIVATE .. ../src)
# u2mp voice chat (src/u2mp/voice.cpp): libopus, linked statically (no extra DLL to ship).
find_library(OPUS_STATIC NAMES libopus.a REQUIRED)
find_path(OPUS_INCLUDE opus/opus.h REQUIRED)
target_include_directories(gow3-probe PRIVATE ${OPUS_INCLUDE})
if (WIN32)
    target_link_libraries(gow3-probe PRIVATE gow3gpu atrac9 ${OPUS_STATIC} onecore bcrypt ws2_32 -pthread)
    # The PS4 range (64 GiB - 1 TiB) must stay free: no high-entropy ASLR for heaps and stacks.
    # The guest main thread runs on the process stack: 16 MiB, committed (no stack probes).
    target_link_options(gow3-probe PRIVATE -Wl,--disable-high-entropy-va "SHELL:-Xlinker --stack -Xlinker 16777216,16777216")
elseif (APPLE)
    # macOS (x86-64; Apple silicon runs it with Rosetta 2): the Windows spellings as on Linux; the host heap stays below
    # 1 TiB through the runtime's own malloc zone (host_macos.cpp), so the program stays position-independent; the
    # libraries the package brings are found beside the program (@executable_path). An executable's symbols
    # (uncharted_u3_voice) are visible to dlsym; -export_dynamic keeps them when the link optimizes the whole program
    # (link-time optimization may otherwise remove a global function nothing in the program calls).
    target_compile_options(gow3-probe PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-include ${CMAKE_CURRENT_SOURCE_DIR}/../src/linux_compat.h>)
    set_target_properties(gow3-probe PROPERTIES BUILD_RPATH "@executable_path;${GOW3_DEPS_LIB_DIR}" INSTALL_RPATH "@executable_path")
    # page zero ends at 16 KiB instead of 4 GiB, so a guest image can sit below 2 GiB (probe.c allocate_low_image)
    target_link_options(gow3-probe PRIVATE -Wl,-pagezero_size,0x4000 -Wl,-export_dynamic)
    target_link_libraries(gow3-probe PRIVATE gow3gpu atrac9 ${OPUS_STATIC} m -pthread)
else()
    # Linux: the Windows spellings shared C++ sources use (src/linux_compat.h); a fixed-address executable, so the
    # brk heap with the host objects handed to the guest stays below 1 TiB (probe.c main; the guest packs pointers
    # into 40 bits); -rdynamic exports uncharted_u3_voice for the helper (src/u3voice/u3voice.h); the C++ library is
    # linked in and the libraries the package brings (SDL3, ...) are found beside the program ($ORIGIN).
    target_compile_options(gow3-probe PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-include ${CMAKE_CURRENT_SOURCE_DIR}/../src/linux_compat.h>)
    set_target_properties(gow3-probe PROPERTIES POSITION_INDEPENDENT_CODE OFF BUILD_RPATH "$ORIGIN")
    target_link_options(gow3-probe PRIVATE -no-pie -rdynamic -static-libstdc++)
    target_link_libraries(gow3-probe PRIVATE gow3gpu atrac9 ${OPUS_STATIC} m -pthread)
endif()
# u2mp network core test (no game needed): ninja -C out/gpu u2mp-net-test
add_executable(u2mp-net-test EXCLUDE_FROM_ALL ../tests/test_u2mp_net.cpp ../src/u2mp/net.cpp)
target_compile_options(u2mp-net-test PRIVATE -Wall -Wextra -Werror)
if (WIN32)
    target_link_libraries(u2mp-net-test PRIVATE ws2_32)
endif()
# u2mp voice codec / jitter buffer test (no game, no audio device): ninja -C out/gpu u2mp-voice-test
add_executable(u2mp-voice-test EXCLUDE_FROM_ALL ../tests/test_u2mp_voice.cpp ../src/u2mp/voice.cpp)
target_compile_definitions(u2mp-voice-test PRIVATE U2MP_VOICE_CORE_ONLY)
target_compile_options(u2mp-voice-test PRIVATE -Wall -Wextra -Werror)
target_include_directories(u2mp-voice-test PRIVATE ${OPUS_INCLUDE})
target_link_libraries(u2mp-voice-test PRIVATE ${OPUS_STATIC} ${GOW3_LIBM})
# u2mp progression store test (no game needed): ninja -C out/gpu u2mp-progression-test
add_executable(u2mp-progression-test EXCLUDE_FROM_ALL ../tests/test_u2mp_progression.cpp ../src/u2mp/progression_store.cpp)
target_compile_options(u2mp-progression-test PRIVATE -Wall -Wextra -Werror)
# u2mp net-event serializer test (no game needed): ninja -C out/gpu u2mp-events-test
add_executable(u2mp-events-test EXCLUDE_FROM_ALL ../tests/test_u2mp_events.cpp ../src/u2mp/events.cpp)
target_compile_options(u2mp-events-test PRIVATE -Wall -Wextra -Werror)
# name ids back to names (no game needed): ninja -C out/gpu name-dictionary-test
add_executable(name-dictionary-test EXCLUDE_FROM_ALL ../tests/test_name_dictionary.cpp ../src/name_dictionary.cpp)
target_compile_options(name-dictionary-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(name-dictionary-test PRIVATE ../src)
# GOW3_POKE parser test (no game needed): ninja -C out/gpu pokes-test
add_executable(pokes-test EXCLUDE_FROM_ALL ../tests/test_pokes.cpp ../src/pokes.cpp)
target_compile_options(pokes-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(pokes-test PRIVATE ../src)
target_link_libraries(pokes-test PRIVATE -pthread)
# Debug mode menu combos on a stand-in Uncharted 1 image (no game needed): ninja -C out/gpu debug-menus-test
add_executable(debug-menus-test EXCLUDE_FROM_ALL ../tests/test_debug_menus.cpp ../src/debug_menus.cpp ${GOW3_U3FIX})
target_compile_options(debug-menus-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(debug-menus-test PRIVATE ../src)
# u2mp party roster wire test (no game needed): ninja -C out/gpu u2mp-roster-test
add_executable(u2mp-roster-test EXCLUDE_FROM_ALL ../tests/test_u2mp_roster.cpp)
target_compile_options(u2mp-roster-test PRIVATE -Wall -Wextra -Werror)
# u2mp game transport window / cadence / snapshot expiry rules (no game needed): ninja -C out/gpu u2mp-gamenet-test
add_executable(u2mp-gamenet-test EXCLUDE_FROM_ALL ../tests/test_u2mp_gamenet.cpp)
target_compile_options(u2mp-gamenet-test PRIVATE -Wall -Wextra -Werror)
# u2mp cinema file store test (no game needed): ninja -C out/gpu u2mp-cinema-test
add_executable(u2mp-cinema-test EXCLUDE_FROM_ALL ../tests/test_u2mp_cinema.cpp ../src/u2mp/cinema_store.cpp)
target_compile_options(u2mp-cinema-test PRIVATE -Wall -Wextra -Werror)
# u2mp PS3 game link rules (packet form, receive rules, clock, ping, silence; no game needed): ninja -C out/gpu u2mp-ps3-link-test
add_executable(u2mp-ps3-link-test EXCLUDE_FROM_ALL ../tests/test_u2mp_ps3_link.cpp)
target_compile_options(u2mp-ps3-link-test PRIVATE -Wall -Wextra -Werror)
# u2mp PS3 session rules (type 46 payloads, ids, handshake, code tables; no game needed): ninja -C out/gpu u2mp-ps3-session-test
add_executable(u2mp-ps3-session-test EXCLUDE_FROM_ALL ../tests/test_u2mp_ps3_session.cpp)
target_compile_options(u2mp-ps3-session-test PRIVATE -Wall -Wextra -Werror)
# u2mp PS3 event forms and anim data conversion (crossplay-ps3-events.md vectors; no game needed): ninja -C out/gpu u2mp-ps3-events-test
add_executable(u2mp-ps3-events-test EXCLUDE_FROM_ALL ../tests/test_u2mp_ps3_events.cpp)
target_compile_options(u2mp-ps3-events-test PRIVATE -Wall -Wextra -Werror)
# u2mp PS3 match start (net game map, content flags, Start Match content check; no game needed): ninja -C out/gpu u2mp-ps3-match-test
add_executable(u2mp-ps3-match-test EXCLUDE_FROM_ALL ../tests/test_u2mp_ps3_match.cpp)
target_compile_options(u2mp-ps3-match-test PRIVATE -Wall -Wextra -Werror)
# u2mp peer rules test (unreachable list, bar colours; no game needed): ninja -C out/gpu u2mp-peer-rules-test
add_executable(u2mp-peer-rules-test EXCLUDE_FROM_ALL ../tests/test_u2mp_peer_rules.cpp)
target_compile_options(u2mp-peer-rules-test PRIVATE -Wall -Wextra -Werror)
# u2mp presence block test (PS3 88-byte block, old PC data, join hint; no game needed): ninja -C out/gpu u2mp-presence-test
add_executable(u2mp-presence-test EXCLUDE_FROM_ALL ../tests/test_u2mp_presence.cpp)
target_compile_options(u2mp-presence-test PRIVATE -Wall -Wextra -Werror)
# u2mp host memory test (HostCodeWrite on a read-only page; Linux, macOS, Windows): ninja -C out/gpu u2mp-host-memory-test
add_executable(u2mp-host-memory-test EXCLUDE_FROM_ALL ../tests/test_u2mp_host_memory.cpp)
target_compile_options(u2mp-host-memory-test PRIVATE -Wall -Wextra -Werror)

# u2mp scoreboard overlay / voice column / ticker rules test (no game needed): ninja -C out/gpu u2mp-overlay-test
add_executable(u2mp-overlay-test EXCLUDE_FROM_ALL ../tests/test_u2mp_overlay.cpp ../src/u2mp/overlay_rules.cpp)
target_compile_options(u2mp-overlay-test PRIVATE -Wall -Wextra -Werror)
# u2mp clan tag check rules test (no game needed): ninja -C out/gpu u2mp-clantag-test
add_executable(u2mp-clantag-test EXCLUDE_FROM_ALL ../tests/test_u2mp_clantag.cpp)
target_compile_options(u2mp-clantag-test PRIVATE -Wall -Wextra -Werror)
# u2mp start rules test (custom solo, matchmaking minimum; no game needed): ninja -C out/gpu u2mp-start-rules-test
add_executable(u2mp-start-rules-test EXCLUDE_FROM_ALL ../tests/test_u2mp_start_rules.cpp)
target_compile_options(u2mp-start-rules-test PRIVATE -Wall -Wextra -Werror)
# u2mp co-op character rules test (preset character per co-op rank; no game needed): ninja -C out/gpu u2mp-coop-rules-test
add_executable(u2mp-coop-rules-test EXCLUDE_FROM_ALL ../tests/test_u2mp_coop_rules.cpp)
target_compile_options(u2mp-coop-rules-test PRIVATE -Wall -Wextra -Werror)
# the U3 helper's host function table (src/runtime_host_api.cpp), called as the helper calls it (no game needed)
add_executable(host-api-test EXCLUDE_FROM_ALL ../tests/test_host_api.cpp ../src/runtime_host_api.cpp)
target_compile_options(host-api-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(host-api-test PRIVATE ../src)
if (WIN32)
    target_link_libraries(host-api-test PRIVATE ws2_32)
else()
    target_link_libraries(host-api-test PRIVATE -pthread)
endif()
# the U3 and U2 multiplayer level sync (src/runtime_level_sync.cpp, src/runtime_level_table_u2.cpp,
# src/runtime_text_banks.cpp): the converter's events
# as the Connecting bar, its result, the U2 level table rules,
# the converter run as a program (the test stands in for it)
add_executable(level-sync-test EXCLUDE_FROM_ALL ../tests/test_level_sync.cpp ../src/runtime_level_sync.cpp
               ../src/runtime_level_table_u2.cpp ../src/runtime_text_banks.cpp)
target_compile_options(level-sync-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(level-sync-test PRIVATE ../src)
if (NOT WIN32)
    target_link_libraries(level-sync-test PRIVATE -pthread)
endif()
# gow3: runtime unit tests (ninja -C out/gpu mp3-test videodec-test services-test).
add_executable(mp3-test EXCLUDE_FROM_ALL ../tests/test_mp3.cpp ../src/runtime_mp3.cpp ${GOW3_TEST_HOST})
add_executable(videodec-test EXCLUDE_FROM_ALL ../tests/test_videodec.cpp ${GOW3_TEST_HOST})
add_executable(services-test EXCLUDE_FROM_ALL ../tests/test_services.cpp ${GOW3_TEST_HOST})
add_executable(clocks-test EXCLUDE_FROM_ALL ../tests/test_clocks.cpp ${GOW3_TEST_HOST})
target_compile_options(clocks-test PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wno-missing-field-initializers)
target_include_directories(clocks-test PRIVATE .. ../src)
target_link_libraries(clocks-test PRIVATE ${GOW3_TEST_LIBS} -pthread)
# gow3 1 Nov 2026: runtime_isa.cpp (old-CPU instruction emulation) against the CPU, on a Windows CONTEXT or a Linux
# ucontext_t ("isa-test fast": the stubs too). Needs a CPU that has MOVBE, BMI1, LZCNT and F16C (the native side).
add_executable(isa-test EXCLUDE_FROM_ALL ../tests/test_isa.cpp ../src/runtime_isa.cpp)
target_compile_options(isa-test PRIVATE -Wall -Wextra -Werror)
target_link_libraries(isa-test PRIVATE Zydis::Zydis)
# gow3 1 Nov 2026 (#311): save data backup at unmount and repair at mount.
add_executable(savedata-test EXCLUDE_FROM_ALL ../tests/test_savedata.cpp ../src/runtime_savedata.cpp ${GOW3_TEST_HOST})
target_compile_options(savedata-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(savedata-test PRIVATE .. ../src)
target_link_libraries(savedata-test PRIVATE ${GOW3_TEST_LIBS} -pthread)
add_executable(range-names-test EXCLUDE_FROM_ALL ../tests/test_range_names.cpp ${GOW3_TEST_HOST})
target_compile_options(range-names-test PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wno-missing-field-initializers)
target_include_directories(range-names-test PRIVATE .. ../src)
target_link_libraries(range-names-test PRIVATE ${GOW3_TEST_LIBS} -pthread)
add_executable(fiber-test EXCLUDE_FROM_ALL ../tests/test_fiber.cpp shim/gow3_fiber.cpp shim/gow3_fiber_context.cpp)
target_compile_options(fiber-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(fiber-test PRIVATE -pthread)
add_executable(content-test EXCLUDE_FROM_ALL ../tests/test_content.cpp ../src/runtime_content.cpp)
target_compile_options(content-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(content-test PRIVATE .. ../src)
# Movie decoder test: the real videodec2 shim on host buffers, guest hooks stubbed out.
add_executable(videodec2-test EXCLUDE_FROM_ALL
    ../tests/test_videodec2.cpp ../tests/test_videodec2_stubs.cpp
    shim/gow3_movie.cpp shim/videodec2/videodec2.cpp shim/videodec2/videodec2_impl.cpp)
target_compile_options(videodec2-test PRIVATE -UNDEBUG)
target_compile_definitions(videodec2-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(videodec2-test PRIVATE shim shadps4)  # shim headers ahead of shadPS4's
target_link_libraries(videodec2-test PRIVATE PkgConfig::FFMPEG Boost::headers -pthread)  # FFmpeg decodes the frames
# u3fix: the PS3 improved tonemap curve (src/u3fix/tonemap_curve.cpp)
add_executable(u3-tonemap-test EXCLUDE_FROM_ALL ../tests/test_u3_tonemap_curve.cpp ${GOW3_U3FIX})
target_compile_options(u3-tonemap-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
# u3fix: the PS3 colour grading table against reference hashes (src/u3fix/lut_grading.cpp)
add_executable(u3-lut-grading-test EXCLUDE_FROM_ALL ../tests/test_u3_lut_grading.cpp ${GOW3_U3FIX})
target_compile_options(u3-lut-grading-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
# u3fix: the job counter history's stubs and counts on a stand-in image (src/u3fix/job_trace.cpp)
add_executable(u3-job-trace-test EXCLUDE_FROM_ALL ../tests/test_u3_job_trace.cpp ${GOW3_U3FIX})
target_compile_options(u3-job-trace-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(u3-job-trace-test PRIVATE ../src)
# u3fix: nine game fixes' byte changes and stubs on a stand-in image, and their rules (src/u3fix/throw_tilt.cpp and
# the others listed in the test)
add_executable(u3-game-fixes-test EXCLUDE_FROM_ALL ../tests/test_u3_game_fixes.cpp ${GOW3_U3FIX})
target_compile_options(u3-game-fixes-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(u3-game-fixes-test PRIVATE ../src)
add_executable(shared-handles-test EXCLUDE_FROM_ALL ../tests/test_shared_handles.cpp)
target_compile_options(shared-handles-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(shared-handles-test PRIVATE -pthread)
add_executable(pad-buffer-test EXCLUDE_FROM_ALL ../tests/test_pad_buffer.cpp ../src/runtime_split.cpp ${GOW3_TEST_HOST})
target_compile_options(pad-buffer-test PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wno-missing-field-initializers)
target_include_directories(pad-buffer-test PRIVATE .. ../src)
target_link_libraries(pad-buffer-test PRIVATE PkgConfig::SDL3 ${GOW3_TEST_LIBS} -pthread)
foreach(test mp3-test videodec-test services-test)
    target_compile_options(${test} PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers)
    target_include_directories(${test} PRIVATE .. ../src)
    target_link_libraries(${test} PRIVATE atrac9 PkgConfig::FFMPEG ${GOW3_TEST_LIBS} -pthread)
endforeach()
# Recomp Achievements (src/runtime_achievements.cpp) against a stand-in for RecompLauncher: ninja -C out/gpu achievements-test
add_executable(achievements-test EXCLUDE_FROM_ALL ../tests/test_achievements.cpp)
target_compile_options(achievements-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(achievements-test PRIVATE .. ../src)
target_link_libraries(achievements-test PRIVATE -pthread)
add_executable(pad-map-test EXCLUDE_FROM_ALL ../tests/test_pad_map.cpp ../src/runtime_split.cpp ${GOW3_TEST_HOST})
target_compile_options(pad-map-test PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wno-missing-field-initializers)
target_include_directories(pad-map-test PRIVATE .. ../src)
target_link_libraries(pad-map-test PRIVATE PkgConfig::SDL3 ${GOW3_TEST_LIBS} -pthread)
# the second player's pad devices (src/runtime_split.cpp, issue 31): ninja -C out/gpu split-pad-test
add_executable(split-pad-test EXCLUDE_FROM_ALL ../tests/test_split_pad.cpp ../src/runtime_split.cpp ${GOW3_U3FIX})
target_compile_options(split-pad-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(split-pad-test PRIVATE ../src)
target_link_libraries(split-pad-test PRIVATE PkgConfig::SDL3)
# each local player's view in splitscreen (src/u3fix/split_view.cpp, issue 31): ninja -C out/gpu split-view-test
add_executable(split-view-test EXCLUDE_FROM_ALL ../tests/test_split_view.cpp shim/gow3_split_view.cpp ${GOW3_U3FIX})
target_compile_options(split-view-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(split-view-test PRIVATE ../src shim)
add_executable(audio-downmix-test EXCLUDE_FROM_ALL ../tests/test_audio_downmix.cpp ${GOW3_TEST_HOST})
target_compile_options(audio-downmix-test PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wno-missing-field-initializers)
target_include_directories(audio-downmix-test PRIVATE .. ../src)
target_link_libraries(audio-downmix-test PRIVATE PkgConfig::SDL3 ${GOW3_TEST_LIBS} -pthread)
add_executable(cpu-check-test EXCLUDE_FROM_ALL ../tests/test_cpu_check.cpp)
target_compile_options(cpu-check-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(cpu-check-test PRIVATE .. ../src)
add_executable(tsc-clock-test EXCLUDE_FROM_ALL ../tests/test_tsc_clock.cpp ${GOW3_TEST_HOST})
target_compile_options(tsc-clock-test PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wno-missing-field-initializers)
target_include_directories(tsc-clock-test PRIVATE .. ../src)
target_link_libraries(tsc-clock-test PRIVATE ${GOW3_TEST_LIBS} -pthread)
if (WIN32)
    add_executable(gow3-gpu-capabilities ../tools/gpu_capabilities.cpp ../packaging/windows/gow3-gpu-capabilities.rc)
    # "Play God of War III.exe": the game with the launcher's saved settings, no launcher window.
    add_executable(gow3-play WIN32 ../packaging/windows/play.cpp ../packaging/windows/play.rc)
    target_compile_options(gow3-play PRIVATE -municode)
    target_link_options(gow3-play PRIVATE -municode)
else()
    add_executable(gow3-gpu-capabilities ../tools/gpu_capabilities.cpp)
endif()
target_link_libraries(gow3-gpu-capabilities PRIVATE Vulkan::Vulkan)

# Explicit test targets; neither launches the game nor needs a Vulkan device.
add_executable(pipeline-binary-cache-test EXCLUDE_FROM_ALL ../tests/test_pipeline_binary_cache.cpp
    ../tests/test_gpu_runtime_stubs.cpp)
target_compile_definitions(pipeline-binary-cache-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_include_directories(pipeline-binary-cache-test PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(pipeline-binary-cache-test PRIVATE gow3gpu)
target_compile_options(pipeline-binary-cache-test PRIVATE -fPIC)
add_executable(pipeline-binary-initialization-test EXCLUDE_FROM_ALL
    ../tests/test_pipeline_binary_initialization.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_compile_definitions(pipeline-binary-initialization-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_include_directories(pipeline-binary-initialization-test PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(pipeline-binary-initialization-test PRIVATE gow3gpu)
target_compile_options(pipeline-binary-initialization-test PRIVATE -fPIC)
set_source_files_properties(../tests/test_pipeline_binary_cache.cpp PROPERTIES
    COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
add_executable(motion-history-test EXCLUDE_FROM_ALL ../tests/test_motion_history.cpp)
target_compile_options(motion-history-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(motion-history-test PRIVATE ..)
add_executable(motion-shader-test EXCLUDE_FROM_ALL ../tests/test_motion_shaders.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(motion-shader-test PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(motion-shader-test PRIVATE gow3gpu)
add_executable(png-decode-test EXCLUDE_FROM_ALL ../tests/test_png_decode.cpp shim/gow3_png.cpp)
target_compile_options(png-decode-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(png-decode-test PRIVATE PkgConfig::FFMPEG)
add_executable(aliasing-test EXCLUDE_FROM_ALL ../tests/test_aliasing.cpp
    shadps4/video_core/texture_cache/aliasing.cpp shadps4/video_core/texture_cache/host_compatibility.cpp)
target_compile_options(aliasing-test PRIVATE -UNDEBUG)
target_include_directories(aliasing-test PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(aliasing-test PRIVATE Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum)
add_executable(blend-rewrite-test EXCLUDE_FROM_ALL ../tests/test_blend_rewrite.cpp)
target_compile_options(blend-rewrite-test PRIVATE -UNDEBUG)
target_include_directories(blend-rewrite-test PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(blend-rewrite-test PRIVATE Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum)
add_executable(depth-stencil-state-test EXCLUDE_FROM_ALL ../tests/test_depth_stencil_state.cpp)
add_executable(copy-region-test EXCLUDE_FROM_ALL ../tests/test_copy_region.cpp)
add_executable(async-compiler-test EXCLUDE_FROM_ALL ../tests/test_async_compiler.cpp)
target_compile_options(async-compiler-test PRIVATE -UNDEBUG)
target_include_directories(async-compiler-test PRIVATE shadps4)
add_executable(warmup-inbox-test EXCLUDE_FROM_ALL ../tests/test_warmup_inbox.cpp)
target_compile_options(warmup-inbox-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(warmup-inbox-test PRIVATE shadps4)
add_executable(async-pipeline-cache-test EXCLUDE_FROM_ALL ../tests/test_async_pipeline_cache.cpp)
target_compile_options(async-pipeline-cache-test PRIVATE -UNDEBUG)
target_include_directories(async-pipeline-cache-test PRIVATE shadps4)
target_link_libraries(async-pipeline-cache-test PRIVATE Vulkan::Vulkan)
add_executable(gcn-disasm EXCLUDE_FROM_ALL ../tests/gcn_disasm.cpp
    shadps4/shader_recompiler/frontend/decode.cpp
    shadps4/shader_recompiler/frontend/format.cpp)
target_include_directories(gcn-disasm PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(gcn-disasm PRIVATE Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum)
add_executable(async-fetch-snapshot-test EXCLUDE_FROM_ALL ../tests/test_async_fetch_snapshot.cpp
    shadps4/shader_recompiler/frontend/fetch_shader.cpp
    shadps4/shader_recompiler/frontend/decode.cpp
    shadps4/shader_recompiler/frontend/format.cpp)
target_compile_options(async-fetch-snapshot-test PRIVATE -UNDEBUG)
target_include_directories(async-fetch-snapshot-test PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(async-fetch-snapshot-test PRIVATE Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum)
target_compile_options(depth-stencil-state-test PRIVATE -UNDEBUG)
target_include_directories(depth-stencil-state-test PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(depth-stencil-state-test PRIVATE Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum)
target_compile_options(copy-region-test PRIVATE -UNDEBUG)
target_include_directories(copy-region-test PRIVATE shadps4)
target_link_libraries(copy-region-test PRIVATE Vulkan::Headers)
add_executable(ui-composition-test EXCLUDE_FROM_ALL ../tests/test_ui_composition.cpp)
target_compile_options(ui-composition-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(ui-composition-test PRIVATE ..)

add_executable(scene-resolution-test EXCLUDE_FROM_ALL ../tests/test_scene_resolution.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(scene-resolution-test PRIVATE shim shadps4 third_party/gcn/include)
# The test's Vulkan-Hpp inline methods have a different set of platform extensions
# from vk_platform.cpp. Keep them local and use an explicit dispatcher in the test.
set_source_files_properties(../tests/test_scene_resolution.cpp PROPERTIES
    COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
target_link_libraries(scene-resolution-test PRIVATE gow3gpu)
add_executable(taa-shader-test EXCLUDE_FROM_ALL ../tests/test_taa_shader.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(taa-shader-test PRIVATE shim shadps4 ${SHADER_INCLUDE} third_party/gcn/include)
set_source_files_properties(../tests/test_taa_shader.cpp PROPERTIES
    COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
target_link_libraries(taa-shader-test PRIVATE gow3gpu)
add_dependencies(taa-shader-test host_shaders)

add_executable(camera-motion-test EXCLUDE_FROM_ALL ../tests/test_camera_motion.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(camera-motion-test PRIVATE shim shadps4 ${SHADER_INCLUDE} third_party/gcn/include)
target_link_libraries(camera-motion-test PRIVATE gow3gpu)
add_dependencies(camera-motion-test host_shaders)

# Position-independent code for the three shader tests that carry their own Vulkan-Hpp inline
# copies (see the note at scene-resolution-test).
foreach(pic_test IN ITEMS scene-resolution-test taa-shader-test camera-motion-test)
    target_compile_options(${pic_test} PRIVATE -fPIC)
endforeach(pic_test)
# NDEBUG changes how Vulkan-Hpp lays out its dispatcher, so these renderer tests are built with
# NDEBUG like gow3gpu itself, in Debug configurations too. The test sources switch their
# asserts back on after the renderer headers have been included.
foreach(renderer_test IN ITEMS
        pipeline-binary-cache-test pipeline-binary-initialization-test motion-shader-test
        scene-resolution-test taa-shader-test camera-motion-test)
    target_compile_definitions(${renderer_test} PRIVATE NDEBUG)
    if(WIN32)  # each test brings the fault recovery gow3gpu calls there (compat_win.cpp); Linux has it in libc
        target_sources(${renderer_test} PRIVATE ../src/compat_win.cpp)
        target_link_libraries(${renderer_test} PRIVATE onecore)
    endif(WIN32)
endforeach(renderer_test)
# gow3: FSR 4 benchmark outside the game (tools/fsr4_bench.cpp): ninja -C out/gpu fsr4-bench.
add_executable(upscaler-support-test EXCLUDE_FROM_ALL ../tests/test_upscaler_support.cpp
    shim/gow3_settings.cpp)
target_include_directories(upscaler-support-test PRIVATE shim)
target_compile_options(upscaler-support-test PRIVATE -UNDEBUG)
add_executable(orb-multiplier-test EXCLUDE_FROM_ALL ../tests/test_orb_multiplier.cpp
    shim/gow3_orbs.cpp shim/gow3_settings.cpp)
target_include_directories(orb-multiplier-test PRIVATE shim)
target_compile_options(orb-multiplier-test PRIVATE -UNDEBUG)
add_executable(stat-multipliers-test EXCLUDE_FROM_ALL ../tests/test_stat_multipliers.cpp
    shim/gow3_settings.cpp)
target_include_directories(stat-multipliers-test PRIVATE shim)
target_compile_options(stat-multipliers-test PRIVATE -UNDEBUG)
add_executable(perf-overlay-test EXCLUDE_FROM_ALL ../tests/test_perf_overlay.cpp
    shim/gow3_settings.cpp)
target_include_directories(perf-overlay-test PRIVATE shim)
target_compile_options(perf-overlay-test PRIVATE -UNDEBUG)
# the performance log without the renderer (shim/gow3_perf_log.h): no user folder or account in it, its costs
add_executable(perf-log-test EXCLUDE_FROM_ALL ../tests/test_perf_log.cpp shim/gow3_perf_log.cpp)
target_include_directories(perf-log-test PRIVATE shim)
target_compile_options(perf-log-test PRIVATE -UNDEBUG)
target_link_libraries(perf-log-test PRIVATE -pthread)
# the notification queue behind uncharted_toast (shim/gow3_toast.h)
add_executable(toast-test EXCLUDE_FROM_ALL ../tests/test_toast.cpp shim/gow3_toast.cpp)
target_include_directories(toast-test PRIVATE shim)
target_compile_options(toast-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_executable(cheat-hooks-test EXCLUDE_FROM_ALL ../tests/test_cheat_hooks.cpp)
target_compile_options(cheat-hooks-test PRIVATE -UNDEBUG)
add_executable(signatures-test EXCLUDE_FROM_ALL ../tests/test_signatures.cpp)
target_compile_options(signatures-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_executable(readback-queue-test EXCLUDE_FROM_ALL ../tests/test_readback_queue.cpp)
target_include_directories(readback-queue-test PRIVATE shadps4)
target_compile_options(readback-queue-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_executable(ring-reuse-test EXCLUDE_FROM_ALL ../tests/test_ring_reuse.cpp)
target_include_directories(ring-reuse-test PRIVATE shadps4)
target_compile_options(ring-reuse-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_executable(sampler-memo-test EXCLUDE_FROM_ALL ../tests/test_sampler_memo.cpp)
target_include_directories(sampler-memo-test PRIVATE shadps4)
target_compile_options(sampler-memo-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_executable(gpu-write-notes-test EXCLUDE_FROM_ALL ../tests/test_gpu_write_notes.cpp)
target_include_directories(gpu-write-notes-test PRIVATE shadps4)
target_compile_options(gpu-write-notes-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_executable(range-set-test EXCLUDE_FROM_ALL ../tests/test_range_set.cpp)
target_include_directories(range-set-test PRIVATE shadps4)
target_compile_options(range-set-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_executable(fence-parts-test EXCLUDE_FROM_ALL ../tests/test_fence_parts.cpp)
target_include_directories(fence-parts-test PRIVATE shadps4)
target_compile_options(fence-parts-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(fence-parts-test PRIVATE -pthread)
add_executable(pipe-drain-wait-test EXCLUDE_FROM_ALL ../tests/test_pipe_drain_wait.cpp)
target_include_directories(pipe-drain-wait-test PRIVATE shadps4)
target_compile_options(pipe-drain-wait-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(pipe-drain-wait-test PRIVATE -pthread)
if(WIN32)
    target_link_libraries(pipe-drain-wait-test PRIVATE synchronization)
endif()
add_executable(wait-diagnostics-test EXCLUDE_FROM_ALL ../tests/test_wait_diagnostics.cpp)
target_include_directories(wait-diagnostics-test PRIVATE shadps4)
target_compile_options(wait-diagnostics-test PRIVATE -UNDEBUG)
# what a render pass asks of a tile-based GPU (video_core/renderer_vulkan/vk_pass_stats.h)
add_executable(pass-stats-test EXCLUDE_FROM_ALL ../tests/test_pass_stats.cpp)
target_include_directories(pass-stats-test PRIVATE shadps4)
target_compile_options(pass-stats-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
# the Metal encoders MoltenVK makes of a command buffer (video_core/renderer_vulkan/vk_encoder_stats.h)
add_executable(encoder-stats-test EXCLUDE_FROM_ALL ../tests/test_encoder_stats.cpp)
target_include_directories(encoder-stats-test PRIVATE shadps4)
target_compile_options(encoder-stats-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
# a quad list drawn as a triangle list (video_core/renderer_vulkan/vk_quad_list.h)
add_executable(quad-list-test EXCLUDE_FROM_ALL ../tests/test_quad_list.cpp)
target_include_directories(quad-list-test PRIVATE shadps4)
target_compile_options(quad-list-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_executable(graphics-settings-test EXCLUDE_FROM_ALL ../tests/test_graphics_settings.cpp
    shim/gow3_settings.cpp)
target_include_directories(graphics-settings-test PRIVATE shim)
target_compile_options(graphics-settings-test PRIVATE -UNDEBUG)
add_executable(actor-hook-test EXCLUDE_FROM_ALL ../tests/test_actor_hook.cpp)
target_include_directories(actor-hook-test PRIVATE shim)
target_compile_options(actor-hook-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_executable(readback-sources-test EXCLUDE_FROM_ALL ../tests/test_readback_sources.cpp)
target_include_directories(readback-sources-test PRIVATE shadps4)
target_compile_options(readback-sources-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_executable(page-state-test EXCLUDE_FROM_ALL ../tests/test_page_state.cpp)
target_include_directories(page-state-test PRIVATE ../tests/stubs shim shadps4)
target_link_libraries(page-state-test PRIVATE Boost::headers)
target_compile_options(page-state-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
# small renderer rules over plain numbers: HTILE clears of a grown depth image, stencil-plane copies, DMA windows of
# all shader stages, the low video memory rule, large staging buffer reuse and trimming
add_executable(gpu-rules-test EXCLUDE_FROM_ALL ../tests/test_gpu_rules.cpp)
target_include_directories(gpu-rules-test PRIVATE shadps4)
target_compile_options(gpu-rules-test PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wno-missing-field-initializers)
# the stub space near the guest image (src/near_reserve.cpp): its piece cursor and its memory on this system
add_executable(near-reserve-test EXCLUDE_FROM_ALL ../tests/test_near_reserve.cpp ../src/near_reserve.cpp)
target_include_directories(near-reserve-test PRIVATE ../src)
target_compile_options(near-reserve-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(near-reserve-test PRIVATE -pthread)

add_executable(fsr4-bench EXCLUDE_FROM_ALL tools/fsr4_bench.cpp
    shadps4/video_core/renderer_vulkan/fsr411/fsr411.cpp)
target_include_directories(fsr4-bench PRIVATE shadps4/video_core/renderer_vulkan/fsr411)
target_link_libraries(fsr4-bench PRIVATE ffx-vulkan::fsr4-v07-vulkan ffx-vulkan::fsr4-v07-assets Vulkan::Vulkan)

add_executable(cheat-hook-test ../tests/test_cheat_hook.cpp)
target_compile_options(cheat-hook-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
