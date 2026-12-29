/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// The issue report (rc11): "I'm having issues..." in the panel.
//
// Included by dlssnr.hpp INSIDE namespace internal, just before
// DrawHealthIssues, so it sees the support report, the verdict, the health
// ledger and the F5 capture.  It is not a standalone header.
//
// What the player sees, in the panel:
//   1. a description, reproduction steps and compatible category slugs;
//   2. optional capture while the game keeps running, with a progress bar
//      and a timeout - a report never waits forever on a capture: it bundles
//      what exists and states why the capture is missing;
//   3. a review of every file with its size and a checkbox, and the consent
//      statement (which host, that anyone with the link can download it, when
//      it is deleted); [Upload & copy link] [Save zip only] [Cancel];
//   4. optional upload, then explicit GitHub or Discord feedback drafts using the approved scope.
// Nothing leaves the PC without the Upload click.
//
// Threads: the panel only reads and writes the flow's state under
// issue_report::mutex, a leaf lock never taken with runtime_mutex or
// screenshot's state_mutex.  Capture waits, file IO, the zip and the upload
// run on a worker thread that holds a reference on this module and ends
// through FreeLibraryAndExitThread (OpenLogFolderMain's pattern), so an
// addon unload cannot pull the code out from under it.
//
// Every step states one line: NR-REPORT v1 begin|capture|review|attempt|
// outcome ..., one grammar for support to grep.  No line ever carries the
// link's path: that is the secret (report::LinkForLog).
//
// The panel's strings use the existing i18n regions and ui/lang tables,
// and drawn through ui::Tr since v8.5.0-rc10; through rc9 they were English
// in every language.  Slugs and zip entry names on those lines are tagged
// "i18n: skip", and CaptureNote's result codes are comparisons.
//
// RENODX_NR_TEST_REPORT=<reason> (test only) clicks through the flow by
// itself: begin at present 60, continue, and upload from the review step.
// RENODX_NR_TEST_REPORT_URL replaces every host with a loopback URL (any
// other host is refused), and RENODX_NR_TEST_REPORT_TIMEOUT_MS shortens the
// capture timeout.  Unset, which is every shipped session, none of this is
// registered.

#pragma comment(lib, "advapi32.lib")

namespace issue_report {

enum class Step : uint8_t {
  kClosed = 0,
  kDescribe,    // step 1, in the panel
  kCapturing,   // worker: the F5 capture
  kCollecting,  // worker: logs, redaction, report.json
  kReview,      // step 3, in the panel
  kPacking,     // worker: the zip
  kUploading,   // worker: the host
  kOpeningIssue,
  kCleaning,
  kDone,        // step 4, in the panel
  kCompatibility,
};

inline constexpr int64_t kCaptureTimeoutMs = 20'000;
// A log longer than this is sent as its last kTextTailBytes.
inline constexpr size_t kTextTailBytes = 16u << 20;

struct Tick {
  const char* slug;
  const char* label;
};
// i18n: begin - display strings (tools/i18n/ui_strings.py catalog)
inline constexpr Tick kTicks[] = {
    {"flicker",  // i18n: skip
     ui::text::kReportVisual},
    {"colours",  // i18n: skip
     ui::text::kReportColour},
    {"crash",  // i18n: skip
     "Crash or freeze"},
    {"fps",  // i18n: skip
     "Low fps"},
    {"nr_not_working",  // i18n: skip
     "NR not working"},
    {"other",  // i18n: skip
     "Something else"},
    {"native_fg", ui::text::kReportNativeFg},
    {"xefg", ui::text::kReportXefg},
    {"compatibility", ui::text::kReportCompatibility},
};
// i18n: end

struct Item {
  const char* label;
  std::string entry;           // the name inside the zip
  std::filesystem::path file;  // staged (redacted) copy, or the capture's own PNG
  uint64_t bytes = 0;
  bool include = true;
  bool required = false;
  std::string preview;
  bool image = false;
  std::string reviewed_digest;
  std::string review_error;
  report::capture::Metadata evidence{};
};

inline std::mutex mutex;
// Under `mutex`.
inline std::string reason = "button";
inline std::string description;
inline uint32_t ticks = 0;  // one bit per kTicks entry
inline std::string capture_result;
inline std::vector<Item> items;
inline std::string summary;  // valid redacted JSON; send appends left_out structurally
inline ReportDiagnosticsSnapshot diagnostics_snapshot;
inline std::filesystem::path stage;
inline std::filesystem::path zip;
inline uint64_t zip_size=0;
inline std::string zip_digest;
inline std::filesystem::path preview_file;
inline std::string link;  // the secret: the panel and the clipboard only
inline std::string error;
inline std::string host_display;
inline std::string reproduction;
inline std::string public_summary;
inline std::string issue_body;
inline std::string issue_notice;
inline bool upload_consent = false;
inline bool public_link_consent = false;
inline bool public_summary_consent = false;
inline bool share_attachment_selected=true;
inline bool public_scope_confirmed=false;
inline bool public_attachment_consent=false;
inline bool browser_attempted=false,browser_opened=false;
inline bool clipboard_attempted=false,clipboard_copied=false;
inline bool explorer_attempted=false,explorer_opened=false,attachment_changed=false;
inline bool link_copied = false;
inline bool capture_requested = false;
inline bool feature_request = false;
inline bool force_issue_fallback = false;
inline report::issue::Destination destination = report::issue::Destination::GITHUB;
inline bool copy_only = false;
inline bool public_choice_expanded = false;
inline bool review_changed = false;
inline bool share_link_selected = true;
inline bool share_summary_selected = true;
inline bool copy_link_only = false;
inline report::Redaction review_redaction;
inline std::string report_game;
inline std::atomic_bool worker_active{false};
inline std::string authorized_host_setting;
inline std::string host_setting = report::kDefaultHosts;  // NRReportHost

inline std::atomic<Step> step{Step::kClosed};
inline std::atomic_bool cancel{false};
inline std::atomic_bool skip_capture{false};
inline std::atomic_bool upload{false};
inline std::atomic_int64_t capture_started_ns{0};
inline report::UploadProgress progress;

// The panel's own copy while the player types; present thread only.
inline char typed[256] = {};
inline char typed_steps[2048] = {};
inline bool typed_capture = false;
inline bool typed_feature = false;
inline uint32_t typed_ticks = 0;

// Test only; set at attach, then read-only.
inline std::string test_reason;
inline std::wstring test_url;
inline int64_t test_timeout_ms = 0;
inline uint32_t test_stall_from = 0;

}  // namespace issue_report

// Opens the report's first step, as if the player had pressed "I'm having
// issues...".  reason_slug names what asked: "button", a health ledger row's
// slug, "test".  Safe from any thread (the flow's leaf lock only); false
// while a report is already under way, which the panel then shows.
inline bool BeginIssueReport(const char* reason_slug) {
  using issue_report::Step;
  if (issue_report::worker_active.load()) return false;
  Step expected = Step::kClosed;
  if (!issue_report::step.compare_exchange_strong(expected, Step::kDescribe)) {
    expected = Step::kDone;
    if (!issue_report::step.compare_exchange_strong(expected, Step::kDescribe)) return false;
  }
  issue_report::cancel = false;
  issue_report::skip_capture = false;
  issue_report::upload = false;
  std::string reason = reason_slug != nullptr && reason_slug[0] != '\0' ? reason_slug : "button";
  {
    std::lock_guard lock(issue_report::mutex);
    issue_report::reason = reason;
    issue_report::items.clear();
    issue_report::capture_result.clear();
    issue_report::link.clear();
    issue_report::error.clear();
    issue_report::zip.clear();
    issue_report::zip_size=0;
    issue_report::zip_digest.clear();
    issue_report::share_attachment_selected=true;
    issue_report::public_scope_confirmed=false;
    issue_report::public_attachment_consent=false;
    issue_report::browser_attempted=issue_report::browser_opened=false;
    issue_report::clipboard_attempted=issue_report::clipboard_copied=false;
    issue_report::explorer_attempted=issue_report::explorer_opened=issue_report::attachment_changed=false;
    issue_report::stage.clear();
    issue_report::summary.clear();
    issue_report::diagnostics_snapshot = {};
    issue_report::public_summary.clear();
    issue_report::issue_body.clear();
    issue_report::issue_notice.clear();
    issue_report::description.clear();
    issue_report::reproduction.clear();
    issue_report::upload_consent = false;
    issue_report::public_link_consent = false;
    issue_report::public_summary_consent = false;
    issue_report::destination = report::issue::Destination::GITHUB;
    issue_report::force_issue_fallback = false;
    issue_report::copy_only = false;
    issue_report::public_choice_expanded = false;
    issue_report::review_changed = false;
    issue_report::share_link_selected = true;
    issue_report::share_summary_selected = true;
    issue_report::copy_link_only = false;
    issue_report::review_redaction = {};
    issue_report::report_game.clear();
    issue_report::authorized_host_setting.clear();
    issue_report::link_copied = false;
    issue_report::capture_requested = false;
    issue_report::feature_request = false;
    issue_report::typed_capture = false;
    issue_report::typed_feature = false;
  }
  Log(reshade::log::level::info, "NR-REPORT v1 begin reason=" + reason);
  return true;
}

// Only the saved attachment is selected in Explorer, never sent to either
// platform by the plugin. Tests may replace this single local OS boundary.
inline bool OpenReportAttachmentLocation(const std::filesystem::path& zip) {
  if(zip.empty()) return false;
  const HRESULT com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
  const std::wstring select=L"/select,\"" + zip.wstring() + L"\"";
  const bool opened=reinterpret_cast<INT_PTR>(
      ShellExecuteW(nullptr,L"open",L"explorer.exe",select.c_str(),nullptr,SW_SHOWNORMAL))>32;
  if(SUCCEEDED(com)) CoUninitialize();
  return opened;
}
namespace issue_report {
inline bool (*select_zip)(const std::filesystem::path&)=OpenReportAttachmentLocation;
}
inline bool ShowReportZip() {
  std::filesystem::path zip;
  {
    std::lock_guard lock(issue_report::mutex);
    zip=issue_report::zip;
  }
  if(zip.empty() || (!issue_report::test_reason.empty()&&issue_report::select_zip==OpenReportAttachmentLocation)) return false;
  std::error_code error;
  const bool exists=std::filesystem::is_regular_file(zip,error);
  const bool opened=exists && issue_report::select_zip(zip);
  std::lock_guard lock(issue_report::mutex);
  issue_report::explorer_attempted=true;
  issue_report::explorer_opened=opened;
  return opened;
}
inline DWORD WINAPI ShowReportZipMain(void* module) {
  ShowReportZip();
  issue_report::worker_active=false;
  FreeLibraryAndExitThread(static_cast<HMODULE>(module),0);
}
inline void SetReportPublicScope(bool confirmed) {
  std::lock_guard lock(issue_report::mutex);
  issue_report::public_scope_confirmed=confirmed;
  issue_report::public_summary_consent=confirmed&&issue_report::share_summary_selected;
  issue_report::public_attachment_consent=confirmed&&issue_report::share_attachment_selected&&!issue_report::zip.empty();
  issue_report::issue_body.clear();
}

