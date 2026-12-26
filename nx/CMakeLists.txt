# h2nx: Halo 2 on Linux, and from there the Nintendo Switch.
#
# This build sits beside upstream's halo2-native-tu15/CMakeLists.txt (Windows,
# Direct3D 11) and leaves it untouched, so upstream's changes merge cleanly.
# It compiles the lifted game code (halo2-native-tu15/src/recomp/gen, made by
# scripts/lift.sh), upstream's portable game files, the vendored toolkit, and
# h2nx's own platform layer in nx/src.
#
#   cmake -S nx -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
#   ninja -C build-linux
#
# Run it from halo2-native-tu15/ (it opens game/default.xbe from there).
#
# The Switch: scripts/build-switch.sh (devkitPro's toolchain file sets
# NINTENDO_SWITCH and __SWITCH__) makes build-switch/h2nx.nro.
cmake_minimum_required(VERSION 3.20)
project(h2nx C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(WIN32)
    message(FATAL_ERROR "nx/ is the Linux/Switch build; on Windows use halo2-native-tu15/CMakeLists.txt")
endif()

set(H2_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../halo2-native-tu15")
set(XBOXRECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../xboxrecomp-toolkit" CACHE PATH "xboxrecomp toolkit")

# No folder paths of the PC a build was made on end up in it (__FILE__ in
# assert and log messages, debug information): the checkout becomes "" and
# the build folder "build/". The last matching map wins, so the build folder,
# usually inside the checkout, comes second.
get_filename_component(H2NX_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
add_compile_options("-ffile-prefix-map=${H2NX_ROOT}/=" "-ffile-prefix-map=${CMAKE_BINARY_DIR}/=build/")

if(NINTENDO_SWITCH)
    add_compile_options(-fno-math-errno)
else()
    add_compile_options(-pthread -fno-math-errno)
endif()
# The Switch's memory model (the toolkit's guest_ptr.h, guest_pagemap.c): the
# guest's 4 GB through a page map, device registers checked on each access
# instead of trapped. Always on for the Switch; -DH2NX_PAGEMAP=ON tests it on
# the desktop.
option(H2NX_PAGEMAP "Guest memory through the page map, as on the Switch" OFF)
if(H2NX_PAGEMAP OR NINTENDO_SWITCH)
    add_compile_definitions(XBOX_PAGEMAP=1)
endif()
# Guest RAM and the contiguous window in one host block, the window's 64 MB
# after RAM's (guest_pagemap.c), so the lifted code's fast guest address needs
# no base select (recomp_types.h xbox_fast_host; the stack path tests bit 31
# only). The Switch, where RAM's base is a register (x28).
option(H2NX_WINDOW_AFTER_RAM "RAM and the contiguous window in one block (Switch)" ON)
if(NINTENDO_SWITCH AND H2NX_WINDOW_AFTER_RAM)
    add_compile_definitions(XBOX_WINDOW_AFTER_RAM=1)
endif()
# The game's x86 registers (eax..esp, the x87 stack top) in CPU registers
# w19-w26, and the rest of its per-thread state in one block reached through
# x27, instead of __thread variables: on the Switch every __thread access is a
# call to __aarch64_read_tp (44% of all calls in the game's code), and any
# guest store forced a reload. Every C file, the toolkit's included, gets the
# header first so none of them uses those registers for anything else
# (xboxrecomp-toolkit/src/kernel/xbox_guest_regs.h; after SSX3NX).
option(H2NX_GUEST_REGS "Keep the game's x86 registers in CPU registers (Switch)" ON)
if(NINTENDO_SWITCH AND H2NX_GUEST_REGS)
    add_compile_definitions(XBOX_GUEST_REGS=1)
    add_compile_options("$<$<COMPILE_LANGUAGE:C>:-include${XBOXRECOMP_DIR}/src/kernel/xbox_guest_regs.h>")
    # GCC's IPA-RA (which registers a function in the same file actually
    # changes) loses assignments to these register variables around calls to
    # such functions: in c_sound_effects::add_sends (sub_002B9450, a cold
    # block calling recomp_cvt_si32.constprop.0) GCC 15.2 loaded the mix-bin
    # count again but indexed the store with eax's old value, a float in
    # decibels, and The Oracle crashed (issue 1). Without IPA-RA every call
    # is taken to change any call-clobbered register, and the value is kept.
    add_compile_options(-fno-ipa-ra)
    # The thread entry goes into the executable itself: in the kernel library
    # it came before the libraries that call it and was never linked.
    set(H2NX_GUEST_REGS_SOURCES "${XBOXRECOMP_DIR}/src/kernel/xbox_guest_regs.c")
    # xmm0-xmm7 too, in v8-v15: in the thread's block every SSE operation went
    # through memory (recomp_types.h, XBOX_XMM_IN_CPU).
    option(H2NX_XMM_REGS "Keep the game's XMM registers in CPU registers (Switch)" ON)
    if(H2NX_XMM_REGS)
        add_compile_definitions(XBOX_XMM_REGS=1)
    endif()
endif()
# The lifted code's guest memory as a flat 4 GB window, one add an access
# (recomp_types.h XBOX_FLAT_CODE, guest_pagemap.c flat_map).
option(H2NX_FLAT_GUEST "The game's code reaches guest memory through a flat window (Switch)" ON)
if(NINTENDO_SWITCH AND H2NX_FLAT_GUEST AND H2NX_GUEST_REGS AND H2NX_WINDOW_AFTER_RAM)
    set(H2NX_FLAT TRUE)
    add_compile_definitions(XBOX_FLAT_GUEST=1)
endif()

if(NINTENDO_SWITCH)
    # After SSX3NX's CMakeLists.txt. The Vulkan renderer runs on mesa-switch's
    # NVK (NVK_SDK: portlibs/switch of the NVK SDK download).
    set(NVK_SDK "" CACHE PATH "mesa-switch NVK install prefix (portlibs/switch of the NVK SDK)")
    if(NOT EXISTS "${NVK_SDK}/lib/cmake/Vulkan/VulkanConfig.cmake")
        message(FATAL_ERROR "NVK_SDK=${NVK_SDK} has no Vulkan: the Switch build needs mesa-switch NVK")
    endif()
    list(PREPEND CMAKE_PREFIX_PATH "${NVK_SDK}")
    # The toolkit's input layer reads controllers through SDL2 (no SDL video
    # or audio on the console). Found here and made global so every
    # subdirectory sees the same targets, its static link list taking
    # mesa-switch's EGL/glapi instead of devkitPro's older Mesa (they clash).
    find_package(SDL2 REQUIRED)
    foreach(_t SDL2::SDL2-static SDL2::SDL2 SDL2::SDL2main)
        if(TARGET ${_t})
            get_target_property(_aliased ${_t} ALIASED_TARGET)
            if(NOT _aliased)
                set_target_properties(${_t} PROPERTIES IMPORTED_GLOBAL TRUE)
            endif()
        endif()
    endforeach()
    if(TARGET SDL2::SDL2-static AND EXISTS "${NVK_SDK}/lib/libEGL.a")
        get_target_property(_sdl_libs SDL2::SDL2-static INTERFACE_LINK_LIBRARIES)
        set(_sdl_new "")
        foreach(l IN LISTS _sdl_libs)
            if(l STREQUAL "EGL" OR l STREQUAL "-lEGL")
                list(APPEND _sdl_new "${NVK_SDK}/lib/libEGL.a")
            elseif(l STREQUAL "glapi" OR l STREQUAL "-lglapi")
                list(APPEND _sdl_new "${NVK_SDK}/lib/libglapi.a")
            elseif(NOT (l STREQUAL "drm_nouveau" OR l STREQUAL "-ldrm_nouveau"))
                list(APPEND _sdl_new "${l}")
            endif()
        endforeach()
        set_target_properties(SDL2::SDL2-static PROPERTIES INTERFACE_LINK_LIBRARIES "${_sdl_new}")
    endif()
    # Halo 2's Direct3D is part of the lifted game and drives the toolkit's
    # pushbuffer executor directly: no D3D8 layer (and no GL) on the console.
    set(XBOXRECOMP_BUILD_D3D8 OFF CACHE BOOL "" FORCE)
endif()
if(APPLE)
    set(XBOXRECOMP_BUILD_D3D8 OFF CACHE BOOL "" FORCE)
endif()
# The game's own DSP programs (effects, mix) as C: scripts/lift-dsp.sh. Without
# the file they are interpreted.
set(XBOX_DSP_XLAT "${H2_DIR}/src/recomp/dsp/dsp_programs.c" CACHE FILEPATH "the game's DSP programs as C")
add_subdirectory(${XBOXRECOMP_DIR} ${CMAKE_BINARY_DIR}/xboxrecomp)

# The lifted code, or a copy of it made by tools/profile_gen.py.
set(H2NX_GEN_DIR "${H2_DIR}/src/recomp/gen" CACHE PATH "the lifted game code")
file(GLOB H2_GEN_SOURCES CONFIGURE_DEPENDS "${H2NX_GEN_DIR}/*.c")
if(NOT H2_GEN_SOURCES)
    message(FATAL_ERROR "No generated code in ${H2NX_GEN_DIR}: run scripts/lift.sh first")
endif()

# The h2nx Settings picture: assets/settings-picture's PNG as the game's
# texture (scripts/picture_bake.py), linked in by src/picture_pack.S. Without
# Python: an empty one, and no picture.
find_package(Python3 COMPONENTS Interpreter)
set(H2NX_PICTURE_DIR "${CMAKE_BINARY_DIR}/picture")
set(H2NX_PICTURE_BIN "${H2NX_PICTURE_DIR}/settings-picture.bin")
set(H2NX_PICTURE_PNG "${CMAKE_CURRENT_SOURCE_DIR}/../assets/settings-picture/settings-picture.png")
file(MAKE_DIRECTORY "${H2NX_PICTURE_DIR}")
if(Python3_FOUND)
    add_custom_command(
        OUTPUT "${H2NX_PICTURE_BIN}"
        COMMAND ${Python3_EXECUTABLE} -I "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/picture_bake.py"
                --png "${H2NX_PICTURE_PNG}" --out "${H2NX_PICTURE_BIN}"
        DEPENDS "${H2NX_PICTURE_PNG}" "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/picture_bake.py"
        COMMENT "Baking the settings picture"
        VERBATIM)
else()
    message(WARNING "Python missing: the build has no h2nx Settings picture")
    file(WRITE "${H2NX_PICTURE_BIN}" "")
endif()
enable_language(ASM)
set_source_files_properties(src/picture_pack.S PROPERTIES OBJECT_DEPENDS "${H2NX_PICTURE_BIN}"
                            COMPILE_OPTIONS "-Wa,-I${H2NX_PICTURE_DIR}")

add_executable(h2nx
    ${H2NX_GUEST_REGS_SOURCES}
    src/picture_pack.S
    "${H2NX_PICTURE_BIN}"
    src/nx_main.c
    src/nx_hooks.c
    src/nx_snap.c
    src/nx_memlive.c
    src/h2nx_settings.c
    src/h2nx_clock.c
    src/h2nx_guest.c
    src/h2nx_menu.c
    src/h2nx_picture.c
    src/h2nx_split.c
    # Upstream's game files that are portable as they are.
    ${H2_DIR}/src/recomp_manual.c
    ${H2_DIR}/src/h2_switch_cases.c
    # smooth motion between the game's 30 Hz updates, for 60 fps (docked)
    ${H2_DIR}/src/h2_interp.c
    ${H2_GEN_SOURCES}
)
target_include_directories(h2nx PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${H2_DIR}/src
    ${H2_DIR}/src/recomp
    ${H2NX_GEN_DIR}
    ${XBOXRECOMP_DIR}/include
    ${XBOXRECOMP_DIR}/src
)
set_source_files_properties(${H2_DIR}/src/h2_interp.c PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/src/winshim")
if(NINTENDO_SWITCH)
    # libnx and its newlib: no libdl. nx_switch.c: the console's host layer.
    target_sources(h2nx PRIVATE src/nx_switch.c)
    # the start menu, and the disc image: read as a drive, or unpacked
    target_sources(h2nx PRIVATE src/h2nx_xiso.c src/h2nx_disc.c src/h2nx_disc_nx.c src/h2nx_install.c
        src/h2nx_start.c src/h2nx_start_nx.c src/h2nx_ui.c src/h2nx_cpu_nx.c src/h2nx_xbe.c)
    # the player's 1.5 executables, so that the card needs only the .nro and
    # the disc image (scripts/xbe_bake.py)
    set(H2NX_GAME_FILES "${H2_DIR}/game" CACHE PATH "the folder with the 1.5 default.xbe and downloader.xbe")
    set(H2NX_XBE_DIR "${CMAKE_BINARY_DIR}/xbe")
    file(MAKE_DIRECTORY "${H2NX_XBE_DIR}")
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_custom_command(
        OUTPUT "${H2NX_XBE_DIR}/xbe.pack"
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/xbe_bake.py"
                "${H2NX_GAME_FILES}" "${H2NX_XBE_DIR}/xbe.pack"
        DEPENDS "${H2NX_GAME_FILES}/default.xbe" "${H2NX_GAME_FILES}/downloader.xbe"
                "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/xbe_bake.py"
        COMMENT "Packing the 1.5 executables"
        VERBATIM)
    set_source_files_properties(src/xbe_pack.S PROPERTIES OBJECT_DEPENDS "${H2NX_XBE_DIR}/xbe.pack"
                                COMPILE_OPTIONS "-Wa,-I${H2NX_XBE_DIR}")
    target_sources(h2nx PRIVATE src/xbe_pack.S "${H2NX_XBE_DIR}/xbe.pack")
    # xboxrecomp.h names the D3D8 layer's header (declarations only; the
    # layer itself is not built here)
    target_include_directories(h2nx PRIVATE ${XBOXRECOMP_DIR}/src/d3d)
    target_link_libraries(h2nx PRIVATE xboxrecomp nx m)
elseif(APPLE)
    # macOS: scripts/sound-effects.sh builds this, without a window, to read
    # the game's sound programs. No nx_prof.c (Linux's profiler) and no D3D8
    # layer (nor its libepoxy): only that layer's header, as on the Switch.
    target_include_directories(h2nx PRIVATE ${XBOXRECOMP_DIR}/src/d3d)
    target_link_libraries(h2nx PRIVATE xboxrecomp m)
else()
    # nx_prof.c: the desktop's sampling profiler (ITIMER_PROF).
    target_sources(h2nx PRIVATE src/nx_prof.c)
    target_link_libraries(h2nx PRIVATE xboxrecomp m dl)
endif()
# zlib, for h2nx_picture.c (the settings picture's texture): on the console the
# portlibs header and the library NVK already links; on the PC the system's.
if(NINTENDO_SWITCH)
    find_path(CRT_ZLIB_INCLUDE zlib.h HINTS "$ENV{DEVKITPRO}/portlibs/switch/include")
    if(NOT CRT_ZLIB_INCLUDE)
        message(FATAL_ERROR "no zlib.h for the Switch (devkitPro portlibs switch-zlib)")
    endif()
    set_source_files_properties(src/h2nx_picture.c src/h2nx_xbe.c PROPERTIES INCLUDE_DIRECTORIES "${CRT_ZLIB_INCLUDE}")
    target_link_libraries(h2nx PRIVATE z)
else()
    find_package(ZLIB REQUIRED)
    target_link_libraries(h2nx PRIVATE ZLIB::ZLIB)
endif()
# nx_snap.c notes each flipped frame on its way to the window.
# Apple's linker has no --wrap: the Mac build does without (nx_snap.c).
if(NOT APPLE)
    target_link_options(h2nx PRIVATE -Wl,--wrap=xbox_FramebufferWindowPresent)
endif()

# The Vulkan renderer (nx/vk, from SSX3NX) behind the toolkit's back-end
# interface (src/nx_vk_backend.c). Off: the toolkit's software rasteriser.
option(H2NX_VULKAN "Build the Vulkan renderer" ON)
if(H2NX_VULKAN)
    add_subdirectory(vk ${CMAKE_BINARY_DIR}/vk)
    target_sources(h2nx PRIVATE src/nx_vk_backend.c src/nx_render_thread.c src/nx_wide.c log.c)
    target_link_libraries(h2nx PRIVATE vkr)
    target_compile_definitions(h2nx PRIVATE H2NX_VULKAN=1)
endif()

# The lifted code: x86 integer semantics (wrapping, type punning) and pointer
# casts the generator writes freely. Same settings as SSX3NX's Linux build.
target_compile_options(h2nx PRIVATE -fno-strict-aliasing -fwrapv
    -Wno-int-conversion -Wno-incompatible-pointer-types)
# No fused multiply-adds: x86 rounds the product first, and two machines in
# lockstep co-op must come to the same bits.
set_property(SOURCE ${H2_GEN_SOURCES} APPEND PROPERTY COMPILE_OPTIONS -ffp-contract=off)
if(NINTENDO_SWITCH)     # it takes a window + register sum apart again (recomp_types.h XBOX_PTR_F)
    set_property(SOURCE ${H2_GEN_SOURCES} APPEND PROPERTY COMPILE_OPTIONS -fno-tree-reassoc)
endif()
option(H2NX_GEN_O3 "Build the lifted game code at -O3" OFF)
if(H2NX_GEN_O3)
    set_source_files_properties(${H2_GEN_SOURCES} PROPERTIES COMPILE_OPTIONS "-O3")
endif()
# devkitA64's GCC 15.2 stops with an internal compiler error in its AArch64
# load/store pair fusion (pair-fusion.cc:1997, fuse_pair) on recomp_0059.c
# once guest RAM's base lives in x28 (xbox_guest_regs.h); either copy of the
# pass alone still fails, both off compile it (2026-12-07). Only the lifted
# code is built without them.
if(NINTENDO_SWITCH)
    set_property(SOURCE ${H2_GEN_SOURCES} APPEND PROPERTY COMPILE_OPTIONS
        -mno-early-ldp-fusion -mno-late-ldp-fusion)
    # Each function a section of its own, the busiest first (functions by
    # their share of the console's samples, scripts/hot_functions.py): 54 MB of
    # code in 4 KB pages, and half the game thread's time in 2.7 MB of it.
    set_property(SOURCE ${H2_GEN_SOURCES} APPEND PROPERTY COMPILE_OPTIONS -ffunction-sections)
    set(H2NX_HOT_FUNCTIONS "${CMAKE_CURRENT_SOURCE_DIR}/hot-functions.ld")
    if(EXISTS "${H2NX_HOT_FUNCTIONS}")
        target_link_options(h2nx PRIVATE "-Wl,--section-ordering-file=${H2NX_HOT_FUNCTIONS}")
        set_property(TARGET h2nx APPEND PROPERTY LINK_DEPENDS "${H2NX_HOT_FUNCTIONS}")
    endif()
endif()
# The title's own code touches no register that needs the test (counted on the
# desktop over a few minutes of each of the 13 levels, 2026-12-10): the
# MCPX's only the XDK's libraries touch, the lowest at 0x0033D410. The NV2A's
# (mapped in the window) three of the title's functions read, 0x0012FBB0,
# 0x00130BD0 and 0x00130C60, and throw the value away (an inlined D3D busy
# test). So files that hold nothing else leave the test out.
if(H2NX_FLAT)
    foreach(f ${H2_GEN_SOURCES})
        file(STRINGS "${f}" _subs REGEX "^void sub_[0-9A-F]+\\(void\\)")
        if(_subs)
            list(GET _subs -1 _last)
            string(REGEX REPLACE "^void sub_([0-9A-F]+).*" "\\1" _last "${_last}")
            if(_last STRLESS "0033C000")
                set_property(SOURCE "${f}" APPEND PROPERTY COMPILE_OPTIONS -DRECOMP_NO_DEVICES)
            endif()
        endif()
    endforeach()
endif()

# The Switch: h2nx.nro for the Homebrew Menu, and h2nx.sym (addresses,
# sizes and names) beside it for reading crash addresses.
if(NINTENDO_SWITCH)
    # a plain variable, not a cache entry: a build folder from an earlier
    # version would otherwise keep showing that version
    set(H2NX_VERSION "1.1.0")
    nx_generate_nacp(h2nx.nacp
        NAME "h2nx"
        AUTHOR "h2nx contributors"
        VERSION "${H2NX_VERSION}")
    nx_create_nro(h2nx
        OUTPUT "${CMAKE_BINARY_DIR}/h2nx.nro"
        NACP h2nx.nacp
        ICON "${CMAKE_CURRENT_SOURCE_DIR}/switch/icon.jpg")
    add_custom_command(TARGET h2nx POST_BUILD
        COMMAND sh -c "\"$0\" -n -S --defined-only \"$1\" | grep ' [TtWw] ' > \"$2\""
                "${CMAKE_NM}" "$<TARGET_FILE:h2nx>" "${CMAKE_BINARY_DIR}/h2nx.sym"
        VERBATIM)
endif()
