#pragma once

namespace native_mfg_ordering_cases {

inline ID3D12Resource* consumed_hudless = nullptr;

inline NVSDK_NGX_Result NVSDK_CONV Consume(ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*,
                                           const NVSDK_NGX_Parameter* parameters, PFN_NVSDK_NGX_ProgressCallback) {
  consumed_hudless = native::PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess);
  return NVSDK_NGX_Result_Success;
}

inline int Run() {
  try {
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    Gpu gpu;
    model_gpu = &gpu;
    {
      using region = native::native_game_xefg::Region;
      using native::native_game_xefg::ColourMode;
      using native::native_game_xefg::SelectColourMode;
      Check(SelectColourMode(true, true, false, false) == ColourMode::ExtractHud,
            "valid separate B/H without alpha uses Intel UI extraction");
      Check(SelectColourMode(true, false, false, false) == ColourMode::Composited,
            "no usable separate HUD-less surface uses composed color in XeSS");
      Check(SelectColourMode(true, true, true, false) == ColourMode::RecomposeHud
                && SelectColourMode(true, true, false, true) == ColourMode::RecomposeHud,
            "the exact NGX alpha and captured renderer UI paths remain HUD-less");
      Check(SelectColourMode(true, false, true, false) == ColourMode::RecomposeHud,
            "an exact alpha route with invalid H still requires normal geometry validation");
      Check(SelectColourMode(false, false, true, true) == ColourMode::Composited,
            "aliased or absent HUD-less resource does not request UI recomposition");
      using native::native_game_xefg::MatchingGuideExtents;
      using native::native_game_xefg::ReadRegion;
      using native::native_game_xefg::FullRegion;
      const D3D12_RESOURCE_DESC motion{.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D,.Width=2562,.Height=1441,
          .DepthOrArraySize=1,.MipLevels=1,.Format=DXGI_FORMAT_R16G16_FLOAT,.SampleDesc={1,0}};
      auto depth = motion;
      depth.Width = 2564;
      depth.Height = 1444;
      depth.Format = DXGI_FORMAT_R32G8X24_TYPELESS;
      constexpr std::array motion_fields{NVSDK_NGX_DLSSG_Parameter_MVecsSubrectBaseX,
          NVSDK_NGX_DLSSG_Parameter_MVecsSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_MVecsSubrectWidth,
          NVSDK_NGX_DLSSG_Parameter_MVecsSubrectHeight};
      constexpr std::array depth_fields{NVSDK_NGX_DLSSG_Parameter_DepthSubrectBaseX,
          NVSDK_NGX_DLSSG_Parameter_DepthSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_DepthSubrectWidth,
          NVSDK_NGX_DLSSG_Parameter_DepthSubrectHeight};
      renodx::addons::dlss5::bridge::OwnedParameters guides;
      for (const auto& keys : {motion_fields, depth_fields}) {
        guides.Set(keys[0],0u); guides.Set(keys[1],0u);
        guides.Set(keys[2],2562u); guides.Set(keys[3],1441u);
      }
      const auto motion_window = ReadRegion(&guides,motion,motion_fields,FullRegion(motion));
      const auto depth_window = ReadRegion(&guides,depth,depth_fields,FullRegion(depth));
      Check(motion_window == region{0,0,2562,1441} && depth_window == motion_window
                && *depth_window != FullRegion(depth) && MatchingGuideExtents(motion_window,depth_window),
            "identical explicitly tagged M/D grid accepts a padded depth texture");
      guides.Set(depth_fields[0],2u);
      guides.Set(depth_fields[1],3u);
      const auto offset_depth = ReadRegion(&guides,depth,depth_fields,FullRegion(depth));
      Check(offset_depth == region{2,3,2562,1441} && MatchingGuideExtents(motion_window,offset_depth),
            "each guide's valid offset is independent, with the same logical extent");
      Check(MatchingGuideExtents(motion_window,motion_window)
                && !MatchingGuideExtents(motion_window,std::nullopt)
                && !MatchingGuideExtents(motion_window,region{0,0,2560,1441}),
            "matching full guides remain supported; missing or incompatible logical extents remain rejected");
      guides.Set(depth_fields[0],3u);
      Check(!ReadRegion(&guides,depth,depth_fields,FullRegion(depth)),
            "guide region beyond its allocation is still refused");
      const D3D12_RESOURCE_DESC full{.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D,.Width=3840,.Height=2160,
          .DepthOrArraySize=1,.MipLevels=1,.Format=DXGI_FORMAT_R10G10B10A2_UNORM,.SampleDesc={1,0}};
      auto tight = full;
      tight.Width=2333;
      tight.Height=1749;
      constexpr region input{753,205,2333,1749};
      constexpr region no_legacy{0,0,3840,2160};
      constexpr std::array fields{NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseX,
          NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectWidth,
          NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectHeight};
      using native::native_game_xefg::OutputRegion;
      renodx::addons::dlss5::bridge::OwnedParameters bounds;
      Check(!OutputRegion(&bounds,full,input,no_legacy,fields),
            "new input-only rectangle cannot authorize a larger SDK output's offset");
      Check(OutputRegion(&bounds,full,input,input,fields)==input,
            "legacy BackbufferSubrect authorizes both source and output");
      Check(OutputRegion(&bounds,tight,input,no_legacy,fields)==region{0,0,2333,1749},
            "packed SDK output starts at the origin");
      using native::native_game_xefg::OutsideRegion;
      using native::native_game_xefg::OutputOutsideRegion;
      constexpr region shifted{17,33,2333,1749};
      constexpr region packed{0,0,2333,1749};
      Check(OutputOutsideRegion(no_legacy, input, no_legacy, input, false) == OutsideRegion::CopyBase,
            "NGX default copies base outside a matching rectangle");
      Check(OutputOutsideRegion(no_legacy, input, no_legacy, shifted, true) == OutsideRegion::Unchanged,
            "NGX UpdateOnlyInsideExtents preserves pixels outside even a shifted rectangle");
      Check(OutputOutsideRegion(no_legacy, input, no_legacy, shifted, false) == OutsideRegion::Unsupported,
            "default fill may not guess a shifted output's surrounding mapping");
      Check(OutputOutsideRegion(no_legacy, input, packed, packed, false) == OutsideRegion::Unchanged,
            "compact output has no surrounding pixels to fill");
      using native::native_game_xefg::ChoosePhaseColourDelivery;
      using native::native_game_xefg::PhaseColourDelivery;
      Check(ChoosePhaseColourDelivery(OutsideRegion::Unsupported, OutsideRegion::CopyBase, 2, true)
                == PhaseColourDelivery::BaseOnly,
            "known real frame still delivered using the SDK disable buffer in an already-owned group");
      Check(ChoosePhaseColourDelivery(OutsideRegion::Unsupported, OutsideRegion::CopyBase, 1, true)
                == PhaseColourDelivery::Unsupported
                && ChoosePhaseColourDelivery(OutsideRegion::Unsupported, OutsideRegion::CopyBase, 2, false)
                == PhaseColourDelivery::Unsupported
                && ChoosePhaseColourDelivery(OutsideRegion::Unsupported, OutsideRegion::Unsupported, 2, true)
                == PhaseColourDelivery::Unsupported,
            "before ownership, without an SDK flag, or with an unmappable B there is no safe substitution");
      bounds.Set(fields[0],17u);
      bounds.Set(fields[1],33u);
      bounds.Set(fields[2],2333u);
      bounds.Set(fields[3],1749u);
      Check(OutputRegion(&bounds,full,input,no_legacy,fields)==region{17,33,2333,1749},
            "SDK output has its own independently declared window");
      bounds.Set(fields[0],1510u);
      Check(!OutputRegion(&bounds,full,input,no_legacy,fields),
            "out-of-bounds destination is rejected before recording");
      bounds.Set(fields[0],17u);
      bounds.Set(fields[3],1750u);
      Check(!OutputRegion(&bounds,full,input,no_legacy,fields),
            "conversion does not rescale an incompatible destination rectangle");
    }
    {
      auto hudless = gpu.Texture();
      auto interpolated = gpu.Texture();
      auto real = gpu.Texture();
      const std::array<ID3D12Resource*, 2> snapshots{hudless.Get(), nullptr};
      const auto* i_id = renodx::utils::directx::NativeIdentity(interpolated.Get());
      const auto* real_id = renodx::utils::directx::NativeIdentity(real.Get());
      const auto* h_id = renodx::utils::directx::NativeIdentity(hudless.Get());
      using native::native_game_xefg::SnapshotAliasesCallerOutput;
      Check(!SnapshotAliasesCallerOutput(snapshots, i_id, real_id), "separate subresources admit snapshot and outputs");
      Check(SnapshotAliasesCallerOutput(snapshots, h_id, real_id), "HUD and interpolation cannot share one subresource");
      Check(SnapshotAliasesCallerOutput(snapshots, i_id, h_id), "HUD and writable real cannot share one subresource");
    }
    {
      using namespace native::native_game_xefg;
      const auto* interrupted = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF079});
      const renodx::addons::dlss5::output_framerate::OutputIdentity prior_output{.swapchain=1,.device=reinterpret_cast<uintptr_t>(
          renodx::utils::directx::NativeIdentity(gpu.device.Get())),.generation=3};
      // The first I of an earlier three-I frame was recorded by XeSS. Its
      // remaining callbacks were cancelled when the game changed options.
      auto earlier = std::make_unique<Session>();
      earlier->device = gpu.device;
      earlier->expected = 2;
      earlier->total = 3;
      earlier->paired = false;
      earlier->group_output = prior_output;
      sessions.emplace(interrupted, std::move(earlier));
      const auto old_startup = native::dlss_mfg_startup.load();
      const auto old_engine = native::independent_fg_startup_engine.exchange(native::kDlssMfgEngine);
      native::dlss_mfg_startup.store({1,4});
      const bool old_active = active;
      const auto old_capacity = capacity.load();
      capacity = 3;
      active = true;
      renodx::addons::dlss5::bridge::OwnedParameters current;
      current.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 3u);
      current.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      Check(!native::TryNativeGameXeFG(gpu.list.Get(), interrupted, &current, {}, nullptr, {})
                && sessions.at(interrupted)->bypass,
            "a rejected new phase one invalidates the interrupted XeSS group before falling back to NGX");
      current.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
      Check(!native::TryNativeGameXeFG(gpu.list.Get(), interrupted, &current, {}, nullptr, {}),
            "an aborted XeSS group cannot capture a later game's NGX phase");

      const auto key = reinterpret_cast<const void*>(prior_output.swapchain);
      auto [entry, inserted] = native::present_streams.try_emplace(key);
      Check(inserted, "an isolated native XeSS output for group attribution");
      auto& stream = entry->second;
      stream.application_output = prior_output;
      BeginGroup(interrupted, prior_output);
      auto& group = *sessions.at(interrupted);
      group.bypass = false;
      group.history_epoch = 7;
      group.expected = 4;
      CompleteGroup(interrupted, prior_output, 7, 4, 100);
      const auto recorded = [&] { return RecordedMultiplier(stream, 7, 101); };
      Check(recorded() == 4 && !RecordedMultiplier(stream, 8, 101)
                && !RecordedMultiplier(stream, 7, 750'000'101),
            "same-output complete XeSS receipt is independent of the SDK count and retires with history or age");
      BeginGroup(interrupted, prior_output);
      group.expected = 2;
      Check(recorded() == 4, "the latest complete model remains available while the next group is in progress");
      auto foreign = prior_output;
      ++foreign.generation;
      auto other_stream = native::PresentStream{};
      other_stream.application_output = foreign;
      Check(!RecordedMultiplier(other_stream, 7, 101), "a physical output rebuild cannot inherit model identity");
      foreign = prior_output;
      ++foreign.swapchain;
      BeginGroup(interrupted, foreign);
      Check(recorded() == 4, "a distinct output claim cannot withdraw the last good model receipt");
      group.expected = 4;
      current.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      native::dlss_mfg_startup.store({0,4});
      Check(!native::TryNativeGameXeFG(gpu.list.Get(), interrupted, &current, {}, nullptr, prior_output) && recorded() == 4,
            "the game's native DLSS-G model leaves the XeSS adapter untouched");
      native::dlss_mfg_startup.store({1,4});
      Check(!native::TryNativeGameXeFG(gpu.list.Get(), interrupted, &current, {}, nullptr, prior_output) && !recorded(),
            "a declined first phase cannot assign another equal-rate SDK group to the previous XeSS recording");
      group.bypass = false;
      BeginGroup(interrupted, prior_output);
      Check(!recorded(), "a new in-progress group after native fallthrough is not a confirmation");
      CompleteGroup(interrupted, prior_output, 7, 4, 101);
      Check(recorded() == 4, "a new complete XeSS group restores attribution without needing a ReShade stream key");
      InvalidateGroup(interrupted, prior_output);
      Check(!recorded(), "a disabled or explicitly skipped group retires the previous generated model");
      CompleteGroup(interrupted, prior_output, 7, 4, 101);
      const auto* replacement = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF07B});
      BeginGroup(replacement, prior_output);
      Check(!recorded(), "a different feature on the same output supersedes a completed recording");
      ReleaseClaims(replacement);
      ReleaseClaims(interrupted);
      native::present_streams.erase(key);
      active = old_active;
      capacity = old_capacity;
      native::dlss_mfg_startup.store(old_startup);
      native::independent_fg_startup_engine.store(old_engine);
      sessions.erase(interrupted);
    }
    {
      using namespace native::native_game_xefg;
      namespace rate = renodx::addons::dlss5::output_framerate;
      namespace input = renodx::addons::dlss5::fg::input;
      struct SizedChain final : ReceiptSwapchain {
        using ReceiptSwapchain::ReceiptSwapchain;
        UINT buffers = 6, queries = 0;
        HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* out) override {
          ++queries;
          *out = {};
          out->BufferCount = buffers;
          return S_OK;
        }
      };
      ComPtr<SizedChain> chain;
      chain.Attach(new SizedChain(gpu.device.Get()));
      const auto device = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(gpu.device.Get()));
      const auto physical = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(chain.Get()));
      const auto old_enabled = native::independent_fg_enabled.exchange(1);
      const auto old_source = input::route.Selected();
      input::route.Configure(input::Source::DLSS_G);
      const bool old_active = active;
      const auto old_capacity = capacity.load();
      active = true;
      capacity = 2;
      const auto* feature = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF07A});
      renodx::addons::dlss5::bridge::OwnedParameters parameters;
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 2u);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      Check(!Evaluate(gpu.list.Get(), feature, &parameters, {}, nullptr, {}, 0)
                && sessions.at(feature)->source_capacity == 3 && chain->queries == 0,
            "setup does not require an output or allocate slots before a valid source");
      constexpr uintptr_t output_key = 0xAF700, buffer = 0xAF701;
      rate::RegisterPresentOutput(output_key, device + 1, physical, {&buffer, 1});
      native::NativePreFgBindings prepared{.observed_output = rate::MatchPresentOutput(output_key, buffer)};
      Evaluate(gpu.list.Get(), feature, &parameters, prepared, nullptr, {}, 0);
      Check(sessions.at(feature)->source_capacity == 3 && chain->queries == 0,
            "wrong-device output cannot affect this recorder's budget");
      rate::RegisterPresentOutput(output_key, device, physical, {&buffer, 1});
      prepared.observed_output = rate::MatchPresentOutput(output_key, buffer);
      Evaluate(gpu.list.Get(), feature, &parameters, prepared, nullptr, {}, 0);
      Check(sessions.at(feature)->source_capacity == 7 && sessions.at(feature)->slots.empty() && chain->queries == 1,
            "an exact six-buffer owner raises the late budget without allocating source slots");
      Evaluate(gpu.list.Get(), feature, &parameters, prepared, nullptr, {}, 0);
      Check(chain->queries == 1, "a stable output generation does not query DXGI per frame");
      chain->buffers = 2;
      rate::RegisterPresentOutput(output_key, device, physical, {&buffer, 1});
      prepared.observed_output = rate::MatchPresentOutput(output_key, buffer);
      Evaluate(gpu.list.Get(), feature, &parameters, prepared, nullptr, {}, 0);
      Check(sessions.at(feature)->source_capacity == 7 && sessions.at(feature)->slots.empty() && chain->queries == 2,
            "a new generation refreshes the budget without shrinking retained resources");
      rate::DestroyPresentOutput(output_key);
      sessions.erase(feature);
      active = old_active;
      capacity = old_capacity;
      input::route.Configure(old_source);
      native::independent_fg_enabled.store(old_enabled);
    }
    native::enabled.store(true);
    native::hooks_enabled.store(true);
    native::hook_point.store(native::kHookPresent);
    native::present_pre_fg.store(1);
    native::stack_passes.store(1);
    native::codec_mode.store(0);
    native::transfer_strength.store(1.f);
    native::color_strength.store(1.f);
    native::direct_api.module = GetModuleHandleW(nullptr);
    native::direct_api.create = CreateModel;
    native::direct_api.evaluate = EvaluateModel;
    native::direct_api.release = ReleaseModel;
    native::direct_load_state = native::DirectLoadState::Ready;
    native::direct_device = gpu.device.Get();
    native::direct_device->AddRef();
    native::direct_device_native = gpu.device.Get();
    native::parameter_runtime_ready = true;
    native::core_allocate_parameters = renodx::addons::dlss5::bridge::AllocateOwnedParameters;
    native::core_destroy_parameters = renodx::addons::dlss5::bridge::DestroyOwnedParameters;
    native::ngx_slot_real[1].evaluate = reinterpret_cast<void*>(&Consume);
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "Legacy MFG queue completion hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "Legacy MFG producer state hooks");

    {
      // Exercise the exact third-party Streamline COM contract against a
      // real device exposed through stacked ReShade/Streamline mock faces.
      struct Proxy final : IUnknown {
        IUnknown* base;
        const GUID retrieval;
        ULONG refs = 1, queries = 0;
        Proxy(IUnknown* base, const GUID& retrieval) : base(base), retrieval(retrieval) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
          if (!out) return E_POINTER;
          *out = nullptr;
          if (iid == IID_IUnknown) {
            AddRef();
            *out = static_cast<IUnknown*>(this);
            return S_OK;
          }
          if (iid != retrieval) return E_NOINTERFACE;
          ++queries;
          base->AddRef();
          *out = base;
          return S_OK;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
        ULONG STDMETHODCALLTYPE Release() override { return --refs; }
      };
      static constexpr GUID STREAMLINE_BASE = {
          0xADEC44E2, 0x61F0, 0x45C3, {0xAD, 0x9F, 0x1B, 0x37, 0x37, 0x92, 0x84, 0xFF}};
      constexpr auto RESHADE_BASE = __uuidof(renodx::utils::directx::ReShadeRetrieveBaseInterface);
      using native::native_game_frayxel::NativeFace;
      using native::native_game_frayxel::OnDevice;
      Proxy inner(gpu.device.Get(), RESHADE_BASE);
      Proxy streamline(&inner, STREAMLINE_BASE);
      Proxy outer(&streamline, RESHADE_BASE);
      const auto before = gpu.device->AddRef();
      gpu.device->Release();
      Check(NativeFace(&outer) == gpu.device.Get() && outer.refs == 1 && streamline.refs == 1 && inner.refs == 1
                && outer.queries == 1 && streamline.queries == 1 && inner.queries == 1,
            "Nested game Streamline/ReShade faces resolve to the actual device with balanced proxy references");
      const auto after = gpu.device->AddRef();
      gpu.device->Release();
      Check(before == after && NativeFace(gpu.device.Get()) == gpu.device.Get()
                && NativeFace(nullptr) == nullptr && OnDevice(gpu.list.Get(), gpu.device.Get())
                && OnDevice(gpu.queue.Get(), gpu.device.Get()),
            "Actual game SDK queue/list retain canonical native device identity and references");
      Proxy other(gpu.queue.Get(), STREAMLINE_BASE);
      Check(!renodx::utils::directx::SameNativeObject(NativeFace(&other), NativeFace(&outer)),
            "A different COM object never aliases the admitted canonical device");
    }
    {
      uint8_t use = 0;
      submission::TrackUse(gpu.list.Get(), &use, submission::UseKind::kProvider);
      const auto receipt = submission::ObserveRecording(gpu.list.Get(), nullptr, true);
      Check(submission::NativeRecordingReceipt(*receipt, &use).state == submission::SubmissionProofState::kUnsubmitted,
            "Frayxel cannot discover its evaluator queue before the actual submission");
      gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK);
      const auto proof = submission::NativeRecordingReceipt(*receipt, &use);
      Check(proof.state == submission::SubmissionProofState::kComplete && proof.value != 0
                && native::native_game_frayxel::QueueForReceipt(proof.fence.fence, gpu.device.Get()).Get() == gpu.queue.Get(),
            "Actual native queue receipt remains available after the borrowed recording was reset and pruned");
      Check(submission::ResourceReleasable(&use),
            "Retired borrowed recording no longer owns its Frayxel slot");
    }
    {
      using native::native_game_frayxel::ReadFrameIntent;
      using native::native_game_frayxel::FrameIdGap;
      renodx::addons::dlss5::bridge::OwnedParameters intent;
      auto state = ReadFrameIntent(&intent);
      Check(!state.ResetHistory() && state.HistoryEligible(),
            "An absent optional NGX flag does not disable native Frayxel");
      intent.Set(NVSDK_NGX_DLSSG_Parameter_Reset, 1u);
      state = ReadFrameIntent(&intent);
      Check(state.ResetHistory() && state.HistoryEligible(),
            "An NGX cut records only the current history seed when rendering is active");
      intent.Set(NVSDK_NGX_DLSSG_Parameter_Reset, 0u);
      intent.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 1);
      state = ReadFrameIntent(&intent);
      Check(state.ResetHistory() && !state.HistoryEligible() && !state.rendering,
            "A paused/repeated game frame neither generates nor becomes a valid history seed");
      intent.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 0);
      intent.Set("DLSSG.EnableInterp", 0);
      state = ReadFrameIntent(&intent);
      Check(state.ResetHistory() && !state.HistoryEligible() && !state.enable_interp,
            "Explicit NGX disable cannot generate or retain a paired history");
      intent.Set("DLSSG.EnableInterp", 1u);
      state = ReadFrameIntent(&intent);
      Check(!state.ResetHistory() && state.HistoryEligible(), "Native Frayxel resumes when NGX requests interpolation again");
      Check(!FrameIdGap(0, 12) && !FrameIdGap(12, 0) && !FrameIdGap(12, 13) && FrameIdGap(12, 14)
                && FrameIdGap(12, 12), "Only actual SDK frame IDs prove a skipped/repeated source");
      native::native_game_frayxel::Group generated;
      generated.ObserveIntent(1, {}, 0);
      generated.ObserveIntent(2, {.reset = true}, 0);
      generated.ObserveIntent(3, {}, 0);
      Check(generated.reset && !generated.history_eligible,
            "A late NGX reset suppresses the group's remaining phases and cannot seed the next pair");
      native::native_game_frayxel::Group cut;
      cut.ObserveIntent(1, {.reset = true}, 0);
      cut.ObserveIntent(2, {.reset = true}, 0);
      Check(cut.reset && cut.history_eligible, "An initial cut seeds exactly one valid current frame");
      native::native_game_frayxel::Group resumed;
      resumed.frame_id = 14;
      resumed.ObserveIntent(1, {}, 12);
      Check(resumed.reset && resumed.frame_id_gap && resumed.history_eligible,
            "A known intervening real SDK frame makes the resumed current B a fresh seed");
    }
    {
      using native::native_game_frayxel::PhaseSettlement;
      using native::native_game_frayxel::SettlePhase;
      using native::native_game_frayxel::CanDiscardSdkRecording;
      using Proof = submission::SubmissionProofState;
      const auto canceled = SettlePhase(true, false, Proof::kUnsubmitted);
      Check(canceled == PhaseSettlement::DISCARDED
                && SettlePhase(false, false, Proof::kUnsubmitted) == PhaseSettlement::WAITING,
            "Only a closed never-forwarded SDK recording can be canceled");
      Check(!CanDiscardSdkRecording(canceled, false, true)
                && !CanDiscardSdkRecording(canceled, true, false)
                && CanDiscardSdkRecording(canceled, true, true),
            "Canceled first phase frees the next real history turn only after all borrowed uses retire");
      Check(SettlePhase(true, true, Proof::kInFlight) == PhaseSettlement::SUBMITTED
                && SettlePhase(true, true, Proof::kComplete) == PhaseSettlement::SUBMITTED
                && !CanDiscardSdkRecording(PhaseSettlement::SUBMITTED, true, true),
            "A mixed submitted/canceled group seals its actual GPU work rather than canceling a submitted SDK slot");
    }

    {
      namespace frayxel = native::native_game_frayxel;
      const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF07C});
      const renodx::addons::dlss5::output_framerate::OutputIdentity output{
          .swapchain = 0xF07D, .device = reinterpret_cast<uintptr_t>(
              renodx::utils::directx::NativeIdentity(gpu.device.Get())), .generation = 4};
      native::PresentStream stream;
      stream.application_output = output;
      native::native_game_xefg::BeginGroup(handle, output);
      auto& entry = frayxel::sessions[handle];
      entry = std::make_unique<frayxel::Session>();
      auto& session = *entry;
      const auto now = native::SteadyNowNs();
      frayxel::Group earlier{.output = output, .epoch = 7, .sequence = 20, .real_ordinal = ++session.real_ordinal, .count = 2};
      session.AdvanceReceipt(earlier.real_ordinal);
      Check(session.ConfirmReceipt(earlier, now) && frayxel::RecordedMultiplier(stream, 7, now) == 3,
            "Frayxel publishes actual complete 3x group identity on its output");
      frayxel::Group next{.output = output, .epoch = 7, .sequence = 20, .real_ordinal = ++session.real_ordinal, .count = 2};
      session.AdvanceReceipt(next.real_ordinal);
      // The next phase one was declined; the game now owns its same-rate 3x.
      // Earlier GPU settlement may still complete, but it is not that model.
      frayxel::InvalidateReceipt(handle);
      Check(!session.ConfirmReceipt(earlier, now + 1) && !session.ConfirmReceipt(next, now + 2)
                && session.confirmed_ns == now && !frayxel::RecordedMultiplier(stream, 7, now + 2),
            "late complete Frayxel group cannot replace current same-rate native fallback or refresh its timestamp");
      frayxel::Group resumed{.output = output, .epoch = 7, .sequence = 20, .real_ordinal = ++session.real_ordinal, .count = 2};
      session.AdvanceReceipt(resumed.real_ordinal);
      Check(session.ConfirmReceipt(resumed, now + 3) && !session.ConfirmReceipt(earlier, now + 4)
                && session.confirmed_ns == now + 3 && frayxel::RecordedMultiplier(stream, 7, now + 4) == 3,
            "the next genuinely completed Frayxel group correctly restores identity even at the same physical sequence");
      frayxel::sessions.erase(handle);
      native::native_game_xefg::ReleaseClaims(handle);
    }

    auto backbuffer = gpu.Texture();
    auto hudless = gpu.Texture();
    gpu.Write(backbuffer.Get(), 64);
    gpu.Write(hudless.Get(), 96);
    gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    gpu.Transition(hudless.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    auto& owner = native::present_streams[nullptr];
    owner.device_identity = renodx::utils::directx::NativeIdentity(gpu.device.Get());
    owner.backbuffer_width = owner.backbuffer_height = 8;
    owner.backbuffer_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    owner.prefg_target_valid = true;
    owner.prefg_target.diagnostic.bypass_host_look = true;
    owner.prefg_target.pass_transfer_strength[0] = 1.f;
    owner.prefg_target.pass_color_strength[0] = 1.f;

    renodx::addons::dlss5::bridge::OwnedParameters parameters;
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, backbuffer.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, hudless.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 3u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 0u);
    const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF078});
    {
      const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
      native::RegisterCreatedFeatureLocked(handle, NVSDK_NGX_Feature_FrameGeneration, &parameters);
    }
    const auto evaluate = [&](ID3D12GraphicsCommandList* list, unsigned long long frame, uint32_t index) {
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, frame);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, index);
      consumed_hudless = nullptr;
      Check(NVSDK_NGX_SUCCEED(native::HookedEvaluateFeatureSlot<1>(list, handle, &parameters, nullptr)),
            "Legacy MFG forwards the SDK result");
      Check(consumed_hudless != nullptr
                && native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
            "Each legacy MFG call reaches the SDK and restores the caller's binding");
      return consumed_hudless;
    };

    ComPtr<ID3D12CommandAllocator> consumer_allocator;
    ComPtr<ID3D12GraphicsCommandList> consumer;
    Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&consumer_allocator)))
              && SUCCEEDED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                  consumer_allocator.Get(), nullptr, IID_PPV_ARGS(&consumer))), "Legacy MFG separate consumer list");
    Check(native::InstallCommandListStateHooks(consumer.Get()), "Legacy MFG consumer state hooks");
    const auto execute = [&](ID3D12GraphicsCommandList* list, bool lose_first_signal = false) {
      ID3D12CommandList* commands[]{list};
      if (lose_first_signal) {
        // Execute real GPU work while attaching the same missing proof as a failed tracker Signal.
        const auto pending = submission::BeginSubmission(1, commands);
        Check(pending.size() == 1, "Reserve the exact faulted first Execute");
        reinterpret_cast<native::QueueExecuteCommandListsFn>(native::real_queue_execute_command_lists)(gpu.queue.Get(), 1, commands);
        submission::CompleteSubmission(pending, nullptr, 0);
      } else {
        gpu.queue->ExecuteCommandLists(1, commands);
      }
      const auto event = std::unique_ptr<void, decltype(&CloseHandle)>(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
      Check(event != nullptr && SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial))
                && SUCCEEDED(gpu.fence->SetEventOnCompletion(gpu.serial, event.get()))
                && WaitForSingleObject(event.get(), 10000) == WAIT_OBJECT_0
                && gpu.fence->GetCompletedValue() == gpu.serial, "Legacy MFG test fence completes actual GPU work");
    };
    const auto recycle = [&](ID3D12GraphicsCommandList* list, ID3D12CommandAllocator* allocator) {
      Check(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator, nullptr)), "Legacy MFG host list Reset");
      const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
      native::PruneCompletedSubmissionUses();
    };