inline bool CopyReportText(std::string_view text) {
  const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                        static_cast<int>(text.size()), nullptr, 0);
  if (length <= 0) return false;
  const HWND owner = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0,
                                     HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (owner == nullptr) return false;
  if (!OpenClipboard(owner)) { DestroyWindow(owner); return false; }
  bool copied = false;
  if (HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (static_cast<size_t>(length) + 1) * sizeof(wchar_t))) {
    if (auto* wide = static_cast<wchar_t*>(GlobalLock(memory))) {
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), wide, length);
      wide[length] = L'\0';
      GlobalUnlock(memory);
      if (EmptyClipboard()) copied = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
    }
    if (!copied) GlobalFree(memory);
  }
  CloseClipboard();
  DestroyWindow(owner);
  return copied;
}

namespace issue_report {
// Only the test fixture substitutes these OS boundaries; default calls remain on the worker.
inline bool (*copy_draft)(std::string_view) = CopyReportText;
inline decltype(&ShellExecuteW) open_browser = ShellExecuteW;
}  // namespace issue_report

inline std::string FormatBytes(uint64_t bytes) {
  char text[32];
  if (bytes >= (1ull << 20)) {
    std::snprintf(text, sizeof(text), "%.1f MB", static_cast<double>(bytes) / (1 << 20));
  } else {
    std::snprintf(text, sizeof(text), "%.0f KB",
                  std::ceil(static_cast<double>(bytes) / 1024.0));
  }
  return text;
}

inline nlohmann::json SelectedReportCardJson(const ReportDiagnosticsSnapshot& snapshot) {
  const auto card = ui::ComputeStatusCard(snapshot.card);
  return {{"id", ui::CardSlug(card.id)}, {"tone", ui::CardToneName(card.tone)}, {"basis", ReportCardBasis(snapshot.output.selected)}, {"present_before_fg", card.present_before_fg}};
}

inline void AppendSelectedReportDiagnostics(nlohmann::json& diagnostics, const ReportOutputObservation& output) {
  diagnostics["selected_output"] = output.selected ? "frozen_at_collection_request" : "unknown";
  auto& colour = diagnostics["colour"];
  colour["effective_basis"] = "selected_output_observation_unavailable";
  colour["sdr_policy_eligible"] = nullptr;
  colour["hdr_active"] = nullptr;
  colour["effective_domain"] = nullptr;
  colour["effective_status"] = "unavailable";

  nlohmann::json groups = nlohmann::json::array();
  for (uint32_t i = 0; i < output.plan.group_count; ++i) {
    const auto& timing = output.timings[i];
    nlohmann::json group = {{"stage", stage_plan::Name(timing.group.stage)}, {"pass_begin", timing.group.begin + 1}, {"pass_count", timing.group.count}, {"status", timing.sequence != 0 ? "collected" : "unavailable"}};
    if (timing.sequence != 0) {
      group["sample_sequence"] = timing.sequence;
      group["total_us"] = timing.total_us;
      auto& passes = group["passes"] = nlohmann::json::array();
      for (uint32_t pass = 0; pass < timing.group.count; ++pass) {
        const auto& sample = timing.passes[pass];
        passes.push_back({{"pass", sample.id + 1}, {"total_us", sample.total_us}, {"evaluate_us", sample.eval_us},
            {"resolved_creation_model",sample.model},{"state",gpu_timers::StateText(sample.state)}});
      }
    }
    groups.push_back(std::move(group));
  }
  const bool single_measured_group = output.plan.group_count == 1 && output.timings[0].sequence != 0;
  const bool measured_groups = std::ranges::any_of(output.timings, [](const auto& timing) { return timing.sequence != 0; });
  diagnostics["performance"] = {{"gpu_chain_ms", {{"status", single_measured_group ? "collected" : measured_groups ? "per_stage_only"
                                                                                                                   : "unavailable"},
                                                  {"value", single_measured_group ? nlohmann::json(output.timings[0].total_us / 1000.0) : nlohmann::json(nullptr)},
                                                  {"basis", "selected_output_single_gpu_submission_not_whole_game_gpu_time"}}},
                                {"gpu_groups_us", std::move(groups)},
                                {"displayed_fps", {{"status", output.fps_available ? output.fps_source == output_framerate::Source::PRESENT ? "application_present_estimate" : "estimated" : "unavailable"}, {"value", output.fps_available ? nlohmann::json(output.fps) : nlohmann::json(nullptr)}, {"basis", output.fps_available ? output_framerate::SourceText(output.fps_source) : output_framerate::ReasonText(output.fps_reason)}, {"comparable", output.fps_comparable}}},
                                {"counters", "cumulative_session_counts_not_rates"}};
}

struct ReportAdapterResolution {
  bool resolved = false;
  std::string gpu;
  std::string driver;
  uint32_t vendor_id = 0;
  uint32_t device_id = 0;
  bool software = false;
};

// Resolve the adapter the selected runtime device uses, by its adapter LUID.
// Never falls back to the first enumerated hardware adapter: on a mixed-GPU
// machine that is often the adapter the game does not render on.
inline ReportAdapterResolution ResolveReportAdapter(const LUID& luid) {
  ReportAdapterResolution result;
  if ((luid.LowPart == 0 && luid.HighPart == 0)
      || !renodx::utils::directx::Initialize()
      || renodx::utils::directx::pCreateDXGIFactory1 == nullptr) return result;
  IDXGIFactory4* factory = nullptr;
  if (FAILED(renodx::utils::directx::pCreateDXGIFactory1(IID_PPV_ARGS(&factory))) || factory == nullptr) {
    return result;
  }
  IDXGIAdapter1* adapter = nullptr;
  if (SUCCEEDED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter))) && adapter != nullptr) {
    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(adapter->GetDesc1(&desc))
        && desc.AdapterLuid.LowPart == luid.LowPart && desc.AdapterLuid.HighPart == luid.HighPart) {
      result.resolved = true;
      result.gpu = report::Utf8(desc.Description);
      result.vendor_id = desc.VendorId;
      result.device_id = desc.DeviceId;
      result.software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
      LARGE_INTEGER umd{};
      if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
        char text[64];
        const auto high = static_cast<uint32_t>(umd.HighPart);
        const auto low = static_cast<uint32_t>(umd.LowPart);
        // NVIDIA's public number is the last five digits: 32.0.15.8129 is 581.29.
        if (desc.VendorId == 0x10DE) {
          const uint32_t nvidia = (HIWORD(low) % 10) * 10000 + LOWORD(low);
          std::snprintf(text, sizeof(text), "%u.%02u (%u.%u.%u.%u)", nvidia / 100, nvidia % 100,
                        HIWORD(high), LOWORD(high), HIWORD(low), LOWORD(low));
        } else {
          std::snprintf(text, sizeof(text), "%u.%u.%u.%u", HIWORD(high), LOWORD(high),
                        HIWORD(low), LOWORD(low));
        }
        result.driver = text;
      }
    }
    adapter->Release();
  }
  factory->Release();
  return result;
}

// The worker's first job: the F5 capture, then everything the review lists.
// Worker-side only. Capture stages already-redacted text; an image is an
// explicitly selected existing capture. The digest binds the exact preview
// to subsequent final export, not a new collection/admission requirement.
inline void SealReportReview(std::vector<issue_report::Item>* items) {
  for (auto& item : *items) {
    item.required = false;
    if (item.file.empty()) {
      item.include = false;
      continue;
    }
    item.reviewed_digest = report::FileDigestHex(item.file, BCRYPT_SHA256_ALGORITHM);
    if (item.reviewed_digest.empty()) {
      item.include = false;
      item.review_error = "Attachment unavailable";
    }
  }
}

// The lock denies writes and replacements while the exact bytes are checked
// and read. Never export bytes from a second unlocked lookup of the preview.
struct ReportReadLock {
  HANDLE handle = INVALID_HANDLE_VALUE;
  explicit ReportReadLock(const std::filesystem::path& path)
      : handle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr)) {}
  ~ReportReadLock() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
  ReportReadLock(const ReportReadLock&) = delete;
  ReportReadLock& operator=(const ReportReadLock&) = delete;
};

inline bool ReadReportText(const issue_report::Item& item, std::string* text,const report::Redaction& redaction) {
  std::ifstream source(item.file, std::ios::binary | std::ios::ate);
  if (!source || source.tellg() < 0 || source.tellg() > static_cast<std::streamoff>((std::max<uint64_t>)(issue_report::kTextTailBytes + 1024, item.bytes))) return false;
  const auto size = static_cast<size_t>(source.tellg());
  std::string bytes(size, '\0');
  source.seekg(0);
  source.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  if (source.gcount() != static_cast<std::streamsize>(bytes.size())) return false;
  if (std::filesystem::path(item.entry).extension() == ".json") {
    return report::RedactJson(bytes, redaction, text);
  }
  *text = report::RedactText(bytes, redaction);
  return true;
}

// A changed file is not silently included under a previous upload decision.
// Only the affected preview is refreshed; all other staged data is retained.
inline void RefreshReportReviewItem(issue_report::Item* item, const std::filesystem::path& stage, size_t index,
                                    std::string_view digest, std::string* summary,const report::Redaction& redaction) {
  item->review_error.clear();
  if (digest.empty()) {
    item->include = false;
    item->reviewed_digest.clear();
    item->preview.clear();
    item->review_error = "Attachment unavailable";
    return;
  }
  if (item->image) {
    std::error_code error;
    item->bytes = std::filesystem::file_size(item->file, error);
    item->reviewed_digest = digest;
    item->include = false;
    item->review_error = "Image changed; preview and select it again.";
    if (error) item->reviewed_digest.clear();
    return;
  }
  std::string text;
  if (!ReadReportText(*item, &text,redaction)) {
    item->include = false;
    item->reviewed_digest.clear();
    item->preview.clear();
    item->review_error = "Attachment could not be sanitized";
    return;
  }
  // Keep the original changed stage file private; expose only a newly
  // sanitized preview. This never changes the captured game's own files.
  std::filesystem::path file = stage / ("review-" + std::to_string(index) + "-" + std::to_string(GetTickCount64()) + ".txt");
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  out.close();
  if (!out.good()) {
    item->include = false;
    item->reviewed_digest.clear();
    item->review_error = "Attachment unavailable";
    return;
  }
  item->file = std::move(file);
  item->bytes = text.size();
  item->preview = text.substr(0, 65536);
  item->reviewed_digest = report::FileDigestHex(item->file, BCRYPT_SHA256_ALGORITHM);
  if (item->reviewed_digest.empty()) {
    item->include = false;
    item->review_error = "Attachment unavailable";
  }
  if (item->entry == "report.json") *summary = std::move(text);
}

