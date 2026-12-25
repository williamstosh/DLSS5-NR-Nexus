/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Native GPU smoke for the actual portable-worker protocol, not a mocked graph.
#include "../temporal/vfg_portable_client_dx12.hpp"
#include <dxgi1_6.h>
#include <cstdio>
#include <cwchar>
#include <stdexcept>
#include <string>

namespace vfg = renodx::addons::dlss5::temporal_backend::vfg;
using Microsoft::WRL::ComPtr;
void Check(HRESULT hr, const char* operation) {
  if (FAILED(hr)) { std::fprintf(stderr, "%s failed 0x%08x\n", operation, unsigned(hr)); throw std::runtime_error(operation); }
}
void Check(vfg::Error error) {
  if (!error.Ok()) { std::fprintf(stderr, "%s failed %u (0x%08x)\n", error.operation, unsigned(error.status),
                                  unsigned(error.native_code)); throw std::runtime_error(error.operation); }
}

// Exercise the actual Win32 auto-reset event with a deterministic stale wake.
// No D3D12 device or worker is needed for this case.
void CheckExportWait() {
  vfg::portable::Handle ready, process;
  *ready.Put() = CreateEventW(nullptr, FALSE, TRUE, nullptr);
  *process.Put() = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!ready.Get() || !process.Get()) throw std::runtime_error("export wait events");
  uint64_t completed = 0;
  unsigned reads = 0;
  const auto read = [&]() noexcept -> uint64_t {
    if (++reads == 1) {
      SetEvent(ready.Get());  // New completion follows the old notification.
      return 1;
    }
    return 2;
  };
  const auto waited = vfg::portable::WaitForPublishedValue(ready.Get(), process.Get(), 2, completed, read, 1000);
  if (waited != WAIT_OBJECT_0 || completed != 2 || reads != 2) throw std::runtime_error("stale export wake");
  completed = 0;
  SetEvent(ready.Get());
  const auto expired = vfg::portable::WaitForPublishedValue(ready.Get(), process.Get(), 2, completed,
                                                         []() noexcept -> uint64_t { return 1; }, 10);
  if (expired != WAIT_TIMEOUT) throw std::runtime_error("export deadline");
  SetEvent(process.Get());
  const auto exited = vfg::portable::WaitForPublishedValue(ready.Get(), process.Get(), 2, completed,
                                                        []() noexcept -> uint64_t { return 1; }, 1000);
  if (exited != WAIT_OBJECT_0 + 1) throw std::runtime_error("export process exit");
}

