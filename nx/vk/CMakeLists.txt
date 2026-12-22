# Vulkan renderer. Standalone: `cmake -S src/vk -B build-vk && ninja -C build-vk`
# builds vkr_selftest. The game links the vkr library target.
cmake_minimum_required(VERSION 3.20)
if(NOT PROJECT_NAME)
    project(vkr C)
endif()

if(NINTENDO_SWITCH)
    # Switch: NVK from mesa-switch, linked in statically (no loader). NVK_SDK
    # is its install prefix (the "mesa-switch-nvk-sdk" download's
    # portlibs/switch). After OpenTrickyNX's xboxrecomp/src/d3d/CMakeLists.txt.
    set(NVK_SDK "" CACHE PATH "mesa-switch install prefix (include/vulkan, lib/libvulkan.a)")
    if(NOT EXISTS "${NVK_SDK}/lib/cmake/Vulkan/VulkanConfig.cmake")
        message(FATAL_ERROR "SSX3_VULKAN on the Switch needs NVK_SDK (mesa-switch with NVK); "
                            "got '${NVK_SDK}'. Or configure with -DSSX3_VULKAN=OFF.")
    endif()
    # its dependencies from the SDK itself when they are there, else portlibs
    foreach(dep ELF:elf EXPAT:expat ZSTD:zstd Z:z)
        string(REPLACE ":" ";" dep "${dep}")
        list(GET dep 0 var)
        list(GET dep 1 lib)
        if(EXISTS "${NVK_SDK}/lib/lib${lib}.a")
            set(_VULKAN_SWITCH_${var}_LIBRARY "${NVK_SDK}/lib/lib${lib}.a" CACHE FILEPATH "" FORCE)
        endif()
    endforeach()
    # NVK calls nothing in libelf, which devkitPro does not package
    find_library(_VULKAN_SWITCH_ELF_LIBRARY elf)
    if(NOT _VULKAN_SWITCH_ELF_LIBRARY)
        set(_VULKAN_SWITCH_ELF_LIBRARY m CACHE STRING "" FORCE)
    endif()
    # set ahead: the Switch toolchain only searches its own sysroot
    set(Vulkan_LIBRARY "${NVK_SDK}/lib/libvulkan.a" CACHE FILEPATH "" FORCE)
    set(Vulkan_INCLUDE_DIR "${NVK_SDK}/include" CACHE PATH "" FORCE)
    include("${NVK_SDK}/lib/cmake/Vulkan/VulkanConfig.cmake")
    if(NOT Vulkan_FOUND)
        message(FATAL_ERROR "NVK_SDK=${NVK_SDK}: VulkanConfig.cmake found no usable Vulkan")
    endif()
else()
    find_package(Vulkan REQUIRED)
endif()

# GLSL -> SPIR-V on the build host (SPIR-V is target-independent): glslc, or
# glslangValidator where only that is installed.
find_program(GLSLC glslc)
if(GLSLC)
    set(VKR_GLSL ${GLSLC} --target-env=vulkan1.3 -O)
else()
    find_program(GLSLANGVALIDATOR glslangValidator)
    if(NOT GLSLANGVALIDATOR)
        message(FATAL_ERROR "Neither glslc nor glslangValidator found (GLSL -> SPIR-V)")
    endif()
    set(VKR_GLSL ${GLSLANGVALIDATOR} -V --target-env vulkan1.3)
    # Unoptimised SPIR-V is many times slower for the Switch driver to turn
    # into GPU code: the first start took minutes instead of about 30 seconds.
    message(WARNING "glslc not found: shaders are built without optimisation, "
        "and the first start on the Switch will be very slow. Install glslc "
        "(Debian/Ubuntu: glslc, Arch: shaderc).")
endif()

