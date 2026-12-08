/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_NR_V6_COLOR_HLSLI
#define RENODX_NR_V6_COLOR_HLSLI

// ST.2084 (PQ) transfer, reference white normalized to 1.0 = 10000 nits.
float3 LinearToPQ(float3 lin) {
  lin = saturate(lin);
  const float m1 = 0.1593017578125;
  const float m2 = 78.84375;
  const float c1 = 0.8359375;
  const float c2 = 18.8515625;
  const float c3 = 18.6875;
  float3 x = pow(lin, m1);
  float3 y = (c1 + c2 * x) / (1.0 + c3 * x);
  return pow(y, m2);
}

float3 PQToLinear(float3 pq) {
  pq = saturate(pq);
  const float m1 = 0.1593017578125;
  const float m2 = 78.84375;
  const float c1 = 0.8359375;
  const float c2 = 18.8515625;
  const float c3 = 18.6875;
  float3 x = pow(pq, 1.0 / m2);
  float3 y = max(x - c1, 0.0) / (c2 - c3 * x);
  return pow(y, 1.0 / m1);
}

// Display-referred SDR in a float buffer (NRSourceEncoding=1, Encoding 3):
// the sRGB transfer extended past [0, 1] by mirroring it through zero and
// continuing the power segment (the scRGB convention), so a float buffer's
// negative or over-white values survive the linearize -> commit round trip
// that SrgbEncode / SrgbDecode, which clip for the proxy, would cut off.
float3 SrgbDecodeExtended(float3 encoded) {
  const float3 a = abs(encoded);
  return sign(encoded) * (a <= 0.04045 ? a / 12.92 : pow((a + 0.055) / 1.055, 2.4));
}

float3 SrgbEncodeExtended(float3 lin) {
  const float3 a = abs(lin);
  return sign(lin) * (a <= 0.0031308 ? a * 12.92 : 1.055 * pow(a, 1.0 / 2.4) - 0.055);
}

// Encoding 4 (rc11, an HDR10 swapchain at the Present hook point): PQ with
// BT.2020 primaries.  The whole v6 chain between linearize and commit is
// BT.709 linear (the proxy is BT.709 display-referred), so the linearize
// converts after the PQ decode and the commit converts back before the PQ
// encode.  Colours outside BT.709 go negative in between, which ClampAp1
// already carries (AP1 contains BT.2020); linear D65, ITU-R BT.2087.
float3 Bt2020ToBt709(float3 color) {
  const float3x3 m = {
    1.6604910, -0.5876411, -0.0728499,
    -0.1245505, 1.1328999, -0.0083494,
    -0.0181508, -0.1005789, 1.1187297,
  };
  return mul(m, color);
}

float3 Bt709ToBt2020(float3 color) {
  const float3x3 m = {
    0.6274040, 0.3292820, 0.0433136,
    0.0690970, 0.9195400, 0.0113612,
    0.0163916, 0.0880132, 0.8955950,
  };
  return mul(m, color);
}

#endif
