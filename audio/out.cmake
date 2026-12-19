include_guard(GLOBAL)

option(MCLA_AUDIO_SURROUND "Expose an eight-channel LPCM guest mixer" OFF)
if(NOT MCLA_AUDIO_SURROUND)
  return()
endif()

function(mcla_audio_output)
  get_target_property(sdk ps3recomp_runtime SOURCE_DIR)
  get_target_property(files ps3recomp_runtime SOURCES)
  set(original "${sdk}/libs/misc/cellAvconfExt.c")
  if(NOT original IN_LIST files)
    message(FATAL_ERROR "The SDK audio-output configuration source is missing")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
  file(READ "${original}" content)
  mcla_sound_replace("static float s_gamma = 1.0f;"
    "#include \"out_state.h\"\nstatic float s_gamma = 1.0f;")
  mcla_sound_replace("if (fs & CELL_AUDIO_OUT_FS_48KHZ) return CELL_AUDIO_OUT_CHNUM_6;"
    "if (fs & CELL_AUDIO_OUT_FS_48KHZ) return CELL_AUDIO_OUT_CHNUM_8;")
  mcla_sound_replace("(void)config; (void)option; (void)waitForEvent;"
    "if (!config) return CELL_EINVAL;\n    mcla_output_set((uint32_t)(uintptr_t)config);")
  mcla_sound_replace("config->channel = CELL_AUDIO_OUT_CHNUM_2;"
    "const MclaOutput current = mcla_output_get();\n    config->channel = current.channels;")
  mcla_sound_replace("config->encoder = CELL_AUDIO_OUT_CODING_TYPE_LPCM;"
    "config->encoder = current.encoder;\n    vm_write32((u32)((u8*)config - vm_base) + 12, current.downmixer);")
  mcla_sound_replace("vm_write8(ea + 1, CELL_AUDIO_OUT_CODING_TYPE_LPCM);"
    "const MclaOutput current = mcla_output_get();\n    vm_write8(ea + 1, current.encoder);")
  mcla_sound_replace("vm_write8(ea + 8, CELL_AUDIO_OUT_CODING_TYPE_LPCM);"
    "vm_write8(ea + 8, current.encoder);")
  mcla_sound_replace("vm_write8(ea + 9, CELL_AUDIO_OUT_CHNUM_2);"
    "vm_write8(ea + 9, current.channels);")
  mcla_sound_replace("vm_write32(ea + 4, 0);" "vm_write32(ea + 4, current.downmixer);")
  set(local "${CMAKE_CURRENT_BINARY_DIR}/mcla_audio/cellAvconfExt.c")
  file(GENERATE OUTPUT "${local}" CONTENT "${content}")
  list(REMOVE_ITEM files "${original}")
  list(APPEND files "${local}")
  set_property(TARGET ps3recomp_runtime PROPERTY SOURCES "${files}")
  set_source_files_properties("${local}" TARGET_DIRECTORY ps3recomp_runtime
    PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_CURRENT_FUNCTION_LIST_DIR};${sdk}/libs/misc")
  if(TARGET mcla_audio_tests)
    target_sources(mcla_audio_tests PRIVATE "${local}")
    target_compile_definitions(mcla_audio_tests PRIVATE MCLA_TEST_OUTPUT=1)
    target_include_directories(mcla_audio_tests PRIVATE "${sdk}/libs/misc")
  endif()
endfunction()

mcla_audio_output()
