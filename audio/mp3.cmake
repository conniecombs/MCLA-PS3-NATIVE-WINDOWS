include_guard(GLOBAL)

option(MCLA_AUDIO_MP3 "Decode the title's Layer III streams with Windows Media Foundation" ON)
if(NOT MCLA_AUDIO_MP3)
  return()
endif()

option(MCLA_AUDIO_DSP "Use a runtime-checked FMA3 path for the SPU audio DSP" ON)
if(MCLA_AUDIO_DSP)
  target_sources(mcla_audio PRIVATE "${CMAKE_CURRENT_LIST_DIR}/dsp.cpp")
  if(TARGET mcla_audio_tests)
    get_target_property(sdk_dir ps3recomp_runtime SOURCE_DIR)
    add_executable(mcla_dsp_tests "${CMAKE_CURRENT_LIST_DIR}/dsp_tests.cpp")
    target_include_directories(mcla_dsp_tests PRIVATE "${sdk_dir}/include" "${sdk_dir}/runtime/spu")
    target_compile_definitions(mcla_dsp_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(mcla_dsp_tests PRIVATE /clang:-msse4.2 /clang:-ffp-contract=off)
    target_link_libraries(mcla_dsp_tests PRIVATE mcla_audio)
    add_test(NAME mcla_dsp COMMAND mcla_dsp_tests)
    add_test(NAME mcla_dsp_fallback COMMAND mcla_dsp_tests)
    set_tests_properties(mcla_dsp_fallback PROPERTIES ENVIRONMENT "MCLA_AUDIO_SIMD=0")
  endif()
endif()

target_sources(mcla_audio PRIVATE "${CMAKE_CURRENT_LIST_DIR}/mp3.cpp")
target_link_libraries(mcla_audio PRIVATE mfplat mfuuid wmcodecdspuuid)
if(TARGET mcla_audio_tests)
  target_compile_definitions(mcla_audio_tests PRIVATE MCLA_TEST_MP3=1)
endif()

function(mcla_mp3_source target original text)
  get_target_property(files ${target} SOURCES)
  get_filename_component(name "${original}" NAME)
  get_filename_component(directory "${original}" DIRECTORY)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
  get_filename_component(folder "${directory}" NAME)
  if(folder MATCHES "^fx_[0-9]+$")
    set(name "${folder}/${name}")
  endif()
  set(local "${CMAKE_CURRENT_BINARY_DIR}/mcla_audio/${name}")
  file(GENERATE OUTPUT "${local}" CONTENT "${text}")
  list(REMOVE_ITEM files "${original}")
  list(APPEND files "${local}")
  set_property(TARGET ${target} PROPERTY SOURCES "${files}")
  set_source_files_properties("${local}" TARGET_DIRECTORY ${target}
    PROPERTIES INCLUDE_DIRECTORIES "${directory};${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
endfunction()

function(mcla_install_mp3)
  # Probe the producer's input polling, handoff and completion latency.
  get_target_property(files mcla_ppu SOURCES)
  list(FILTER files INCLUDE REGEX "/ppu_recomp_001[.]cpp$")
  list(GET files 0 submitter)
  file(READ "${submitter}" content)
  foreach(mark IN ITEMS "void func_00025008(ppu_context* ctx) {" "loc_000252BC:")
    if(mark MATCHES "func_")
      set(stage 0)
    else()
      set(stage 1)
    endif()
    mcla_sound_replace("${mark}" "${mark}\n        mcla_audio_submit_stage(${stage}, 0);")
  endforeach()
  mcla_sound_replace("loc_0002531C:"
    "loc_0002531C:\n        mcla_audio_submit_stage(2, (unsigned)ctx->gpr[4]);")
  mcla_sound_replace("ctx->lr = 0x00025534;"
    "mcla_audio_submit_stage(3, 0); ctx->lr = 0x00025534;")
  mcla_sound_replace("ctx->lr = 0x00025510;"
    "mcla_audio_submit_stage(4, 0); ctx->lr = 0x00025510;")
  mcla_sound_replace("loc_000253E8:"
    "loc_000253E8:\n        mcla_audio_submit_stage(5, 0);")
  mcla_mp3_source(mcla_ppu "${submitter}" "#include \"mp3.h\"\n${content}")

  # The PPU asks the filesystem to load a firmware-only decoder. The only
  # caller ignores its result. The Windows route needs no guest module.
  get_target_property(files mcla_ppu SOURCES)
  list(FILTER files INCLUDE REGEX "/ppu_recomp_002[.]cpp$")
  list(LENGTH files count)
  if(NOT count EQUAL 1)
    message(FATAL_ERROR "Unexpected PPU source list for the MP3 loader")
  endif()
  list(GET files 0 loader)
  file(READ "${loader}" content)
  mcla_sound_replace("ctx->lr = 0x0002CFC4; func_00024C20(ctx)"
    "ctx->lr = 0x0002CFC4; mcla_mp3_prepare()")
  mcla_mp3_source(mcla_ppu "${loader}" "#include \"mp3.h\"\n${content}")

  # Target only this title's mixer ELF. Preserve all surrounding task,
  # DMA, scheduling and effect code in the generated private translation unit.
  get_target_property(files mcla_spu SOURCES)
  list(FILTER files INCLUDE REGEX "/spu_0e193327f9cedb5c[0-9a-f]+/spu_recomp[.]c$")
  list(LENGTH files count)
  if(NOT count EQUAL 1)
    message(FATAL_ERROR "Unexpected SPU mixer image for the MP3 requests")
  endif()
  list(GET files 0 worker)
  get_filename_component(dir "${worker}" DIRECTORY)
  get_filename_component(id "${dir}" NAME)
  file(READ "${worker}" content)
  mcla_sound_replace("#include \"spu_helpers.h\""
    "#include \"spu_helpers.h\"\n#include \"mp3_bridge.h\"")

  # Skip the .pic descriptor and code DMA, resuming with the original
  # task-state read. The function still restores the matching SPU register frame.
  string(FIND "${content}" "void ${id}_spu_func_000076C0(spu_context* ctx) {" start)
  if(start LESS 0)
    message(FATAL_ERROR "Cannot locate the SPU MP3 loader entry")
  endif()
  string(SUBSTRING "${content}" 0 ${start} prefix)
  string(SUBSTRING "${content}" ${start} -1 content)
  mcla_sound_section("spu_wrch(ctx, MFC_LSA, ctx->gpr[7]);" "\n}"
    "{ SPU_DIRECT(ctx, 0x77F0, ${id}_spu_func_000077F0); }")
  set(content "${prefix}${content}")

  foreach(site IN ITEMS 8168 81F0)
    if(site STREQUAL "8168")
      set(reg 49)
    else()
      set(reg 61)
    endif()
    mcla_sound_section("{ uint32_t _tg = ctx->gpr[${reg}]._u32[0]; ctx->gpr[0] = spu_link(0x${site});"
      "\n" "mcla_mp3_call(ctx, 0x${site});")
  endforeach()
  mcla_sound_replace("ctx->gpr[0] = spu_link(0x3100);"
    "mcla_mp3_close(); ctx->gpr[0] = spu_link(0x3100);")
  # Stage timing is opt-in. Use the mixer's call boundaries, including the
  # time spent waiting for the game to request the next block.
  foreach(point IN ITEMS "0,8EC4,after" "1,9388,before" "2,9388,after"
                         "3,9828,before" "4,9828,after" "5,9AAC,before")
    string(REPLACE "," ";" parts "${point}")
    list(GET parts 0 stage)
    list(GET parts 1 addr)
    list(GET parts 2 edge)
    set(probe "mcla_audio_stage(${stage}, ctx->ls);")
    if(edge STREQUAL "before")
      set(mark "ctx->gpr[0] = spu_link(0x${addr});")
      mcla_sound_replace("${mark}" "${probe} ${mark}")
    else()
      set(mark "spu_drain_call(ctx, 0x${addr});")
      mcla_sound_replace("${mark}" "${mark} ${probe}")
    endif()
  endforeach()
  if(MCLA_AUDIO_DSP)
    mcla_sound_replace("#include \"mp3_bridge.h\""
      "#include \"mp3_bridge.h\"\n#include \"dsp.h\"")
    # Restrict round-to-zero to the voice/effect section, restoring normal
    # rounding before the task signals completion or parks.
    mcla_sound_replace("mcla_audio_stage(2, ctx->ls);"
      "mcla_audio_stage(2, ctx->ls); mcla_dsp_enter();")
    foreach(addr IN ITEMS 8EC4 9388 9AAC 3100)
      mcla_sound_replace("ctx->gpr[0] = spu_link(0x${addr});"
        "mcla_dsp_leave(); ctx->gpr[0] = spu_link(0x${addr});")
    endforeach()
  endif()
  mcla_mp3_source(mcla_spu "${worker}" "${content}")

  if(MCLA_AUDIO_DSP)
    get_target_property(effects mcla_spu SOURCES)
    list(FILTER effects INCLUDE REGEX "/overlays/fx_[0-9]+/spu_recomp[.]c$")
    foreach(effect IN LISTS effects)
      file(READ "${effect}" content)
      mcla_sound_replace("#include \"spu_helpers.h\""
        "#include \"spu_helpers.h\"\n#include \"dsp.h\"")
      mcla_mp3_source(mcla_spu "${effect}" "${content}")
    endforeach()
  endif()
endfunction()

if(TARGET mcla_ppu AND TARGET mcla_spu)
  mcla_install_mp3()
endif()
