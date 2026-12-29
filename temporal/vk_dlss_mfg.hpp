/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "vk_hdr_metadata.hpp"

// Included in the Vulkan owner namespace. A Win32 surface can have only
// one flip owner: Vulkan keeps the game's render targets, and the existing
// D3D12 frontend owns the real window and any physical format upgrade.
class VulkanMfg {
  template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
  using Device = vulkan_backend::Device;
  using Source = vulkan_backend::Source;
  using Interop = vulkan_backend::InteropDevice;
  using WindowResult = temporal_backend::WindowResult;
  using Startup = temporal_dxgi::StartupOutcome;

  struct SharedColor {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    ComPtr<ID3D12Resource> dx12;
  };

  struct Slot {
    SharedColor shared;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkCommandBuffer export_commands = VK_NULL_HANDLE;
    std::unique_ptr<vulkan_backend::SharedBuffer> color;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    uint64_t consumed = 0;
    bool acquired = false;
  };

 public:
  struct Frame {
    const Source& source;
    const vulkan_backend::EstimateReceipt& guides;
    float frame_ms;
    bool edited;
    bool base_accepted = false;
    bool generated = false;
    bool lite_video = false;
    vulkan_backend::DepthSource fg_depth = vulkan_backend::DepthSource::UNAVAILABLE;

    const temporal_backend::OutputDx12* MatchedGuides() const noexcept {
      const auto& data = guides.dx12;
      if (!guides.completion_value || !source.source_epoch || !source.source_sequence
          || data.source_generation != source.source_epoch || data.source_sequence != source.source_sequence
          || data.width != source.extent.width || data.height != source.extent.height) return nullptr;
      return &data;
    }

    const temporal_backend::OutputDx12* GenerationGuides() const noexcept {
      const auto* data = MatchedGuides();
      if (!data || !data->motion_ready || !data->motion || !data->depth_ready || !data->depth
          || guides.depth.source == vulkan_backend::DepthSource::UNAVAILABLE) return nullptr;
      return data;
    }

    bool PrepareFsr(temporal_backend::WindowFrameDx12& output) noexcept {
      const auto* data = MatchedGuides();
      if (!data || !output.complete_base || !std::isfinite(frame_ms) || frame_ms <= 0.f
          || !vulkan_backend::ResolveFsrGuides(source, guides, output.depth)) return false;
      fg_depth = (output.depth ? guides.depth.source : vulkan_backend::DepthSource::FIXED_PLANE);
      output.motion = data->motion;
      output.motion_scale_x = static_cast<float>(data->width);
      output.motion_scale_y = static_cast<float>(data->height);
      const auto& camera = scene_feed::GeneratorCamera(guides.generator_camera);
      if (camera.vertical_fov > 0.f) output.vertical_fov = camera.vertical_fov;
      const auto phase = temporal_backend::fsr_prepare::JitterPixels(guides.raster_jitter_uv, data->width, data->height);
      output.jitter_x = phase[0];
      output.jitter_y = phase[1];
      output.inverted_depth = true;
      output.media = {.identified = source.media_identified, .observed_timing = source.media_base_due_qpc <= 0,
                      .base_due_qpc = source.media_base_due_qpc, .clock = source.media_clock};
      return true;
    }

    bool ResolveGuides(const temporal_backend::WindowFrameDx12& frame,
                       temporal_backend::standalone_xefg_present::FrameInputs& inputs) const noexcept {
      const auto* data = GenerationGuides();
      if (!data || frame.source_epoch != source.source_epoch || frame.source_sequence != source.source_sequence
          || frame.motion != data->motion || frame.depth != data->depth) return false;
      // Native depth already left the producer as reverse Z. Only relative
      // depth needs the SDK's device-depth conversion, with this frame's policy.
      inputs.shared_depth_policy = guides.depth.RelativePolicy();
      inputs.motion.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      inputs.depth.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      return true;
    }

    temporal_backend::client::DepthBindingDx12 DepthBinding() const noexcept {
      using Binding = temporal_backend::client::DepthBindingDx12;
      using Depth = vulkan_backend::DepthSource;
      if (!guides.dx12.depth_ready || !guides.dx12.depth) return Binding::UNAVAILABLE;
      switch (guides.depth.source) {
        case Depth::NATIVE: return Binding::NATIVE;
        case Depth::FIXED_PLANE: return Binding::FIXED_PLANE;
        default: return Binding::UNAVAILABLE;
      }
    }
  };

  VulkanMfg(const Device& device, const std::shared_ptr<NativeWsiDevice>& owner)
      : interop_(device, UnwrapPresentInteropDevice), acquire_queue_mutex_(owner, &owner->acquire_queue_mutex), owner_(owner) {}

  ~VulkanMfg() {
    Retire();
    const auto device = interop_.native.device;
    if (pool_) destroy_pool_(device, pool_, nullptr);
    for (auto& slot : slots_) {
      FreeSharedColor(slot.shared);
      if (slot.image) destroy_image_(device, slot.image, nullptr);
      if (slot.memory) interop_.free_memory(device, slot.memory, nullptr);
    }
    if (event_) CloseHandle(event_);
  }

  VulkanMfg(const VulkanMfg&) = delete;
  VulkanMfg& operator=(const VulkanMfg&) = delete;

  ID3D12CommandQueue* Queue() const noexcept { return queue_.Get(); }
  bool DeviceRemoved() const noexcept { return FAILED(interop_.dx12->GetDeviceRemovedReason()); }
  std::unique_ptr<Interop> GuideDevice() const { return std::make_unique<Interop>(interop_); }
  VulkanOutput Output() const noexcept { return output_; }
  bool HasFrontend() const noexcept { return frontend_ != nullptr; }

  VkSwapchainKHR Identity() const noexcept { return identity_.chain; }
  bool UsesSharedColor() const noexcept { return shared_retired_ != nullptr; }
  bool UsesVfg() const noexcept { return vfg_ != nullptr; }
  bool UsesGuides() const noexcept {
    return !UsesVfg() && installed_model_ != ui::independent_fg_panel::kDlssMfgFrayxelModel;
  }
  std::optional<uint32_t> InstalledModel() const noexcept { return installed_model_; }

  struct Delivery {
    temporal_backend::standalone_vfg::Window::StreamlineStatus writer{};
    vulkan_backend::SdkPresentCounts counts{};
    int64_t accepted_ns = 0;
    bool vfg = false, generated = false, retired = false;

