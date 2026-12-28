# Compile the upstream entry points with their original FXC profiles and
# strict IEEE flags. The shared shader driver checks every DXBC container.
function(nexus_scene_feed_shaders root)
  if(NOT Python3_EXECUTABLE AND EXISTS "${root}/.local/game-compare-venv/Scripts/python.exe")
    set(Python3_EXECUTABLE "${root}/.local/game-compare-venv/Scripts/python.exe")
  endif()
  find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
  set(native "${root}/third_party/mfg-unlocker/source/native")
  set(source "${native}/scene_feed/shaders")
  set(output "${CMAKE_CURRENT_BINARY_DIR}/dlss5.include/scene_feed_dxbc")
  set(driver "${root}/tools/scene-feed/build_live_shaders.py")
  set(headers "${output}/compose.h" "${output}/layers.h" "${output}/movers.h")
  get_filename_component(fxc_dir "${FXC_BIN}" DIRECTORY)
  add_custom_command(OUTPUT ${headers} "${output}/manifest.json"
    COMMAND "${Python3_EXECUTABLE}" -B "${driver}" "${FXC_BIN}" "${output}"
    DEPENDS "${driver}" "${source}/build_shaders.py" "${source}/compose.hlsl"
      "${source}/compose_layout.hlsli" "${source}/movers.hlsl" "${source}/layers.hlsl"
      "${root}/shaders/scene_flow_refine.hlsli" "${FXC_BIN}" "${fxc_dir}/d3dcompiler_47.dll"
    COMMENT "Compiling Scene Feed motion, regional fill and layer shaders"
    VERBATIM)
  add_custom_target(nexus_scene_feed_dxbc DEPENDS ${headers} "${output}/manifest.json")
  foreach(target dlss5 nexus_temporal)
    add_dependencies(${target} nexus_scene_feed_dxbc)
    target_include_directories(${target} SYSTEM PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/dlss5.include"
      "${root}/temporal/scene_host" "${native}")
  endforeach()
endfunction()