#if defined(NR_NEXUS_DEV_CONTROL)
    {
      namespace recorder = native::native_game_xefg;
      namespace rate = renodx::addons::dlss5::output_framerate;
      auto source = gpu.Texture();
      auto destination = gpu.Texture();
      auto unrelated = gpu.Texture();
      const auto source_id = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(source.Get()));
      const auto destination_id = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(destination.Get()));
      const auto unrelated_id = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(unrelated.Get()));
      const auto device = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(gpu.device.Get()));
      constexpr uintptr_t output_id = 0xAF730;
      rate::RegisterPresentOutput(output_id, device, output_id, {&destination_id, 1});
      const auto output = rate::MatchPresentOutput(output_id, destination_id);
      recorder::ArmSlotCopyObservation(1, device, source.Get(), nullptr);
      const auto untracked_before = submission::Snapshot();
      recorder::ObserveSlotCandidateCopy(consumer.Get(), source.Get(), destination.Get(), source_id, destination_id, true);
      Check(!recorder::slot_copy_observation.copy.list && submission::Snapshot().lists == untracked_before.lists,
            "An untracked list gains no tracking from a copy observation");
      submission::TrackUse(gpu.list.Get(), source.Get());  // Existing owner receipt, independent of this observer.
      const auto observed_before = submission::Snapshot();
      auto reduced_source = gpu.Texture(4, 4);
      const auto small_id = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(reduced_source.Get()));
      recorder::ArmSlotCopyObservation(1, device, reduced_source.Get(), nullptr);
      recorder::ObserveSlotCandidateCopy(gpu.list.Get(), reduced_source.Get(), destination.Get(), small_id, destination_id, true);
      Check(!recorder::slot_copy_observation.copy.list, "A no-box small source does not cover the physical output");
      recorder::ArmSlotCopyObservation(1, device, source.Get(), nullptr);
      recorder::ObserveSlotCandidateCopy(gpu.list.Get(), unrelated.Get(), destination.Get(), unrelated_id, destination_id, true);
      recorder::ObserveSlotCandidateCopy(gpu.list.Get(), source.Get(), destination.Get(), source_id, destination_id, false);
      Check(!recorder::slot_copy_observation.copy.list, "Slot witness refuses unrelated and partial copies");
      recorder::ObserveSlotCandidateCopy(gpu.list.Get(), source.Get(), destination.Get(), source_id, destination_id, true);
      recorder::ObserveSlotCandidateCopy(gpu.list.Get(), unrelated.Get(), destination.Get(), unrelated_id, destination_id, false);
      Check(!recorder::slot_copy_observation.copy.list, "An observed overwrite invalidates the earlier copy candidate");
      gpu.list->CopyResource(destination.Get(), source.Get());
      recorder::ObserveSlotCandidateCopy(gpu.list.Get(), source.Get(), destination.Get(), source_id, destination_id, true);
      Check(submission::Snapshot().live_uses == observed_before.live_uses, "Slot diagnostics add no recording use");
      const auto begin = recorder::slot_copy_observation.copy.recorded_ns + 1;
      Check(begin > 1, "Track the actual candidate copy recording");
      recorder::ObserveSlotCandidatePresent(output, destination_id, output_id, 1, 1, begin, true);
      Check(recorder::slot_copy_observation.copy.accepted_scope == 0, "Unsubmitted copy cannot enter a Present receipt");
      Check(SUCCEEDED(gpu.list->Close()), "Close exact slot witness copy list");
      execute(gpu.list.Get());
      recorder::ObserveSlotCandidatePresent(output, unrelated_id, output_id, 2, 2, begin, true);
      Check(recorder::slot_copy_observation.copy.accepted_scope == 0, "Other physical image cannot confirm a candidate copy");
      recorder::ObserveSlotCandidatePresent(output, destination_id, output_id, 3, 3, begin, true);
      Check(recorder::slot_copy_observation.copy.accepted_scope == 3 && recorder::slot_copy_observation.copy.completed_before_present,
            "The real GPU copy completed before the exact SDK Present scope");
      recorder::ObserveSlotCandidatePresent(output, destination_id, output_id, 4, 4, begin, false);
      Check(recorder::slot_copy_observation.armed.load(), "A different completed SDK scope cannot claim the receipt");
      recorder::ObserveSlotCandidatePresent(output, destination_id, output_id, 3, 3, begin, false);
      Check(!recorder::slot_copy_observation.armed.load(), "Successful matching physical scope consumes one receipt");
      rate::DestroyPresentOutput(output_id);
      recycle(gpu.list.Get(), gpu.allocator.Get());
      std::puts("PASS native XeSS slot copy candidate: completed WARP copy, exact SDK scope");
    }