    void ObserveWriter(const temporal_backend::WindowStatusDx12& status, int64_t now) noexcept {
      vfg = true;
      // Only a new accepted base closes a group. Neither intake nor polling
      // the same asynchronous writer receipt advances its lifetime.
      if (status.last_present_result != S_OK || status.base_callbacks < counts.base
          || status.generated_callbacks < counts.generated) {
        accepted_ns = 0;
        generated = false;
      } else if (status.base_callbacks > counts.base) {
        accepted_ns = now;
        generated = writer.rate.delivered > 1
            && status.generated_callbacks - counts.generated >= writer.rate.delivered - 1;
      }
      counts = {.base = status.base_callbacks, .generated = status.generated_callbacks,
                .native_result = PresentResult(status.last_present_result)};
    }

    void Apply(PresentOutputReceipt& receipt, bool current_group, int64_t bound_ns, int64_t now) const noexcept {
      if (retired) {
        receipt = {};
        return;
      }
      if (vfg) {
        receipt.vfg_status = writer.model;
        receipt.vfg_pacing = writer.pacing;
        receipt.mfg_rate = writer.rate;
        receipt.mfg_rejected_rate = writer.rate.refused;
        if (counts.base || counts.generated || counts.native_result < VK_SUCCESS) receipt.driver = counts;
        current_group = receipt.accepted_output_owner && accepted_ns > 0 && accepted_ns >= bound_ns
            && now >= accepted_ns && now - accepted_ns <= output_framerate::PresenterCadence::STALE_NS;
        receipt.generated_submitted = current_group && generated && writer.rate.delivered > 1
            && writer.model.multiplier == writer.rate.delivered && writer.pacing.generation == writer.model.generation
            && writer.pacing.owner == temporal_backend::PacingOwner::STREAMLINE;
        receipt.mfg_rate.MatchSource(current_group, receipt.generated_submitted);
        receipt.mfg_submitted_rate = receipt.mfg_rate.delivered;
      } else if (receipt.mfg_live_rate) {
        receipt.generated_submitted &= receipt.mfg_rate.delivered > 1;
      }
      if (!current_group || (receipt.driver && receipt.driver->native_result < VK_SUCCESS)) {
        receipt.mfg_rate.MatchSource(false, false);
        receipt.mfg_submitted_rate = 0;
        receipt.generated_submitted = false;
      }
    }
  };
  Delivery LastDelivery() noexcept {
    std::lock_guard lock(counters_);
    return delivery_;
  }

  static bool Supported(const VkSwapchainCreateInfoKHR& info, const NativeWsiDevice& owner, VulkanOutput request) {
    const bool waits = (info.flags & VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR) != 0;
    const bool direct = request.hdr && !request.fg;
    const bool wait_supported = !waits || (direct && owner.present_wait2_covered && !owner.present_wait2_failed.load());
    return info.imageArrayLayers == 1 && temporal::vulkan::DirectHdrWindowFlags(info)
        && (!(info.flags & VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR) || direct) && wait_supported
        && info.imageExtent.width && info.imageExtent.height && info.preTransform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
        && info.imageSharingMode == VK_SHARING_MODE_EXCLUSIVE && owner.SupportsDxgi(wait_supported, true);
  }

  std::shared_ptr<temporal::vulkan::DirectPresentWait> PresentWait() const noexcept { return present_wait_; }

