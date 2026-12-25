cmake_minimum_required(VERSION 3.20)
project(nexus-vfg-portable LANGUAGES CXX)
add_executable(nexus-vfg-worker
  worker.cpp
  "${VEYRA_PATCHED_BACKEND}"
  "${VEYRA_SOURCE}/src/pipeline/VfgDmlGraphBuilder.cpp"
  "${VEYRA_SOURCE}/src/pipeline/VfgEma32OnnxBuilder.cpp"
  "${VEYRA_SOURCE}/src/pipeline/VfgMediumOnnxBuilder.cpp"
)
target_compile_features(nexus-vfg-worker PRIVATE cxx_std_20)
set_property(TARGET nexus-vfg-worker PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_compile_definitions(nexus-vfg-worker PRIVATE
  NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE VEYRA_HAS_VFG_AMD_DML=1
)
target_include_directories(nexus-vfg-worker PRIVATE
  shim "${VEYRA_SOURCE}/include" "${VEYRA_SOURCE}/src/pipeline" "${ORT_INCLUDE}" "${DML_INCLUDE}"
)
target_compile_options(nexus-vfg-worker PRIVATE /utf-8 /Zc:__cplusplus /FIformat)
target_link_options(nexus-vfg-worker PRIVATE /STACK:33554432)
target_link_libraries(nexus-vfg-worker PRIVATE d3d12 dxgi d3dcompiler bcrypt version dxguid)

