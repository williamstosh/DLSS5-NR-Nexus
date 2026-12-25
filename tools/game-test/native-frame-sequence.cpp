// SPDX-License-Identifier: MIT
// Full native display sequence. Reuses the guarded desktop-duplication sampler,
// separating GPU copy from readback so capture does not wait per frame.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <span>
#include <sstream>

namespace {
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
void Check(HRESULT result, const char* operation) {
  if (FAILED(result)) {
    std::cerr << operation << " HRESULT=0x" << std::hex << static_cast<uint32_t>(result) << '\n';
    throw std::runtime_error(operation);
  }
}

int64_t Counter() {
  LARGE_INTEGER value{};
  QueryPerformanceCounter(&value);
  return value.QuadPart;
}

// Windows linear scRGB uses 80 nits at RGB=1. Query the actual SDR
// white mapping separately so SDR-on-HDR-desktop samples can be decoded
// into their original relative display light instead of an arbitrary scale.
UINT32 SdrWhiteLevel(const WCHAR* display) {
  for (unsigned attempt = 0; attempt < 4; ++attempt) {
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return 0;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    const LONG result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr);
    if (result == ERROR_INSUFFICIENT_BUFFER) continue;
    if (result != ERROR_SUCCESS) return 0;
    for (UINT32 i = 0; i < np; ++i) {
      const auto& path = paths[i];
      DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
      source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                       path.sourceInfo.adapterId, path.sourceInfo.id};
      if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS
          || _wcsicmp(source.viewGdiDeviceName, display) != 0) continue;
      DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
      white.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(white),
                      path.targetInfo.adapterId, path.targetInfo.id};
      if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS) return white.SDRWhiteLevel;
    }
    return 0;
  }
  return 0;
}

bool OwnsForeground(HWND window, DWORD pid, HANDLE process) {
  DWORD actual = 0;
  return IsWindowVisible(window) && GetForegroundWindow() == window
      && GetWindowThreadProcessId(window, &actual) != 0 && pid == actual
      && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
}

uint64_t Number(const wchar_t* text, uint64_t lower, uint64_t upper) {
  const std::wstring_view value(text);
  uint64_t result = 0;
  if (value.empty() || value.size() > 20) throw std::runtime_error("invalid decimal argument");
  for (auto c : value) {
    if (c < L'0' || c > L'9' || result > (UINT64_MAX - (c - L'0')) / 10) {
      throw std::runtime_error("invalid decimal argument");
    }
    result = result * 10 + (c - L'0');
  }
  if (result < lower || result > upper) throw std::runtime_error("decimal argument out of range");
  return result;
}
struct Handle {
  HANDLE value = nullptr;
  ~Handle() { if (value != nullptr) CloseHandle(value); }
};

struct FrameLease {
  IDXGIOutputDuplication* duplication;
  ~FrameLease() { if (duplication != nullptr) duplication->ReleaseFrame(); }
  void Release() {
    auto* held = duplication;
    duplication = nullptr;
    Check(held->ReleaseFrame(), "release output frame");
  }
};

constexpr UINT CLIENT_WIDTH = 3840, CLIENT_HEIGHT = 2160;
constexpr UINT ROI_X = 0, ROI_Y = 0, ROI_WIDTH = CLIENT_WIDTH, ROI_HEIGHT = CLIENT_HEIGHT;
constexpr UINT MAX_ROWS = 37;
constexpr size_t MAX_BYTES = size_t{ROI_WIDTH} * ROI_HEIGHT * 8u * MAX_ROWS;
static_assert(MAX_BYTES < 3ull * 1024ull * 1024ull * 1024ull);
constexpr std::array OUTPUT_FORMATS{
    DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT,
    DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM};

constexpr UINT BytesPerPixel(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return 8;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM: return 4;
    default: return 0;
  }
}

bool PackRows(const D3D11_MAPPED_SUBRESOURCE& mapped, UINT row_bytes, UINT rows, std::span<uint8_t> packed) {
  if (!mapped.pData || row_bytes == 0 || rows == 0 || mapped.RowPitch < row_bytes
      || packed.size() != size_t{row_bytes} * rows) return false;
  const auto* source = static_cast<const uint8_t*>(mapped.pData);
  for (size_t row = 0; row < rows; ++row) {
    std::memcpy(packed.data() + row * row_bytes, source + row * mapped.RowPitch, row_bytes);
  }
  return true;
}

