/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#ifndef NEXUS_TEMPORAL_ANALYSIS_COLOR
#define NEXUS_TEMPORAL_ANALYSIS_COLOR

float Luminance(float3 value) {
  return dot(max(value, 0.0), float3(0.2126, 0.7152, 0.0722));
}

float3 PhotoColor(float3 value, uint transfer_function) {
  value = max(value, 0.0);
  if (transfer_function == 1) {
    const float3 power_value = pow(value, 1.0 / 78.84375);
    value = 10000.0 * pow(max(power_value - 0.8359375, 0.0) / max(18.8515625 - 18.6875 * power_value, 1e-6),
                          1.0 / 0.1593017578125);
    value = mul(float3x3(1.660491, -0.587641, -0.072850, -0.124550, 1.132900, -0.008349,
                         -0.018151, -0.100579, 1.118730), value) / 80.0;
  }
  if (transfer_function != 0) {
    value = max(value, 0.0);
    value = value / (1.0 + value);
    value = pow(value, 1.0 / 2.2);
  }
  return saturate(value);
}

#endif