inline void RunReportCaptureJob() {
  using issue_report::Step;
  ReportDiagnosticsSnapshot snapshot;
  {
    std::lock_guard lock(issue_report::mutex);
    snapshot = issue_report::diagnostics_snapshot;
  }
  std::filesystem::path base = renodx::utils::path::GetReShadeBasePath();
  if (base.empty()) base = AddonDirectory();
  const auto request = report::capture::ResolveRequest(snapshot.source_identity, snapshot.carrier, base,
                                          std::filesystem::path(lastgasp::crash_log_path));
  Log(reshade::log::level::info, request.log_marker);
  const int64_t started_ns = SteadyNowNs();
  issue_report::capture_started_ns = started_ns;
  screenshot::internal::FinishedCapture capture;
  std::string result = "skipped";
  if (issue_report::capture_requested) {
    const uint64_t armed_at = screenshot::internal::capture_serial.load();
    screenshot::RequestCapture();
    const int64_t timeout_ms = issue_report::test_timeout_ms > 0 ? issue_report::test_timeout_ms
                                                                  : issue_report::kCaptureTimeoutMs;
    result.clear();
    while (result.empty()) {
      const bool prepared = screenshot::internal::capture_serial.load() != armed_at;
      if (screenshot::internal::finished_serial.load(std::memory_order_acquire) > armed_at) {
        std::lock_guard lock(screenshot::internal::finished_mutex);
        capture = screenshot::internal::finished;
        result = capture.outcome;
      } else if (issue_report::cancel || issue_report::skip_capture) {
        if (!prepared) screenshot::Disarm();
        result = issue_report::cancel ? "cancelled" : "skipped";
      } else if (!prepared && !screenshot::IsArmed()) {
        result = "no_nr_frame";  // the arm ran out: no NR evaluation for ~10 s
      } else if (SteadyNowNs() - started_ns >= timeout_ms * 1'000'000) {
        if (!prepared) screenshot::Disarm();
        result = prepared ? "timeout" : "no_nr_frame";
      } else {
        Sleep(50);
      }
    }
  }
  const int64_t capture_ms = (SteadyNowNs() - started_ns) / 1'000'000;
  Log(reshade::log::level::info,
      "NR-REPORT v1 capture result=" + result + " ms=" + std::to_string(capture_ms)
          + " serial=" + std::to_string(capture.serial));
  if (issue_report::cancel) {
    const auto redaction=report::capture::RequestRedaction(request);
    {
      std::lock_guard lock(issue_report::mutex);
      issue_report::review_redaction=redaction;
      issue_report::report_game=report::RedactText(report::capture::GameName(request),redaction);
      issue_report::description=report::RedactText(issue_report::description,redaction);
      issue_report::reproduction=report::RedactText(issue_report::reproduction,redaction);
    }
    issue_report::step = Step::kDone;
    Log(reshade::log::level::info, "NR-REPORT v1 outcome=cancelled step=capture");
    return;
  }
  issue_report::step = Step::kCollecting;

  // Everything below is file IO into <ReShade folder>\DLSS5 Reports.
  const report::Redaction redaction = report::capture::RequestRedaction(request);
  auto collected = report::capture::Collect(request);
  snapshot.report_game=report::capture::GameName(request);
  if (snapshot.report_game=="unknown" && !collected.source_game.empty()) {
    snapshot.report_game=collected.source_game;
  }
  report::capture::AppendStoredConfig(&snapshot.effective_config,collected,snapshot.carrier);
  SYSTEMTIME now{};
  GetLocalTime(&now);
  char stamp[32];
  std::snprintf(stamp, sizeof(stamp), "%04u%02u%02u-%02u%02u%02u", now.wYear, now.wMonth,
                now.wDay, now.wHour, now.wMinute, now.wSecond);
  const std::filesystem::path stage = base / L"DLSS5 Reports" / L".cache"
      / (std::string("report-") + stamp + "-" + std::to_string(GetCurrentProcessId())
         + "-" + std::to_string(GetTickCount64()));
  std::error_code ignored;
  std::filesystem::create_directories(stage);
  {
    std::lock_guard lock(issue_report::mutex);
    issue_report::stage = stage;
  }

  std::vector<issue_report::Item> items;
  const auto add_evidence = [&](report::capture::Evidence evidence) {
    issue_report::Item item{.label=evidence.label,.entry=std::move(evidence.entry),
                            .evidence=std::move(evidence.meta)};
    if (item.evidence.availability=="available") {
      std::string sanitized;
      if (evidence.json) {
        if (!report::RedactJson(evidence.text,redaction,&sanitized)) {
          item.review_error="Attachment could not be sanitized";
        }
      } else {
        sanitized=report::RedactText(evidence.text,redaction);
      }
      if (item.review_error.empty()) {
        const auto file=stage/std::filesystem::path(item.entry);
        std::error_code error;
        std::filesystem::create_directories(file.parent_path(),error);
        std::ofstream out(file,std::ios::binary|std::ios::trunc);
        out.write(sanitized.data(),static_cast<std::streamsize>(sanitized.size()));
        out.close();
        if (out.good()&&!error) {
          item.file=file;
          item.bytes=sanitized.size();
          item.preview=sanitized.substr(0,65536);
        } else {
          item.review_error="Attachment unavailable";
        }
      }
    }
    if(item.file.empty())item.include=false;
    items.push_back(std::move(item));
  };
  const auto owner = snapshot.carrier ? "carrier" : "game";
  const std::string support = BuildSupportReport(snapshot);
  add_evidence({.label="Support report",.entry="support-report.txt",.text=support,
    .meta={.owner=owner,.availability="available",.session="current_session_confirmed",
        .original_bytes=support.size(),.captured_filetime=report::capture::Now()}});
  const auto effective=snapshot.effective_config.dump(2,' ',false,nlohmann::json::error_handler_t::replace);
  add_evidence({.label="Effective Nexus settings",.entry="nexus-effective-config.json",.text=effective,
    .meta={.owner=owner,.availability="available",.session="current_config_owner",
        .original_bytes=effective.size(),.captured_filetime=snapshot.effective_config.value("captured_filetime_utc",uint64_t(0))},.json=true});
  for (auto& evidence:collected.items) {
    add_evidence(std::move(evidence));
  }
  // i18n: begin - the review step's file labels, drawn through ui::Tr
  // The capture's PNG when it wrote one, else its JPEG; the entry keeps the
  // extension (ours: .png or .jpg, ASCII).
  const auto add_image = [&](const char* label, const char* entry, const std::filesystem::path& file) {
    const uint64_t bytes = file.empty() ? 0 : std::filesystem::file_size(file, ignored);
    if (!file.empty() && !ignored) {
      items.push_back({label, entry + file.extension().string(), file, bytes, false, false, {}, true});
    }
    ignored.clear();
  };
  add_image(capture.model_diagnostic ? "Model output diagnostic" : "Screenshot, NR on",
            capture.model_diagnostic ? "capture/MODEL_OUTPUT" : "capture/NR_ON",  // i18n: skip
            capture.post_image);
  add_image(capture.model_diagnostic ? "Model input diagnostic" : "Screenshot, NR off",
            capture.model_diagnostic ? "capture/MODEL_INPUT" : "capture/NR_OFF",  // i18n: skip
            capture.pre_image);
  if (!capture.meta.empty()) {
    auto meta=report::capture::ReadText(capture.meta);
    meta.meta.owner=owner;
    meta.meta.session="current_session_confirmed";
    add_evidence({.label="Capture details",.entry="capture/capture.meta.txt",
                   .text=std::move(meta.text),.meta=std::move(meta.meta)});  // i18n: skip
  }
  // i18n: end

  // report.json: what support needs first, as data.  Closed by the send
  // job, which appends what the player left out.
  const auto& inputs = snapshot.card;
  const auto& verdict = inputs.verdict;

  std::string json = "{\n  \"schema\": \"renodx-dlss5-report/1\"";
  const auto field = [&json](const char* key, const std::string& value) {
    json += ",\n  " + report::JsonString(key) + ": " + value;
  };
  std::string ticks = "[";
  std::string description;
  {
    std::lock_guard lock(issue_report::mutex);
    field("reason", report::JsonString(issue_report::reason));
    description = issue_report::description;
    field("reproduction", report::JsonString(issue_report::reproduction));
    for (size_t i = 0; i < std::size(issue_report::kTicks); ++i) {
      if ((issue_report::ticks >> i) & 1u) {
        ticks += (ticks.size() > 1 ? ", " : "") + report::JsonString(issue_report::kTicks[i].slug);
      }
    }
  }
  field("description", report::JsonString(report::RedactText(description, redaction)));
  field("ticks", ticks + "]");
  wchar_t addon_path[MAX_PATH * 4] = {};
  GetModuleFileNameW(addon_module, addon_path, static_cast<DWORD>(std::size(addon_path)));
  field("brand", report::JsonString(NR_NEXUS_NAME));
  field("addon", "{\"version\": " + report::JsonString(kAddonVersion) + ", \"build\": "
                     + report::JsonString(__DATE__ " " __TIME__) + ", \"md5\": "
                     + report::JsonString(report::FileDigestHex(addon_path, BCRYPT_MD5_ALGORITHM))
                     + "}");
  const std::string source_api = snapshot.carrier ? collected.source_api : (verdict.api ? verdict.api : "unknown");
  field("game", nlohmann::json{{"exe",snapshot.report_game},
      {"api",source_api.empty()?"unknown":source_api},
      {"output_api",verdict.api},{"output_owner",owner},{"path",verdict.path},
      {"source_bits",request.game.bits? nlohmann::json(request.game.bits):nlohmann::json(nullptr)},
      {"source_generation",snapshot.source_identity? nlohmann::json(snapshot.source_identity->generation):nlohmann::json(nullptr)}}.dump());
  // Frame totals are not an observation of the selected output.
  field("verdict", "{\"state\": " + report::JsonString(NrStateName(verdict.state))
                       + ", \"stage\": " + report::JsonString(verdict.StageName())
                       + ", \"reason\": " + report::JsonString(verdict.ReasonName())
                       + ", \"injected\": null, \"eligible\": null}");
  field("card", SelectedReportCardJson(snapshot).dump());
  // The health ledger's active rows, log-tone ones included: the panel
  // hides those, support wants them.
  std::string ledger = "[";
  const uint64_t mask = health_active_mask.load(std::memory_order_relaxed);
  for (size_t i = 0; i < health::kRowCount; ++i) {
    if (((mask >> i) & 1u) == 0) continue;
    const health::Row& row = health::kRows[i];
    char value[64];
    std::snprintf(value, sizeof(value), "%.6g",
                  health_row_values[i].load(std::memory_order_relaxed) * row.measure_scale);
    ledger += std::string(ledger.size() > 1 ? ", " : "") + "{\"slug\": " + report::JsonString(row.slug)
              + ", \"tone\": " + report::JsonString(health::ToneName(row.tone))
              + ", \"value\": " + value + "}";
  }
  field("ledger", ledger + "]");
  // The support report's settings/counters lines as objects, its telemetry
  // line as text.
  for (const char* key : {"settings", "counters", "telemetry"}) {
    const std::string prefix = std::string(key) + ": ";
    const size_t at = support.find("\n" + prefix);
    if (at == std::string::npos) continue;
    const size_t begin = at + 1 + prefix.size();
    const std::string line = support.substr(begin, support.find('\n', begin) - begin);
    if (std::strcmp(key, "telemetry") == 0) {
      field(key, report::JsonString(line));
      continue;
    }
    std::string object = "{";
    for (size_t token = 0; token < line.size();) {
      const size_t end = (std::min)(line.find(' ', token), line.size());
      const std::string pair = line.substr(token, end - token);
      const size_t equals = pair.find('=');
      if (equals != std::string::npos) {
        object += (object.size() > 1 ? ", " : "") + report::JsonString(pair.substr(0, equals))
                  + ": " + report::JsonString(pair.substr(equals + 1));
      }
      token = end + 1;
    }
    field(key, object + "}");
  }
  // The machine: the adapter of the runtime device the report was requested
  // from, resolved by its adapter LUID. Do not infer it from the first
  // enumerated hardware adapter on a mixed-GPU machine.
  std::string gpu;
  std::string driver;
  std::string gpu_source = "unavailable_no_selected_runtime_device_adapter_luid";
  ReportAdapterResolution resolved_adapter;
  if (snapshot.render_adapter.available) {
    resolved_adapter = ResolveReportAdapter(snapshot.render_adapter.luid);
    if (resolved_adapter.resolved) {
      gpu = resolved_adapter.gpu;
      driver = resolved_adapter.driver;
      gpu_source = "selected_runtime_device_adapter_luid";
    } else {
      gpu_source = "unavailable_selected_runtime_device_adapter_luid_not_resolved";
    }
  }
  std::string os;
  using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
  if (const auto get_version = reinterpret_cast<RtlGetVersionFn>(
          GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))) {
    OSVERSIONINFOW version{sizeof(version)};
    DWORD revision = 0;
    DWORD revision_bytes = sizeof(revision);
    const bool revision_known = RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR",
                 RRF_RT_REG_DWORD, nullptr, &revision, &revision_bytes) == ERROR_SUCCESS;
    if (get_version(&version) == 0) {
      os = std::to_string(version.dwMajorVersion) + "." + std::to_string(version.dwMinorVersion)
           + "." + std::to_string(version.dwBuildNumber) + (revision_known ? "." + std::to_string(revision) : "");
    }
  }
  const std::string& reshade_version=collected.output_version;
  field("system", nlohmann::json{{"gpu",gpu},{"driver",driver},{"os",os},
          {"reshade",reshade_version},{"reshade_source",collected.source_version}}.dump());
  const auto& loader = NgxLoaderView();
  field("nr_runtime", "{\"sha256\": " + report::JsonString(loader.nr_sha256)
                          + ", \"reference_match\": "
                          + (loader.nr_sha256 == kExpectedNrSha256 ? "true" : "false")
                          + ", \"file_version\": "
                          + report::JsonString(loader.nr_requirements.file_version) + "}");
  field("capture", "{\"result\": " + report::JsonString(result) + ", \"ms\": "
                       + std::to_string(capture_ms) + ", \"comparison\": "
                       + report::JsonString(result != "written" ? "none"
                             : capture.model_diagnostic ? "model-pass-input-output"
                                                        : "final-present-same-frame")
                       + "}");

  nlohmann::json diagnostics;
  diagnostics["extension_version"] = 2;
  diagnostics["availability"] = {{"gpu", gpu.empty() ? "unavailable" : "collected"},
      {"driver", driver.empty() ? "unavailable" : "collected"}, {"os", os.empty() ? "unavailable" : "collected"},
      {"reshade", reshade_version.empty() ? "unavailable" : "collected"}};
  diagnostics["gpu_source"] = gpu_source;
  {
    nlohmann::json render_adapter = {
        {"basis", "selected_runtime_device_adapter_luid"},
        {"status", "unavailable"},
        {"luid", nullptr},
        {"vendor_id", nullptr},
    };
    if (snapshot.render_adapter.available) {
      char luid_text[24];
      std::snprintf(luid_text, sizeof(luid_text), "%08lX:%08lX",
                    static_cast<unsigned long>(static_cast<uint32_t>(snapshot.render_adapter.luid.HighPart)),
                    static_cast<unsigned long>(snapshot.render_adapter.luid.LowPart));
      render_adapter["luid"] = luid_text;
      if (resolved_adapter.resolved) {
        render_adapter["status"] = "collected";
        render_adapter["vendor_id"] = resolved_adapter.vendor_id;
        render_adapter["device_id"] = resolved_adapter.device_id;
        render_adapter["software"] = resolved_adapter.software;
      } else {
        render_adapter["status"] = "unavailable_not_resolved";
        if (snapshot.render_adapter.vendor_id != 0) {
          render_adapter["vendor_id"] = snapshot.render_adapter.vendor_id;
        }
      }
    }
    diagnostics["render_adapter"] = std::move(render_adapter);
  }
  diagnostics["snapshot"] = "selected_output_frozen_at_request_process_counters_independent_not_a_frame_capture";
  diagnostics["card_basis"] = ReportCardBasis(snapshot.output.selected);
  diagnostics["nr"] = {{"status", NrStateName(verdict.state)}, {"hook", verdict.path}, {"sizes_basis", "selected_complete_gpu_group_or_unknown"}, {"passes", snapshot.output.plan.pass_count}, {"input_width", inputs.input_width}, {"input_height", inputs.input_height}, {"output_width", inputs.output_width}, {"output_height", inputs.output_height}, {"resource_details", "unavailable_not_traced"}};
  diagnostics["process_status"] = {{"basis", "session_diagnostics_not_selected_output"},
                                   {"card", ui::CardSlug(ui::ComputeStatusCard(snapshot.session).id)},
                                   {"state", NrStateName(snapshot.session.verdict.state)},
                                   {"hook", snapshot.session.verdict.path},
                                   {"injected", snapshot.session.verdict.injected},
                                   {"eligible", snapshot.session.verdict.eligible}};
  {
    std::unique_lock lock(runtime_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
      diagnostics["nr"]["resource_details"] = {{"status", "collected"},
                                               {"live_worksets", worksets.size()},
                                               {"retired_worksets", retired_final_resources.size()},
                                               {"basis", "process_metadata_only_no_GPU_reads"}};
    } else {
      diagnostics["nr"]["resource_details"] = {{"status", "unavailable_busy"}};
    }
  }
  const bool native_observed = native_fg_options_generation.load() != 0 || native_fg_submitted_frames.load() != 0;
  diagnostics["native_fg"] = {{"status", "collected_public_state"}, {"owns_stream", native_fg_owns.load()},
      {"declared_off", native_fg_public_off.load()}, {"result_code", static_cast<int>(native_fg_result.load())},
      {"submitted_frames", native_fg_submitted_frames.load()},
      {"mfg_multiplier", {{"status", "unavailable_not_measured"}}}};
  if (!native_observed) {
    diagnostics["native_fg"] = {{"status", "unavailable_not_observed"}};
  }
  diagnostics["xefg"] = {{"status", "collected_public_state"}, {"owns_stream", fg::xefg::OwnsStream()},
      {"submitted_frames", fg::xefg::SubmittedFrames()}};
  {
    std::shared_lock lock(fg::xefg::internal::state.mutex);
    nlohmann::json contexts = nlohmann::json::array();
    for (const auto& [handle, context] : fg::xefg::internal::state.contexts) {
      contexts.push_back({{"enabled", context->enabled}, {"ui_composition", context->ui_composition},
          {"application_frames_in_current_interval", context->interval_presents},
          {"sdk_displayed_frames_in_current_interval", context->interval_displayed},
          {"sdk_status_samples_in_current_interval", context->interval_status_samples}});
    }
    diagnostics["xefg"]["contexts"] = std::move(contexts);
    if (fg::xefg::internal::state.contexts.empty()) {
      diagnostics["xefg"]["status"] = "unavailable_not_observed";
    }
  }
  diagnostics["colour"] = {{"codec_mode", codec_mode.load()}, {"paper_white_scale", paper_white_scale.load()},
      {"transfer_strength", transfer_strength.load()}, {"sdr_restore", sdr_black_restore.load()},
      {"hdr_pedestal", display_pedestal.load()}};
  diagnostics["colour"]["basis"] = "configured_values_effective_state_separate";
  diagnostics["colour"]["sdr_policy"] = present_sdr_restore_policy.load();
  {
    std::shared_lock lock(present_restore_configuration.mutex);
    diagnostics["colour"]["restore_scope"] = static_cast<uint32_t>(present_restore_configuration.scope.scope);
  }
  AppendSelectedReportDiagnostics(diagnostics, snapshot.output);
  diagnostics["current_receipts"]=snapshot.current_receipts;
  diagnostics["permissions"] = {{"screenshots", issue_report::capture_requested ? "authorized" : "not_authorized"},
      {"hardware_diagnostics", "authorized_local_collection"}, {"network_upload", "not_authorized"},
      {"public_report_link", "not_authorized"}};
  field("diagnostics", diagnostics.dump());
  json += "\n}\n";
  issue_report::Item summary_item{
    .label="Summary: version, status, settings, GPU and driver", .entry="report.json",
    .evidence={.owner=owner,.availability="available",.session="current_session_confirmed",
        .original_bytes=json.size(),.captured_filetime=report::capture::Now()}};
  std::string redacted_json;
  if (report::RedactJson(json,redaction,&redacted_json)) {
    json=std::move(redacted_json);
    const auto file=stage/"report.json";
    std::ofstream preview(file,std::ios::binary|std::ios::trunc);
    preview.write(json.data(),static_cast<std::streamsize>(json.size()));
    preview.close();
    if(preview.good()) {
      summary_item.file=file;
      summary_item.bytes=json.size();
      summary_item.preview=json;
    } else {
      summary_item.review_error="Attachment unavailable";
    }
  } else {
    summary_item.review_error="Attachment could not be sanitized";
  }
  if(summary_item.file.empty()) {
    summary_item.include=false;
    json="{\"schema\":\"renodx-dlss5-report/1\"}";
  }
  const std::string public_summary = std::string(NR_NEXUS_NAME " ") + kAddonVersion
      + " | API=" + (source_api.empty()? "unknown":source_api) + " | NR=" + NrStateName(verdict.state) + " | path=" + verdict.path
      + " | DLSSNR=" + (NgxLoaderView().nr_requirements.file_version.empty()
          ? std::string("unavailable") : NgxLoaderView().nr_requirements.file_version)
      + " | Native FG owner=" + (native_fg_owns.load() ? "yes" : "no")
      + " | XeFG owner=" + (fg::xefg::OwnsStream() ? "yes" : "no")
      + " | GPU=" + (gpu.empty() ? "unavailable" : gpu)
      + " | driver=" + (driver.empty() ? "unavailable" : driver)
      + " | OS=" + (os.empty() ? "unavailable" : os)
      + " | ReShade=" + (reshade_version.empty() ? "unavailable" : reshade_version);
  if (issue_report::cancel) {
    std::filesystem::remove_all(stage);
    {
      std::lock_guard lock(issue_report::mutex);
      issue_report::report_game=report::RedactText(snapshot.report_game,redaction);
      issue_report::description=report::RedactText(issue_report::description,redaction);
      issue_report::reproduction=report::RedactText(issue_report::reproduction,redaction);
      issue_report::stage.clear();
    }
    issue_report::step = Step::kDone;
    return;
  }

  uint64_t total = json.size();
  for (const issue_report::Item& item : items) total += item.bytes;
  // i18n: begin - the review step's file labels, drawn through ui::Tr
  items.insert(items.begin(),std::move(summary_item));  // i18n: skip
  // i18n: end
  SealReportReview(&items);
  const size_t files = items.size();
  std::string hosts = issue_report::test_url.empty() ? std::string() : "test";
  {
    std::lock_guard lock(issue_report::mutex);
    std::string unknown;
    for (const report::Host* host : report::ParseHosts(issue_report::host_setting, &unknown)) {
      if (issue_report::test_url.empty()) hosts += (hosts.empty() ? "" : ",") + std::string(host->id);
    }
    issue_report::capture_result = result;
    issue_report::items = std::move(items);
    issue_report::summary = std::move(json);
    issue_report::public_summary = report::RedactText(public_summary, redaction);
    issue_report::report_game = report::RedactText(snapshot.report_game, redaction);
    issue_report::review_redaction = redaction;
    issue_report::description = report::RedactText(issue_report::description, redaction);
    issue_report::reproduction = report::RedactText(issue_report::reproduction, redaction);
    issue_report::stage = stage;
  }
  Log(reshade::log::level::info,
      "NR-REPORT v1 review files=" + std::to_string(files) + " bytes="
          + std::to_string(total) + " capture=" + result
          + " hosts=" + (hosts.empty() ? "none" : hosts));
  issue_report::step = Step::kReview;
}