# h2nx: VKR_GEN_FROM=<another build's vkr_gen folder> builds only vkr and
# vkr_make_cache, with that build's shaders as they are. scripts/
# make-shader-cache.sh gives the Switch build's: the cache is then made from
# exactly the shaders in the .nro, and they are not compiled a second time.
set(VKR_GEN_FROM "" CACHE PATH "use the generated shaders of another build (its vkr_gen folder)")
if(VKR_GEN_FROM AND NOT NINTENDO_SWITCH)
    if(NOT EXISTS "${VKR_GEN_FROM}/pipe_list_gen.h")
        message(FATAL_ERROR "VKR_GEN_FROM=${VKR_GEN_FROM} has no generated shaders")
    endif()
    enable_language(ASM)
    find_package(ZLIB REQUIRED)
    set_source_files_properties(crt_pack.S PROPERTIES OBJECT_DEPENDS "${VKR_GEN_FROM}/crt.pack"
                                COMPILE_OPTIONS "-Wa,-I${VKR_GEN_FROM}")
    add_library(vkr STATIC vkr.c crt_chain.c crt_pack.S)
    target_include_directories(vkr PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" PRIVATE "${VKR_GEN_FROM}")
    target_link_libraries(vkr PUBLIC Vulkan::Vulkan ZLIB::ZLIB m)
    add_executable(vkr_make_cache vkr_make_cache.c)
    target_link_libraries(vkr_make_cache PRIVATE vkr)
    target_sources(vkr_make_cache PRIVATE ../log.c)
    return()
endif()

set(VKR_GEN "${CMAKE_CURRENT_BINARY_DIR}/vkr_gen")
file(MAKE_DIRECTORY "${VKR_GEN}")

# vkr_shader(<stage> [<base>]): shaders/<base>.<stage> (default base xbox)
# -> vkr_gen/<name>_spv.h with the array <name>_spv, name = xbox_<stage>, or
# <base>_<stage> for another base.
function(vkr_shader stage)
    set(base "xbox")
    set(name "xbox_${stage}")
    if(ARGC GREATER 1)
        set(base "${ARGV1}")
        set(name "${ARGV1}_${stage}")
    endif()
    set(src "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${base}.${stage}")
    set(spv "${VKR_GEN}/${name}.spv")
    set(hdr "${VKR_GEN}/${name}_spv.h")
    add_custom_command(
        OUTPUT "${hdr}"
        COMMAND ${VKR_GLSL} -o "${spv}" "${src}"
        COMMAND ${CMAKE_COMMAND} -DIN=${spv} -DOUT=${hdr} -DNAME=${name}_spv
                -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_spv.cmake"
        DEPENDS "${src}" "${CMAKE_CURRENT_SOURCE_DIR}/embed_spv.cmake"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene_common.glsl"
        VERBATIM)
    set(VKR_HEADERS ${VKR_HEADERS} "${hdr}" PARENT_SCOPE)
endfunction()
# vkr_shader_variant(<stage> <base> <name> <define> [<define>...]): the same
# source built with -D<define> into <name>_spv.
function(vkr_shader_variant stage base name def)
    set(src "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${base}.${stage}")
    set(spv "${VKR_GEN}/${name}.spv")
    set(hdr "${VKR_GEN}/${name}_spv.h")
    set(defs "")
    foreach(d ${def} ${ARGN})
        list(APPEND defs "-D${d}")
    endforeach()
    add_custom_command(
        OUTPUT "${hdr}"
        COMMAND ${VKR_GLSL} ${defs} -o "${spv}" "${src}"
        COMMAND ${CMAKE_COMMAND} -DIN=${spv} -DOUT=${hdr} -DNAME=${name}_spv
                -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_spv.cmake"
        DEPENDS "${src}" "${CMAKE_CURRENT_SOURCE_DIR}/embed_spv.cmake"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene_common.glsl"
        VERBATIM)
    set(VKR_HEADERS ${VKR_HEADERS} "${hdr}" PARENT_SCOPE)
endfunction()
vkr_shader(vert)
vkr_shader(frag)
vkr_shader_variant(frag xbox xbox_frag_wdepth W_DEPTH)
# RECOMP_MBLUR rider tags: the draw's tag in the frame's alpha, the real alpha
# as the second blend source
vkr_shader_variant(frag xbox xbox_frag_tags TAGS)
vkr_shader_variant(frag xbox xbox_frag_wdepth_tags W_DEPTH TAGS)
# h2nx: bump environment by a texture of signed bytes. A variant of its own,
# so the other shaders stay as they are and the console's pipeline cache
# (vkr.c pcache_shader_id) stays good.
vkr_shader_variant(frag xbox xbox_frag_sbump SBUMP)
vkr_shader_variant(frag xbox xbox_frag_wdepth_sbump W_DEPTH SBUMP)
vkr_shader(vert xbox_vsh)
# h2nx: no near plane, for draws under ZCLAMP (the character shadows). The
# vertex programs below have the variant too (_open).
vkr_shader_variant(vert xbox_vsh xbox_vsh_open NEAR_OPEN)
vkr_shader(vert crt)
vkr_shader(frag crt)
vkr_shader(frag scene)
# Switch: the frame onto the swapchain image (gamma ramp, FPS overlay)
vkr_shader(frag present)
vkr_shader(frag crt_in)         # h2nx: a CRT style's Original (crt_chain.c)
vkr_shader(frag speedlines)
# with MSAA the depth it reads is multisampled
vkr_shader_variant(frag scene scene_frag_ms MS_DEPTH)

# The game's vertex programs as compiled shaders (tools/gen_vsh_shaders.py):
# build/vsh-progs/*.vsh, collected by a run with RECOMP_VSH_PROGS_DIR (not in
# git: they come from the game). None there, or no Python: an empty table, and
# every program is interpreted by xbox_vsh.vert as before.
set(VSH_PROGS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../build/vsh-progs" CACHE PATH "folder of collected *.vsh vertex programs")
find_package(Python3 COMPONENTS Interpreter)
set(VSH_PROGS "")
if(Python3_FOUND)
    file(GLOB _vsh_files CONFIGURE_DEPENDS "${VSH_PROGS_DIR}/*.vsh")
    execute_process(COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gen_vsh_shaders.py"
                            "${VSH_PROGS_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/xbox_vsh.vert" "${VKR_GEN}"
                    RESULT_VARIABLE _vsh_rc)
    if(_vsh_rc EQUAL 0)
        include("${VKR_GEN}/vsh_progs.cmake")
    endif()
    # the template or a program changing regenerates the sources at build time too
    add_custom_command(
        OUTPUT "${VKR_GEN}/vsh_progs.stamp"
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gen_vsh_shaders.py"
                "${VSH_PROGS_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/xbox_vsh.vert" "${VKR_GEN}"
        COMMAND ${CMAKE_COMMAND} -E touch "${VKR_GEN}/vsh_progs.stamp"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/xbox_vsh.vert" ${_vsh_files}
                "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gen_vsh_shaders.py"
        VERBATIM)
else()
    file(WRITE "${VKR_GEN}/vsh_progs_gen.h"
         "static const struct { uint32_t hash; const unsigned char *spv; unsigned long len; const unsigned char *open; unsigned long open_len; } k_vsh_progs[] = {{0, 0, 0, 0, 0}};\n#define VSH_PROGS_N 0\n")
endif()
foreach(h ${VSH_PROGS})
    set(src "${VKR_GEN}/vshp_${h}.vert")
    set(spv "${VKR_GEN}/vshp_${h}.spv")
    set(hdr "${VKR_GEN}/vshp_${h}_spv.h")
    add_custom_command(
        OUTPUT "${hdr}"
        COMMAND ${VKR_GLSL} -o "${spv}" "${src}"
        COMMAND ${CMAKE_COMMAND} -DIN=${spv} -DOUT=${hdr} -DNAME=vshp_${h}_spv
                -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_spv.cmake"
        DEPENDS "${VKR_GEN}/vsh_progs.stamp" "${CMAKE_CURRENT_SOURCE_DIR}/embed_spv.cmake"
        VERBATIM)
    list(APPEND VKR_HEADERS "${hdr}")
    set(ospv "${VKR_GEN}/vshp_${h}_open.spv")
    set(ohdr "${VKR_GEN}/vshp_${h}_open_spv.h")
    add_custom_command(
        OUTPUT "${ohdr}"
        COMMAND ${VKR_GLSL} -DNEAR_OPEN -o "${ospv}" "${src}"
        COMMAND ${CMAKE_COMMAND} -DIN=${ospv} -DOUT=${ohdr} -DNAME=vshp_${h}_open_spv
                -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_spv.cmake"
        DEPENDS "${VKR_GEN}/vsh_progs.stamp" "${CMAKE_CURRENT_SOURCE_DIR}/embed_spv.cmake"
        VERBATIM)
    list(APPEND VKR_HEADERS "${ohdr}")
endforeach()

# h2nx: the pipelines known in advance (tools/gen_pipe_list.py): the list
# shipped in pipelines/h2.keys, and a builder's own in build/pipelines/*.keys
# (from the console and from desktop runs). No Python: an empty table.
set(PIPE_LIST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../build/pipelines" CACHE PATH "folder of pipeline lists (*.keys)")
if(Python3_FOUND)
    file(GLOB _pipe_lists CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/pipelines/*.keys" "${PIPE_LIST_DIR}/*.keys")
    add_custom_command(
        OUTPUT "${VKR_GEN}/pipe_list.stamp"
        BYPRODUCTS "${VKR_GEN}/pipe_list_gen.h"
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gen_pipe_list.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/pipelines" "${PIPE_LIST_DIR}" "${VKR_GEN}/pipe_list_gen.h"
        COMMAND ${CMAKE_COMMAND} -E touch "${VKR_GEN}/pipe_list.stamp"
        DEPENDS ${_pipe_lists} "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gen_pipe_list.py"
        VERBATIM)
    list(APPEND VKR_HEADERS "${VKR_GEN}/pipe_list.stamp")
else()
    file(WRITE "${VKR_GEN}/pipe_list_gen.h"
         "#define PIPE_LIST_N 0u\nstatic const uint32_t k_pipe_list[1][48];\n")
endif()

# h2nx: those pipelines' pixel shaders, specialized here so the Switch's driver
# compiles small shaders instead of folding the large one down for each
# (tools/gen_spec_frag.py; without it a first start took 15 to 25 minutes).
# No Python or spirv-opt: an empty table.
find_program(SPIRV_OPT spirv-opt)
set(_spec_frag_names xbox_frag xbox_frag_wdepth xbox_frag_sbump xbox_frag_wdepth_sbump
    xbox_frag_tags xbox_frag_wdepth_tags)
set(_spec_frag_spv "")
set(_spec_frag_hdr "")
foreach(n IN LISTS _spec_frag_names)
    list(APPEND _spec_frag_spv "${VKR_GEN}/${n}.spv")
    list(APPEND _spec_frag_hdr "${VKR_GEN}/${n}_spv.h")
endforeach()
if(Python3_FOUND AND SPIRV_OPT)
    add_custom_command(
        OUTPUT "${VKR_GEN}/spec_frag.stamp"
        BYPRODUCTS "${VKR_GEN}/spec_frag_gen.h"
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gen_spec_frag.py"
                "${SPIRV_OPT}" "${VKR_GEN}/spec_frag_gen.h" ${_spec_frag_spv} --
                "${CMAKE_CURRENT_SOURCE_DIR}/pipelines" "${PIPE_LIST_DIR}"
        COMMAND ${CMAKE_COMMAND} -E touch "${VKR_GEN}/spec_frag.stamp"
        DEPENDS ${_pipe_lists} ${_spec_frag_hdr} "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gen_spec_frag.py"
        VERBATIM)
    list(APPEND VKR_HEADERS "${VKR_GEN}/spec_frag.stamp")
else()
    message(WARNING "spirv-opt or Python not found: the Switch's first start will take "
        "15 to 25 minutes (Debian/Ubuntu: spirv-tools, Arch: spirv-tools)")
    file(WRITE "${VKR_GEN}/spec_frag_gen.h"
         "#define SPEC_FRAG_N 0u\nstatic const struct { uint32_t module, off, len, spec[39]; } k_spec_frag[1];\nstatic const uint32_t k_spec_frag_code[1];\n")
endif()

# h2nx: the CRT styles (third_party/crt): RetroArch presets baked by
# scripts/crt_bake.py into one pack, which crt_pack.S links in for
# crt_chain.c. Without Python or glslc: a pack of no styles.
set(CRT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/crt")
set(CRT_BAKE "${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/crt_bake.py")
set(CRT_PACK "${VKR_GEN}/crt.pack")
if(GLSLC)
    set(_crt_glslc "${GLSLC}")
else()
    set(_crt_glslc "${GLSLANGVALIDATOR}")
endif()
if(Python3_FOUND AND _crt_glslc)
    execute_process(COMMAND ${Python3_EXECUTABLE} -I "${CRT_BAKE}" --root "${CRT_DIR}" --list-files
                    OUTPUT_VARIABLE _crt_list RESULT_VARIABLE _crt_rc)
    if(NOT _crt_rc EQUAL 0)
        message(FATAL_ERROR "scripts/crt_bake.py --list-files failed")
    endif()
    string(STRIP "${_crt_list}" _crt_list)
    string(REPLACE "\n" ";" _crt_list "${_crt_list}")
    set(_crt_deps "")
    foreach(f IN LISTS _crt_list)
        list(APPEND _crt_deps "${CRT_DIR}/${f}")
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CRT_DIR}/styles.txt")
    add_custom_command(
        OUTPUT "${CRT_PACK}"
        COMMAND ${Python3_EXECUTABLE} -I "${CRT_BAKE}" --root "${CRT_DIR}" --glslc "${_crt_glslc}"
                --out "${CRT_PACK}"
        DEPENDS ${_crt_deps} "${CRT_BAKE}"
        COMMENT "Baking the CRT styles"
        VERBATIM)
else()
    message(WARNING "Python or glslc missing: the build has no CRT styles")
    file(WRITE "${CRT_PACK}" "H2CRTPK1")
endif()
enable_language(ASM)
set_source_files_properties(crt_pack.S PROPERTIES OBJECT_DEPENDS "${CRT_PACK}" COMPILE_OPTIONS "-Wa,-I${VKR_GEN}")
add_library(vkr STATIC vkr.c crt_chain.c crt_pack.S ${VKR_HEADERS} "${CRT_PACK}")
# vkr_backend.c is added by the game build (needs the toolkit headers).
target_include_directories(vkr PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" PRIVATE "${VKR_GEN}")
if(NINTENDO_SWITCH)
    # the package's own list in one link group ($<LINK_GROUP> is not available
    # to C targets with this toolchain), and the ICD entry points kept
    target_include_directories(vkr PUBLIC ${Vulkan_INCLUDE_DIRS})
    # zlib (crt_chain.c's lookup textures): the header from portlibs, the
    # library the one NVK already links (z)
    find_path(CRT_ZLIB_INCLUDE zlib.h HINTS "$ENV{DEVKITPRO}/portlibs/switch/include")
    if(NOT CRT_ZLIB_INCLUDE)
        message(FATAL_ERROR "no zlib.h for the Switch (devkitPro portlibs switch-zlib)")
    endif()
    target_include_directories(vkr PRIVATE "${CRT_ZLIB_INCLUDE}")
    target_link_libraries(vkr PUBLIC
        -Wl,--start-group ${_VULKAN_SWITCH_LIBRARIES} -Wl,--end-group z nx stdc++ m
        -Wl,-u,vk_icdGetInstanceProcAddr -Wl,-u,vk_icdNegotiateLoaderICDInterfaceVersion -pthread)
    return()   # no selftest on the console
endif()
find_package(ZLIB REQUIRED)
target_link_libraries(vkr PUBLIC Vulkan::Vulkan ZLIB::ZLIB m)

add_executable(vkr_selftest vkr_selftest.c)
target_link_libraries(vkr_selftest PRIVATE vkr)
target_sources(vkr_selftest PRIVATE ../log.c)   # vkr.c logs through log_msg

# h2nx: the lighting buffer's size and shared depth (vkr_offscreen_test.c)
add_executable(vkr_offscreen_test vkr_offscreen_test.c)
target_link_libraries(vkr_offscreen_test PRIVATE vkr)
target_sources(vkr_offscreen_test PRIVATE ../log.c)

# h2nx: the console's pipeline cache made on the PC (vkr_make_cache.c,
# scripts/make-shader-cache.sh)
add_executable(vkr_make_cache vkr_make_cache.c)
target_link_libraries(vkr_make_cache PRIVATE vkr)
target_sources(vkr_make_cache PRIVATE ../log.c)

# h2nx: the CRT player on a still picture, to compare with librashader
# (scripts/crt-check.sh)
add_executable(crt_still tools/crt_still.c)
target_link_libraries(crt_still PRIVATE vkr)
target_sources(crt_still PRIVATE ../log.c)
