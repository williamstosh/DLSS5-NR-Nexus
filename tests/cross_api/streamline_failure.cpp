/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include "../../temporal/xefg_streamline_output.hpp"

#include <cstdio>
#include <string>

namespace output = renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline;

namespace {
struct Session final : output::Session {
  using output::Session::CompleteProvider;
  HRESULT Create(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                 const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept override {
    return E_NOTIMPL;
  }
};
}  // namespace

int main() {
  Session session;
  output::Receipt actual{.token = 101, .presented = 3, .enabled = true, .state_valid = true, .input_value = 19,
                         .stage = "PresentEnd", .present_begin_qpc = 111, .present_end_qpc = 222};
  output::ProviderReceipt partial{.sequence = 74, .evaluations = 1, .recorded_mask = 1, .feature_bound = true,
                                  .incomplete = true, .requested_phases = 2};
#if defined(NR_NEXUS_DEV_CONTROL)
  static std::string line;
  static int logged = 0;
  session.SetFailureLogger(+[](sl::LogType level, const char* message) {
    if (level == sl::LogType::eWarn) ++logged;
    line = message;
    SetLastError(ERROR_BAD_COMMAND);
  });
  partial.epoch = 5;
  partial.received_mask = 1;
  partial.binding_generation = 77;
  partial.callback_timeout = true;
#endif
  auto retired = partial;
  retired.callbacks_retired = true;
  session.CompleteProvider(true, true, retired, actual, S_OK, 2, true);
  if (session.Unavailable()) return 1;
  SetLastError(ERROR_SUCCESS);
  session.CompleteProvider(true, true, partial, actual, S_OK, 2, true);
  if (!session.Unavailable()) return 2;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (GetLastError() != ERROR_SUCCESS || logged != 1 || !session.FirstFailure().provider.callback_timeout) return 3;
  for (const auto* field : {"reason=IncompleteBatch", "sequence=74", "epoch=5", "binding=77", "token=101", "reported=3",
                            "requested=2", "evaluations=1", "received=0x1", "retired=0 timeout=1",
                            "input_fence_value=19", "proxy_begin_qpc=111 proxy_end_qpc=222"}) {
    if (line.find(field) == std::string::npos) return 4;
  }
  session.CompleteProvider(true, false, {}, actual, S_OK, 2, true);
  if (logged != 1 || session.FirstFailure().provider.sequence != 74) return 5;
  if (session.provider.TakeLateCallback()) return 6;
#endif
  std::puts("MOCK: Streamline callback retirement and first-failure reporting passed");
}
