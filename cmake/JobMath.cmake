# Specialize Edge math independently from audio and preserve scalar fallback.
option(MCLA_VECTOR_JOBS "Enable runtime-dispatched FMA on rendering workers" ON)
# The executable is built locally from its owner's input. Detect the
# build PC's CPU/OS support before targeting wider instructions. Set OFF
# to retain the SSE4.2 baseline when building for another machine.
option(MCLA_NATIVE_JOBS "Specialize graphics jobs and PPU vector math for the local CPU" ON)
if(MCLA_NATIVE_JOBS AND NOT CMAKE_CROSSCOMPILING)
    include(CheckCSourceRuns)
    check_c_source_runs([=[
        #include <intrin.h>
        #include <immintrin.h>
        int main(void) {
            int r[4];
            __cpuid(r,1);
            int need=(1<<12)|(1<<27)|(1<<28);
            if ((r[2]&need)!=need || (_xgetbv(0)&6)!=6) return 1;
            __cpuidex(r,7,0);
            return !(r[1]&(1<<5));
        }
    ]=] MCLA_HAS_AVX2_FMA)
endif()
set(job_vector 0)
if(MCLA_NATIVE_JOBS AND MCLA_HAS_AVX2_FMA AND NOT CMAKE_CROSSCOMPILING)
    target_compile_options(mcla_ppu PRIVATE /O2 /clang:-mavx2 /clang:-mfma
        "/FI${CMAKE_CURRENT_SOURCE_DIR}/src/ppu_vector.h")
    if(TARGET mcla_dsp_tests)
        target_compile_options(mcla_dsp_tests PRIVATE /clang:-march=native)
    endif()
    if(BUILD_TESTING)
        add_executable(mcla_ppu_test tests/ppu_vector.cpp)
        target_include_directories(mcla_ppu_test PRIVATE src "${SDK}/runtime/ppu")
        target_compile_options(mcla_ppu_test PRIVATE /O2 /clang:-mavx2 /clang:-mfma /clang:-ffp-contract=off)
        add_test(NAME ppu.vector COMMAND mcla_ppu_test)
    endif()
endif()
if(MCLA_AUDIO_DSP AND MCLA_AUDIO_MP3 AND MCLA_VECTOR_JOBS)
    set(job_vector 1)
    target_compile_definitions(ps3recomp_runtime PRIVATE MCLA_JOB_VECTOR=1)
    if(BUILD_TESTING)
        add_executable(mcla_job_channels tests/job_channels.c)
        target_include_directories(mcla_job_channels PRIVATE src "${SDK}/include" "${SDK}/runtime/spu")
        target_compile_definitions(mcla_job_channels PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_compile_options(mcla_job_channels PRIVATE /O2 /clang:-msse4.2)
        add_test(NAME spu.job_channels COMMAND mcla_job_channels)
    endif()
endif()
set(job_math "${CMAKE_CURRENT_SOURCE_DIR}/tools/job_math.py")
set(job_dir "${CMAKE_CURRENT_BINARY_DIR}/job_math")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${job_math}")
execute_process(COMMAND "${Python3_EXECUTABLE}" -B "${job_math}" "${MCLA_WORK}/raw"
                        "${job_dir}" "${job_vector}" COMMAND_ERROR_IS_FATAL ANY)
get_target_property(workloads mcla_spu SOURCES)
file(GLOB raw_jobs CONFIGURE_DEPENDS "${MCLA_WORK}/raw/j_*/spu_recomp.c")
foreach(src IN LISTS raw_jobs)
    get_filename_component(dir "${src}" DIRECTORY)
    get_filename_component(job "${dir}" NAME)
    if(NOT src IN_LIST workloads)
        message(FATAL_ERROR "Missing raw job input ${job}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${src}")
    if(job STREQUAL "j_a58880")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/local.elf")
    endif()
    list(REMOVE_ITEM workloads "${src}")
    set(new "${job_dir}/${job}/spu_recomp.c")
    list(APPEND workloads "${new}")
    set_source_files_properties("${new}" TARGET_DIRECTORY mcla_spu PROPERTIES
        INCLUDE_DIRECTORIES "${dir};${CMAKE_CURRENT_SOURCE_DIR}/audio;${CMAKE_CURRENT_SOURCE_DIR}/src")
    if(MCLA_NATIVE_JOBS AND MCLA_HAS_AVX2_FMA AND NOT CMAKE_CROSSCOMPILING)
        set_property(SOURCE "${new}" TARGET_DIRECTORY mcla_spu APPEND PROPERTY
            COMPILE_OPTIONS /clang:-march=native /clang:-ffp-contract=off)
    endif()
endforeach()
set_property(TARGET mcla_spu PROPERTY SOURCES "${workloads}")