int wmain(int argc, wchar_t** argv) try {
  CheckExportWait();
  if (argc == 2 && std::wcscmp(argv[1], L"--event-test") == 0) {
    std::puts("export wait: stale wake, deadline, process exit verified");
    return 0;
  }
  if (argc != 9 && argc != 10) { std::fprintf(stderr,"worker.exe shader-dir ort-dir model-dir DXGI-format model vendor-hex width [flow-short-side]\n"); return 1; }
  const auto format = static_cast<DXGI_FORMAT>(_wtoi(argv[5]));
  const uint32_t model = _wtoi(argv[6]), vendor = std::wcstoul(argv[7], nullptr, 16), width = _wtoi(argv[8]), height = 720;
  const auto flow = argc == 10 ? static_cast<uint32_t>(std::wcstoul(argv[9], nullptr, 10)) : 0u;
  if (flow && !vfg::portable::IsFlowTarget(model,flow)) { std::fprintf(stderr,"Invalid model/flow target\n"); return 1; }
  static_assert(vfg::portable::FlowTarget(1,384)==540 && vfg::portable::FlowTarget(2,384)==384
                && vfg::portable::FlowTarget(1,720)==720 && vfg::portable::FlowTarget(2,720)==540);
  vfg::portable::Paths paths{argv[1],argv[2],argv[3],argv[4]};
  ComPtr<IDXGIFactory4> factory; Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)),"factory");
  ComPtr<IDXGIAdapter1> adapter; DXGI_ADAPTER_DESC1 desc{};
  for (uint32_t i=0;;++i) { auto hr = factory->EnumAdapters1(i,&adapter); Check(hr,"adapter enumeration");
    Check(adapter->GetDesc1(&desc),"adapter description");
    if (desc.VendorId == vendor && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) break;
    adapter.Reset();
  }
  ComPtr<ID3D12Device> device; Check(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_12_0,IID_PPV_ARGS(&device)),"device");
  ComPtr<ID3D12CommandQueue> queue; D3D12_COMMAND_QUEUE_DESC q{};
  Check(device->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)),"queue");
  ComPtr<ID3D12CommandAllocator> alloc; Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&alloc)),"allocator");
  ComPtr<ID3D12GraphicsCommandList> commands;
  Check(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,alloc.Get(),nullptr,IID_PPV_ARGS(&commands)),"commands");
  Check(commands->Close(),"close initial");
  ComPtr<ID3D12Fence> fence; Check(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)),"local fence");
  UINT64 local=0; auto submit=[&] {Check(commands->Close(),"close"); ID3D12CommandList* lists[]={commands.Get()};
    queue->ExecuteCommandLists(1,lists); Check(queue->Signal(fence.Get(),++local),"local signal");
    Check(fence->SetEventOnCompletion(local,nullptr),"complete");};
  auto begin=[&] {Check(alloc->Reset(),"reset allocator"); Check(commands->Reset(alloc.Get(),nullptr),"reset");};
  vfg::portable::Client client;
  Check(client.Initialize({.device=device.Get(),.width=width,.height=height,.format=format,.model=model,.flow_short_side=flow},paths));
  const auto footprint=client.InputSlot(0).footprint;
  const auto bytes=client.InputSlot(0).resource->GetDesc().Width;
  auto buffer=[&](D3D12_HEAP_TYPE type,D3D12_RESOURCE_STATES state) {
    D3D12_HEAP_PROPERTIES heap{.Type=type,.CreationNodeMask=1,.VisibleNodeMask=1};
    const auto resource=client.InputSlot(0).resource->GetDesc();
    ComPtr<ID3D12Resource> ret; Check(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&resource,state,
      nullptr,IID_PPV_ARGS(&ret)),"staging"); return ret;};
  auto upload=buffer(D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ);
  auto readback=buffer(D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_STATE_COPY_DEST);
  auto packed=[&](int x,int y,int shift) { int i=(x+shift)/48%4;
    uint32_t b=((y/32)%2)?34u:40u, g=55u+2u*i, r=125u+20u*i;
    if(format==DXGI_FORMAT_R10G10B10A2_UNORM) return (r*4u)|(g*4u<<10u)|(b*4u<<20u)|0xc0000000u;
    return format==DXGI_FORMAT_B8G8R8A8_UNORM ? b|(g<<8)|(r<<16)|0xff000000u : r|(g<<8)|(b<<16)|0xff000000u;};
  auto fill=[&](uint32_t slot,int shift) { uint8_t* ptr=nullptr; D3D12_RANGE empty{};
    Check(upload->Map(0,&empty,reinterpret_cast<void**>(&ptr)),"map upload");
    for(uint32_t y=0;y<height;++y){auto row=reinterpret_cast<uint32_t*>(ptr+y*footprint.Footprint.RowPitch);
      for(uint32_t x=0;x<width;++x) row[x]=packed(x,y,shift);}
    upload->Unmap(0,nullptr);begin();commands->CopyBufferRegion(client.InputSlot(slot).resource,0,upload.Get(),0,bytes);submit();};
  uint64_t input=0; uint32_t prev=0,cur=1; fill(prev,0);
  const uint32_t factors[]{2,3,6,4,8,3,2}; uint64_t total=0;
  for(uint32_t i=0;i<std::size(factors);++i) {
    const auto n=factors[i]; fill(cur,int(i+1)*4);
    Check(queue->Signal(client.InputFence(),++input),"signal input");Check(client.BindPair(prev,cur,input,n,i!=0 && i!=5));
    for(uint32_t phase=i==3?2:1;phase<n;++phase){
      const auto slot=(i%2)*vfg::MAX_OUTPUT_SLOTS+(phase-1); auto result=client.SubmitPhase(phase,slot);
      Check(result.error);Check(client.WaitForPhaseExport(result,nullptr,nullptr));
      // One real readback per phase. Unequal red/blue values catch BGRA/RGBA swaps.
      begin();commands->CopyBufferRegion(readback.Get(),0,client.OutputSlot(slot).resource,0,bytes);submit();
      uint8_t* data=nullptr;D3D12_RANGE range{0,static_cast<SIZE_T>(bytes)};Check(readback->Map(0,&range,reinterpret_cast<void**>(&data)),"map result");
      const auto value=*reinterpret_cast<const uint32_t*>(data+height/2*footprint.Footprint.RowPitch+(width/2)*4);
      const uint32_t r=format==DXGI_FORMAT_R10G10B10A2_UNORM?(value&1023)/4:
        format==DXGI_FORMAT_B8G8R8A8_UNORM?(value>>16)&255:value&255;
      const uint32_t b=format==DXGI_FORMAT_R10G10B10A2_UNORM?((value>>20)&1023)/4:
        format==DXGI_FORMAT_B8G8R8A8_UNORM?value&255:(value>>16)&255;
      D3D12_RANGE empty{}; readback->Unmap(0,&empty);
      if(r<95 || b>80 || r<=b+40) {std::fprintf(stderr,"invalid color %08x\n",value);return 3;}
      ++total;
    }
    Check(client.EndPair());prev=cur;cur=(cur+1)%vfg::INPUT_SLOT_COUNT;
  }
  std::printf("adapter=%04x model=%u format=%u width=%u flow_target=%u groups=%zu phases=%llu channels=verified\n",vendor,model,
              static_cast<uint32_t>(format),width,vfg::portable::FlowTarget(model,flow),std::size(factors),total);
  return 0;
} catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 2;}
