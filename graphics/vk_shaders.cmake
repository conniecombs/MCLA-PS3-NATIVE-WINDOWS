# Include after the port's private Vulkan backend has been selected.
if(CMAKE_SCRIPT_MODE_FILE)
    # CTest runs each pass in a fresh process. All mutations are confined to
    # a new directory in this build, independent of the user's normal cache.
    if(NOT EXISTS "${TEST_EXE}")
        message(FATAL_ERROR "Missing Vulkan test executable")
    endif()
    string(RANDOM LENGTH 16 nonce)
    set(work "${CMAKE_CURRENT_BINARY_DIR}/vk-test-${nonce}")
    if(EXISTS "${work}")
        message(FATAL_ERROR "Unexpected pre-existing test workspace")
    endif()
    file(MAKE_DIRECTORY "${work}")
    set(ENV{MCLA_SHADER_CACHE} "${work}")
    set(ENV{MCLA_VK_READONLY} 0)
    set(ENV{MCLA_PSO_PREWARM} 128)
    set(ENV{MCLA_CONFIG} "${work}/settings.ini")
    if(TEST_DISPLAY)
        file(WRITE "${work}/settings.ini" "[display]\nmode=exclusive\nmonitor=31\nwide=1\nhud=center\naf=16\nwidth=3840\nheight=2160\n")
        execute_process(COMMAND "${TEST_EXE}" display WORKING_DIRECTORY "${work}"
                        COMMAND_ERROR_IS_FATAL ANY)
        file(APPEND "${work}/settings.ini" "render_scale=50\nfilter=lanczos\nsharpen=25\n")
        execute_process(COMMAND "${TEST_EXE}" filtered WORKING_DIRECTORY "${work}"
                        COMMAND_ERROR_IS_FATAL ANY)
        file(WRITE "${work}/settings.ini" "[display]\nwide=0\nwidth=2560\nheight=1080\n")
        execute_process(COMMAND "${TEST_EXE}" aspect WORKING_DIRECTORY "${work}"
                        COMMAND_ERROR_IS_FATAL ANY)
        file(REMOVE_RECURSE "${work}")
        return()
    endif()
    file(WRITE "${work}/settings.ini" "[display]\nguest_width=64\nguest_height=64\n")
    foreach(pass IN ITEMS cold warm audit repair-spvbin repair-vkp repair-vkpc warm no-prewarm disabled)
        if(pass MATCHES "^repair-(.*)$")
            file(GLOB_RECURSE records "${work}/vk1/*.${CMAKE_MATCH_1}")
            if(NOT records)
                message(FATAL_ERROR "No records for ${pass}")
            endif()
            foreach(record IN LISTS records)
                if(pass STREQUAL "repair-vkp")
                    file(WRITE "${record}" "truncated")
                else()
                    file(APPEND "${record}" "unexpected bytes")
                endif()
            endforeach()
        elseif(pass STREQUAL "no-prewarm")
            set(ENV{MCLA_PSO_PREWARM} 0)
        elseif(pass STREQUAL "disabled")
            set(ENV{MCLA_SHADER_CACHE} off)
        endif()
        execute_process(COMMAND "${TEST_EXE}" "${pass}" WORKING_DIRECTORY "${work}"
                        COMMAND_ERROR_IS_FATAL ANY)
    endforeach()
    file(REMOVE_RECURSE "${work}")
    return()
endif()

include_guard(GLOBAL)
option(MCLA_VK_CACHE "Persist validated Vulkan shaders and prewarm previous pipelines" ON)
option(MCLA_SHADER_TESTS "Enable synthetic RSX shader and Vulkan pipeline tests" OFF)
if(NOT MCLA_VK_CACHE)
    return()
endif()
if(NOT TARGET ps3recomp_runtime OR NOT TARGET SPIRV-Tools-static OR NOT PS3RECOMP_RSX_VULKAN)
    message(FATAL_ERROR "The Vulkan cache needs ps3recomp and glslang with SPIRV-Tools")
endif()

# Refuse SDK drift instead of accepting a build with missing hooks. Changes
# apply only to private build files. The SDK and the host overlay stay intact.
function(mcla_vk_replace needle replacement)
    string(FIND "${text}" "${needle}" first)
    string(FIND "${text}" "${needle}" last REVERSE)
    if(first LESS 0 OR NOT first EQUAL last)
        message(FATAL_ERROR "Unexpected Vulkan SDK call site in ${src}: ${needle}")
    endif()
    string(REPLACE "${needle}" "${replacement}" changed "${text}")
    set(text "${changed}" PARENT_SCOPE)
endfunction()

function(mcla_vk_cut start end)
    string(FIND "${text}" "${start}" left)
    string(FIND "${text}" "${end}" right)
    if(left LESS 0 OR right LESS_EQUAL left)
        message(FATAL_ERROR "Unexpected Vulkan SDK cache layout in ${src}")
    endif()
    string(SUBSTRING "${text}" 0 ${left} prefix)
    string(SUBSTRING "${text}" ${right} -1 suffix)
    set(text "${prefix}${suffix}" PARENT_SCOPE)
