// SPDX-License-Identifier: MIT
// Offline Frayxel full-pipeline experiment only. Not used in game builds.
#include <cuda_runtime_api.h>

#include <iostream>
extern "C" cudaError_t runCoarse(const unsigned char*, unsigned char*, int, int, int, int, size_t, int, int,
                                 cudaStream_t);
static void cu(cudaError_t e) {
  if (e != cudaSuccess) throw std::runtime_error(cudaGetErrorString(e));
}
struct CudaScratch {
  Resource resource;
  cudaExternalMemory_t memory{};
  unsigned char* ptr{};
  ~CudaScratch() {
    if (ptr) cudaFree(ptr);
    if (memory) cudaDestroyExternalMemory(memory);
  }
  void init(ID3D12Device* d, UINT64 bytes) {
    D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                             D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    check(d->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                     IID_PPV_ARGS(&resource)));
    HANDLE handle{};
    check(d->CreateSharedHandle(resource.Get(), nullptr, GENERIC_ALL, nullptr, &handle));
    cudaExternalMemoryHandleDesc info{};
    info.type = cudaExternalMemoryHandleTypeD3D12Resource;
    info.handle.win32.handle = handle;
    info.size = d->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
    info.flags = cudaExternalMemoryDedicated;
    auto e = cudaImportExternalMemory(&memory, &info);
    CloseHandle(handle);
    cu(e);
    cudaExternalMemoryBufferDesc data{};
    data.size = bytes;
    cu(cudaExternalMemoryGetMappedBuffer((void**)&ptr, memory, &data));
  }
};
struct CudaGraph {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  cudaExternalSemaphore_t sem{};
  cudaStream_t stream{};
  cudaEvent_t kernelBegin{}, kernelEnd{};
  bool measured = false;
  UINT64 value = 0;
  CudaScratch src, dst;
  bool submitted = false;
  CudaGraph(ID3D12CommandQueue* q) : queue(q) {
    check(q->GetDevice(IID_PPV_ARGS(&device)));
    auto luid = device->GetAdapterLuid();
    int count = 0;
    cu(cudaGetDeviceCount(&count));
    int found = -1;
    for (int i = 0; i < count; i++) {
      cudaDeviceProp p{};
      cu(cudaGetDeviceProperties(&p, i));
      if (!memcmp(p.luid, &luid, sizeof(luid))) {
        found = i;
        break;
      }
    }
    if (found < 0) throw std::runtime_error("No CUDA device with identical D3D12 LUID");
    cu(cudaSetDevice(found));
    cu(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking));
    cu(cudaEventCreate(&kernelBegin));
    cu(cudaEventCreate(&kernelEnd));
    auto type = q->GetDesc().Type;
    check(device->CreateCommandAllocator(type, IID_PPV_ARGS(&allocator)));
    check(device->CreateCommandList(0, type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
    check(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence)));
    HANDLE handle{};
    check(device->CreateSharedHandle(fence.Get(), nullptr, GENERIC_ALL, nullptr, &handle));
    cudaExternalSemaphoreHandleDesc desc{};
    desc.type = cudaExternalSemaphoreHandleTypeD3D12Fence;
    desc.handle.win32.handle = handle;
    auto e = cudaImportExternalSemaphore(&sem, &desc);
    CloseHandle(handle);
    cu(e);
  }
  ~CudaGraph() {
    if (stream) {
      cudaStreamSynchronize(stream);
      reportTiming();
      cudaEventDestroy(kernelBegin);
      cudaEventDestroy(kernelEnd);
      cudaStreamDestroy(stream);
    }
    if (sem) cudaDestroyExternalSemaphore(sem);
  }
  void submit() {
    check(list->Close());
    ID3D12CommandList* commands[] = {list.Get()};
    queue->ExecuteCommandLists(1, commands);
    check(queue->Signal(fence.Get(), ++value));
  }
  void reportTiming() {
    if (!measured) return;
    float ms = 0;
    if (cudaEventElapsedTime(&ms, kernelBegin, kernelEnd) == cudaSuccess)
      std::cerr << "CUDA coarse gpu_ms=" << ms << "\n";
    measured = false;
  }
  void reset() {
    if (submitted) {
      reportTiming();
      check(allocator->Reset());
      check(list->Reset(allocator.Get(), nullptr));
      submitted = false;
    }
  }
  void replace(const Pass& p, const std::vector<Resource>& images, ID3D12GraphicsCommandList* suffix) {
    auto luma = images[p.inputs[2]].Get(), cut = images[p.inputs[0]].Get(), output = images[p.output].Get();
    auto ld = luma->GetDesc(), cd = cut->GetDesc(), od = output->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT lf{}, cf{}, of{};
    UINT64 lbytes = 0, cbytes = 0, obytes = 0;
    device->GetCopyableFootprints(&ld, 0, 1, 0, &lf, nullptr, nullptr, &lbytes);
    UINT64 offset = (lbytes + 511) & ~UINT64(511);
    device->GetCopyableFootprints(&cd, 0, 1, offset, &cf, nullptr, nullptr, &cbytes);
    device->GetCopyableFootprints(&od, 0, 1, 0, &of, nullptr, nullptr, &obytes);
    if (!src.ptr) {
      src.init(device.Get(), offset + cbytes);
      dst.init(device.Get(), obytes);
    }
    auto copyin = [&](ID3D12Resource* texture, D3D12_PLACED_SUBRESOURCE_FOOTPRINT f) {
      transition(list.Get(), texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      D3D12_TEXTURE_COPY_LOCATION a{src.resource.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
      a.PlacedFootprint = f;
      D3D12_TEXTURE_COPY_LOCATION b{texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      list->CopyTextureRegion(&a, 0, 0, 0, &b, nullptr);
      transition(list.Get(), texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    };
    transition(list.Get(), src.resource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    copyin(luma, lf);
    copyin(cut, cf);
    transition(list.Get(), src.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    submit();
    cudaExternalSemaphoreWaitParams w{};
    w.params.fence.value = value;
    cu(cudaWaitExternalSemaphoresAsync(&sem, &w, 1, stream));
    const bool tensor = std::getenv("FX_LAB_SCALAR") == nullptr;
    cu(cudaEventRecord(kernelBegin, stream));
    cu(runCoarse(src.ptr, dst.ptr, p.data.w, p.data.h, lf.Footprint.RowPitch, of.Footprint.RowPitch, cf.Offset,
                 ld.Format == DXGI_FORMAT_R8G8_UNORM, tensor, stream));
    cu(cudaEventRecord(kernelEnd, stream));
    measured = true;
    cudaExternalSemaphoreSignalParams s{};
    s.params.fence.value = ++value;
    cu(cudaSignalExternalSemaphoresAsync(&sem, &s, 1, stream));
    check(queue->Wait(fence.Get(), value));
    submitted = true;
    transition(suffix, dst.resource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(suffix, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION a{output, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX},
        b{dst.resource.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    b.PlacedFootprint = of;
    suffix->CopyTextureRegion(&a, 0, 0, 0, &b, nullptr);
    transition(suffix, dst.resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    transition(suffix, output, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    std::cerr << (tensor ? "WMMA" : "CUDA scalar") << " coarse " << p.data.w << "x" << p.data.h
              << " sharedBytes=" << (offset + cbytes + obytes) << "\n";
  }
};