struct Sample {
  int64_t present, acquired, copied;
  UINT accumulated;
  bool coalesced;
};

struct Recording {
  int64_t frequency, started, deadline, stopped = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  std::vector<Sample> samples;
  UINT masked = 0;

  UINT RowBytes() const { return ROI_WIDTH * BytesPerPixel(format); }
  size_t FrameBytes() const { return size_t{RowBytes()} * ROI_HEIGHT; }
  bool Accept(int64_t present, int64_t acquired) const {
    return samples.size() < MAX_ROWS && started <= present && present <= acquired && acquired < deadline
        && (samples.empty() || samples.back().present < present);
  }

  std::string Csv() const {
    std::ostringstream csv;
    csv << "index,offset,bytes,format,bytes_per_pixel,row_bytes,roi_x,roi_y,roi_w,roi_h,qpc_hz,"
           "start_qpc,deadline_qpc,stop_qpc,last_present_qpc,acquire_qpc,copy_submit_qpc,accumulated,coalesced,masked_total\n";
    for (size_t i = 0; i < samples.size(); ++i) {
      const auto& row = samples[i];
      csv << i << ',' << i * FrameBytes() << ',' << FrameBytes() << ',' << format << ',' << BytesPerPixel(format)
          << ',' << RowBytes() << ',' << ROI_X << ',' << ROI_Y << ',' << ROI_WIDTH << ',' << ROI_HEIGHT
          << ',' << frequency << ',' << started << ',' << deadline << ',' << stopped << ',' << row.present
          << ',' << row.acquired << ',' << row.copied << ',' << row.accumulated << ',' << row.coalesced
          << ',' << masked << '\n';
    }
    return csv.str();
  }
};

bool SafeScope(const fs::path& scope) {
  if (!scope.is_absolute() || scope.root_name() != L"D:" || !fs::equivalent(fs::current_path(), scope)) return false;
  for (auto path = scope; path != path.root_path(); path = path.parent_path()) {
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
  }
  return true;
}

void WriteNew(const fs::path& path, const void* data = nullptr, size_t bytes = 0) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("create output");
  Handle guard{file};
  const auto* p = static_cast<const uint8_t*>(data);
  while (bytes != 0) {
    const auto chunk = static_cast<DWORD>(std::min<size_t>(bytes, 8u * 1024u * 1024u));
    DWORD written = 0;
    if (!WriteFile(file, p, chunk, &written, nullptr) || written != chunk) throw std::runtime_error("write output");
    p += chunk;
    bytes -= chunk;
  }
}

int CpuCheck() {
  if (BytesPerPixel(DXGI_FORMAT_UNKNOWN) != 0) return 1;
  for (const auto format : OUTPUT_FORMATS) {
    constexpr UINT rows = 3;
    const UINT bpp = BytesPerPixel(format);
    if (bpp != (format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8u : 4u)) return 1;
    Recording recording{10000, 100, 500, 420, format};
    UINT row_bytes = recording.RowBytes();
    if (row_bytes != ROI_WIDTH * bpp || recording.FrameBytes() * MAX_ROWS > MAX_BYTES) return 1;
    const UINT pitch = row_bytes + 256;
    std::vector<uint8_t> source(rows * pitch, 0xfe), packed(rows * row_bytes);
    for (UINT row = 0; row < rows; ++row) {
      for (UINT x = 0; x < row_bytes; ++x) source[row * pitch + x] = static_cast<uint8_t>(row + x);
    }
    const D3D11_MAPPED_SUBRESOURCE mapped{source.data(), pitch, 0};
    if (!PackRows(mapped, row_bytes, rows, packed)
        || PackRows({source.data(), row_bytes - 1, 0}, row_bytes, rows, packed)
        || PackRows(mapped, row_bytes, rows, std::span{packed}.subspan(1))) return 1;
    for (UINT row = 0; row < rows; ++row) {
      if (std::memcmp(packed.data() + row * row_bytes, source.data() + row * pitch, row_bytes) != 0) return 1;
    }
    if (recording.Accept(99, 110) || recording.Accept(103, 102) || !recording.Accept(100, 102)
        || recording.Accept(500, 500) || recording.Accept(499, 500)) return 1;
    recording.samples.push_back({100, 102, 120, 1, false});
    if (recording.Accept(100, 102) || !recording.Accept(101, 200)) return 1;
    recording.samples.push_back({200, 220, 230, 2, true});
    const auto csv = recording.Csv();
    const std::string expected = "1," + std::to_string(recording.FrameBytes()) + "," + std::to_string(recording.FrameBytes()) + "," + std::to_string(format) + "," + std::to_string(bpp) + "," + std::to_string(row_bytes) + ",";
    if (csv.find(expected) == std::string::npos || !csv.ends_with("0,0,3840,2160,10000,100,500,420,200,220,230,2,1,0\n")) return 1;
    recording.samples.resize(MAX_ROWS, {200, 220, 230, 2, true});
    if (recording.Accept(300, 302)) return 1;
  }
  std::cout << "CPU PASS: 4 DXGI formats, padded full-frame rows, packed offsets, clocks, frame cap and CSV\n";
  return 0;
}
}  // namespace

