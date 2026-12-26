/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>

#include <d3d9.h>
#include <vulkan/vulkan.h>
#include <wrl/client.h>

#include <cstdio>
#include <filesystem>
#include <string_view>
#include <vector>

static_assert(sizeof(void*) == 4);

int main(int argc, char** argv) {
  if (argc != 2) return 1;
  const std::string_view mode(argv[1]);
  if (mode == "vulkan" || mode == "implicit") {
    const auto loader = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!loader) return 2;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(GetProcAddress(loader, "vkCreateInstance"));
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        GetProcAddress(loader, "vkEnumeratePhysicalDevices"));
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        GetProcAddress(loader, "vkGetPhysicalDeviceProperties"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(GetProcAddress(loader, "vkDestroyInstance"));
    if (!create || !enumerate || !properties || !destroy) return 3;
    const char* layer = "VK_LAYER_reshade";
    const VkApplicationInfo app{
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .apiVersion = VK_API_VERSION_1_1,
    };
    const VkInstanceCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
        .enabledLayerCount = (mode == "vulkan" ? 1u : 0u),
        .ppEnabledLayerNames = (mode == "vulkan" ? &layer : nullptr),
    };
    VkInstance instance = VK_NULL_HANDLE;
    const auto result = create(&info, nullptr, &instance);
    std::printf("vkCreateInstance=%d requestedLayers=%u\n", result, info.enabledLayerCount);
    if (result != VK_SUCCESS) return 4;
    wchar_t loaded[MAX_PATH]{};
    const auto host = GetModuleHandleW(L"ReShade32.dll");
    const auto count = (host ? GetModuleFileNameW(host, loaded, MAX_PATH) : 0);
    uint32_t adapters = 0;
    const bool valid = count != 0 && count < MAX_PATH
                       && std::filesystem::equivalent(loaded, L"layer/ReShade32.dll")
                       && enumerate(instance, &adapters, nullptr) == VK_SUCCESS && adapters != 0;
    std::vector<VkPhysicalDevice> devices(adapters);
    const bool enumerated = valid && enumerate(instance, &adapters, devices.data()) == VK_SUCCESS && adapters != 0;
    if (enumerated) {
      for (uint32_t index = 0; index < adapters; ++index) {
        VkPhysicalDeviceProperties gpu{};
        properties(devices[index], &gpu);
        std::printf("adapter=%s vendor=%04x device=%04x driver=%08x\n",
                    gpu.deviceName, gpu.vendorID, gpu.deviceID, gpu.driverVersion);
      }
    }
    destroy(instance, nullptr);
    if (!enumerated) return 5;
  } else {
    if (mode != "d3d9" && mode != "upgrade") return 6;
    const auto host = LoadLibraryExW(std::filesystem::absolute(L"d3d9.dll").c_str(), nullptr,
                                     LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!host) {
      std::printf("LoadLibraryEx(d3d9) error=%lu\n", GetLastError());
      return 7;
    }
    const auto create = reinterpret_cast<decltype(&Direct3DCreate9)>(GetProcAddress(host, "Direct3DCreate9"));
    if (!create) return 8;
    Microsoft::WRL::ComPtr<IDirect3D9> api;
    api.Attach(create(D3D_SDK_VERSION));
    if (!api) return 9;
    D3DADAPTER_IDENTIFIER9 gpu{};
    if (FAILED(api->GetAdapterIdentifier(0, 0, &gpu))) return 10;
    std::printf("adapter=%s vendor=%04x device=%04x driver=%llx\n",
                gpu.Description, gpu.VendorId, gpu.DeviceId, gpu.DriverVersion.QuadPart);
    const auto hwnd = CreateWindowExW(0, L"STATIC", L"Win32 API probe", WS_POPUP,
                                      0, 0, 128, 128, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) return 11;
    D3DPRESENT_PARAMETERS params{
        .BackBufferWidth = 128,
        .BackBufferHeight = 128,
        .BackBufferFormat = D3DFMT_X8R8G8B8,
        .BackBufferCount = 1,
        .SwapEffect = D3DSWAPEFFECT_DISCARD,
        .hDeviceWindow = hwnd,
        .Windowed = TRUE,
    };
    Microsoft::WRL::ComPtr<IDirect3DDevice9> device;
    const auto result = api->CreateDevice(0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &params, &device);
    Microsoft::WRL::ComPtr<IDirect3DDevice9Ex> extended;
    const bool is_ex = device && SUCCEEDED(device.As(&extended));
    std::printf("CreateDevice=%08lx IDirect3DDevice9Ex=%d\n", result, is_ex);
    extended.Reset();
    device.Reset();
    api.Reset();
    DestroyWindow(hwnd);
    if (FAILED(result) || is_ex != (mode == "upgrade")) return 12;
  }
  return GetModuleHandleW(L"probe.addon32") != nullptr ? 13 : 0;
}
