# Adapted from MFG Unlocker scene_feed/unity/managed.cmake, MIT.
# Copyright (c) 2026 Michael Robles. Only the URP hook payload is embedded.
function(nexus_scene_feed_engines root)
  if(NOT Python3_EXECUTABLE AND EXISTS "${root}/.local/game-compare-venv/Scripts/python.exe")
    set(Python3_EXECUTABLE "${root}/.local/game-compare-venv/Scripts/python.exe")
  endif()
  find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
  set(native "${root}/third_party/mfg-unlocker/source/native")
  set(feed "${native}/scene_feed")
  set(unity "${feed}/unity")
  set(output "${CMAKE_CURRENT_BINARY_DIR}/dlss5.include/scene_feed_urp")
  file(TO_CMAKE_PATH "$ENV{SystemRoot}/Microsoft.NET/Framework64/v4.0.30319" clr)
  add_custom_command(OUTPUT "${output}/urp_payload.h" "${output}/SceneFeed.Urp.dll"
    COMMAND "${Python3_EXECUTABLE}" -B "${unity}/build_urp.py" "${clr}/csc.exe" "${output}"
    DEPENDS "${clr}/csc.exe" "${clr}/mscorlib.dll" "${unity}/build_urp.py"
      "${unity}/CoreContract.cs" "${unity}/CanvasContract.cs" "${unity}/RenderCoreContract.cs"
      "${unity}/UniversalContract.cs" "${unity}/UrpEvents.cs"
    COMMENT "Embedding Scene Feed Unity URP camera support"
    VERBATIM)
  add_library(nexus_scene_engines OBJECT "${output}/urp_payload.h" "${feed}/unity_screen.cpp"
    "${feed}/unreal_cvars.cpp" "${feed}/creation_screen.cpp" "${feed}/dunia_screen.cpp"
    "${feed}/respawn_screen.cpp" "${feed}/ue3_screen.cpp" "${feed}/fromsoft_screen.cpp"
    "${root}/temporal/scene_engine_runtime.cpp")
  target_compile_features(nexus_scene_engines PRIVATE cxx_std_20)
  target_compile_definitions(nexus_scene_engines PRIVATE UNICODE _UNICODE NOMINMAX SCENEFEED_URP_PAYLOAD=1)
  if(NR_NEXUS_DEV_CONTROL)
    target_compile_definitions(nexus_scene_engines PRIVATE NR_NEXUS_DEV_CONTROL)
  endif()
  target_include_directories(nexus_scene_engines PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/dlss5.include"
    "${root}/temporal/scene_host" "${native}")
  target_link_libraries(dlss5 PRIVATE nexus_scene_engines)
endfunction()
