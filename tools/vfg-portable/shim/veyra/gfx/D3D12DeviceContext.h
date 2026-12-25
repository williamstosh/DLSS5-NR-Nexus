// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <d3d12.h>
#include <dxgi1_6.h>
#include <format>
#include <string>

namespace veyra::gfx {
struct AdapterInfo {
  unsigned vendorId;
  std::string vendorIdHex;
  std::wstring description;
};

class D3D12DeviceContext {
 public:
  D3D12DeviceContext(ID3D12Device* device, const DXGI_ADAPTER_DESC1& adapter)
      : device_(device), adapter_{adapter.VendorId, std::format("0x{:04X}", adapter.VendorId), adapter.Description} {}
  const AdapterInfo& adapter() const { return adapter_; }
  ID3D12Device* device() const { return device_; }

 private:
  ID3D12Device* device_;
  AdapterInfo adapter_;
};
}