// The worker's second job: the zip, then the upload when the player asked
// for one.
inline void RunReportSendJob() {
  using issue_report::Step;
  const int64_t started_ns = SteadyNowNs();
  std::vector<issue_report::Item> items;
  std::string json;
  std::filesystem::path stage;
  std::string host_setting;
  report::Redaction redaction;
  {
    std::lock_guard lock(issue_report::mutex);
    redaction=issue_report::review_redaction;
    items = issue_report::items;
    json = issue_report::summary;
    stage = issue_report::stage;
    host_setting = issue_report::authorized_host_setting;
  }
  // One locked verification/read per selected attachment. A changed file
  // returns to review, rather than expanding the existing authorization.
  bool changed = false;
  nlohmann::json included = nlohmann::json::array();
  nlohmann::json left_out = nlohmann::json::array();
  nlohmann::json selected_metadata = nlohmann::json::array();
  bool include_summary = false;
  const std::filesystem::path reports = stage.parent_path().parent_path();
  const std::filesystem::path zip = reports / ("renodx-dlss5-" + stage.filename().string() + ".zip");
  uint64_t zip_bytes = 0;
  bool packed = false;
  {
    report::ZipWriter writer(stage / "archive.zip");
    bool attachments_valid = true;
    for (size_t index = 0; index < items.size() && attachments_valid; ++index) {
      auto& item = items[index];
      if (issue_report::cancel) break;
      if (!item.include) {
        left_out.push_back(item.entry);
        continue;
      }
      ReportReadLock lock(item.file);
      const auto digest = lock.handle == INVALID_HANDLE_VALUE ? std::string{} :
          report::FileDigestHex(item.file, BCRYPT_SHA256_ALGORITHM);
      if (digest.empty() || digest != item.reviewed_digest) {
        RefreshReportReviewItem(&item, stage, index, digest, &json, redaction);
        changed = true;
        continue;
      }
      if (item.entry == "report.json") {
        include_summary = ReadReportText(item, &json,redaction);
        if (!include_summary) {
          item.include = false;
          item.review_error = "Attachment could not be sanitized";
          changed = true;
          continue;
        }
      } else if (item.image) {
        attachments_valid = writer.AddFile(item.entry, item.file);
      } else {
        std::string text;
        if (!ReadReportText(item, &text,redaction)) {
          item.include = false;
          item.review_error = "Attachment could not be sanitized";
          changed = true;
          continue;
        }
        attachments_valid = writer.AddBytes(item.entry, text.data(), text.size());
      }
      included.push_back(item.entry);
      const auto& evidence = item.evidence;
      if (!evidence.owner.empty()) {
        selected_metadata.push_back({{"entry", item.entry}, {"owner", evidence.owner},
          {"availability", evidence.availability}, {"session", evidence.session},
          {"original_bytes", evidence.original_bytes}, {"captured_filetime", evidence.captured_filetime},
          {"modified_filetime", evidence.modified_filetime}, {"truncated", evidence.truncated}});
      }
    }
    if (!changed && attachments_valid && !issue_report::cancel) {
      auto document = include_summary ? nlohmann::json::parse(json)
          : nlohmann::json{{"schema", "renodx-dlss5-report/1"}};
      document["included"] = included;
      document["left_out"] = left_out;
      if (!selected_metadata.empty()) document["attachment_metadata"] = std::move(selected_metadata);
      if (include_summary) {
        std::lock_guard lock(issue_report::mutex);
        document["description"] = issue_report::description;
        document["reproduction"] = issue_report::reproduction;
        document["diagnostics"]["permissions"]["network_upload"] = issue_report::upload.load() ? "authorized" : "not_authorized";
      }
      std::string final_json;
      if (!report::RedactJson(document.dump(2), redaction, &final_json)) {
        throw std::runtime_error("Report JSON could not be sanitized.");
      }
      attachments_valid = writer.AddBytes("report.json", final_json.data(), final_json.size());
    }
    packed = writer.Finish() && attachments_valid && !changed && !issue_report::cancel.load();
    zip_bytes = writer.Bytes();
  }
  if (changed && !issue_report::cancel) {
    std::error_code cleanup_error;
    std::filesystem::remove(stage / "archive.zip", cleanup_error);
    std::lock_guard lock(issue_report::mutex);
    issue_report::items = std::move(items);
    issue_report::summary = std::move(json);
    issue_report::upload_consent = false;
    issue_report::public_link_consent = false;
    issue_report::public_summary_consent = false;
    issue_report::public_scope_confirmed=false;
    issue_report::public_attachment_consent=false;
    issue_report::review_changed = true;
    issue_report::step = Step::kReview;
    return;
  }
  std::error_code ignored;
  if (packed) {
    std::filesystem::rename(stage / "archive.zip", zip, ignored);
    packed = !ignored;
  }
  std::filesystem::remove_all(stage, ignored);
  // Explicitly saved ZIPs, including legacy reports, are never pruned automatically.
  const auto actual_size=packed?std::filesystem::file_size(zip,ignored):0;
  const auto digest=packed?report::FileDigestHex(zip,BCRYPT_SHA256_ALGORITHM):std::string{};
  {
    std::lock_guard lock(issue_report::mutex);
    issue_report::zip = packed ? zip : std::filesystem::path();
    issue_report::zip_size=ignored?0:actual_size;
    issue_report::zip_digest=digest;
    issue_report::attachment_changed=false;
  }
  const std::string zip_name = zip.filename().string();
  const auto finish = [&](const char* outcome, const std::string& detail) {
    Log(std::strcmp(outcome, "uploaded") == 0 || std::strcmp(outcome, "saved") == 0
            ? reshade::log::level::info
            : reshade::log::level::warning,
        std::string("NR-REPORT v1 outcome=") + outcome + " bytes=" + std::to_string(zip_bytes)
            + " ms=" + std::to_string((SteadyNowNs() - started_ns) / 1'000'000) + " zip="
            + (packed ? zip_name : "-") + detail);
    issue_report::step = Step::kDone;
  };
  if (!packed) {
    if (issue_report::cancel) { finish("cancelled", ""); return; }
    {
      std::lock_guard lock(issue_report::mutex);
      issue_report::error = "the zip could not be written in " + report::Utf8(reports.wstring());
    }
    finish("pack_failed", "");
    return;
  }
  if (issue_report::cancel) { finish("cancelled", ""); return; }
  // A test posts litterbox's form to its loopback server.
  std::vector<const report::Host*> hosts;
  const bool test = !issue_report::test_reason.empty() || !issue_report::test_url.empty();
  if (test && issue_report::test_url.empty()) issue_report::test_url = L"http://127.0.0.1:1/unset";
  if (issue_report::upload && (test || issue_report::upload_consent)) {
    hosts = issue_report::test_url.empty() ? report::ParseHosts(host_setting, nullptr)
                                           : std::vector<const report::Host*>{&report::kHosts[0]};
  }
  if (hosts.empty()) {
    // The local ZIP remains available from the explicit Open folder action.
    finish("saved", issue_report::upload ? " hosts=none" : "");
    return;
  }
  issue_report::step = Step::kUploading;
  const std::wstring agent = L"RenoDX-DLSS5/" + std::wstring(kAddonVersion, kAddonVersion + std::strlen(kAddonVersion));
  report::UploadResult result;
  const report::Host* answered = nullptr;
  for (const report::Host* host : hosts) {
    const char* id = issue_report::test_url.empty() ? host->id : "test";
    {
      std::lock_guard lock(issue_report::mutex);
      issue_report::host_display = issue_report::test_url.empty() ? host->display : "loopback test server";
    }
    Log(reshade::log::level::info,
        std::string("NR-REPORT v1 attempt host=") + id + " bytes=" + std::to_string(zip_bytes));
    result = report::Upload(*host, issue_report::test_url.empty() ? host->url : issue_report::test_url,
                            zip, agent, &issue_report::progress);
    if (result.ok || result.cancelled) {
      answered = host;
      break;
    }
    Log(reshade::log::level::warning,
        std::string("NR-REPORT v1 attempt host=") + id + " failed: " + result.error);
  }
  if (result.cancelled) {
    finish("cancelled", "");
    return;
  }
  if (!result.ok) {
    {
      std::lock_guard lock(issue_report::mutex);
      issue_report::error = result.error;
    }
    // The local ZIP remains available from the explicit Open folder action.
    finish("upload_failed", " error=\"" + result.error + "\"");
    return;
  }
  // Upload authorization is not an instruction to publish or open a page.
  // Clipboard/browser actions remain explicit after the actual receipt.
  const bool copied = false;
  {
    std::lock_guard lock(issue_report::mutex);
    issue_report::link = result.link;
    issue_report::link_copied = copied;
  }
  finish("uploaded", std::string(" host=")
                         + (issue_report::test_url.empty() ? answered->id : "test")
                         + " clipboard=" + (copied ? "copied" : issue_report::test_url.empty() ? "failed" : "skipped_test"));
}