int wmain(int argc, wchar_t** argv) try {
  if (argc == 2 && std::wstring_view(argv[1]) == L"--cpu-check") return CpuCheck();
  if (argc != 10) {
    std::cerr << "Usage: sample-sequence HWND PID CREATION_FILETIME SCOPE MS X Y WIDTH HEIGHT\n";
    return 2;
  }
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  const auto hwnd = reinterpret_cast<HWND>(Number(argv[1], 1, UINTPTR_MAX));
  const auto pid = static_cast<DWORD>(Number(argv[2], 1, UINT32_MAX));
  const auto created = Number(argv[3], 1, UINT64_MAX);
  const fs::path scope = argv[4];
  const auto duration = Number(argv[5], 250, 2500);
  const auto roi_x = static_cast<UINT>(Number(argv[6], ROI_X, ROI_X));
  const auto roi_y = static_cast<UINT>(Number(argv[7], ROI_Y, ROI_Y));
  const auto roi_width = static_cast<UINT>(Number(argv[8], ROI_WIDTH, ROI_WIDTH));
  const auto roi_height = static_cast<UINT>(Number(argv[9], ROI_HEIGHT, ROI_HEIGHT));
  const auto stopped_by_parent = [&] { return fs::exists(scope / "capture.stop"); };
  if (!SafeScope(scope) || stopped_by_parent() || !fs::is_empty(scope)) return 3;

  Handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid)};
  FILETIME start{}, exited{}, kernel{}, user{};
  if (process.value == nullptr || !GetProcessTimes(process.value, &start, &exited, &kernel, &user)
      || ((static_cast<uint64_t>(start.dwHighDateTime) << 32) | start.dwLowDateTime) != created
      || !OwnsForeground(hwnd, pid, process.value)) return 3;
  const auto monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
  if (monitor == nullptr) return 4;
  ComPtr<IDXGIFactory1> factory;
  Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "factory");
  ComPtr<IDXGIAdapter1> selected_adapter;
  ComPtr<IDXGIOutput6> selected_output;
  DXGI_OUTPUT_DESC1 output{};
  for (UINT a = 0; !selected_output; ++a) {
    ComPtr<IDXGIAdapter1> adapter;
    const auto enumerated = factory->EnumAdapters1(a, &adapter);
    if (enumerated == DXGI_ERROR_NOT_FOUND) break;
    Check(enumerated, "enumerate adapter");
    for (UINT o = 0;; ++o) {
      ComPtr<IDXGIOutput> candidate;
      const auto found = adapter->EnumOutputs(o, &candidate);
      if (found == DXGI_ERROR_NOT_FOUND) break;
      Check(found, "enumerate output");
      ComPtr<IDXGIOutput6> output6;
      DXGI_OUTPUT_DESC1 desc{};
      if (SUCCEEDED(candidate.As(&output6)) && SUCCEEDED(output6->GetDesc1(&desc))
          && desc.AttachedToDesktop && desc.Monitor == monitor) {
        selected_output = output6;
        selected_adapter = adapter;
        output = desc;
        break;
      }
    }
  }
  if (!selected_output) return 4;
  RECT client{};
  POINT origin{};
  if (!GetClientRect(hwnd, &client) || !ClientToScreen(hwnd, &origin)) return 4;
  OffsetRect(&client, origin.x, origin.y);
  if (client.left < output.DesktopCoordinates.left || client.top < output.DesktopCoordinates.top
      || client.right > output.DesktopCoordinates.right || client.bottom > output.DesktopCoordinates.bottom
      || output.Rotation != DXGI_MODE_ROTATION_IDENTITY || client.right <= client.left || client.bottom <= client.top
      || static_cast<UINT>(client.right - client.left) != CLIENT_WIDTH
      || static_cast<UINT>(client.bottom - client.top) != CLIENT_HEIGHT
      || roi_x + roi_width > static_cast<UINT>(client.right - client.left)
      || roi_y + roi_height > static_cast<UINT>(client.bottom - client.top)) return 5;
  DXGI_ADAPTER_DESC1 adapter{};
  Check(selected_adapter->GetDesc1(&adapter), "adapter identity");

  const auto within_client = [&] {
    RECT current{};
    POINT point{};
    if (!GetClientRect(hwnd, &current) || !ClientToScreen(hwnd, &point)) return false;
    OffsetRect(&current, point.x, point.y);
    return EqualRect(&current, &client) && MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL) == monitor;
  };
  const auto x = static_cast<UINT>(client.left - output.DesktopCoordinates.left) + roi_x;
  const auto y = static_cast<UINT>(client.top - output.DesktopCoordinates.top) + roi_y;
  const auto width = static_cast<UINT>(output.DesktopCoordinates.right - output.DesktopCoordinates.left);
  const auto height = static_cast<UINT>(output.DesktopCoordinates.bottom - output.DesktopCoordinates.top);
  const D3D11_BOX box{x, y, 0, x + roi_width, y + roi_height, 1};
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  Check(D3D11CreateDevice(selected_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                          nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), "capture device");
  ComPtr<IDXGIOutputDuplication> duplication;
  Check(selected_output->DuplicateOutput1(device.Get(), 0, static_cast<UINT>(OUTPUT_FORMATS.size()), OUTPUT_FORMATS.data(),
                                         &duplication), "DuplicateOutput1");
  LARGE_INTEGER frequency{};
  if (!QueryPerformanceFrequency(&frequency)) return 4;
  // Allocate all staging textures before the timed capture.
  DXGI_OUTDUPL_DESC duplication_desc{};
  duplication->GetDesc(&duplication_desc);
  const auto format = duplication_desc.ModeDesc.Format;
  if (!BytesPerPixel(format) || duplication_desc.ModeDesc.Width != width
      || duplication_desc.ModeDesc.Height != height) return 7;
  const D3D11_TEXTURE2D_DESC desc{.Width = roi_width, .Height = roi_height, .MipLevels = 1, .ArraySize = 1,
      .Format = format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
  std::array<ComPtr<ID3D11Texture2D>, MAX_ROWS> staging;
  for (auto& surface : staging)
    Check(device->CreateTexture2D(&desc, nullptr, &surface), "create full-frame staging");
  Recording recording{frequency.QuadPart};
  recording.format = format;
  recording.samples.reserve(MAX_ROWS);
  const auto safe_window = [&] { return OwnsForeground(hwnd, pid, process.value) && within_client(); };
  if (!safe_window() || !SafeScope(scope) || stopped_by_parent()) return 7;
  // Warm the new D3D11 copy context and allow the desktop compositor to
  // settle after acquiring duplication. No warm-up image is a test sample.
  const auto warmup_deadline = Counter() + frequency.QuadPart;
  unsigned warmed = 0;
  while (warmed < 12 && Counter() < warmup_deadline) {
    if (!safe_window() || stopped_by_parent()) return 7;
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> resource;
    const auto hr = duplication->AcquireNextFrame(20, &info, &resource);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
    Check(hr, "warm-up desktop update");
    FrameLease lease{duplication.Get()};
    if (!info.LastPresentTime.QuadPart || info.ProtectedContentMaskedOut) continue;
    ComPtr<ID3D11Texture2D> image;
    Check(resource.As(&image), "warm-up image");
    context->CopySubresourceRegion(staging.front().Get(), 0, 0, 0, 0, image.Get(), 0, &box);
    context->Flush();
    lease.Release();
    ++warmed;
  }
  if (!warmed) return 8;
  D3D11_MAPPED_SUBRESOURCE warm{};
  Check(context->Map(staging.front().Get(), 0, D3D11_MAP_READ, 0, &warm), "retire warm-up copy");
  context->Unmap(staging.front().Get(), 0);
  const auto white_level = SdrWhiteLevel(output.DeviceName);
  const auto started = Counter();
  const auto deadline = started + static_cast<int64_t>(duration) * frequency.QuadPart / 1000;
  std::cout << "ready,pid,hwnd,filetime,luid_high,luid_low,monitor,colorspace,bpc,width,height,"
               "roi_x,roi_y,roi_w,roi_h,qpc_hz,start_qpc,deadline_qpc,sdr_white_level,warmup_copies\n"
            << "identity," << pid << ',' << reinterpret_cast<uintptr_t>(hwnd) << ',' << created
            << ',' << static_cast<uint32_t>(adapter.AdapterLuid.HighPart) << ',' << adapter.AdapterLuid.LowPart
            << ',' << reinterpret_cast<uintptr_t>(monitor) << ',' << output.ColorSpace << ',' << output.BitsPerColor
            << ',' << width << ',' << height << ',' << roi_x << ',' << roi_y << ',' << roi_width << ',' << roi_height
            << ',' << frequency.QuadPart << ',' << started << ',' << deadline << ',' << white_level << ',' << warmed << std::endl;

  recording.started = started;
  recording.deadline = deadline;
  if (!safe_window() || stopped_by_parent()) return 7;
  WriteNew(scope / "capture.ready");
  while (recording.samples.size() < MAX_ROWS && Counter() < deadline && !stopped_by_parent()) {
    if (!safe_window()) return 7;
    const auto remaining_ms = (deadline - Counter()) * 1000 / frequency.QuadPart;
    if (remaining_ms <= 0) break;
    const auto timeout = static_cast<UINT>(std::min<int64_t>(20, remaining_ms));
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> resource;
    const auto result = duplication->AcquireNextFrame(timeout, &info, &resource);
    if (result == DXGI_ERROR_WAIT_TIMEOUT) continue;
    Check(result, "acquire desktop update");
    FrameLease lease{duplication.Get()};
    const auto acquired = Counter();
    if (!safe_window()) return 7;
    if (stopped_by_parent() || acquired >= deadline) break;
    const auto present = info.LastPresentTime.QuadPart;
    if (!recording.Accept(present, acquired)) continue;
    if (info.ProtectedContentMaskedOut) {
      ++recording.masked;
      continue;
    }
    ComPtr<ID3D11Texture2D> image;
    Check(resource.As(&image), "output texture");
    D3D11_TEXTURE2D_DESC actual{};
    image->GetDesc(&actual);
    if (actual.Width != width || actual.Height != height || actual.Format != format) return 7;
    auto* slot = staging[recording.samples.size()].Get();
    context->CopySubresourceRegion(slot, 0, 0, 0, 0, image.Get(), 0, &box);
    context->Flush();
    lease.Release();
    const auto copied = Counter();
    if (!safe_window()) return 7;
    if (copied >= deadline || stopped_by_parent()) break;
    recording.samples.push_back({present, acquired, copied, info.AccumulatedFrames, !!info.RectsCoalesced});
  }
  recording.stopped = Counter();
  if (!safe_window()) return 7;
  duplication.Reset();
  if (recording.samples.empty()) return 8;
  if (!SafeScope(scope)) return 3;
  // Map and write only after the last observed frame. Each map waits for
  // its real copy; never replace a missing native update with duplicates.
  std::vector<uint8_t> pixels(recording.samples.size() * recording.FrameBytes());
  for (size_t i = 0; i < recording.samples.size(); ++i) {
    if (!safe_window() || stopped_by_parent()) return 7;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(context->Map(staging[i].Get(), 0, D3D11_MAP_READ, 0, &mapped), "retired full-frame staging");
    const bool packed = PackRows(mapped, recording.RowBytes(), roi_height,
        std::span{pixels}.subspan(i * recording.FrameBytes(), recording.FrameBytes()));
    context->Unmap(staging[i].Get(), 0);
    if (!packed) return 7;
    staging[i].Reset();
  }
  context.Reset();
  device.Reset();
  std::cout << "capture-status," << recording.format << ',' << recording.samples.size() << ',' << recording.masked
            << ",0," << recording.stopped << ",readback_qpc," << Counter() << std::endl;
  if (!SafeScope(scope)) return 3;
  const auto csv = recording.Csv();
  WriteNew(scope / "sequence.raw", pixels.data(), pixels.size());
  WriteNew(scope / "sequence.csv", csv.data(), csv.size());
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 9;
}
