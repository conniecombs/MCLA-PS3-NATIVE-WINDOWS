include_guard(GLOBAL)
if(NOT WIN32 OR NOT TARGET ps3recomp_runtime)
  message(FATAL_ERROR "Include audio/wasapi.cmake after the ps3recomp Windows runtime")
endif()
option(MCLA_AUDIO_TESTS "Build synthetic cellAudio and mixer tests" OFF)

# Make scoped edits in the private build tree. A changed SDK must fail at
# configure time instead of silently falling back to its stereo-only mixer.
function(mcla_sound_replace old new)
  string(FIND "${content}" "${old}" pos)
  if(pos LESS 0)
    message(FATAL_ERROR "Unexpected source near ${old}")
  endif()
  string(REPLACE "${old}" "${new}" content "${content}")
  set(content "${content}" PARENT_SCOPE)
endfunction()

function(mcla_sound_section first last new)
  string(FIND "${content}" "${first}" begin)
  if(begin LESS 0)
    message(FATAL_ERROR "Unexpected source near ${first}")
  endif()
  string(SUBSTRING "${content}" 0 ${begin} lhs)
  string(SUBSTRING "${content}" ${begin} -1 tail)
  string(FIND "${tail}" "${last}" end)
  if(end LESS 0)
    message(FATAL_ERROR "Missing source end marker near ${last}")
  endif()
  string(SUBSTRING "${tail}" ${end} -1 rhs)
  set(content "${lhs}${new}${rhs}" PARENT_SCOPE)
endfunction()