inline void RunReportIssueJob() {
  report::issue::Input input;
  bool force_fallback = false, copy_only = false, copy_link_only = false;
  bool scope_confirmed=false, selected_attachment=false;
  std::filesystem::path zip;
  std::string zip_digest;
  report::Redaction approved_redaction;
  report::issue::Destination destination;
  {
    std::lock_guard lock(issue_report::mutex);
    input.kind = issue_report::feature_request ? report::issue::Kind::FEATURE : report::issue::Kind::BUG;
    input.game = issue_report::report_game;
    input.title = issue_report::description.empty() ? std::string(NR_NEXUS_NAME " - ") + input.game
                                                   : issue_report::description;
    for (size_t i = 0; i < std::size(issue_report::kTicks); ++i) {
      if ((issue_report::ticks >> i) & 1u) input.categories.emplace_back(issue_report::kTicks[i].slug);
    }
    input.reproduction = issue_report::description + "\n\n" + issue_report::reproduction;
    if (issue_report::public_summary_consent) input.diagnostics = issue_report::public_summary;
    input.include_report_link = issue_report::public_link_consent;
    input.report_link = issue_report::link;
    force_fallback = issue_report::force_issue_fallback;
    destination = issue_report::destination;
    copy_only = issue_report::copy_only;
    copy_link_only = issue_report::copy_link_only;
    scope_confirmed=issue_report::public_scope_confirmed;
    selected_attachment=issue_report::public_attachment_consent;
    zip=issue_report::zip;
    zip_digest=issue_report::zip_digest;
    approved_redaction=issue_report::review_redaction;
  }
  if (!copy_only && !copy_link_only && !scope_confirmed) {
    issue_report::step=issue_report::Step::kDone;
    return;
  }
  const auto& redaction=approved_redaction;
  const bool changed=selected_attachment && (zip_digest.empty() || report::FileDigestHex(zip,BCRYPT_SHA256_ALGORITHM)!=zip_digest);
  input.attach_zip=selected_attachment&&!changed;
  input.title = report::RedactText(input.title, redaction);
  input.game = report::RedactText(input.game, redaction);
  input.reproduction = report::RedactText(input.reproduction, redaction);
  input.diagnostics = report::RedactText(input.diagnostics, redaction);
  auto draft = report::issue::BuildDraft(input, destination);
  if (force_fallback && destination == report::issue::Destination::GITHUB) {
    draft.url = report::issue::NEW_ISSUE_URL;
    draft.fallback = true;
  }
  bool copied = false;
  bool opened = false;
  bool clipboard_attempted=false,browser_attempted=false;
  const bool test = !issue_report::test_reason.empty();
  const bool substituted = issue_report::copy_draft != CopyReportText || issue_report::open_browser != ShellExecuteW;
  if (!test || issue_report::copy_draft != CopyReportText) {
    clipboard_attempted=true;
    copied = issue_report::copy_draft(copy_link_only ? input.report_link : draft.body);
  }
  if (!copy_only && !copy_link_only && (!test || issue_report::open_browser != ShellExecuteW)) {
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, draft.url.data(),
                                          static_cast<int>(draft.url.size()), nullptr, 0);
    if (length > 0) {
      std::wstring url(length, L'\0');
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, draft.url.data(),
                          static_cast<int>(draft.url.size()), url.data(), length);
      const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
      browser_attempted=true;
      opened = reinterpret_cast<INT_PTR>(issue_report::open_browser(
          nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
      if (SUCCEEDED(com)) CoUninitialize();
    }
  }
  if (!copy_only && !copy_link_only && input.attach_zip) {
    ShowReportZip();
  }
  {
    std::lock_guard lock(issue_report::mutex);
    issue_report::clipboard_attempted=clipboard_attempted;
    issue_report::clipboard_copied=copied;
    issue_report::browser_attempted=browser_attempted;
    issue_report::browser_opened=opened;
    issue_report::attachment_changed=changed;
    if (!copy_link_only && !input.attach_zip) {
      issue_report::explorer_attempted=false;
      issue_report::explorer_opened=false;
    }
    if (!copy_link_only) issue_report::issue_body = std::move(draft.body);
    else issue_report::link_copied = copied;
    issue_report::issue_notice = test && !substituted ? "test_browser_suppressed"
        : !copy_only && !copy_link_only && !opened ? "browser_unavailable" : !copied ? "clipboard_unavailable"
        : copy_only || copy_link_only ? "copied" : draft.fallback ? "manual_fallback" : "draft_opened";
    issue_report::copy_only = false;
    issue_report::copy_link_only = false;
  }
  Log(reshade::log::level::info, "NR-REPORT v1 issue action=prepare result=ready");
  issue_report::step = issue_report::Step::kDone;
}
inline DWORD WINAPI ReportPreviewMain(void* module) {
  std::filesystem::path file;
  { std::lock_guard lock(issue_report::mutex); file = issue_report::preview_file; }
  if (!file.empty() && issue_report::test_reason.empty()) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ShellExecuteW(nullptr, L"open", file.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (SUCCEEDED(com)) CoUninitialize();
  }
  issue_report::worker_active = false;
  FreeLibraryAndExitThread(static_cast<HMODULE>(module), 0);
}

