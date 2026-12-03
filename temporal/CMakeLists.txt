cmake_minimum_required(VERSION 3.27)
project(nexus_temporal LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT NEXUS_TEMPORAL_DEPENDENCIES)
  set(NEXUS_TEMPORAL_DEPENDENCIES "${CMAKE_CURRENT_SOURCE_DIR}/../.local/temporal")
endif()
set(ffx "${NEXUS_TEMPORAL_DEPENDENCIES}/fidelityfx-v1.1.4/sdk")
if(NOT EXISTS "${ffx}/bin/ffx_sdk/ffx_opticalflow_x64.lib")
  message(FATAL_ERROR "Prepare the pinned temporal dependencies before building the temporal backend")
endif()
set(vulkan_stage "${CMAKE_CURRENT_SOURCE_DIR}/../.local/vulkan-headers/Vulkan-Headers-2cd90f9d20df57eac214c148f3aed885372ddcfe/include")
if(NOT EXISTS "${vulkan_stage}/vulkan/vulkan.h")
  message(FATAL_ERROR "Prepare the pinned Vulkan headers with tools/setup-vulkan-headers.ps1")
endif()
set(vk_swapchain "${ffx}/src/backends/vk/FrameInterpolationSwapchain")
add_library(nexus_temporal_vk_vendor OBJECT
  "${vk_swapchain}/FrameInterpolationSwapchainVK.cpp"
  "${vk_swapchain}/FrameInterpolationSwapchainVK_Helpers.cpp"
  "${vk_swapchain}/FrameInterpolationSwapchainVK_UiComposition.cpp"
  "${vk_swapchain}/FrameInterpolationSwapchainVK_DebugPacing.cpp")
set_property(TARGET nexus_temporal_vk_vendor PROPERTY MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
# Both SDK swapchain targets have internal global symbols with the same
# names. Namespace the fixed Vulkan objects without modifying their sources.
set(vk_sdk_private_symbols
  interpolationThread=NexusTemporalVkInterpolationThread
  ffxWaitForPresents=NexusTemporalVkWaitForPresents
  ffxFrameInterpolationUiComposition=NexusTemporalVkUiComposition
  s_debugPacingFrameIndex=NexusTemporalVkDebugPacingFrameIndex)
target_compile_definitions(nexus_temporal_vk_vendor PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN "${vk_sdk_private_symbols}")
set_source_files_properties(vk_sdk.cpp PROPERTIES COMPILE_DEFINITIONS "${vk_sdk_private_symbols}")
target_compile_options(nexus_temporal_vk_vendor PRIVATE
  "/FI${CMAKE_CURRENT_SOURCE_DIR}/vk_sdk_native.hpp" /permissive /Zc:strictStrings-)
target_include_directories(nexus_temporal_vk_vendor SYSTEM PRIVATE "${vulkan_stage}" "${ffx}/include")
add_library(nexus_temporal SHARED backend.cpp vk_sdk.cpp $<TARGET_OBJECTS:nexus_temporal_vk_vendor>)
set_property(TARGET nexus_temporal PROPERTY MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
target_compile_definitions(nexus_temporal PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(NR_NEXUS_DEV_CONTROL)
  target_compile_definitions(nexus_temporal PRIVATE NR_NEXUS_DEV_CONTROL=1)
  target_link_libraries(nexus_temporal PRIVATE advapi32)
endif()
target_compile_options(nexus_temporal PRIVATE /W4 /utf-8)
target_include_directories(nexus_temporal SYSTEM PRIVATE "${ffx}/include" "${vulkan_stage}" "${vk_swapchain}"
  "${NEXUS_TEMPORAL_DEPENDENCIES}/fidelityfx-v1.1.4/ffx-api/include"
  "${NEXUS_TEMPORAL_DEPENDENCIES}/onnxruntime-directml-1.24.4/build/native/include"
  "${NEXUS_TEMPORAL_DEPENDENCIES}/directml-1.15.4/include")
target_link_libraries(nexus_temporal PRIVATE bcrypt d3d12 d3d11 d3dcompiler dxgi user32 winmm
  "${ffx}/bin/ffx_sdk/ffx_backend_dx12_x64.lib"
  "${ffx}/bin/ffx_sdk/ffx_opticalflow_x64.lib"
  "${ffx}/bin/ffx_sdk/ffx_frameinterpolation_x64.lib"
  "${ffx}/libs/pix/bin/x64/WinPixEventRuntime.lib")
set_target_properties(nexus_temporal PROPERTIES OUTPUT_NAME "nexus-temporal")
add_executable(nexus_temporal_dx12_test EXCLUDE_FROM_ALL ../tests/temporal_backend_dx12_tests.cpp)
target_compile_definitions(nexus_temporal_dx12_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(nexus_temporal_dx12_test PRIVATE /W4 /utf-8)
target_link_libraries(nexus_temporal_dx12_test PRIVATE d3d12 dxgi)

add_executable(nexus_temporal_depth_test EXCLUDE_FROM_ALL ../tests/temporal_depth_dx12_tests.cpp)
target_compile_definitions(nexus_temporal_depth_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(nexus_temporal_depth_test PRIVATE /W4 /utf-8)
target_include_directories(nexus_temporal_depth_test SYSTEM PRIVATE
  "${NEXUS_TEMPORAL_DEPENDENCIES}/onnxruntime-directml-1.24.4/build/native/include"
  "${NEXUS_TEMPORAL_DEPENDENCIES}/directml-1.15.4/include")
target_link_libraries(nexus_temporal_depth_test PRIVATE bcrypt d3d12 dxgi)
