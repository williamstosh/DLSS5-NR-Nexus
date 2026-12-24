// SPDX-License-Identifier: MIT
#include "d3d12_test_gpu.hpp"
#include "../third_party/temporal/Frayxel/frayxel_rt_d3d12.h"

#include <cmath>
#include <string_view>

using namespace d3d12_test;

namespace {
constexpr UINT WIDTH = 128;
constexpr UINT HEIGHT = 64;

template <typename T>
T Export(HMODULE module, const char* name) {
  const auto fn = reinterpret_cast<T>(GetProcAddress(module, name));
  Check(fn != nullptr, name);
  return fn;
}

std::vector<uint8_t> Pattern(double shift) {
  std::vector<uint8_t> image(WIDTH * HEIGHT * 4, 255);
  for (UINT y=0; y<HEIGHT; ++y) {
    for (UINT x=0; x<WIDTH; ++x) {
      auto v = uint8_t(128. + 75. * std::sin((double(x)-shift)*.21 + double(y)*.17)
                           + 42. * std::sin((double(x)-shift)*.11 - double(y)*.3));
      const auto i = (size_t(y)*WIDTH+x)*4;
      image[i]=v; image[i+1]=uint8_t(20+v*.7); image[i+2]=uint8_t(180-v*.3);
    }
  }
  return image;
}

double Difference(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
  Check(a.size() == b.size(), "image dimensions");
  double sum=0;
  for (UINT y=8; y<HEIGHT-8; ++y) {
    for (UINT x=8; x<WIDTH-8; ++x) {
      for (size_t c=0; c<3; ++c) {
        const auto i = (size_t(y)*WIDTH+x)*4+c;
        sum += std::abs(double(a[i])-double(b[i]));
      }
    }
  }
  return sum / ((WIDTH-16)*(HEIGHT-16)*3);
}

ComPtr<ID3D12Resource> Resource(ID3D12Device* device, D3D12_RESOURCE_STATES state, bool uav=false) {
  const D3D12_HEAP_PROPERTIES heap{.Type=D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC desc{.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width=WIDTH,
      .Height=HEIGHT, .DepthOrArraySize=1, .MipLevels=1, .Format=DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc={1,0}, .Flags=uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE};
  ComPtr<ID3D12Resource> r;
  Check(SUCCEEDED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,state,nullptr,
          IID_PPV_ARGS(&r))), "resource");
  return r;
}