inline DWORD WINAPI IssueReportMain(void* module) {
  try {
    if (issue_report::step.load() == issue_report::Step::kOpeningIssue) {
      RunReportIssueJob();
    } else if (issue_report::step.load() == issue_report::Step::kCleaning) {
      std::filesystem::path stage;
      { std::lock_guard lock(issue_report::mutex); stage = issue_report::stage; }
      if (!stage.empty()) std::filesystem::remove_all(stage);
      issue_report::typed_capture = false;
      issue_report::upload_consent = false;
      issue_report::public_link_consent = false;
      issue_report::public_summary_consent = false;
      issue_report::step = issue_report::Step::kDone;
    } else if (issue_report::step.load() == issue_report::Step::kCapturing) {
      RunReportCaptureJob();
    } else {
      RunReportSendJob();
    }
  } catch (const std::exception&) {
    std::filesystem::path stage;
    {
      std::lock_guard lock(issue_report::mutex);
      stage = issue_report::stage;
      issue_report::error = "Report generation failed; local files were kept when possible.";
    }
    std::error_code ignored;
    if (!stage.empty()) std::filesystem::remove_all(stage, ignored);
    Log(reshade::log::level::warning,
        "NR-REPORT v1 outcome=failed reason=worker_exception");
    issue_report::step = issue_report::Step::kDone;
  }
  issue_report::worker_active = false;
  FreeLibraryAndExitThread(static_cast<HMODULE>(module), 0);
}

// Runs `main` on a thread of its own that holds a reference on this module.
inline bool StartReportThread(LPTHREAD_START_ROUTINE main) {
  bool expected = false;
  if (!issue_report::worker_active.compare_exchange_strong(expected, true)) return false;
  HMODULE self = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(main),
                          &self)) {
    issue_report::worker_active = false;
    return false;
  }
  if (HANDLE thread = CreateThread(nullptr, 0, main, self, 0, nullptr)) {
    CloseHandle(thread);
    return true;
  }
  FreeLibrary(self);
  issue_report::worker_active = false;
  return false;
}

// Step 1 -> 2: keeps what the player typed and starts the capture.
inline void ContinueIssueReport(bool collect_diagnostics = true, reshade::api::effect_runtime* runtime = nullptr) {
  if (issue_report::step.load() != issue_report::Step::kDescribe || issue_report::worker_active.load()) return;
  auto snapshot = collect_diagnostics ? CaptureReportDiagnostics(runtime) : ReportDiagnosticsSnapshot{};
  snapshot.carrier=bridge::IsCarrierProcess();
  if(snapshot.carrier) snapshot.source_identity=bridge::ReadSourceIdentity();
  if (collect_diagnostics) {
    snapshot.effective_config=CaptureReportEffectiveConfig();
    snapshot.current_receipts=CaptureReportFeatureReceipts(runtime);
  }
  {
    std::lock_guard lock(issue_report::mutex);
    issue_report::diagnostics_snapshot = snapshot;
    if (issue_report::report_game.empty()) {
      issue_report::report_game = snapshot.carrier ? "unknown" : GameExeName();
      if (snapshot.carrier && snapshot.source_identity) {
        const auto source=report::capture::ReadProcess(snapshot.source_identity->source_pid,
                                                      snapshot.source_identity->source_bits);
        if (!source.image.empty()) {
          issue_report::report_game=report::Utf8(source.image.filename().wstring());
        }
      }
    }
    issue_report::description = issue_report::typed;
    issue_report::ticks = issue_report::typed_ticks;
    issue_report::reproduction = issue_report::typed_steps;
    issue_report::capture_requested = issue_report::typed_capture || !issue_report::test_reason.empty();
    issue_report::feature_request = issue_report::typed_feature;
  }
  if (!collect_diagnostics) {
    report::capture::Request identity;
    identity.carrier=snapshot.carrier;
    identity.output=report::capture::ReadProcess(GetCurrentProcessId());
    identity.game=snapshot.carrier && snapshot.source_identity
        ? report::capture::ReadProcess(snapshot.source_identity->source_pid) : identity.output;
    const auto redaction = report::capture::RequestRedaction(identity,false);
    {
      std::lock_guard lock(issue_report::mutex);
      issue_report::review_redaction=redaction;
      issue_report::description = report::RedactText(issue_report::description, redaction);
      issue_report::reproduction = report::RedactText(issue_report::reproduction, redaction);
      issue_report::report_game = report::RedactText(issue_report::report_game, redaction);
    }
    issue_report::capture_requested = false;
    issue_report::step = issue_report::Step::kDone;
    return;
  }
  issue_report::step = issue_report::Step::kCapturing;
  if (!StartReportThread(IssueReportMain)) {
    Log(reshade::log::level::warning, "NR-REPORT v1 outcome=failed error=\"no worker thread\"");
    issue_report::step = issue_report::Step::kDone;
  }
}

// Step 3 -> 4: the zip, and the upload when `with_upload`.
inline void SendIssueReport(bool with_upload, [[maybe_unused]] bool explicit_upload = false) {
  if (issue_report::step.load() != issue_report::Step::kReview || issue_report::worker_active.load()) return;
  {
    std::lock_guard lock(issue_report::mutex);
    // The one explicit UI button is the authorization action. Scope selections
    // are not independent approvals and no post-upload repeat is required.
    if (with_upload && issue_report::test_reason.empty()) return;
    issue_report::upload_consent = with_upload;
    issue_report::authorized_host_setting = issue_report::host_setting;
    issue_report::public_link_consent = with_upload && issue_report::share_link_selected;
    issue_report::public_summary_consent = with_upload && issue_report::share_summary_selected;
    issue_report::public_scope_confirmed=false;
    issue_report::public_attachment_consent=false;
    issue_report::description = report::RedactText(issue_report::description, issue_report::review_redaction);
    issue_report::reproduction = report::RedactText(issue_report::reproduction, issue_report::review_redaction);
    issue_report::review_changed = false;
  }
  issue_report::upload = with_upload;
  issue_report::progress.cancel = false;
  issue_report::step = issue_report::Step::kPacking;
  if (!StartReportThread(IssueReportMain)) {
    Log(reshade::log::level::warning, "NR-REPORT v1 outcome=failed error=\"no worker thread\"");
    issue_report::step = issue_report::Step::kReview;
  }
}

// Cancel review retains text feedback after removing staging; Close returns to the button.
inline void CloseIssueReport() {
  const issue_report::Step at = issue_report::step.load();
  if (issue_report::worker_active.load()) return;
  if (at == issue_report::Step::kReview) {
    issue_report::step = issue_report::Step::kCleaning;
    if (!StartReportThread(IssueReportMain)) issue_report::step = at;
    return;
  }
  issue_report::typed[0] = '\0';
  issue_report::typed_ticks = 0;
  issue_report::typed_steps[0] = '\0';
  issue_report::typed_capture = false;
  issue_report::step = issue_report::Step::kClosed;
}

// What the panel says about a capture result (English; drawn through Tr).
// i18n: begin - display strings (tools/i18n/ui_strings.py catalog)
inline const char* CaptureNote(const std::string& result) {
  if (result == "written") return "Capture taken.";
  if (result == "unsupported_present") return "No capture: this API or presentation path does not support an exact final-frame comparison yet.";
  if (result == "unsupported_diagnostic") return "No capture: model-buffer readback is unavailable on this path; use the game's screenshot function for the displayed image.";
  if (result == "unproven_baseline") return "No capture: exact comparison unavailable with this frame-generation route; disable frame generation for the capture.";
  if (result == "nr_disabled") return "No capture: enable NR before taking a comparison.";
  if (result == "foreign_nr") return "No capture: another NR implementation owns this frame.";
  if (result == "unexecuted") return "No capture: the command list carrying its copies did not execute.";
  if (result == "no_nr_frame") {
    return "No capture: NR did not run a frame (NR off, a menu or a loading screen).";
  }
  if (result == "timeout") return "No capture: it did not finish in time.";
  if (result == "gpu_unconfirmed") return "No capture: the GPU did not confirm the copies in time.";
  if (result == "aborted" || result == "not_ready") {
    return "No capture: the frame's NR pass did not complete.";
  }
  if (result == "skipped") return "No capture: skipped.";
  return "No capture: the files could not be written.";
}

#include "ui/scene_database_report.hpp"

