get_filename_component(nexus_temporal_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(NOT TARGET nexus_temporal)
  add_subdirectory("${nexus_temporal_root}/temporal" "${CMAKE_BINARY_DIR}/nexus-temporal")
endif()
# Use with -DCMAKE_PROJECT_renodx_INCLUDE=<this file> in RenoDX's existing build.
# Defer until its dlss5 target exists; no upstream CMake files are modified.
function(nr_nexus_apply_version)
  get_filename_component(nexus_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
  file(READ "${nexus_root}/version.h" nexus_header)
  if(NOT nexus_header MATCHES "#define NR_NEXUS_VERSION \"([^\"]+)\"")
    message(FATAL_ERROR "Missing NR_NEXUS_VERSION in version.h")
  endif()
  set(nexus_version "${CMAKE_MATCH_1}")
  if(NOT nexus_version MATCHES "^([0-9]+)[.]([0-9]+)[.]([0-9]+)(-[0-9A-Za-z.-]+)?([+][0-9A-Za-z.-]+)?$")
    message(FATAL_ERROR "Invalid NR Nexus SemVer: ${nexus_version}")
  endif()
  set(nexus_major "${CMAKE_MATCH_1}")
  set(nexus_minor "${CMAKE_MATCH_2}")
  set(nexus_patch "${CMAKE_MATCH_3}")
  if(NOT TARGET dlss5)
    message(FATAL_ERROR "The dlss5 target in RenoDX is required")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${nexus_root}/version.h")
  # Replace only this target's generated version resource; the host stays intact.
  get_target_property(nexus_sources dlss5 SOURCES)
  list(FILTER nexus_sources EXCLUDE REGEX "[/\\\\]resource[.]rc$")
  set_property(TARGET dlss5 PROPERTY SOURCES "${nexus_sources}")
  target_sources(dlss5 PRIVATE "${nexus_root}/cmake/nexus-version.rc")
  target_include_directories(dlss5 SYSTEM PRIVATE
    "${nexus_root}/.local/vulkan-headers/Vulkan-Headers-2cd90f9d20df57eac214c148f3aed885372ddcfe/include")
  option(NR_NEXUS_IME_DIAGNOSTICS "Enable the synthetic, opt-in IME research overlay" OFF)
  if(NR_NEXUS_IME_DIAGNOSTICS)
    target_compile_definitions(dlss5 PRIVATE NR_NEXUS_IME_DIAGNOSTICS)
  endif()
  option(NR_NEXUS_DEV_CONTROL "Enable the local development-only configuration pipe" OFF)
  if(NR_NEXUS_DEV_CONTROL)
    target_compile_definitions(dlss5 PRIVATE NR_NEXUS_DEV_CONTROL)
  endif()
  target_compile_definitions(dlss5 PRIVATE
    "VER_FILEVERSION=${nexus_major},${nexus_minor},${nexus_patch},0"
    "VER_FILEVERSION_STR=\"${nexus_version}\\0\""
    "$<$<CONFIG:Debug>:RENODX_DLSS5_DEBUG>")
  target_link_libraries(dlss5 PRIVATE d3d12 dxgi mfuuid)
  add_dependencies(dlss5 nexus_temporal)
  add_custom_command(TARGET dlss5 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:nexus_temporal>" "$<TARGET_FILE_DIR:dlss5>/nexus-temporal.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${nexus_root}/.local/temporal/fidelityfx-v1.1.4/sdk/libs/pix/bin/x64/WinPixEventRuntime.dll"
      "$<TARGET_FILE_DIR:dlss5>/WinPixEventRuntime.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${nexus_root}/.local/temporal/msvc-crt-x64/msvcp140.dll"
      "${nexus_root}/.local/temporal/msvc-crt-x64/msvcp140_1.dll"
      "${nexus_root}/.local/temporal/msvc-crt-x64/vcruntime140.dll"
      "${nexus_root}/.local/temporal/msvc-crt-x64/vcruntime140_1.dll"
      "$<TARGET_FILE_DIR:dlss5>/"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:dlss5>/nexus-temporal"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${nexus_root}/.local/temporal/onnxruntime-directml-1.24.4/runtimes/win-x64/native/onnxruntime.dll"
      "${nexus_root}/.local/temporal/directml-1.15.4/bin/x64-win/DirectML.dll"
      "${nexus_root}/.local/temporal/depth-anything-v2-small.onnx"
      "${nexus_root}/.local/temporal/fidelityfx-v1.1.4/PrebuiltSignedDLL/amd_fidelityfx_dx12.dll"
      "$<TARGET_FILE_DIR:dlss5>/nexus-temporal/")
  message(STATUS "NR Nexus: v${nexus_version}; loader: renodx-dlss5.addon64")
endfunction()

cmake_language(DEFER CALL nr_nexus_apply_version)