endfunction()

function(mcla_vk_hooks)
    get_target_property(sources ps3recomp_runtime SOURCES)
    set(out "${CMAKE_CURRENT_BINARY_DIR}/port/vk-cache")
    file(MAKE_DIRECTORY "${out}")
    foreach(name IN ITEMS rsx_shader_spirv.cpp rsx_vulkan_backend.c)
        set(src "${sources}")
        list(FILTER src INCLUDE REGEX "(^|/)${name}$")
        list(LENGTH src n)
        if(NOT n EQUAL 1)
            message(FATAL_ERROR "Expected one ${name} in ps3recomp_runtime")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${src}")
        file(READ "${src}" text)
        file(SHA256 "${src}" stamp)
        if(name STREQUAL "rsx_shader_spirv.cpp")
            set(compiler_stamp "${stamp}")
            mcla_vk_replace("#include \"rsx_shader_spirv.h\""
                "#include \"rsx_shader_spirv.h\"\n#include \"vk_shaders.h\"")
            # Keep the SDK front end, in-memory map, lock and counters.
            mcla_vk_cut("const u32 kCacheFormat =" "struct Cache {")
            mcla_vk_cut("const std::string& cache_dir(" "std::string cache_key(")
            mcla_vk_cut("std::string cache_path(" "} // namespace")
            mcla_vk_cut("const std::string& dir = cache_dir(c);" "if (!dir.empty() && cache_load(")
            mcla_vk_replace("!dir.empty() && cache_load(path, key, spirv)" "mcla_spirv_load(key, spirv)")
            mcla_vk_replace("if (!dir.empty()) cache_store(path, key, spirv);"
                "if (!mcla_spirv_accept(key, spirv, log, log_size)) return -1;")
        else()
            # Recreate layouts and render passes against today's device at
            # replay. Changes to presentation or scheduling leave the binary
            # recipe format intact. Fingerprint its ABI and the pinned SDK.
            file(SHA256 "${SDK}/libs/video/rsx_vulkan_backend.c" pipeline_stamp)
            file(SHA256 "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/vk_shaders.h" recipe_layout)
            mcla_vk_replace("#include \"rsx_draw_engine.h\""
                "#include \"rsx_draw_engine.h\"\n#include \"vk_shaders.h\"")
            mcla_vk_replace("if (vk_load_device_functions()) return -1;"
                "if (vk_load_device_functions()) return -1;\n    mcla_vk_open(s_vk.device, s_vk.phys, pvkGetPhysicalDeviceProperties, pvkGetDeviceProcAddr);")
            mcla_vk_replace("pvkDestroyDevice(s_vk.device, NULL);"
                "mcla_vk_close();\n        pvkDestroyDevice(s_vk.device, NULL);")
            string(REGEX MATCHALL "pvkCreateGraphicsPipelines[(]s_vk.device, VK_NULL_HANDLE," sites "${text}")
            list(LENGTH sites sites_n)
            if(NOT sites_n EQUAL 3)
                message(FATAL_ERROR "Expected three graphics pipeline sites in ${src}")
            endif()
            string(REPLACE "pvkCreateGraphicsPipelines(s_vk.device, VK_NULL_HANDLE,"
                "pvkCreateGraphicsPipelines(s_vk.device, mcla_vk_driver_cache()," text "${text}")
            mcla_vk_replace("typedef struct vk_eng_pipe {"
                "typedef struct vk_eng_pipe {\n    mcla_vk_recipe prior;")
            mcla_vk_replace("P->cube_mask = vk_eng_cube_units(ps_hlsl);" [=[P->cube_mask = vk_eng_cube_units(ps_hlsl);
    mcla_vk_identify(&P->prior, vs_hlsl, ps_hlsl);
    P->prior.state = *rs;
    P->prior.count = P->nslots;
    P->prior.stride = P->stride;
    P->prior.targets = P->rt_count;
    P->prior.format = (uint32_t)P->rt_fmt;
    P->prior.cubes = P->cube_mask;]=])
            mcla_vk_replace("if (P->variant[topo_idx]) return P->variant[topo_idx];"
                [=[if (!P->variant[topo_idx]) P->variant[topo_idx] = mcla_vk_take(&P->prior, topo_idx);
    if (P->variant[topo_idx]) return P->variant[topo_idx];]=])
            mcla_vk_replace("    return P->variant[topo_idx];"
                "    if (P->variant[topo_idx]) mcla_vk_record(&P->prior);\n    return P->variant[topo_idx];")
            # Build against the current driver's render pass and descriptor
            # layouts. An empty prior key makes the replay non-recursive.
            mcla_vk_replace("static void vk_eng_bind_pipeline(" [=[static VkPipeline mcla_vk_build(const mcla_vk_recipe* r, VkShaderModule vs, VkShaderModule fs)
{
    int packed=0;
#ifdef MCLA_COMPACT_INPUT
    packed=mcla_input_supported && mcla_compact_input(r->count,r->stride,NULL);
#endif
    if (r->count > VK_GUEST_ATTRS || (!packed && r->stride < r->count * 16u) ||
        r->stride > 2048u || !r->stride || !r->targets || r->targets > RSX_BE_MAX_COLOR_TARGETS ||
        r->topology >= VK_ENG_TOPOLOGIES || vk_eng_rt_index((VkFormat)r->format) < 0)
        return VK_NULL_HANDLE;
    vk_eng_pipe tmp = {0};
    tmp.vs = vs; tmp.fs = fs;
    tmp.rs = r->state;
    tmp.nslots = r->count;
    tmp.stride = r->stride;
    tmp.rt_count = r->targets;
    tmp.rt_fmt = (VkFormat)r->format;
    tmp.cube_mask = r->cubes;
    return vk_eng_variant(&tmp, r->topology);
}

static void vk_eng_bind_pipeline(]=])
            mcla_vk_replace("rsx_draw_engine_set_default(s_g.on ? 1 : 0);"
                "rsx_draw_engine_set_default(s_g.on ? 1 : 0);\n    if (s_g.on && rsx_draw_engine_enabled()) mcla_vk_prewarm(mcla_vk_build);")
        endif()
        file(CONFIGURE OUTPUT "${out}/${name}" CONTENT "${text}" @ONLY)
        list(REMOVE_ITEM sources "${src}")
        list(APPEND sources "${out}/${name}")
    endforeach()

    # Key validity follows the compiler and the pinned headers, not wall time.
    file(SHA256 "${GLSLANG_SOURCE_DIR}/CHANGES.md" glslang_version)
    file(SHA256 "${GLSLANG_SOURCE_DIR}/known_good.json" tools_version)
    file(SHA256 "${SDK}/libs/video/rsx_draw_engine.h" engine_layout)
    string(SHA256 compiler_stamp "${compiler_stamp}${glslang_version}${tools_version}")
    set(input_header "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/vk_input.h")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input_header}")
    file(SHA256 "${input_header}" input_layout)
    string(SHA256 pipeline_stamp "${pipeline_stamp}${input_layout}${engine_layout}${recipe_layout}${compiler_stamp}::display-${MCLA_DISPLAY}")
    set_property(TARGET ps3recomp_runtime PROPERTY SOURCES "${sources}")
    set_property(SOURCE "${out}/rsx_shader_spirv.cpp" TARGET_DIRECTORY ps3recomp_runtime
                 APPEND PROPERTY COMPILE_DEFINITIONS PS3RECOMP_HAVE_SPIRV_TRANSLATION=1 ENABLE_HLSL=1)
    target_include_directories(ps3recomp_runtime PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    add_library(mcla_vk_cache STATIC "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/vk_shaders.cpp")
    target_compile_features(mcla_vk_cache PRIVATE cxx_std_20)
    target_include_directories(mcla_vk_cache PRIVATE "${SDK}/include" "${SDK}/libs/video"
                                "${PS3RECOMP_VULKAN_INCLUDE_DIR}")
    target_compile_definitions(mcla_vk_cache PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX VK_NO_PROTOTYPES
        MCLA_VK_COMPILER_ID="${compiler_stamp}" MCLA_VK_ENGINE_ID="${pipeline_stamp}")
    target_link_libraries(mcla_vk_cache PRIVATE SPIRV-Tools-static bcrypt)
    target_link_libraries(ps3recomp_runtime PRIVATE mcla_vk_cache)
endfunction()
mcla_vk_hooks()
if(TARGET mcla_display)
    target_compile_definitions(mcla_display PRIVATE MCLA_FILTER_CACHE=1)
endif()

if(MCLA_SHADER_TESTS)
    add_executable(mcla_vk_tests "${CMAKE_CURRENT_LIST_DIR}/tests/vk_shaders.cpp")
    target_compile_features(mcla_vk_tests PRIVATE cxx_std_20)
    target_include_directories(mcla_vk_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}" "${SDK}/libs/video"
                               "${PS3RECOMP_VULKAN_INCLUDE_DIR}")
    target_compile_definitions(mcla_vk_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX VK_NO_PROTOTYPES)
    target_link_libraries(mcla_vk_tests PRIVATE ps3recomp_runtime mcla_vk_cache user32 gdi32 winmm)
    add_test(NAME mcla.vulkan.shaders COMMAND "${CMAKE_COMMAND}" "-DTEST_EXE=$<TARGET_FILE:mcla_vk_tests>"
             -P "${CMAKE_CURRENT_LIST_FILE}")
    set_tests_properties(mcla.vulkan.shaders PROPERTIES TIMEOUT 90)
    if(TARGET mcla_display)
        target_compile_definitions(mcla_vk_tests PRIVATE MCLA_WITH_DISPLAY=1 VK_USE_PLATFORM_WIN32_KHR)
        add_test(NAME mcla.vulkan.display COMMAND "${CMAKE_COMMAND}" "-DTEST_EXE=$<TARGET_FILE:mcla_vk_tests>"
                 -DTEST_DISPLAY=1 -P "${CMAKE_CURRENT_LIST_FILE}")
        set_tests_properties(mcla.vulkan.display PROPERTIES TIMEOUT 90)
    endif()
endif()
