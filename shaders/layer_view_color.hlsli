/* Adapted from MFG Unlocker source/native/scene_feed/shaders/view.hlsl
 * 1f02ce2b23b32855deae0174b1b5995e3531b483.
 * Copyright (c) 2026 Michael Robles. SPDX-License-Identifier: MIT.
 * See third_party/mfg-unlocker/LICENSE.
 */
#ifndef NR_NEXUS_LAYER_VIEW_COLOR
#define NR_NEXUS_LAYER_VIEW_COLOR
float3 SrgbToLinear(float3 colour)
{
    colour = saturate(colour);
    float3 low = colour / 12.92;
    float3 high = pow((colour + 0.055) / 1.055, 2.4);
    return float3(colour.x <= 0.04045 ? low.x : high.x, colour.y <= 0.04045 ? low.y : high.y,
        colour.z <= 0.04045 ? low.z : high.z);
}

// SMPTE ST 2084 of linear light in units of 10000 nits.
float3 Pq(float3 light)
{
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    float3 p = pow(max(light, 0.0), m1);
    return pow((c1 + c2 * p) / (1.0 + c3 * p), m2);
}

// A colour of the view (sRGB-encoded, 0..1) in the chain's encoding: on an HDR chain at 160 nits for white.
float3 EncodeViewColour(float3 colour, uint encoding)
{
    if (encoding == 1u)
        return SrgbToLinear(colour) * 2.0;
    if (encoding == 2u)
    {
        float3 lit = SrgbToLinear(colour);
        float3 wide = float3(dot(lit, float3(0.6274, 0.3293, 0.0433)), dot(lit, float3(0.0691, 0.9195, 0.0114)),
            dot(lit, float3(0.0164, 0.0880, 0.8956)));
        return Pq(wide * 0.016);
    }
    return saturate(colour);
}

#endif