void Validate(const wchar_t* sdk, const wchar_t* reshade, bool compatible) {
  SetEnvironmentVariableW(L"RESHADE_DISABLE_LOADING_CHECK", L"1");
  SetEnvironmentVariableW(L"RESHADE_DISABLE_INPUT_HOOK", L"1");
  SetEnvironmentVariableW(L"RESHADE_DISABLE_NETWORK_HOOK", L"1");
  Check(LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) != nullptr,"system D3D12");
  auto host = LoadLibraryExW(reshade, nullptr,
      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  Check(host != nullptr, "actual ReShade host");
  Gpu gpu(true,WIDTH,HEIGHT,Export<decltype(&D3D12CreateDevice)>(host,"D3D12CreateDevice"));
  namespace dx = renodx::utils::directx;
  auto* native_device=gpu.device.Get();
  auto* native_queue=gpu.queue.Get();
  auto* native_list=gpu.list.Get();
  Check(dx::NativeFromReShadeProxy(&native_device) && native_device!=gpu.device.Get(),"device proxy");
  Check(dx::NativeFromReShadeProxy(&native_queue) && native_queue!=gpu.queue.Get(),"queue proxy");
  Check(dx::NativeFromReShadeProxy(&native_list) && native_list!=gpu.list.Get(),"list proxy");
  auto current=Resource(gpu.device.Get(),D3D12_RESOURCE_STATE_COPY_DEST);
  auto output=Resource(gpu.device.Get(),D3D12_RESOURCE_STATE_UNORDERED_ACCESS,true);
  ComPtr<ID3D12Device> q_owner, l_owner, i_owner, o_owner;
  Check(SUCCEEDED(native_queue->GetDevice(IID_PPV_ARGS(&q_owner)))
      && SUCCEEDED(native_list->GetDevice(IID_PPV_ARGS(&l_owner)))
      && SUCCEEDED(current->GetDevice(IID_PPV_ARGS(&i_owner)))
      && SUCCEEDED(output->GetDevice(IID_PPV_ARGS(&o_owner))),"actual exposed owners");
  Check(q_owner.Get()==native_device && l_owner.Get()==native_device
      && i_owner.Get()!=native_device && o_owner.Get()!=native_device
      && dx::SameNativeObject(q_owner.Get(),i_owner.Get())
      && dx::SameNativeObject(q_owner.Get(),o_owner.Get()),"reproduce mixed actual ReShade/native faces");
  std::cout << "same native identity, distinct raw resource owners verified\n";

  const HMODULE module=LoadLibraryExW(sdk,nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
  Check(module!=nullptr,"SDK module");
  FxRtApi12 api{sizeof(api)};
  Check(Export<FxRtGetApi12Fn>(module,"fxGetRealtimeApiD3D12")(FXRT_ABI_V2,&api)==FXRT_OK,"ABI");
  FxRtStream12* stream=nullptr;
  const FxRtConfig cfg{.structSize=sizeof(cfg),.algorithm=FXRT_FLOW,.shaderVariant=FXRT_STANDARD};
  Check(api.create(native_queue,&cfg,0,&stream)==FXRT_OK,"native queue SDK create");
  Check(stream!=nullptr,"stream");
  auto transfer=gpu.CreateTextureTransfer(current.Get());
  auto readback=gpu.CreateTextureTransfer(output.Get());

  // The factory explicitly creates a different real D3D12 device on the same
  // NVIDIA adapter, avoiding the process's normal per-adapter singleton.
  constexpr GUID factory_clsid{0x114863bf,0xc386,0x4aee,{0xb3,0x9d,0x8f,0x0b,0xbb,0x06,0x29,0x55}};
  ComPtr<ID3D12DeviceFactory> device_factory;
  Check(SUCCEEDED(D3D12GetInterface(factory_clsid,IID_PPV_ARGS(&device_factory))),"D3D12 independent factory");
  Check(SUCCEEDED(device_factory->SetFlags(D3D12_DEVICE_FACTORY_FLAG_DISALLOW_STORING_NEW_DEVICE_AS_SINGLETON)),
      "independent factory flags");
  ComPtr<IDXGIAdapter> adapter;
  const auto luid=native_device->GetAdapterLuid();
  Check(SUCCEEDED(gpu.factory->EnumAdapterByLuid(luid,IID_PPV_ARGS(&adapter))),"same LUID adapter");
  ComPtr<ID3D12Device> other;
  Check(SUCCEEDED(device_factory->CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&other))),
      "second device on same physical adapter");
  const auto other_luid=other->GetAdapterLuid();
  Check(luid.LowPart==other_luid.LowPart && luid.HighPart==other_luid.HighPart
      && !dx::SameNativeObject(native_device,other.Get()),"genuinely distinct same-LUID devices");
  auto unrelated=Resource(other.Get(),D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  ComPtr<ID3D12Fence> wrong_fence;
  Check(SUCCEEDED(other->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&wrong_fence))),"unrelated fence");
  ComPtr<ID3D12CommandAllocator> wrong_allocator;
  ComPtr<ID3D12GraphicsCommandList> wrong_list;
  Check(SUCCEEDED(other->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&wrong_allocator)))
      && SUCCEEDED(other->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,wrong_allocator.Get(),nullptr,
          IID_PPV_ARGS(&wrong_list))),"unrelated list");
  const auto expect_reject=[&](const FxRtInput12& request) {
    FxRtResult result{sizeof(result)};
    Check(api.record(stream,&request,&result)==FXRT_INVALID
        && std::string_view(api.lastError()).find("Different D3D12 device")!=std::string_view::npos,
        "foreign real device rejected");
  };
  for (uint64_t id=1; id<=2; ++id) {
    const auto pixels=Pattern(id==1 ? 0 : 8);
    gpu.UploadTexture(current.Get(),transfer,pixels.data(),pixels.size(),transfer.row_bytes);
    gpu.Transition(current.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    const FxRtInput12 input{.structSize=sizeof(input),.multiplier=2,.outputMask=1,.frameId=id,
        .timestampNs=id*16666667ull,.slot=uint32_t(id-1),.commands=native_list,
        .current=current.Get(),.outputs={output.Get()}};
    if (id==1) {
      auto bad=input;
      bad.current=unrelated.Get();
      expect_reject(bad);
      bad=input;
      bad.commands=wrong_list.Get();
      expect_reject(bad);
      std::cout << "foreign texture and list on same adapter rejected\n";
    }
    FxRtResult result{sizeof(result)};
    const int rc=api.record(stream,&input,&result);
    if (!compatible) {
      Check(id==1 && rc==FXRT_INVALID && std::string_view(api.lastError()).find("Different D3D12 device")!=std::string_view::npos,
          "unmodified source reproduces real mixed-face failure");
      gpu.Submit();
      api.destroy(stream);
      std::cout << "PASS: unmodified upstream rejects genuine same-device proxy\n";
      FreeLibrary(module);
      return;
    }
    Check(rc==(id==1 ? FXRT_WARMUP : FXRT_OK) && result.currentId==id && result.validMask==(id==1 ? 0u : 1u),
        api.lastError());
    if (id==2) {
      Check(result.previousId==1,"exact previous real frame");
      gpu.Transition(output.Get(),D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(output.Get(),readback);
      gpu.Transition(output.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    gpu.Transition(current.Get(),D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.Submit();
    Check(api.submitted(stream,input.slot,wrong_fence.Get(),1)==FXRT_INVALID
        && std::string_view(api.lastError()).find("Different D3D12 device")!=std::string_view::npos,
        "foreign same-adapter fence rejected");
    Check(api.submitted(stream,input.slot,gpu.fence.Get(),gpu.serial)==FXRT_OK,api.lastError());
    Check(api.retire(stream,input.slot)==FXRT_OK,api.lastError());
  }
  auto actual=gpu.ReadTexture(readback);
  const auto a=Pattern(0), b=Pattern(8), midpoint=Pattern(4);
  const auto error=Difference(actual,midpoint);
  Check(error<std::min(Difference(actual,a),Difference(actual,b)), "actual midpoint pixels");
  std::cout << "GPU midpoint MAE=" << error << " (8-bit code units)\n";
  api.destroy(stream);

  // Legacy API checks the same child/device relation on create/bind.
  auto second=Resource(gpu.device.Get(),D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  auto first=Resource(gpu.device.Get(),D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  const auto legacy_create=Export<decltype(&fxCreateD3D12)>(module,"fxCreateD3D12");
  const auto legacy_destroy=Export<decltype(&fxDestroyD3D12)>(module,"fxDestroyD3D12");
  ID3D12Resource* outputs[]{output.Get()};
  auto legacy=legacy_create(native_device,first.Get(),second.Get(),2,outputs,1,nullptr);
  Check(legacy!=nullptr,"legacy accepts genuine proxy-owned resources");
  legacy_destroy(legacy);
  legacy=legacy_create(native_device,unrelated.Get(),second.Get(),2,outputs,1,nullptr);
  Check(legacy==nullptr,"legacy rejects genuinely distinct same-LUID resource");
  std::cout << "PASS: realtime and legacy validation; foreign same-adapter resource/list/fence rejected\n";
  FreeLibrary(module);
}
} // namespace

int wmain(int argc,wchar_t** argv) {
  try {
    Check(argc==4,"usage: frayxel_device_identity SDK_DLL RESHADE_DLL original|compat");
    Validate(argv[1],argv[2],std::wstring_view(argv[3])==L"compat");
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