// The report, drawn under the status card and the health ledger's issue
// list: the button while closed, the current step otherwise.
// Player-visible evidence labels use the same metadata captured by the
// collection owner; no file discovery or timestamp inference in the panel.
// i18n: begin - display strings
inline const char* ReportAvailabilityLabel(std::string_view value) {
  if (value == "available") return "Available";
  if (value == "missing") return "Missing";
  if (value == "busy") return "File is busy";
  if (value == "unreadable") return "Unreadable";
  if (value == "owner_unavailable") return "Source unavailable";
  if (value == "no_matching_current_log") return "No matching current log";
  if (value == "not_generated") return "Not generated";
  if (value == "no_matching_current_session") return "No matching current session";
  return "Unknown";
}
inline const char* ReportSessionLabel(std::string_view value) {
  if (value == "confirmed_current" || value == "current_session_confirmed") return "Current session confirmed";
  if (value == "related_session_unconfirmed") return "Related session unconfirmed";
  if (value == "current_config_owner") return "Current configuration owner";
  if (value == "related_config_owner_unconfirmed") return "Related configuration owner unconfirmed";
  if (value == "current_pid_same_exe_and_related_unclean_date_unavailable") return "Related crash; time unavailable";
  return "Unknown";
}
// i18n: end
inline std::string ReportFileTime(uint64_t value) {
  if (!value) return {};
  FILETIME time{static_cast<DWORD>(value), static_cast<DWORD>(value >> 32)};
  SYSTEMTIME utc{};
  if (!FileTimeToSystemTime(&time, &utc)) return {};
  char text[32]{};
  std::snprintf(text, sizeof(text), "%04u-%02u-%02u %02u:%02u UTC",
                static_cast<unsigned>(utc.wYear), static_cast<unsigned>(utc.wMonth),
                static_cast<unsigned>(utc.wDay), static_cast<unsigned>(utc.wHour),
                static_cast<unsigned>(utc.wMinute));
  return text;
}
inline void DrawIssueReport(reshade::api::effect_runtime* runtime) {
  using issue_report::Step;
  const Step at = issue_report::step.load();
  if (at == Step::kCompatibility) {
    compatibility_report::Draw(runtime, at);
    return;
  }
  if (at == Step::kClosed) {
    // With a ledger warning active the button names it, and the report
    // carries the row that asked.
    const uint64_t mask = health_active_mask.load(std::memory_order_relaxed);
    const char* row_slug = nullptr;
    for (size_t i = 0; i < health::kRowCount && row_slug == nullptr; ++i) {
      if (((mask >> i) & 1u) != 0 && health::kRows[i].tone == health::Tone::kWarn) {
        row_slug = health::kRows[i].slug;
      }
    }
    if (ui::ActionButton(ui::Tr("Report an issue"),"report_start")) {
      BeginIssueReport(row_slug != nullptr ? row_slug : "button");  // i18n: skip
    }
    ui::ItemTooltip("%s", ui::Tr(ui::text::kReportPrivacy));
    if (issue_report::step.load() == Step::kClosed) {
      const auto width=ImGui::CalcTextSize(ui::Tr("You can make Nexus smarter, too!")).x
          +ImGui::GetStyle().FramePadding.x*2.f;
      ui::SameLineIfFits(width);
      if (ui::ActionButton(ui::Tr("You can make Nexus smarter, too!"),"community_contribute")) {
        compatibility_report::Begin(runtime);
      }
      if(issue_report::step.load()==Step::kClosed) {
        compatibility_report::Draw(runtime, at, false);
      }
    }
    return;
  }

  ui::StyleScope frame;
  frame.Color(ImGuiCol_ChildBg, ui::CurrentTheme().bg_card)
      .Var(ImGuiStyleVar_WindowPadding, ImVec2(ui::tokens::kCardPadding, ui::tokens::kCardPadding));
  if (ImGui::BeginChild("##nr_issue_report", ImVec2(0.f, 0.f),
                        ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding)) {
    ImGui::PushTextWrapPos(0.f);
    ui::CardHeading({.tone = ui::CardTone::kIdle, .glyph = ui::CardGlyph::kInfo,
                     .title = "Report an issue"});
    const auto progress_bar = [](float fraction) {
      ImGui::ProgressBar(std::clamp(fraction, 0.f, 1.f), ImVec2(-FLT_MIN, 0.f), "");
    };
    switch (at) {
      case Step::kDescribe: {
        ui::text_input::Hint();
        ImGui::SetNextItemWidth(-FLT_MIN);
        ui::text_input::Draw("##issue_description", issue_report::typed, sizeof(issue_report::typed),
                             false, ImVec2(), ui::Tr("Step 1 of 3: what went wrong?"),
                             ui::Tr("One line: what you saw, and where in the game (optional)"));
        ImGui::SetNextItemWidth(-FLT_MIN);
        ui::text_input::Draw("##issue_steps", issue_report::typed_steps, sizeof(issue_report::typed_steps), true,
                             ImVec2(-FLT_MIN, ImGui::GetTextLineHeightWithSpacing() * 3.f), ui::Tr(ui::text::kReportSteps));
        ui::Checkbox(ui::Tr(ui::text::kReportFeature), &issue_report::typed_feature);
        for (size_t i = 0; i < std::size(issue_report::kTicks); ++i) {
          bool ticked = ((issue_report::typed_ticks >> i) & 1u) != 0;
          ImGui::PushID(static_cast<int>(i));
          const char* label = ui::Tr(issue_report::kTicks[i].label);
          if (i % 2 == 1) ui::SameLineIfFits(ImGui::CalcTextSize(label).x
                                             + ImGui::GetFrameHeight() * 2.f);
          if (ui::Checkbox(label, &ticked)) {
            issue_report::typed_ticks ^= 1u << i;
          }
          ImGui::PopID();
        }
        ImGui::TextDisabled("%s", ui::Tr(ui::text::kReportLocalSaved));
        ui::Checkbox(ui::Tr(ui::text::kReportCapture), &issue_report::typed_capture);
        if (ui::ActionButton(ui::Tr("Full diagnostic report (recommended)"))) ContinueIssueReport(true, runtime);
        if (ui::ActionButton(ui::Tr("Text feedback only"))) ContinueIssueReport(false);
        ui::SameLineIfFits(ImGui::GetFontSize() * 12.f);
        if (ui::ActionButton(ui::Tr("Cancel"))) CloseIssueReport();
        break;
      }
      case Step::kCapturing: {
        ImGui::TextUnformatted(ui::Tr("Step 2 of 3: capturing"));
        ImGui::TextDisabled(
            ui::Tr("Capturing automatically. Screenshot shortcut: %s. Keep playing until a frame with NR is captured."),
            VirtualKeyName(screenshot_hotkey.load()).c_str());
        const int64_t timeout_ms = issue_report::test_timeout_ms > 0
                                       ? issue_report::test_timeout_ms
                                       : issue_report::kCaptureTimeoutMs;
        progress_bar(static_cast<float>(SteadyNowNs() - issue_report::capture_started_ns.load())
                     / (static_cast<float>(timeout_ms) * 1e6f));
        if (ui::ActionButton(ui::Tr("Continue without a capture"))) issue_report::skip_capture = true;
        ui::SameLineIfFits(ImGui::GetFontSize() * 12.f);
        if (ui::ActionButton(ui::Tr("Cancel"))) issue_report::cancel = true;
        break;
      }
      case Step::kCollecting:
        ImGui::TextUnformatted(ui::Tr("Collecting the logs..."));
        if (ui::ActionButton(ui::Tr("Cancel"))) issue_report::cancel = true;
        break;
      case Step::kReview: {
        ImGui::TextUnformatted(ui::Tr("Step 3 of 3: review the report"));
        if (ui::text_input::Draw("##review_description", issue_report::typed, sizeof(issue_report::typed),
                                 false, {}, ui::Tr("Title"))) {
          std::lock_guard lock(issue_report::mutex);
          issue_report::description = report::RedactText(issue_report::typed, issue_report::review_redaction);
        }
        if (ui::text_input::Draw("##review_reproduction", issue_report::typed_steps, sizeof(issue_report::typed_steps),
                                 true, ImVec2(-FLT_MIN, ImGui::GetTextLineHeightWithSpacing() * 3.f),
                                 ui::Tr(ui::text::kReportSteps))) {
          std::lock_guard lock(issue_report::mutex);
          issue_report::reproduction = report::RedactText(issue_report::typed_steps, issue_report::review_redaction);
        }
        bool send = false;
        bool save = false;
        bool close = false;
        bool preview = false;
        {
        std::lock_guard lock(issue_report::mutex);
        ImGui::TextDisabled("%s", ui::Tr(CaptureNote(issue_report::capture_result)));
        if (issue_report::review_changed) ImGui::TextWrapped("%s", ui::Tr("An attachment changed. Review the updated selection before continuing."));
        ImGui::TextUnformatted(ui::Tr(ui::text::kReportPrivacy));
        ImGui::TextDisabled("%s", ui::Tr(ui::text::kReportPreviewLimit));
        uint64_t total = 0;
        for (size_t i = 0; i < issue_report::items.size(); ++i) {
          issue_report::Item& item = issue_report::items[i];
          ImGui::PushID(static_cast<int>(i));
          ImGui::BeginDisabled(item.file.empty() || item.reviewed_digest.empty());
          ui::Checkbox(ui::Tr(item.label), &item.include);
          ImGui::EndDisabled();
          ImGui::PopID();
          ui::SameLineIfFits(ImGui::GetFontSize() * 12.f);
          ImGui::TextDisabled("%s, %s", item.entry.c_str(), FormatBytes(item.bytes).c_str());
          const auto& evidence = item.evidence;
          if (!evidence.owner.empty()) {
            const auto* owner = evidence.owner == "carrier" ? ui::Tr("Carrier") :
                evidence.owner == "source" ? ui::Tr("Game source") : ui::Tr("Game");
            ImGui::TextWrapped("%s · %s · %s", owner, ui::Tr(ReportAvailabilityLabel(evidence.availability)),
                               ui::Tr(ReportSessionLabel(evidence.session)));
            if (const auto captured = ReportFileTime(evidence.captured_filetime); !captured.empty()) {
              ImGui::TextWrapped("%s: %s", ui::Tr("Collected"), captured.c_str());
            }
            if (const auto modified = ReportFileTime(evidence.modified_filetime); !modified.empty()) {
              ImGui::TextWrapped("%s: %s", ui::Tr("File modified"), modified.c_str());
            }
            if (evidence.truncated) {
              ImGui::TextWrapped("%s: %s", ui::Tr("Truncated from"), FormatBytes(evidence.original_bytes).c_str());
            }
          }
          if (!item.review_error.empty()) ImGui::TextWrapped("%s", ui::Tr(item.review_error.c_str()));
          if (item.image) ImGui::TextWrapped("%s", ui::Tr("Images may contain private visible information. Preview before selecting."));
          if (!item.file.empty() && !item.reviewed_digest.empty()) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::BeginDisabled(issue_report::worker_active.load());
            if (ui::ActionButton(ui::Tr(ui::text::kReportOpenPreview), "attachment_open")) {
              issue_report::preview_file = item.file;
              preview = true;
            }
            ImGui::EndDisabled();
            ImGui::PopID();
          }
          if (!item.preview.empty() && ui::TreeNode((std::string("attachment_preview_")
                  + std::to_string(i)).c_str(), ui::Tr(ui::text::kReportPreview))) {
            if (ImGui::BeginChild(("##attachment_preview" + std::to_string(i)).c_str(),
                ImVec2(0.f, ImGui::GetTextLineHeightWithSpacing() * 8.f), ImGuiChildFlags_Borders)) {
              ImGui::TextWrapped("%s",item.preview.c_str());
            }
            ImGui::EndChild();
            ImGui::TreePop();
          }
          if (item.include) total += item.bytes;
        }
        ImGui::Text(ui::Tr("Total: %s"), FormatBytes(total).c_str());
        ImGui::TextWrapped("%s", ui::Tr(ui::text::kReportLocalSaved));
        send = ui::ActionButton(ui::Tr("Prepare local report"),"report_prepare_local");
        ui::SameLineIfFits(ImGui::CalcTextSize(ui::Tr("Save zip only")).x+ImGui::GetStyle().FramePadding.x*2.f);
        save = ui::ActionButton(ui::Tr("Save zip only"),"report_save_local");
        ui::SameLineIfFits(ImGui::CalcTextSize(ui::Tr("Cancel")).x+ImGui::GetStyle().FramePadding.x*2.f);
        close = ui::ActionButton(ui::Tr("Cancel"));
        }
        // Out of the lock: both take it.
        if (preview) StartReportThread(ReportPreviewMain);
        if (send || save) {
          issue_report::share_summary_selected=send;
          issue_report::share_attachment_selected=send;
          SendIssueReport(false);
        }
        if (close) CloseIssueReport();
        break;
      }
      case Step::kPacking:
        ImGui::TextUnformatted(ui::Tr("Packing the zip..."));
        if (ui::ActionButton(ui::Tr("Cancel"))) issue_report::cancel = true;
        break;
      case Step::kCleaning:
        ImGui::TextUnformatted(ui::Tr(ui::text::kReportCleaning));
        break;
      case Step::kOpeningIssue:
        ImGui::TextUnformatted(ui::Tr("Preparing feedback..."));
        break;
      case Step::kUploading: {
        std::string host;
        {
          std::lock_guard lock(issue_report::mutex);
          host = issue_report::host_display;
        }
        ImGui::Text(ui::Tr("Uploading to %s..."), host.c_str());
        const uint64_t total = issue_report::progress.total.load();
        progress_bar(total == 0 ? 0.f
                                : static_cast<float>(issue_report::progress.sent.load())
                                      / static_cast<float>(total));
        if (ui::ActionButton(ui::Tr("Cancel"))) issue_report::progress.cancel = true;
        break;
      }
      case Step::kDone: {
        std::filesystem::path zip;
        uint64_t zip_size=0;
        std::string body,public_summary,title,reproduction,game,error;
        bool browser_attempted,browser_opened,clipboard_attempted,clipboard_copied,explorer_attempted,explorer_opened,attachment_changed;
        {
          std::lock_guard lock(issue_report::mutex);
          zip=issue_report::zip;
          zip_size=issue_report::zip_size;
          body=issue_report::issue_body;
          public_summary=issue_report::public_summary;
          title=issue_report::description;
          reproduction=issue_report::reproduction;
          game=issue_report::report_game;
          error=issue_report::error;
          browser_attempted=issue_report::browser_attempted;browser_opened=issue_report::browser_opened;
          clipboard_attempted=issue_report::clipboard_attempted;clipboard_copied=issue_report::clipboard_copied;
          explorer_attempted=issue_report::explorer_attempted;explorer_opened=issue_report::explorer_opened;
          attachment_changed=issue_report::attachment_changed;
        }
        if (!error.empty()) ImGui::TextWrapped(ui::Tr(ui::text::kReportFailed),error.c_str());
        ImGui::BeginDisabled(issue_report::worker_active.load());
        if(!zip.empty()) {
          ImGui::TextWrapped("%s · %s",report::Utf8(zip.filename().wstring()).c_str(),FormatBytes(zip_size).c_str());
          ImGui::TextWrapped("%s",ui::Tr("Local report ready. Attach the ZIP yourself; nothing is uploaded by Nexus."));
          ImGui::TextWrapped("%s",ui::Tr("GitHub ZIP attachments: 25 MB. Discord limits depend on the account or server (often 10–20 MB)."));
          if(zip_size>10'000'000) ImGui::TextWrapped("%s",ui::Tr("This report may exceed a platform limit. Keep the full ZIP and choose another destination or select attachments yourself."));
          if(ui::ActionButton(ui::Tr("Open attachment location"),"report_attachment_location")) StartReportThread(ShowReportZipMain);
        }
        ImGui::TextWrapped("%s",ui::Tr("Public feedback preview"));
        ImGui::TextWrapped("%s: %s",ui::Tr("Game"),game.c_str());
        ImGui::TextWrapped("%s",title.c_str());
        ImGui::TextWrapped("%s",reproduction.c_str());
        bool scope_changed=false;
        if(!public_summary.empty()) {
          scope_changed|=ui::Checkbox(ui::Tr("Include the reviewed summary in GitHub or Discord feedback"),&issue_report::share_summary_selected);
          if(issue_report::share_summary_selected) ImGui::TextWrapped("%s",public_summary.c_str());
        }
        if(!zip.empty()) {
          scope_changed|=ui::Checkbox(ui::Tr("Include the prepared ZIP as an attachment"),&issue_report::share_attachment_selected);
        }
        if(scope_changed) SetReportPublicScope(false);
        ImGui::TextWrapped("%s",ui::Tr("The chosen description, summary and attached files may be visible to GitHub or Discord readers and forwarded. GitHub uploads a file when you attach it."));
        bool confirmed=issue_report::public_scope_confirmed;
        if(ui::Checkbox(ui::Tr("I reviewed the selected public content"),&confirmed)) SetReportPublicScope(confirmed);
        ImGui::BeginDisabled(!confirmed);
        const bool github=ui::ActionButton(ui::Tr("Report on GitHub"),"report_github");
        ui::SameLineIfFits(ImGui::CalcTextSize(ui::Tr("Report on Discord")).x+ImGui::GetStyle().FramePadding.x*2.f);
        const bool discord=ui::ActionButton(ui::Tr("Report on Discord"),"report_discord");
        ImGui::EndDisabled();
        const bool copy=ui::ActionButton(ui::Tr("Copy feedback text"),"report_copy_body");
        if(github || discord || copy) {
          if(github || discord) issue_report::destination=discord?report::issue::Destination::DISCORD:report::issue::Destination::GITHUB;
          issue_report::force_issue_fallback=false;
          issue_report::copy_only=copy;
          issue_report::copy_link_only=false;
          issue_report::step=Step::kOpeningIssue;
          if(!StartReportThread(IssueReportMain)) {
            issue_report::copy_only=false;
            issue_report::step=Step::kDone;
          }
        }
        if(attachment_changed) ImGui::TextWrapped("%s",ui::Tr("The saved ZIP changed or is missing. Prepare it again or select a file manually."));
        if(browser_attempted) ImGui::TextWrapped("%s",ui::Tr(browser_opened?"The browser opened. Paste or submit the feedback yourself.":"Browser could not open. Copy the feedback and open your chosen destination manually."));
        if(clipboard_attempted) ImGui::TextWrapped("%s",ui::Tr(clipboard_copied?"Copied":ui::text::kReportClipboardFailed));
        if(explorer_attempted) ImGui::TextWrapped("%s",ui::Tr(explorer_opened?"Attachment location opened":"Attachment location could not open. Select the saved ZIP manually."));
        if(!body.empty()&&ui::TreeNode("public_report_preview",ui::Tr(ui::text::kReportPreview))) {
          ImGui::InputTextMultiline("##public_markdown",body.data(),body.size()+1,
              ImVec2(-FLT_MIN,ImGui::GetTextLineHeightWithSpacing()*8.f),ImGuiInputTextFlags_ReadOnly);
          ImGui::TreePop();
        }
        if(ui::ActionButton(ui::Tr("Close"))) CloseIssueReport();
        ImGui::EndDisabled();
        break;
      }
      case Step::kCompatibility:
      case Step::kClosed:
        break;
    }
    ImGui::PopTextWrapPos();
  }
  ImGui::EndChild();
}
// i18n: end