#endif
    {
      // The SDK may record each interpolation on another list or queue.
      // Retain the exact producer and hold its real queue at a known fence.
      const auto objects = std::make_unique<int>(9);
      // The recorder uses the same opaque marker for a Slot and for every later read of it.
      const auto slot_recordings = [&] {
        return submission::InspectRecordedWork([&](uint64_t, uint64_t, const submission::Generation& generation) {
          return std::ranges::find(generation.uses, objects.get()) != generation.uses.end();
        }, nullptr);
      };
      const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
      ComPtr<ID3D12CommandQueue> other_queue;
      ComPtr<ID3D12Fence> start, finish;
      Check(SUCCEEDED(gpu.device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&other_queue)))
                && SUCCEEDED(gpu.device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&start)))
                && SUCCEEDED(gpu.device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&finish))),
            "Create two explicit native XeSS dependency fences");
      const auto reader_recording = submission::RecordingIdentity(consumer.Get());
      Check(reader_recording.first != 0,"Observe separate consumer recording");
      submission::TrackUse(gpu.list.Get(),objects.get());
      const auto source_write = submission::ObserveRecording(gpu.list.Get());
      Check(source_write && submission::DependOnRecorderWrite(gpu.list.Get(),*source_write,objects.get())
                && !submission::DependOnRecorderWrite(consumer.Get(),*source_write,objects.get()),
            "Only one recording may read the unsubmitted source snapshot");
      const auto unblock = std::unique_ptr<ID3D12Fence, void (*)(ID3D12Fence*)>(
          start.Get(), +[](ID3D12Fence* fence) { fence->Signal(1); });
      Check(SUCCEEDED(gpu.list->Close()) && SUCCEEDED(gpu.queue->Wait(start.Get(),1)),
            "Hold the real tracked producer queue after Close");
      ID3D12CommandList* producer_batch[]{gpu.list.Get()};
      gpu.queue->ExecuteCommandLists(1,producer_batch);
      Check(submission::DependOnRecorderWrite(consumer.Get(),*source_write,objects.get()),
            "A forwarded source under a real queued Signal admits one cross-queue dependency");
      submission::TrackUse(consumer.Get(),objects.get());
      Check(SUCCEEDED(consumer->Close()), "Close consumer over its exact D3D12 dependency");
      ID3D12CommandList* consumer_batch[]{consumer.Get()};
      other_queue->ExecuteCommandLists(1,consumer_batch);
      Check(SUCCEEDED(other_queue->Signal(finish.Get(),1)) && finish->GetCompletedValue()==0,
            "A consumer queue cannot complete ahead of the held producer");
      const auto completion = std::unique_ptr<void,decltype(&CloseHandle)>(CreateEventW(nullptr,FALSE,FALSE,nullptr),CloseHandle);
      Check(completion != nullptr && SUCCEEDED(finish->SetEventOnCompletion(1,completion.get()))
                && WaitForSingleObject(completion.get(),30)==WAIT_TIMEOUT,
            "The foreign source really waits on the producer fence on GPU");
      Check(slot_recordings() == submission::RecordedWork::kPending && !submission::ResourceReleasable(objects.get()),
            "A slot read in flight cannot be recycled");
      Check(SUCCEEDED(start->Signal(1)) && WaitForSingleObject(completion.get(),10000)==WAIT_OBJECT_0,
            "Releasing the real producer fence allows the dependent GPU queue to complete");
      Check(slot_recordings() == submission::RecordedWork::kReplayable && !submission::ResourceReleasable(objects.get()),
            "Fence completion is not enough while either borrowed list can still replay");
      Check(SUCCEEDED(gpu.allocator->Reset()) && SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)),
            "Discard the producer recording after its completed GPU work");
      Check(slot_recordings() == submission::RecordedWork::kReplayable && !submission::ResourceReleasable(objects.get()),
            "Resetting only the producer does not release a slot still read by another list");
      Check(SUCCEEDED(consumer_allocator->Reset()) && SUCCEEDED(consumer->Reset(consumer_allocator.Get(), nullptr)),
            "Discard the final reading recording");
      Check(slot_recordings() == submission::RecordedWork::kComplete && !submission::ResourceReleasable(objects.get()),
            "Completed nonreplayable recordings can still be in live_uses before prune");
      {
        const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
        native::PruneCompletedSubmissionUses();
      }
      Check(submission::ResourceReleasable(objects.get()), "Existing retirement reclaims the closed same-slot uses");
      std::puts("PASS native XeSS slot retirement: pending, replayable, complete before prune, reclaimed after prune");
      Check(submission::DependOnRecorderWrite(consumer.Get(),*source_write,objects.get()),
            "A successfully retired source needs no new wait");
      // A successful Signal for an unsafe forward is not a colour receipt.
      const auto damaged = std::make_unique<int>(10);
      submission::TrackUse(gpu.list.Get(),damaged.get());
      const auto damaged_source = submission::ObserveRecording(gpu.list.Get());
      Check(SUCCEEDED(gpu.list->Close()),"Close failed-forward fixture recording");
      const auto damaged_pending = submission::BeginSubmission(1,producer_batch);
      Check(SUCCEEDED(gpu.queue->Signal(start.Get(),2)),"A failed forward can still queue its retirement Signal");
      submission::CompleteSubmission(damaged_pending,start.Get(),2,{},false);
      Check(!submission::DependOnRecorderWrite(consumer.Get(),*damaged_source,damaged.get()),
            "Signal alone never authorizes a forward with unsafe command lists");
      const auto retire = std::unique_ptr<void,decltype(&CloseHandle)>(CreateEventW(nullptr,FALSE,FALSE,nullptr),CloseHandle);
      Check(retire != nullptr && SUCCEEDED(start->SetEventOnCompletion(2,retire.get()))
                && WaitForSingleObject(retire.get(),10000)==WAIT_OBJECT_0,"Retire the actual signaled failed forward");
      recycle(gpu.list.Get(),gpu.allocator.Get());
      Check(!submission::DependOnRecorderWrite(consumer.Get(),*damaged_source,damaged.get()),
            "The retired but unhealthy producer does not authorize the consumer");
      submission::TrackUse(gpu.list.Get(),objects.get());
      const auto later_source = submission::ObserveRecording(gpu.list.Get());
      const auto unblock_later = std::unique_ptr<ID3D12Fence, void (*)(ID3D12Fence*)>(
          start.Get(), +[](ID3D12Fence* fence) { fence->Signal(3); });
      Check(SUCCEEDED(gpu.list->Close()) && SUCCEEDED(gpu.queue->Wait(start.Get(),3)),
            "Hold a healthy producer before forcing its consumer Wait to fail");
      gpu.queue->ExecuteCommandLists(1,producer_batch);
      Check(submission::DependOnRecorderWrite(consumer.Get(),*later_source,objects.get()),
            "A real pending producer again publishes its dependency");
      submission::TrackUse(consumer.Get(),damaged.get());
      const auto rejected = submission::ObserveRecording(consumer.Get());
      Check(SUCCEEDED(consumer->Close()),"Close exact consumer before forcing Wait failure");
      submission::recorder_wait_override = +[](ID3D12CommandQueue*,ID3D12Fence*,uint64_t) -> HRESULT {
        return E_FAIL;
      };
      other_queue->ExecuteCommandLists(1,consumer_batch);
      submission::recorder_wait_override = nullptr;
      Check(SUCCEEDED(other_queue->Signal(finish.Get(),2)) && SUCCEEDED(finish->SetEventOnCompletion(2,completion.get()))
                && WaitForSingleObject(completion.get(),10000)==WAIT_OBJECT_0,
            "The unaffected foreign queue still forwards its next work");
      recycle(consumer.Get(),consumer_allocator.Get());
      Check(!submission::DependOnRecorderWrite(consumer.Get(),*rejected,damaged.get()),
            "A consumer rejected after Wait failure never becomes a readable producer");
      Check(SUCCEEDED(start->Signal(3)), "Release the producer after failed consumer Wait");
      Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(),++gpu.serial))
                && SUCCEEDED(gpu.fence->SetEventOnCompletion(gpu.serial,retire.get()))
                && WaitForSingleObject(retire.get(),10000)==WAIT_OBJECT_0,
            "The actual producer still drains after consumer failure");
      recycle(gpu.list.Get(),gpu.allocator.Get());
      std::cout << "PASS native XeSS cross-recording dependency is exact and GPU ordered\n";
    }
    const auto capture = [&](ID3D12GraphicsCommandList* list) {
      auto image = gpu.CreateTextureTransfer(backbuffer.Get());
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = backbuffer.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION target{.pResource = image.readback.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = image.footprint};
      native::Transition(list, backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
      native::Transition(list, backbuffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
      return image;
    };
    {
      auto generated = gpu.Texture();
      auto alpha = gpu.Texture(8,8,DXGI_FORMAT_R8_UNORM);
      auto copied_output = gpu.Texture();
      auto legacy_output = gpu.Texture();
      ComPtr<ID3D12Resource> direct_output;
      Check(native::CreateScratchTexture(gpu.device.Get(),8,8,DXGI_FORMAT_R8G8B8A8_UNORM,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                direct_output.GetAddressOf(),L"native FG test direct colour"),"Create direct output UAV");
      gpu.Write(generated.Get(),181);
      gpu.Write(alpha.Get(),97);
      gpu.Write(legacy_output.Get(),64);
      gpu.Transition(legacy_output.Get(),D3D12_RESOURCE_STATE_COMMON,NATIVE_INPUT_STATE);
      gpu.Transition(generated.Get(),D3D12_RESOURCE_STATE_COMMON,NATIVE_INPUT_STATE);
      gpu.Transition(alpha.Get(),D3D12_RESOURCE_STATE_COMMON,NATIVE_INPUT_STATE);
      const native::NativeFgUiWindow ui{alpha.Get(),{0,0,8,8},true};
      bool copied_directly = false, written_directly = false;
      const native::NativeFgCompositeTarget copied{copied_output.Get(),D3D12_RESOURCE_STATE_COMMON,&copied_directly};
      const native::NativeFgCompositeTarget direct{direct_output.Get(),D3D12_RESOURCE_STATE_UNORDERED_ACCESS,&written_directly};
      for (const auto* output : {&copied,&direct}) {
        Check(native::ComposePresentPreFg(gpu.list.Get(),&parameters,backbuffer.Get(),hudless.Get(),
                  backbuffer->GetDesc(),NATIVE_INPUT_STATE,generated.Get(),&ui,output) == 0,
              "Record exact alpha through scratch and direct SDK output");
      }
      Check(written_directly && !copied_directly,"Only the actual compatible SDK UAV removes the copy");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UIAlpha,alpha.Get());
      Check(native::ComposePresentPreFg(gpu.list.Get(),&parameters,legacy_output.Get(),hudless.Get(),
                legacy_output->GetDesc(),NATIVE_INPUT_STATE,generated.Get(),&ui) == 0,
            "Record the unmodified legacy exact-alpha shader for comparison");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UIAlpha,static_cast<ID3D12Resource*>(nullptr));
      const auto read_color = [&](const native::NativeFgCompositeTarget& target) {
        auto copy = gpu.CreateTextureTransfer(target.image);
        const D3D12_TEXTURE_COPY_LOCATION source{.pResource=target.image,.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        const D3D12_TEXTURE_COPY_LOCATION sink{.pResource=copy.readback.Get(),
            .Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,.PlacedFootprint=copy.footprint};
        native::Transition(gpu.list.Get(),target.image,target.state,D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.list->CopyTextureRegion(&sink,0,0,0,&source,nullptr);
        native::Transition(gpu.list.Get(),target.image,D3D12_RESOURCE_STATE_COPY_SOURCE,target.state);
        return copy;
      };
      auto base_canvas = gpu.Texture();
      auto inside_image = gpu.Texture(3, 2, DXGI_FORMAT_R8G8B8A8_UNORM);
      auto default_canvas = gpu.Texture();
      auto inside_canvas = gpu.Texture();
      gpu.Write(base_canvas.Get(), 64);
      gpu.Write(inside_image.Get(), 181);
      gpu.Write(default_canvas.Get(), 99);
      gpu.Write(inside_canvas.Get(), 99);
      using native::native_game_xefg::OutsideRegion;
      using native::native_game_xefg::OutputOutsideRegion;
      using native::native_game_xefg::Region;
      constexpr Region full{0, 0, 8, 8}, input{2, 3, 3, 2}, shifted{1, 4, 3, 2};
      const auto render_region = [&](ID3D12Resource* output, const Region& window, bool only_inside) {
        if (OutputOutsideRegion(full, input, full, window, only_inside) == OutsideRegion::CopyBase) {
          native::fg_service::CopyColor(gpu.list.Get(), output, D3D12_RESOURCE_STATE_COMMON,
                                       base_canvas.Get(), D3D12_RESOURCE_STATE_COMMON);
        }
        native::fg_service::CopyColor(gpu.list.Get(), output, D3D12_RESOURCE_STATE_COMMON,
                                     inside_image.Get(), D3D12_RESOURCE_STATE_COMMON,
                                     0, 0, window.x, window.y, window.width, window.height);
        return read_color({output, D3D12_RESOURCE_STATE_COMMON});
      };
      auto default_region = render_region(default_canvas.Get(), input, false);
      auto inside_region = render_region(inside_canvas.Get(), shifted, true);
      // Exercise the exact production Frayxel native B/H/A connection,
      // not just the shared recomposition shader in isolation.
      namespace frayxel = native::native_game_frayxel;
      frayxel::Session native_session;
      native_session.device = gpu.device;
      frayxel::Group native_group, regional_group, missing_alpha_group, alias_group;
      native::NativePreFgBindings native_bindings;
      ComPtr<ID3D12Resource> native_output;
      Check(native::CreateScratchTexture(gpu.device.Get(),8,8,DXGI_FORMAT_R8G8B8A8_UNORM,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                native_output.GetAddressOf(),L"Frayxel exact native HUD"), "Create Frayxel native HUD UAV");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UIAlpha, alpha.Get());
      frayxel::PrepareNativeHud(gpu.list.Get(),native_session,native_group,&parameters,native_bindings,
        backbuffer.Get(),native_output.Get(),nullptr,full);
      Check(native_group.hud_separate && native_group.alpha_plane
            && native_group.hud->color[frayxel::HudSlot::CLEAN].Get() == native_group.hud->color[frayxel::HudSlot::ORIGINAL_H].Get(),
          "Frayxel selects real B/H/A and shares the identical unedited H snapshot");
      const auto native_generated = frayxel::ComposeNativeHud(gpu.list.Get(),native_session,native_group,&parameters,
        DXGI_FORMAT_R8G8B8A8_UNORM,full,full,native_output.Get(),1,
        {.image=generated.Get(),.state=NATIVE_INPUT_STATE});
      Check(native_generated.image==native_output.Get() && !native_group.failed,
          "Frayxel's exact native layer writes the actual phase destination");
      frayxel::PrepareNativeHud(gpu.list.Get(),native_session,regional_group,&parameters,native_bindings,
        backbuffer.Get(),native_output.Get(),nullptr,input);
      Check(regional_group.hud_separate && regional_group.hud!=native_group.hud
          && regional_group.hud->color[frayxel::HudSlot::CLEAN]->GetDesc().Width==input.width,
          "A regional native Frayxel group owns a different compact color snapshot");
      gpu.Transition(inside_image.Get(),D3D12_RESOURCE_STATE_COMMON,NATIVE_INPUT_STATE);
      const auto regional_generated = frayxel::ComposeNativeHud(gpu.list.Get(),native_session,regional_group,&parameters,
        DXGI_FORMAT_R8G8B8A8_UNORM,input,shifted,native_output.Get(),2,
        {.image=inside_image.Get(),.state=NATIVE_INPUT_STATE});
      gpu.Transition(inside_image.Get(),NATIVE_INPUT_STATE,D3D12_RESOURCE_STATE_COMMON);
      Check(regional_generated.image && regional_generated.image!=native_output.Get()
          && regional_generated.image->GetDesc().Width==input.width && !regional_group.failed,
          "Frayxel recomposes the regional phase in its compact, separately owned texture");
      auto regional_native_composed = read_color({regional_generated.image,regional_generated.state});
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UIAlpha,static_cast<ID3D12Resource*>(nullptr));
      frayxel::PrepareNativeHud(gpu.list.Get(),native_session,missing_alpha_group,&parameters,native_bindings,
        backbuffer.Get(),native_output.Get(),nullptr,full);
      Check(!missing_alpha_group.hud_separate && !missing_alpha_group.hud,
          "Frayxel leaves genuine B/H without alpha on the baked color path");
      native_group.ObserveHudDomain(true,false);
      regional_group.ObserveHudDomain(true,true);
      missing_alpha_group.ObserveHudDomain(true,true);
      Check(native_group.reset && missing_alpha_group.reset && !regional_group.reset,
          "Frayxel seeds a new history only across real separated/baked domain changes");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UIAlpha,native_output.Get());
      frayxel::PrepareNativeHud(gpu.list.Get(),native_session,alias_group,&parameters,native_bindings,
        backbuffer.Get(),native_output.Get(),nullptr,full);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UIAlpha,static_cast<ID3D12Resource*>(nullptr));
      Check(!alias_group.hud_separate && !alias_group.hud,
          "Frayxel doesn't borrow an alpha plane that aliases the writable output");
      auto native_composed = read_color({native_output.Get(),D3D12_RESOURCE_STATE_UNORDERED_ACCESS});
      auto coupled_clean = gpu.Texture(8, 8, DXGI_FORMAT_R16G16B16A16_UNORM);
      auto coupled_ui = gpu.Texture(8, 8, DXGI_FORMAT_R16G16B16A16_UNORM);
      gpu.Write(coupled_clean.Get(), 181);
      gpu.Write(coupled_ui.Get(), 97);
      gpu.Transition(coupled_clean.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      gpu.Transition(coupled_ui.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, coupled_clean.Get());
      auto invalid_alpha = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UIAlpha, invalid_alpha.Get());
      const auto absent = native::native_game_xefg::GameUiLayer(&parameters, backbuffer->GetDesc(), full);
      Check(!absent.resource && native::native_game_xefg::SelectColourMode(true, true, absent.resource != nullptr, false)
                == native::native_game_xefg::ColourMode::ExtractHud,
            "A two-channel plane cannot hide the SDK's usable B/H pair");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UI, coupled_ui.Get());
      frayxel::Group unrelated_group, coupled_group;
      frayxel::PrepareNativeHud(gpu.list.Get(), native_session, unrelated_group, &parameters, native_bindings,
                               backbuffer.Get(), native_output.Get(), nullptr, full);
      Check(!unrelated_group.hud_separate, "unrelated UNORM16 does not establish a common colour domain");
      native_bindings.inputs[0].original = hudless.Get();
      native_bindings.inputs[0].replacement = coupled_clean.Get();
      frayxel::PrepareNativeHud(gpu.list.Get(), native_session, coupled_group, &parameters, native_bindings,
                               backbuffer.Get(), native_output.Get(), nullptr, full);
      Check(coupled_group.hud_separate && !coupled_group.alpha_plane,
            "Frayxel separates the coupled NR scene and preserves explicit UI alpha");
      const auto& planes = coupled_group.hud->color;
      Check(planes[frayxel::HudSlot::CLEAN]->GetDesc().Format == DXGI_FORMAT_R8G8B8A8_UNORM
                && planes[frayxel::HudSlot::ALPHA]->GetDesc().Format == DXGI_FORMAT_R16G16B16A16_UNORM,
            "only the model scene is repacked to the game's format");
      auto coupled_input = read_color({planes[frayxel::HudSlot::CLEAN].Get(), NATIVE_INPUT_STATE});
      auto original_input = read_color({planes[frayxel::HudSlot::ORIGINAL_H].Get(), NATIVE_INPUT_STATE});
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, hudless.Get());
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UI, static_cast<ID3D12Resource*>(nullptr));
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UIAlpha, static_cast<ID3D12Resource*>(nullptr));
      auto reference = read_color(copied);
      auto optimized = read_color(direct);
      auto legacy = read_color({legacy_output.Get(),NATIVE_INPUT_STATE});
      Check(SUCCEEDED(gpu.list->Close()),"Close direct composition test with independent results");
      execute(gpu.list.Get());
      const auto expected = gpu.ReadTexture(reference);
      Check(gpu.ReadTexture(coupled_input) == std::vector<uint8_t>(256, 181)
                && gpu.ReadTexture(original_input) == std::vector<uint8_t>(256, 96),
            "Frayxel observes edited HUD-less colours and retains the original game scene for UI composition");
      Check(expected == gpu.ReadTexture(optimized) && expected == gpu.ReadTexture(legacy)
                && expected == gpu.ReadTexture(native_composed)
                && expected != std::vector<uint8_t>(256,181),
            "Direct output preserves every pixel of the original exact-alpha composition");
      std::vector<uint8_t> expected_compact(input.width * input.height * 4);
      for (uint32_t y = 0; y < input.height; ++y) {
        std::copy_n(expected.begin() + 4 * ((input.y + y) * 8 + input.x), input.width * 4,
                    expected_compact.begin() + 4 * y * input.width);
      }
      Check(gpu.ReadTexture(regional_native_composed)==expected_compact,
          "Every compact Frayxel native generated pixel uses the real exact game alpha");
      const auto expect_region = [](const Region& roi, uint8_t outside) {
        std::vector<uint8_t> pixels(256, outside);
        for (uint32_t y = roi.y; y < roi.y + roi.height; ++y) {
          for (uint32_t x = roi.x; x < roi.x + roi.width; ++x) {
            std::fill_n(pixels.begin() + 4 * (y * 8 + x), 4, 181);
          }
        }
        return pixels;
      };
      Check(gpu.ReadTexture(default_region) == expect_region(input, 64)
                && gpu.ReadTexture(inside_region) == expect_region(shifted, 99),
            "GPU regional writes fill outside from B or retain all outside pixels by EvalFlags");
      recycle(gpu.list.Get(),gpu.allocator.Get());
      std::cout << "PASS native XeSS and Frayxel direct SDK UAV preserve exact alpha pixel output" << std::endl;
    }
    Check(SUCCEEDED(gpu.list->Close()), "Legacy MFG input seed closes");
    execute(gpu.list.Get());
    recycle(gpu.list.Get(), gpu.allocator.Get());

    unsigned long long frame = 1;
    ID3D12Resource* enhanced = nullptr;
    for (; frame <= 8; ++frame) {
      enhanced = evaluate(gpu.list.Get(), frame, 1);
      if (enhanced != hudless.Get()) break;
      Check(SUCCEEDED(gpu.list->Close()), "Legacy MFG warmup closes");
      execute(gpu.list.Get());
      recycle(gpu.list.Get(), gpu.allocator.Get());
    }
    Check(enhanced != nullptr && enhanced != hudless.Get(), "Legacy first delivery records a mature private color");
    const auto calls = model_calls;
    Check(evaluate(consumer.Get(), frame, 2) == hudless.Get() && model_calls == calls,
          "List B cannot substitute an unsubmitted List A result");
    auto image = capture(consumer.Get());
    Check(SUCCEEDED(consumer->Close()), "Legacy MFG consumer closes before the producer");
    execute(consumer.Get());
    const auto raw = gpu.ReadTexture(image);
    Check(raw == std::vector<uint8_t>(256, 64), "List B submitted first observes and leaves raw RGBA");
    recycle(consumer.Get(), consumer_allocator.Get());

    Check(evaluate(gpu.list.Get(), frame, 2) == enhanced && model_calls == calls,
          "The open producing recording may re-deliver in command order with zero extra Evaluate");
    image = capture(gpu.list.Get());
    Check(SUCCEEDED(gpu.list->Close()), "Legacy MFG producer closes");
    execute(gpu.list.Get());
    const auto edited = gpu.ReadTexture(image);
    Check(edited != raw && edited.size() == raw.size(), "The ordered same-list delivery changes RGB");
    for (size_t alpha = 3; alpha < edited.size(); alpha += 4) {
      Check(edited[alpha] == raw[alpha], "Legacy MFG preserves alpha");
    }
    Check(evaluate(consumer.Get(), frame, 2) == hudless.Get() && model_calls == calls,
          "GPU completion alone cannot authorize re-delivery from a replayable producer");
    recycle(gpu.list.Get(), gpu.allocator.Get());
    Check(evaluate(consumer.Get(), frame, 2) == enhanced && model_calls == calls,
          "A successful first receipt survives Reset and prune and authorizes cross-list re-delivery");
    image = capture(consumer.Get());
    Check(SUCCEEDED(consumer->Close()), "Legacy MFG ordered consumer closes");
    execute(consumer.Get());
    Check(gpu.ReadTexture(image) == edited, "Retired producer gives the same edited RGBA to the separate consumer");
    recycle(consumer.Get(), consumer_allocator.Get());

    ++frame;
    gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Write(backbuffer.Get(), 64);
    gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    Check(evaluate(gpu.list.Get(), frame, 1) != hudless.Get() && model_calls > calls,
          "A genuine subsequent legacy frame still evaluates and delivers NR");
    const auto fault_recording = submission::RecordingIdentity(gpu.list.Get());
    image = capture(gpu.list.Get());
    Check(SUCCEEDED(gpu.list->Close()), "Legacy MFG faulted producer closes");
    execute(gpu.list.Get(), true);
    Check(gpu.ReadTexture(image) == edited, "Losing Signal evidence leaves the first actual edited RGBA observable");
    execute(gpu.list.Get());
    std::vector<submission::RecordingBlocker> blockers;
    submission::InspectRecordedWork([&](uint64_t list, uint64_t generation, const submission::Generation&) {
      return std::pair{list, generation} == fault_recording;
    }, &blockers);
    Check(blockers.size() == 1 && blockers.front().first_submission.state == submission::SubmissionProofState::kSignalFailed
              && blockers.front().submissions.size() == 2
              && blockers.front().submissions.back().state == submission::SubmissionProofState::kComplete,
          "Actual replay completes but cannot repair the first Signal receipt");
    recycle(gpu.list.Get(), gpu.allocator.Get());

    auto producer = std::exchange(gpu.list, consumer);
    gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Write(backbuffer.Get(), 112);
    gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    gpu.list = std::move(producer);
    const auto fault_calls = model_calls;
    Check(evaluate(consumer.Get(), frame, 2) == hudless.Get() && model_calls == fault_calls,
          "Reset and a healthy replay leave first-Signal loss unproven with zero extra Evaluate");
    image = capture(consumer.Get());
    Check(SUCCEEDED(consumer->Close()), "Legacy MFG first-Signal recovery probe closes");
    execute(consumer.Get());
    Check(gpu.ReadTexture(image) == std::vector<uint8_t>(256, 112), "A faulted producer cannot replace current raw RGBA");
    std::cout << "NR_RELEASE_PARITY native-prefg-present-x2 legacy-mfg-ordering"
                 " unsubmitted-consumer-first=raw-rgba,zero-evaluate open-replayable=original-binding"
                 " same-recording=edited-rgba,zero-evaluate retired-producer=edited-rgba,zero-evaluate"
                 " first-signal-loss-after-replay=raw-rgba,zero-evaluate next-base=edited\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL legacy Native MFG ordering: " << error.what() << '\n';
    return 1;
  }
}

}  // namespace native_mfg_ordering_cases