  Startup Create(const VkSwapchainCreateInfoKHR& info, const temporal_backend::client::Module& module, HWND window,
                 VulkanOutput request) {
    using namespace temporal_backend;
    if (!window || !IsWindow(window) || !GetClientRect(window, &client_)) return Startup::UNSUPPORTED;
    const auto choice = dlss_mfg_startup.load(std::memory_order_acquire);
    const bool vfg = request.mfg && choice.model == ui::independent_fg_panel::kDlssMfgVfgModel;
    auto create_frontend = module.create_frontend12;
    if (vfg) {
      if (fg::xefg::HasExternalReceiver(window)) return Startup::EXTERNAL_PENDING;
      create_frontend = reinterpret_cast<temporal_dxgi::CreateFrontendDx12Fn>(
          GetProcAddress(module.image, temporal_dxgi::CREATE_NVIDIA_VFG_FRONTEND_DX12));
    }
    if (!create_frontend) return Startup::MISSING_COMPONENTS;
    window_ = window;
    extent_ = info.imageExtent;
    format_ = info.imageFormat;
    const auto format = vulkan_backend::Estimator::SourceFormat(format_);
    if (format == DXGI_FORMAT_UNKNOWN || (info.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0) return Startup::UNSUPPORTED;
    // Export and application buffers keep the Vulkan extent. The frontend
    // selects the physical output size independently when video is attached.
    DXGI_SWAP_CHAIN_DESC1 desc{.Width = extent_.width, .Height = extent_.height, .Format = format,
        .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD};
    const bool hdr = info.imageColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;
    const bool scrgb = info.imageColorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT
        && format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!hdr && !scrgb && info.imageColorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return Startup::UNSUPPORTED;
    const auto color_space = (hdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
        : scrgb ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    sync_ = (info.presentMode == VK_PRESENT_MODE_FIFO_KHR || info.presentMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR);
    const auto& native = interop_.native;
    if (format_ == VK_FORMAT_A2R10G10B10_UNORM_PACK32) {
      packed_blit_ = vulkan_backend::PackedColorBlit(native, true);
      if (!packed_blit_) return Startup::UNSUPPORTED;
    }
    const auto get = [&]<class T>(T& fn, const char* name) {
      fn = reinterpret_cast<T>(native.device_proc(native.device, name));
      return fn != nullptr;
    };
    PFN_vkCreateCommandPool create_pool{};
    PFN_vkAllocateCommandBuffers allocate{};
    PFN_vkCreateImage create_image{};
    PFN_vkBindImageMemory bind{};
    PFN_vkGetImageMemoryRequirements requirements{};
    if (!get(create_pool, "vkCreateCommandPool") || !get(destroy_pool_, "vkDestroyCommandPool")
        || !get(allocate, "vkAllocateCommandBuffers") || !get(create_image, "vkCreateImage")
        || !get(destroy_image_, "vkDestroyImage") || !get(bind, "vkBindImageMemory")
        || !get(requirements, "vkGetImageMemoryRequirements") || !get(reset_, "vkResetCommandBuffer")
        || !get(begin_, "vkBeginCommandBuffer") || !get(end_, "vkEndCommandBuffer")
        || !get(barrier_, "vkCmdPipelineBarrier") || !get(export_, "vkCmdCopyImageToBuffer")
        || !get(submit_, "vkQueueSubmit")) return Startup::UNSUPPORTED;

    auto* device = interop_.dx12.Get();
    const D3D12_COMMAND_QUEUE_DESC q{};
    if (FAILED(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue_)))
        || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&retired_)))) return Startup::FAILED;
    const auto hdr_policy = request.mfg ? hdr::OutputPolicy::PQ_REQUIRED : hdr::OutputPolicy::EITHER;
    // Keep the game's linear FP16 buffers. Only the Streamline presenter
    // needs a PQ output, independently of any SDR enhancement setting.
    const bool transport = request.mfg && scrgb;
    auto enhancement = (request.hdr || transport)
        ? hdr_output::MakeOutput(queue_.Get(), sr::Api::VULKAN, window_, format, color_space, hdr_policy)
        : nullptr;
    // Leave native HDR and ineligible SDR surfaces with their original owner.
    if (!enhancement && (transport || request.FsrBridge() || (!request.fg && !request.video))) return Startup::UNSUPPORTED;
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event_) return Startup::FAILED;
    ready_ = std::make_unique<vulkan_backend::SharedFence>(&interop_);
    const D3D12_RESOURCE_DESC raster{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = extent_.width, .Height = extent_.height, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = format, .SampleDesc = {1, 0}};
    UINT64 bytes{};
    device->GetCopyableFootprints(&raster, 0, 1, 0, &footprint_, nullptr, nullptr, &bytes);
    const VkCommandPoolCreateInfo pi{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = native.queue_family};
    if (create_pool(native.device, &pi, nullptr, &pool_) != VK_SUCCESS) return Startup::FAILED;
    const VkCommandBufferAllocateInfo ai{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool_, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    const VkImageCreateInfo image{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = (info.flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) ? VkImageCreateFlags(VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) : 0u,
        .imageType = VK_IMAGE_TYPE_2D, .format = format_, .extent = {extent_.width, extent_.height, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = info.imageUsage | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    slots_.resize(std::max(3u, info.minImageCount));
    // Keep ordinary app drawables and replace only the bridge's transfer target.
    const auto transfer_format = SharedTransferFormat(format_, hdr);
    if (transfer_format != VK_FORMAT_UNDEFINED && device->GetNodeCount() == 1
        && get(copy_image_, "vkCmdCopyImage")) {
      auto transfer_image = image;
      transfer_image.format = transfer_format;
      transfer_image.flags = 0;
      transfer_image.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      try {
        auto shared_retired = std::make_unique<vulkan_backend::SharedFence>(&interop_);
        if (std::ranges::all_of(slots_, [&](Slot& slot) {
              return CreateSharedImage(transfer_image, raster, create_image, requirements, bind, slot.shared);
            })) {
          retired_ = shared_retired->dx12;
          shared_retired_ = std::move(shared_retired);
        }
      } catch (const std::runtime_error&) {
        // The entire swapchain can still use its original row-major bridge.
      }
      if (!shared_retired_) for (auto& slot : slots_) FreeSharedColor(slot.shared);
    }
    if (packed_blit_ && !shared_retired_ && !packed_color_.Create(interop_, extent_, packed_blit_)) {
      return Startup::UNSUPPORTED;
    }
    for (auto& slot : slots_) {
      if (create_image(native.device, &image, nullptr, &slot.image) != VK_SUCCESS) return Startup::UNSUPPORTED;
      VkMemoryRequirements req{};
      requirements(native.device, slot.image, &req);
      uint32_t type = 0;
      for (; type < interop_.memory_properties.memoryTypeCount; ++type) {
        if ((req.memoryTypeBits & (1u << type))
            && (interop_.memory_properties.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) break;
      }
      if (type == interop_.memory_properties.memoryTypeCount) return Startup::UNSUPPORTED;
      const VkMemoryAllocateInfo alloc{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
          .allocationSize = req.size, .memoryTypeIndex = type};
      if (interop_.allocate_memory(native.device, &alloc, nullptr, &slot.memory) != VK_SUCCESS
          || bind(native.device, slot.image, slot.memory, 0) != VK_SUCCESS
          || allocate(native.device, &ai, &slot.export_commands) != VK_SUCCESS) return Startup::FAILED;
      if (!shared_retired_) slot.color = std::make_unique<vulkan_backend::SharedBuffer>(&interop_, bytes);
      if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(),
              nullptr, IID_PPV_ARGS(&slot.commands))) || FAILED(slot.commands->Close())) return Startup::FAILED;
    }
    if (identity_.Create(interop_.native, window_, info, false) != VK_SUCCESS) return Startup::UNSUPPORTED;
    VfgStreamlineCreate streamline{.directory = module.assets / L"streamline",
        .startup_maximum = dlss_mfg_dynamic_maximum.load(std::memory_order_relaxed)};
    if (request.mfg && !std::filesystem::exists(streamline.directory / L"sl.interposer.dll")) return Startup::MISSING_COMPONENTS;
    temporal_dxgi::InternalCreationScope creation;
    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return Startup::FAILED;
    temporal_dxgi::CreateFrontendDx12 create{
        .window = {.queue = queue_.Get(), .factory = factory.Get(), .window = window_,
            .description = &desc, .color_space = color_space},
        .callbacks = {.prepare = Prepare, .context = this}};
    ComPtr<video::Output> video_output;
    if (request.video) {
      video_output = video::MakeOutput(queue_.Get(), sr::Api::VULKAN);
      if (video_output) {
        create.abi_version = VIDEO_FRONTEND_ABI_VERSION;
        create.video = video_output.Get();
      }
    }
    if (enhancement) {
      create.abi_version = HDR_FRONTEND_ABI_VERSION;
      create.hdr = enhancement.Get();
      if (transport && module.hdr_transport_frontend) {
        create.abi_version = HDR_TRANSPORT_FRONTEND_ABI_VERSION;
        create.transport_only = true;
        create.record_hdr_host_gui = &hdr_output::RecordHostGui;
      }
    }
    if (request.mfg && !vfg) {
      bindings_.evidence = std::make_shared<standalone_xefg::streamline::Session::OutputEvidence>();
      bindings_.resolve_context = this;
      bindings_.installed_model = &installed_model_;
      create.window.observer_context = &bindings_;
    }
    std::filesystem::path library;
    if (!request.fg) {
      if (!video_output && !enhancement) return Startup::UNSUPPORTED;
      library = module.assets;
      create.functions = video::kDirectWindowFunctions;
      create.callbacks = {};
      create.window.observer_context = enhancement ? enhancement->Direct() : video_output->Direct();
    } else if (request.FsrBridge()) {
      library = module.assets / INDEPENDENT_FFX_DX12_DLL;
      if (!std::filesystem::exists(library) || !module.window.create || !module.window.prepare || !module.window.present) {
        return Startup::MISSING_COMPONENTS;
      }
      create.functions = module.window;
      create.callbacks.submitted = Submitted<false>;
    } else {
      switch (choice.model) {
        case 1:
          if (!std::filesystem::exists(module.assets / INDEPENDENT_XEFG_DX12_DLL)
              || !std::filesystem::exists(module.assets / INDEPENDENT_XELL_DX12_DLL)) {
            return Startup::MISSING_COMPONENTS;
          }
          [[fallthrough]];
        case 0:
        case ui::independent_fg_panel::kDlssMfgFrayxelModel:
          library = std::move(streamline.directory);
          create.functions = kDlssMfgFunctions;
          create.functions.create = &CreateStandaloneDlssMfg<false, Resolve, true>;
          // Common Streamline models seal source reads on the export queue.
          create.callbacks.submitted = Submitted<false>;
          break;
        case ui::independent_fg_panel::kDlssMfgVfgModel:
          library = VfgSdkDirectory(module.assets);
          create.functions = kStandaloneVfgWindowFunctions;
          create.window.observer_context = &streamline;
          break;
        default: return Startup::UNSUPPORTED;
      }
    }
    create.window.library_path = library.c_str();
    void* owner = nullptr;
    auto result = create_frontend(&create, &owner, &frontend_);
    if (!owner && !frontend_ && !DeviceRemoved()
        && hdr_output::MayRetryLinear(hdr_policy, enhancement.Get(), result)) {
      auto linear = hdr_output::MakeOutput(queue_.Get(), sr::Api::VULKAN, window_, format, color_space,
                                          hdr::OutputPolicy::SCRGB_REQUIRED);
      if (linear) {
        enhancement = std::move(linear);
        create.hdr = enhancement.Get();
        if (!request.fg) create.window.observer_context = enhancement->Direct();
        result = create_frontend(&create, &owner, &frontend_);
      }
    }
    if (create.hdr && !transport && (request.mfg || (!request.fg && create.video)) && !owner && !frontend_
        && HdrCreationRefused(result) && !DeviceRemoved()) {
      // A companion without v7 support or a failed physical upgrade must
      // leave the original video/MFG frontend available on this surface.
      create.hdr = nullptr;
      create.abi_version = create.video ? VIDEO_FRONTEND_ABI_VERSION : WINDOW_ABI_VERSION;
      if (!request.fg) create.window.observer_context = video_output->Direct();
      result = create_frontend(&create, &owner, &frontend_);
    }
    if (request.mfg && !transport && create.video && result == WindowResult::INVALID_INPUT && !owner && !frontend_ && !DeviceRemoved()) {
      // A v5 companion can still deliver the original FG path.
      create.abi_version = WINDOW_ABI_VERSION;
      create.video = nullptr;
      result = create_frontend(&create, &owner, &frontend_);
    }
    if (result != WindowResult::READY || !frontend_) {
      if (result == WindowResult::EXTERNAL_PENDING) return Startup::EXTERNAL_PENDING;
      return HdrCreationRefused(result) ? Startup::UNSUPPORTED : Startup::FAILED;
    }
    output_ = {.dxgi = true, .fg = request.fg, .video = create.video != nullptr, .hdr = create.hdr != nullptr,
               .mfg = request.mfg};
    if (output_.FsrBridge()) {
      ApplicationFrameIdentityDxgi identity;
      UINT size = sizeof(identity);
      if (FAILED(frontend_->GetPrivateData(APPLICATION_FRAME_IDENTITY_DXGI, &size, &identity))
          || size != sizeof(identity) || !identity.buffer_generation) return Startup::UNSUPPORTED;
      fsr_generation_ = identity.buffer_generation;
      UINT count{};
      if (SUCCEEDED(frontend_->GetLastPresentCount(&count))) fsr_start_ = count;
    }
    vfg_ = streamline.writer;
    if (vfg_) { installed_model_ = ui::independent_fg_panel::kDlssMfgVfgModel; }
    if ((hdr || scrgb) && FAILED(frontend_->SetColorSpace1(color_space))) return Startup::UNSUPPORTED;
    if ((info.flags & VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR) != 0) {
      if (!output_.hdr || output_.fg) return Startup::UNSUPPORTED;
      present_wait_ = std::make_shared<temporal::vulkan::DirectPresentWait>(
          frontend_.Get(), std::shared_ptr<std::atomic_bool>(owner_, &owner_->present_wait2_failed));
    }
    return Startup::UNKNOWN;
  }

  void ConfigureFsr(const temporal_backend::client::Module& module, uint32_t cap,
                    temporal_backend::ffx_pacing::Receipt& pacing) {
    // The WSI identity and the DXGI application buffer generation have
    // independent lifetimes. Pacing belongs to this DXGI window only.
    if (cap != fsr_cap_) {
      const temporal_backend::OutputLimitRequestDxgi limit{.buffer_generation = fsr_generation_, .target_fps = cap};
      if (SUCCEEDED(frontend_->SetPrivateData(temporal_backend::INDEPENDENT_FG_OUTPUT_LIMIT_REQUEST_DXGI,
                                              sizeof(limit), &limit))) fsr_cap_ = cap;
    }
    if (module.apply_ffx_pacing_dxgi) {
      const auto settings = RequestedFfxPacing();
      module.apply_ffx_pacing_dxgi(frontend_.Get(), fsr_generation_, &settings, &pacing);
    }
  }

  bool ReadFsrLimit(temporal_backend::OutputLimitStatus& limit) const noexcept {
    temporal_backend::OutputLimitStatusDxgi status;
    UINT size = sizeof(status);
    if (FAILED(frontend_->GetPrivateData(temporal_backend::INDEPENDENT_FG_OUTPUT_LIMIT_STATUS_DXGI, &size, &status))
        || size != sizeof(status) || status.buffer_generation != fsr_generation_) return false;
    limit = status.limit;
    return true;
  }

  bool Drain() noexcept {
    if (!queue_ || !retired_) return true;
    // The transfer queue cannot retire the last asynchronous display group.
    // Keep the final counters after replacement releases the borrowed writer.
    const bool drained = !vfg_ || SUCCEEDED(vfg_->Drain());
    if (vfg_ && drained) {
      std::lock_guard lock(counters_);
      ReadWriterCounts();
    }
    // A writer error does not retire the independent Vulkan export list.
    const auto final = ++sequence_;
    if (FAILED(queue_->Signal(retired_.Get(), final))) return false;
    return SUCCEEDED(retired_->SetEventOnCompletion(final, nullptr)) && drained;
  }

  void Retire() noexcept {
    if (present_wait_) present_wait_->Retire();
    if (!frontend_) return;
    {
      // The old WSI identity survives replacement until vkDestroySwapchainKHR.
      // Readers take a snapshot, never the borrowed writer or the drain lock.
      std::lock_guard lock(counters_);
      delivery_.retired = true;
    }
    Drain();
    vfg_ = nullptr;
    frontend_.Reset();
    if (output_.mfg) {
      NexusStreamlineSession::EndDevice(interop_.dx12.Get());
    }
  }

  VkResult Images(uint32_t* count, VkImage* images) const noexcept {
    if (!count) return VK_ERROR_INITIALIZATION_FAILED;
    const auto available = static_cast<uint32_t>(slots_.size());
    *count = images ? std::min(*count, available) : available;
    if (images) {
      for (uint32_t i = 0; i < *count; ++i) images[i] = slots_[i].image;
    }
    return *count < available ? VK_INCOMPLETE : VK_SUCCESS;
  }

  VkResult Acquire(uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index) noexcept {
    std::lock_guard lock(acquire_);
    if (!frontend_ || !index) return VK_ERROR_OUT_OF_DATE_KHR;
    RECT current{};
    if (!GetClientRect(window_, &current)) return VK_ERROR_SURFACE_LOST_KHR;
    if (!EqualRect(&client_, &current)) return VK_ERROR_OUT_OF_DATE_KHR;
    uint32_t selected = UINT32_MAX;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0; i < slots_.size(); ++i) {
      auto& slot = slots_[i];
      if (!slot.acquired && slot.consumed < oldest) {
        oldest = slot.consumed;
        selected = i;
      }
    }
    if (selected == UINT32_MAX) return timeout ? VK_TIMEOUT : VK_NOT_READY;
    const auto start = GetTickCount64();
    while (retired_->GetCompletedValue() < oldest) {
      if (!timeout) return VK_NOT_READY;
      const auto elapsed = GetTickCount64() - start;
      const auto ms = timeout / 1'000'000 + (timeout % 1'000'000 != 0);
      if (elapsed >= ms) return VK_TIMEOUT;
      if (FAILED(retired_->SetEventOnCompletion(oldest, event_))) return VK_ERROR_DEVICE_LOST;
      const auto wait = WaitForSingleObject(event_, timeout == UINT64_MAX ? INFINITE
          : static_cast<DWORD>(std::min<uint64_t>(INFINITE - 1u, ms - elapsed)));
      if (wait == WAIT_TIMEOUT) return VK_TIMEOUT;
      if (wait != WAIT_OBJECT_0) return VK_ERROR_DEVICE_LOST;
    }
    if (retired_->GetCompletedValue() == UINT64_MAX) return VK_ERROR_DEVICE_LOST;
    // The reserved queue signals the application's acquire objects. No
    // acquisition or present on the private ICD metadata surface.
    const VkSubmitInfo signal{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .signalSemaphoreCount = semaphore ? 1u : 0u, .pSignalSemaphores = semaphore ? &semaphore : nullptr};
    VkResult result;
    {
      // Every DXGI window on this device signals through the same VkQueue.
      // Keep slot selection and fence waits local to the acquiring window.
      std::lock_guard submit_lock(*acquire_queue_mutex_);
      result = submit_(interop_.native.acquire_queue, 1, &signal, fence);
    }
    if (result == VK_SUCCESS) {
      *index = selected;
      slots_[selected].acquired = true;
    }
    return result;
  }

  VkResult Present(VkQueue queue, const VkPresentInfoKHR& request, Frame& frame, bool enable) {
    if (!frontend_ || request.swapchainCount != 1 || !request.pImageIndices
        || *request.pImageIndices >= slots_.size() || queue != interop_.native.game_queue) return VK_ERROR_OUT_OF_DATE_KHR;
    auto& slot = slots_[*request.pImageIndices];
    const auto value = ++sequence_;
    const Source post{.color = slot.image, .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .extent = extent_};
    auto command = slot.export_commands;
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (reset_(command, 0) != VK_SUCCESS || begin_(command, &begin) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;
    if (shared_retired_) {
      ExportSharedColor(command, slot);
    } else {
      vulkan_backend::ExportPresentedColor(command, barrier_, export_, interop_.native.queue_family,
          footprint_.Footprint.Format, footprint_, post, slot.color.get(), packed_color_);
    }
    if (end_(command) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;
    ComPtr<ID3D12Resource> target;
    if (FAILED(frontend_->GetBuffer(frontend_->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&target)))
        || FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) return VK_ERROR_DEVICE_LOST;
    auto* list = slot.commands.Get();
    D3D12_RESOURCE_BARRIER to_copy{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = target.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            .StateBefore = D3D12_RESOURCE_STATE_PRESENT, .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}};
    list->ResourceBarrier(1, &to_copy);
    D3D12_RESOURCE_BARRIER source_copy{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = slot.shared.dx12.Get(), .Subresource = 0,
            .StateBefore = D3D12_RESOURCE_STATE_COMMON, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
    D3D12_TEXTURE_COPY_LOCATION from{};
    if (shared_retired_) {
      list->ResourceBarrier(1, &source_copy);
      from = {.pResource = slot.shared.dx12.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    } else {
      slot.color->Transition(list, D3D12_RESOURCE_STATE_COPY_SOURCE);
      from = {.pResource = slot.color->dx12.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint_};
    }
    const D3D12_TEXTURE_COPY_LOCATION to{.pResource = target.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    if (shared_retired_) {
      std::swap(source_copy.Transition.StateBefore, source_copy.Transition.StateAfter);
      list->ResourceBarrier(1, &source_copy);
    } else {
      slot.color->Transition(list, D3D12_RESOURCE_STATE_COMMON);
    }
    std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
    list->ResourceBarrier(1, &to_copy);
    if (FAILED(list->Close())) return VK_ERROR_DEVICE_LOST;
    std::vector<VkSemaphore> waits;
    if (request.waitSemaphoreCount) {
      waits.assign(request.pWaitSemaphores, request.pWaitSemaphores + request.waitSemaphoreCount);
    }
    std::vector<uint64_t> wait_values(waits.size(), 0);
    if (shared_retired_ && slot.consumed) {
      waits.push_back(shared_retired_->semaphore);
      wait_values.push_back(slot.consumed);
    }
    const auto wait_count = static_cast<uint32_t>(waits.size());
    const std::vector<VkPipelineStageFlags> stages(wait_count, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    const VkD3D12FenceSubmitInfoKHR values{.sType = VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR,
        .waitSemaphoreValuesCount = wait_count, .pWaitSemaphoreValues = wait_values.data(),
        .signalSemaphoreValuesCount = 1, .pSignalSemaphoreValues = &value};
    const VkSubmitInfo transfer{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &values,
        .waitSemaphoreCount = wait_count, .pWaitSemaphores = waits.data(),
        .pWaitDstStageMask = stages.data(), .commandBufferCount = 1, .pCommandBuffers = &command,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &ready_->semaphore};
    const auto result = submit_(queue, 1, &transfer, VK_NULL_HANDLE);
    if (result != VK_SUCCESS) return result;
    if (FAILED(queue_->Wait(ready_->dx12.Get(), value))) return VK_ERROR_DEVICE_LOST;
    ID3D12CommandList* lists[]{list};
    queue_->ExecuteCommandLists(1, lists);
    if (FAILED(queue_->Signal(retired_.Get(), value))) return VK_ERROR_DEVICE_LOST;
    {
      std::lock_guard lock(acquire_);
      slot.consumed = value;
      slot.acquired = false;
    }
    // The estimator signals completion on this same DIRECT queue before
    // the color transfer. Its guides stay in NON_PIXEL_SHADER_RESOURCE.
    std::optional<video::GuideScope> video_guides;
    if (output_.video) {
      if (const auto* guides = frame.MatchedGuides(); guides || frame.lite_video) {
        video_guides.emplace(frontend_.Get(), guides, frame.guides.motion_source, frame.DepthBinding(), frame.source.reset,
                             frame.lite_video);
      }
    }
    // Both resolvers run inside the frontend's synchronous Prepare. A nested
    // Present must restore the outer source before its submitted callback.
    struct RestoreFrame {
      Frame*& current;
      Frame* previous;
      hdr::external::Source previous_hdr;
      ~RestoreFrame() {
        current = previous;
        hdr::external::vulkan_source = previous_hdr;
      }
    } restore{current_, std::exchange(current_, enable ? &frame : nullptr),
              std::exchange(hdr::external::vulkan_source,
                            hdr::external::Source{window_, reinterpret_cast<uint64_t>(slot.image)})};
    const auto hr = frontend_->Present(sync_, 0);
    // VFG queues the base for a separate writer. Intake is not a physical flip.
    frame.base_accepted = hr == S_OK;
    if (frame.base_accepted && present_wait_) {
      const auto recorded = present_wait_->Record(temporal::vulkan::DirectPresentId(request));
      if (recorded != VK_SUCCESS) return recorded;
    }
    if (frame.base_accepted && !vfg_) {
      UINT count{};
      const bool measured = fsr_start_ && SUCCEEDED(frontend_->GetLastPresentCount(&count));
      std::lock_guard lock(counters_);
      ++delivered_.base;
      if (output_.FsrBridge()) {
        // Scheduling alone is not evidence of an extra physical present.
        // The SDK's swapchain may still be displaying the preceding group.
        if (frame.generated) ++fsr_scheduled_;
        if (measured) {
          const auto accepted = static_cast<UINT>(count - *fsr_start_);
          if (accepted > delivered_.base && accepted <= delivered_.base + fsr_scheduled_) {
            delivered_.generated = (std::max)(delivered_.generated, accepted - delivered_.base);
          }
        }
      }
    }
    return PresentResult(hr);
  }

  static VkResult PresentResult(HRESULT hr) noexcept {
    return SUCCEEDED(hr) ? VK_SUCCESS
        : hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_DATE_KHR;
  }

  void Counts(vulkan_backend::SdkPresentCounts* counts) {
    std::lock_guard lock(counters_);
    if (vfg_) ReadWriterCounts();
    *counts = delivered_;
    if (bindings_.evidence != nullptr) {
      counts->generated = bindings_.evidence->Generated();
    }
  }

  bool LiveRateEnabled() const noexcept { return bindings_.evidence != nullptr || vfg_ != nullptr; }
  temporal_backend::dlss_mfg::LiveRateStatus GuidedRate() const noexcept {
    return bindings_.evidence ? bindings_.evidence->Rate() : temporal_backend::dlss_mfg::LiveRateStatus{};
  }

  static constexpr DXGI_HDR_METADATA_HDR10 EncodeHdr10(const VkHdrMetadataEXT& metadata) noexcept {
    return EncodeVulkanHdr10(metadata);
  }

  void Hdr(const VkHdrMetadataEXT& metadata) noexcept {
    if (!frontend_ || output_.hdr) return;
    auto hdr = EncodeHdr10(metadata);
    frontend_->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(hdr), &hdr);
  }

 private:
  static constexpr VkFormat SharedTransferFormat(VkFormat source, bool hdr) noexcept {
    if (source == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || source == VK_FORMAT_A2R10G10B10_UNORM_PACK32) {
      return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    }
    if (hdr) return VK_FORMAT_UNDEFINED;
    // Image copies preserve the already encoded sRGB bytes. Match the channel
    // order and typed UNORM format used by the D3D12 swapchain.
    switch (source) {
      case VK_FORMAT_R8G8B8A8_SRGB:
      case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
      case VK_FORMAT_B8G8R8A8_SRGB:
      case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
      case VK_FORMAT_R16G16B16A16_SFLOAT: return source;
      default: return VK_FORMAT_UNDEFINED;
    }
  }

  bool CreateSharedImage(VkImageCreateInfo image, D3D12_RESOURCE_DESC raster,
      PFN_vkCreateImage create, PFN_vkGetImageMemoryRequirements requirements,
      PFN_vkBindImageMemory bind, SharedColor& color) {
    const auto& native = interop_.native;
    const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
        native.instance_proc(native.instance, "vkGetPhysicalDeviceImageFormatProperties2"));
    if (!query || !interop_.get_win32_properties) return false;
    constexpr auto handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
    const VkPhysicalDeviceExternalImageFormatInfo external{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
        .handleType = handle_type};
    const VkPhysicalDeviceImageFormatInfo2 input{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
        .pNext = &external, .format = image.format, .type = image.imageType,
        .tiling = image.tiling, .usage = image.usage, .flags = image.flags};
    VkExternalImageFormatProperties caps{.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 output{.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &caps};
    if (query(native.physical, &input, &output) != VK_SUCCESS
        || !(caps.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)
        || !(caps.externalMemoryProperties.compatibleHandleTypes & handle_type)
        || image.extent.width > output.imageFormatProperties.maxExtent.width
        || image.extent.height > output.imageFormatProperties.maxExtent.height) return false;

    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    auto* device = interop_.dx12.Get();
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &raster,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&color.dx12)))) return false;
    const VkExternalMemoryImageCreateInfo external_image{.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = handle_type};
    image.pNext = &external_image;
    if (create(native.device, &image, nullptr, &color.image) != VK_SUCCESS) return false;

    HANDLE handle{};
    if (FAILED(device->CreateSharedHandle(color.dx12.Get(), nullptr, GENERIC_ALL, nullptr, &handle))) return false;
    VkMemoryWin32HandlePropertiesKHR properties{.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    VkMemoryRequirements req{};
    requirements(native.device, color.image, &req);
    const VkMemoryDedicatedAllocateInfo dedicated{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .image = color.image};
    const VkImportMemoryWin32HandleInfoKHR import{.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
        .pNext = &dedicated, .handleType = handle_type, .handle = handle};
    const auto compatible = interop_.get_win32_properties(native.device, handle_type, handle, &properties) == VK_SUCCESS
        ? properties.memoryTypeBits & req.memoryTypeBits : 0u;
    const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &import, .allocationSize = req.size, .memoryTypeIndex = static_cast<uint32_t>(std::countr_zero(compatible))};
    const auto result = compatible ? interop_.allocate_memory(native.device, &allocation, nullptr, &color.memory)
                                   : VK_ERROR_INVALID_EXTERNAL_HANDLE;
    CloseHandle(handle);
    return result == VK_SUCCESS && bind(native.device, color.image, color.memory, 0) == VK_SUCCESS;
  }


  void FreeSharedColor(SharedColor& color) noexcept {
    const auto device = interop_.native.device;
    if (color.image) destroy_image_(device, color.image, nullptr);
    if (color.memory) interop_.free_memory(device, color.memory, nullptr);
    color = {};
  }

  void ExportSharedColor(VkCommandBuffer command, const Slot& slot) const noexcept {
    const auto family = interop_.native.queue_family;
    const auto initial = slot.consumed == 0;
    constexpr VkImageSubresourceRange range{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1};
    VkImageMemoryBarrier images[]{
        {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = slot.image, .subresourceRange = range},
        {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = initial ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = initial ? VK_QUEUE_FAMILY_IGNORED : VK_QUEUE_FAMILY_EXTERNAL,
            .dstQueueFamilyIndex = initial ? VK_QUEUE_FAMILY_IGNORED : family,
            .image = slot.shared.image, .subresourceRange = range}};
    barrier_(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 0, nullptr, 2, images);
    if (packed_blit_) {
      vulkan_backend::BlitPackedColor(packed_blit_, command, slot.image, slot.shared.image, extent_);
    } else {
      constexpr VkImageSubresourceLayers layer{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1};
      const VkImageCopy copy{.srcSubresource = layer, .dstSubresource = layer,
          .extent = {extent_.width, extent_.height, 1}};
      copy_image_(command, slot.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          slot.shared.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    }
    std::swap(images[0].oldLayout, images[0].newLayout);
    images[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    images[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    images[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    images[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    images[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    images[1].dstAccessMask = 0;
    images[1].srcQueueFamilyIndex = family;
    images[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    barrier_(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0, 0, nullptr, 0, nullptr, 2, images);
  }

  static bool Prepare(const temporal_dxgi::Dx12SourceFrame* frontend, temporal_backend::WindowFrameDx12* output,
                      void* instance) noexcept {
    auto* self = static_cast<VulkanMfg*>(instance);
    if (!self->current_) return false;
    auto& input = *self->current_;
    const auto& source = input.source;
    if (!source.source_epoch || !source.source_sequence) return false;
    if (self->output_.FsrBridge()) {
      if (!input.PrepareFsr(*output)) return false;
    } else if (source.media_identified) {
      return false;
    } else if (self->UsesGuides()) {
      const auto* data = input.GenerationGuides();
      if (!data || !output->complete_base || input.frame_ms <= 0.f) return false;
      // XeFG upsamples the guide grid itself. Convert UV to pixels of
      // this grid before any change of presentation resolution.
      output->motion = data->motion;
      output->depth = data->depth;
      output->motion_scale_x = static_cast<float>(data->width);
      output->motion_scale_y = static_cast<float>(data->height);
      output->inverted_depth = true;
    }
    if (output->depth != nullptr && output->depth == input.guides.dx12.depth) {
      self->current_->fg_depth = input.guides.depth.source;
    }
    output->source_epoch = source.source_epoch;
    output->source_sequence = output->color_version = source.source_sequence;
    output->source_time_ns = source.observed_ns;
    output->frame_time_ms = input.frame_ms;
    output->minimum_luminance = source.minimum_luminance;
    output->maximum_luminance = source.maximum_luminance;
    output->nr_edited = input.edited;
    output->discontinuity = source.reset;
    if (self->output_.FsrBridge() && self->fsr_depth_ && input.guides.depth.source != vulkan_backend::DepthSource::NATIVE) {
      output->discontinuity |= *self->fsr_depth_ != input.guides.depth.policy;
    }
    // A v5 fallback has no video_edit tail, even if VSR was requested.
    if (self->output_.video && frontend != nullptr) {
      output->nr_edited |= frontend->video_edit.nr_edited;
      output->discontinuity |= frontend->video_edit.reset;
    }
    output->enabled = true;
    return true;
  }

  static void Resolve(const temporal_backend::WindowFrameDx12* frame, IDXGISwapChain4*,
      temporal_backend::standalone_xefg_present::FrameInputs* inputs, void* context) noexcept {
    using namespace temporal_backend;
    const auto* self = static_cast<const VulkanMfg*>(context);
    if (!self || !self->current_ || !frame || !frame->enabled || !inputs || !inputs->complete_base_known
        || !inputs->complete_base.texture || !self->current_->ResolveGuides(*frame, *inputs)) return;
    const auto size = inputs->complete_base.texture->GetDesc();
    std::ranges::copy(standalone_xefg_camera::VirtualCamera::VIEW, inputs->camera.view);
    const auto& camera = scene_feed::GeneratorCamera(self->current_->guides.generator_camera);
    std::ranges::copy(standalone_xefg_camera::VirtualCamera::Projection(static_cast<uint32_t>(size.Width), size.Height,
        camera.Focal()), inputs->camera.projection);
    inputs->camera.ApplyGeneratorCamera(camera, frame->discontinuity || self->current_->source.reset, true);
    if (self->installed_model_ == 0 && self->current_->guides.raster_jitter_uv) {
      const auto& guides = self->current_->guides;
      const auto& phase = *guides.raster_jitter_uv;
      inputs->camera.jitter_pixels = std::array{phase[0] * guides.dx12.width, phase[1] * guides.dx12.height};
    } else {
      inputs->camera.jitter_pixels = std::array{0.f, 0.f};
    }
    inputs->camera.available = true;
    inputs->camera.domain = standalone_xefg::CameraDomain::ESTIMATED_GUIDES;
    inputs->camera_read.stage = CameraReadStageDx12::READY;
  }

  template <bool SeparateReader>
  static void Submitted(const temporal_dxgi::Dx12SourceFrame*, const temporal_backend::WindowReceiptDx12* receipt,
      HRESULT result, void* instance) noexcept {
    auto& self = *static_cast<VulkanMfg*>(instance);
    if (!self.current_ || !receipt) return;
    if constexpr (SeparateReader) {
      if (receipt->first_read_fence && receipt->first_read_value
          && FAILED(self.queue_->Wait(receipt->first_read_fence, receipt->first_read_value))) return;
    }
    if (result != S_OK || receipt->source_epoch != self.current_->source.source_epoch
        || receipt->source_sequence != self.current_->source.source_sequence) return;
    self.current_->generated = receipt->generation_scheduled;
    if (self.output_.FsrBridge() && receipt->first_color_read_submitted
        && self.current_->guides.depth.source != vulkan_backend::DepthSource::NATIVE) {
      self.fsr_depth_ = self.current_->guides.depth.policy;
    }
  }

  void ReadWriterCounts() noexcept {
    temporal_backend::WindowStatusDx12 status;
    vfg_->Query(&status, &delivery_.writer);
    delivery_.ObserveWriter(status, SteadyNowNs());
    delivered_ = delivery_.counts;
  }

  Interop interop_;
  std::shared_ptr<std::mutex> acquire_queue_mutex_;
  std::shared_ptr<NativeWsiDevice> owner_;
  std::shared_ptr<temporal::vulkan::DirectPresentWait> present_wait_;
  VulkanOutput output_;
  uint64_t fsr_generation_ = 0, fsr_scheduled_ = 0;
  std::optional<UINT> fsr_start_;
  std::optional<uint32_t> fsr_cap_;
  std::optional<temporal_backend::DepthPolicy> fsr_depth_;
  std::vector<Slot> slots_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Fence> retired_;
  ComPtr<IDXGISwapChain4> frontend_;
  temporal_backend::standalone_vfg::AsyncWindow* vfg_ = nullptr;  // Borrowed from frontend_.
  std::unique_ptr<vulkan_backend::SharedFence> ready_;
  std::unique_ptr<vulkan_backend::SharedFence> shared_retired_;
  VkCommandPool pool_ = VK_NULL_HANDLE;
  PFN_vkDestroyCommandPool destroy_pool_ = nullptr;
  PFN_vkDestroyImage destroy_image_ = nullptr;
  PFN_vkResetCommandBuffer reset_ = nullptr;
  PFN_vkBeginCommandBuffer begin_ = nullptr;
  PFN_vkEndCommandBuffer end_ = nullptr;
  PFN_vkCmdPipelineBarrier barrier_ = nullptr;
  PFN_vkCmdCopyImageToBuffer export_ = nullptr;
  PFN_vkCmdCopyImage copy_image_ = nullptr;
  PFN_vkCmdBlitImage packed_blit_ = nullptr;
  vulkan_backend::PackedColorImage packed_color_;
  PFN_vkQueueSubmit submit_ = nullptr;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint_{};
  VkExtent2D extent_{};
  VkFormat format_{};
  HWND window_ = nullptr;
  HiddenSwapchain identity_;
  RECT client_{};
  HANDLE event_ = nullptr;
  std::mutex acquire_, counters_;
  vulkan_backend::SdkPresentCounts delivered_;
  Delivery delivery_;
  // Bound at successful writer creation, before this output is published.
  std::optional<uint32_t> installed_model_;
  VulkanMfgBindings bindings_;
  uint64_t sequence_ = 0;
  UINT sync_ = 0;
  Frame* current_ = nullptr;
};

inline constexpr vulkan_backend::SdkApi kVulkanMfgApi{
    .destroy = +[](void* proxy) noexcept { delete static_cast<VulkanMfg*>(proxy); },
    .images = +[](void* proxy, uint32_t* count, VkImage* images) noexcept {
      return static_cast<VulkanMfg*>(proxy)->Images(count, images);
    },
    .acquire = +[](void* proxy, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index) noexcept {
      return static_cast<VulkanMfg*>(proxy)->Acquire(timeout, semaphore, fence, index);
    },
    .present = +[](void* proxy, VkQueue queue, const VkPresentInfoKHR* info,
                   const vulkan_backend::SdkConfiguration* config) noexcept {
      VkResult result = VK_ERROR_UNKNOWN;
      try {
        result = static_cast<VulkanMfg*>(proxy)->Present(queue, *info,
            *static_cast<VulkanMfg::Frame*>(config->context), config->enabled);
      } catch (...) {
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
      }
      if (info->pResults) info->pResults[0] = result;
      return result;
    },
    .hdr = +[](void* proxy, const VkHdrMetadataEXT* metadata) noexcept {
      static_cast<VulkanMfg*>(proxy)->Hdr(*metadata);
    },
    .wait = +[](void* proxy) noexcept { return static_cast<VulkanMfg*>(proxy)->Drain(); },
    .counts = +[](void* proxy, vulkan_backend::SdkPresentCounts* counts) noexcept {
      static_cast<VulkanMfg*>(proxy)->Counts(counts);
    }};
