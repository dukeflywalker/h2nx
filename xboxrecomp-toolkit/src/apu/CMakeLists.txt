# MCPX APU Emulation Library
# Extracted from xemu (https://github.com/xemu-project/xemu)
#
# Voice Processor (VP): ADPCM/PCM decode, sample mixing, envelopes, filters
# Global Processor (GP) and Encode Processor (EP): the title's own DSP
#   programs, interpreted (apu_gpep.c, dsp/); RECOMP_APU_DSP=0: not run, a
#   plain mixdown (apu_dsp.c)

add_library(xbox_apu STATIC
    apu_core.c
    apu_vp.c
    apu_dsp.c
    apu_gpep.c
    dsp/dsp.c
    dsp/dsp_cpu.c
    dsp/dsp_dma.c
    apu_mmio_hook.c
    apu_xaudio2.c
    apu_wav.c
)
if(NINTENDO_SWITCH)
    # h2nx: libnx audout (after SSX3NX's Switch backend): SDL's Switch
    # audio driver keeps one buffer at the device and stutters.
    target_sources(xbox_apu PRIVATE apu_audout_nx.c)
else()
    target_sources(xbox_apu PRIVATE apu_sdl2.c)
endif()

# The title's DSP programs, translated ahead of time (tools/dsp/dsp_translate.py):
# the generated file, if there is one. Without it they are interpreted.
set(XBOX_DSP_XLAT "" CACHE FILEPATH "the title's DSP programs as C (tools/dsp/dsp_translate.py)")
if(XBOX_DSP_XLAT AND EXISTS "${XBOX_DSP_XLAT}")
    target_sources(xbox_apu PRIVATE "${XBOX_DSP_XLAT}")
    set_source_files_properties("${XBOX_DSP_XLAT}" PROPERTIES COMPILE_OPTIONS "-O3;-w")
    target_compile_definitions(xbox_apu PRIVATE DSP_XLAT=1)
    target_include_directories(xbox_apu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/dsp)
endif()

# The voice processor's inner loops (apu_vp_kern.h) want the vectorizer.
if(NOT MSVC)
    set_source_files_properties(apu_vp.c apu_gpep.c dsp/dsp_dma.c PROPERTIES COMPILE_OPTIONS "-O3")
endif()

target_include_directories(xbox_apu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# qemu_shim.h lives in nv2a/ - shared QEMU type abstraction
target_include_directories(xbox_apu PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../nv2a
)

if(MSVC)
    target_compile_options(xbox_apu PRIVATE
        /W3
        /wd4244  # conversion warnings (float/double/int)
        /wd4146  # unary minus on unsigned
        /wd4267  # size_t to int conversion
    )
    target_compile_definitions(xbox_apu PRIVATE
        _CRT_SECURE_NO_WARNINGS
        _USE_MATH_DEFINES
    )
endif()

if(WIN32)
    # xaudio2_8 for XAudio2Create, which apu_xaudio2.c calls directly.
    # It was missing: nothing had ever referenced this library from a linked
    # target, so the archive was built and never pulled in, and the first
    # target to actually call into the APU failed at link with an undefined
    # XAudio2Create rather than at build time here.
    target_link_libraries(xbox_apu PRIVATE platform kernel32 winmm xaudio2_8 ole32)
elseif(NINTENDO_SWITCH)
    target_link_libraries(xbox_apu PRIVATE platform nx m)
else()
    # POSIX (macOS, Linux): platform layer (Win32 primitives on POSIX),
    # SDL2 for the audio device (apu_sdl2.c) and libm
    find_package(SDL2 REQUIRED)
    target_link_libraries(xbox_apu PRIVATE platform SDL2::SDL2 m)
endif()