function(mcla_install_audio)
  set(src "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
  get_target_property(root ps3recomp_runtime SOURCE_DIR)
  get_target_property(files ps3recomp_runtime SOURCES)
  set(sdk "${root}/libs/audio/cellAudio.c")
  if(NOT sdk IN_LIST files)
    message(FATAL_ERROR "Missing cellAudio.c in pinned SDK")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${sdk}")
  file(READ "${sdk}" content)

  # Retain guest allocation, read indices, clearing, pacing, notifications
  # and optional diagnostics. Create and release COM on the mixer thread.
  mcla_sound_section("static IAudioClient*" "#endif /* AUDIO_BACKEND_WASAPI */"
    "#include \"audio_api.h\"\n")
  mcla_sound_section("if (audio_backend_init() < 0)" "#ifdef _WIN32" "")
  mcla_sound_replace("audio_backend_shutdown();" "")
  mcla_sound_section("/* The device deadline" "/* Pace to the device clock"
    "mcla_audio_open();\n    ")
  mcla_sound_replace("printf(\"[cellAudio] Mixing thread stopped"
    "mcla_audio_close();\n    printf(\"[cellAudio] Mixing thread stopped")
  mcla_sound_replace("audio_backend_room()" "mcla_audio_room()")
  mcla_sound_replace("audio_backend_wait()" "mcla_audio_wait()")
  mcla_sound_replace("s_wasapi_buf_frames" "mcla_audio_capacity()")
  mcla_sound_replace("audio_backend_submit(s_mix_buffer, CELL_AUDIO_BLOCK_SAMPLES);"
    "g_audio_dropped += mcla_audio_submit();")
  mcla_sound_replace("volatile int  s_mix_thread_running" "_Atomic int s_mix_thread_running")
  mcla_sound_replace("WaitForSingleObject(s_mix_thread, 2000)"
    "WaitForSingleObject(s_mix_thread, INFINITE)")

  # Honor the optional initial level, including zero, before mixing.
  mcla_sound_replace("port->param.nBlock   = nblk;"
    "port->param.nBlock = nblk;\n    port->param.attr = vm_read64(param_ea + 16);\n    port->param.level = mcla_audio_level(port->param.attr, vm_read32(param_ea + 24));")
  mcla_sound_replace("if (level <= 0.0f) level = 1.0f;" "")
  mcla_sound_replace("memset(s_mix_buffer, 0, sizeof(s_mix_buffer));" "mcla_audio_begin();")
  mcla_sound_section("for (u32 s = 0; s < CELL_AUDIO_BLOCK_SAMPLES; s++)"
    "/* Firmware clears a ring-buffer" "mcla_audio_add(src, nch, level);\n\n        ")
  mcla_sound_section("/* Clip to [-1.0, 1.0] */" "\n}\n" "mcla_audio_finish(s_mix_buffer);")

  set(local "${CMAKE_CURRENT_BINARY_DIR}/mcla_audio/cellAudio.c")
  file(GENERATE OUTPUT "${local}" CONTENT "${content}")
  list(REMOVE_ITEM files "${sdk}")
  list(APPEND files "${local}")
  set_property(TARGET ps3recomp_runtime PROPERTY SOURCES "${files}")
  set_source_files_properties("${local}" TARGET_DIRECTORY ps3recomp_runtime
    PROPERTIES INCLUDE_DIRECTORIES "${src};${root}/libs/audio")
  add_library(mcla_audio STATIC "${src}/wasapi.cpp")
  target_compile_features(mcla_audio PRIVATE cxx_std_20)
  target_link_libraries(mcla_audio PRIVATE avrt ole32 uuid)
  target_link_libraries(ps3recomp_runtime PRIVATE mcla_audio)

  if(MCLA_AUDIO_TESTS)
    add_executable(mcla_audio_tests "${src}/tests.cpp" "${local}")
    target_include_directories(mcla_audio_tests PRIVATE "${src}" "${root}/include" "${root}/libs/audio")
    target_compile_definitions(mcla_audio_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(mcla_audio_tests PRIVATE mcla_audio)
    add_test(NAME mcla_audio_headless COMMAND mcla_audio_tests)
    set_tests_properties(mcla_audio_headless PROPERTIES TIMEOUT 10)
  endif()
endfunction()

mcla_install_audio()

# The verified title submits five normalized slider values to its own mixer.
# Both the initialization path and UI changes use the same loop. Change f1
# only at that call site, before the title combines effects and music.
function(mcla_audio_categories)
  get_target_property(sources mcla_ppu SOURCES)
  set(candidates "${sources}")
  list(FILTER candidates INCLUDE REGEX "ppu_recomp_[0-9]+[.]cpp$")
  # Try the expected chunk first. Other job counts can move a function.
  set(preferred "${PPU_DIR}/ppu_recomp_064.cpp")
  if(preferred IN_LIST candidates)
    list(REMOVE_ITEM candidates "${preferred}")
    list(PREPEND candidates "${preferred}")
  endif()
  set(call "ctx->lr = 0x002E45CC; func_00705108(ctx)")
  foreach(chunk IN LISTS candidates)
    file(READ "${chunk}" content)
    string(FIND "${content}" "${call}" pos)
    if(pos GREATER_EQUAL 0)
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${chunk}")
      string(REPLACE "${call}"
        "ctx->fpr[1] = mcla_audio_category((unsigned)ctx->gpr[31], ctx->fpr[1]); ${call}"
        content "${content}")
      get_filename_component(name "${chunk}" NAME)
      set(generated "${CMAKE_CURRENT_BINARY_DIR}/mcla_audio/${name}")
      file(GENERATE OUTPUT "${generated}" CONTENT "#include \"audio_api.h\"\n${content}")
      list(REMOVE_ITEM sources "${chunk}")
      list(APPEND sources "${generated}")
      set_property(TARGET mcla_ppu PROPERTY SOURCES "${sources}")
      set_source_files_properties("${generated}" TARGET_DIRECTORY mcla_ppu
        PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
      return()
    endif()
  endforeach()
  message(FATAL_ERROR "The verified BLUS30442 audio category setter was not found")
endfunction()

if(TARGET mcla_ppu)
  mcla_audio_categories()
endif()

include("${CMAKE_CURRENT_LIST_DIR}/mp3.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/out.cmake")