// ---------------------------------------------------------------------------
// The test driver (RENODX_NR_TEST_REPORT*)
// ---------------------------------------------------------------------------

inline bool InitIssueReportTest() {
  char buffer[512] = {};
  size_t length = 0;
  if (getenv_s(&length, buffer, sizeof(buffer), "RENODX_NR_TEST_REPORT") != 0 || length <= 1) {
    return false;
  }
  issue_report::test_reason = buffer;
  length = 0;
  if (getenv_s(&length, buffer, sizeof(buffer), "RENODX_NR_TEST_REPORT_URL") == 0 && length > 1) {
    // Loopback only: a test never reaches a real host.
    const std::string url = buffer;
    const std::wstring wide(url.begin(), url.end());
    report::ParsedReportUrl parsed;
    if (report::ParseReportUrl(wide, &parsed) && parsed.loopback && !parsed.secure) {
      issue_report::test_url = wide;
    } else {
      Log(reshade::log::level::warning,
          "RENODX_NR_TEST_REPORT_URL is not a loopback URL; the test report will not upload");
      issue_report::test_url = L"http://127.0.0.1:1/refused";
    }
  } else {
    issue_report::test_url = L"http://127.0.0.1:1/unset";
  }
  length = 0;
  if (getenv_s(&length, buffer, sizeof(buffer), "RENODX_NR_TEST_REPORT_TIMEOUT_MS") == 0
      && length > 1) {
    issue_report::test_timeout_ms = std::strtoll(buffer, nullptr, 10);
  }
  // Presents are held (not the capture's: it needs them) from 30 before
  // the host's last, so a session outlives its report's worker.
  length = 0;
  const uint32_t frames = getenv_s(&length, buffer, sizeof(buffer), "RENODX_E2E_FRAMES") == 0
                                  && length > 1
                              ? static_cast<uint32_t>(std::strtoul(buffer, nullptr, 10))
                              : 240u;
  issue_report::test_stall_from = frames > 90 ? frames - 30 : 60;
  return true;
}

inline void OnIssueReportTestPresent(reshade::api::effect_runtime* runtime) {
  using issue_report::Step;
  static uint32_t presents = 0;
  static bool sent = false;
  static uint32_t stalled_ms = 0;
  ++presents;
  const Step at = issue_report::step.load();
  if (presents == 60 && at == Step::kClosed && BeginIssueReport(issue_report::test_reason.c_str())) {
    // The player's own words carry their profile path: the bundle must not.
    char profile[MAX_PATH] = {};
    GetEnvironmentVariableA("USERPROFILE", profile, MAX_PATH);
    std::snprintf(issue_report::typed, sizeof(issue_report::typed),
                  "test report, saved under %s\\Documents", profile);
    issue_report::typed_ticks = 0b10001;
    ContinueIssueReport(true, runtime);
  }
  if (at == Step::kReview && !sent) {
    sent = true;
    SendIssueReport(true);
  }
  if (presents < issue_report::test_stall_from) return;
  // The host's last presents: hold this one until the worker is done (at
  // most two minutes), so the process outlives its report.
  for (Step now = at; (now == Step::kCapturing || now == Step::kCollecting || now == Step::kPacking
                       || now == Step::kUploading || (now == Step::kReview && !sent))
                      && stalled_ms < 120'000;
       now = issue_report::step.load()) {
    if (now == Step::kReview && !sent) {
      sent = true;
      SendIssueReport(true);
    }
    Sleep(20);
    stalled_ms += 20;
  }
}
