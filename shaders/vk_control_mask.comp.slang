// Standalone ControlMask layout: 28 DWORDs, depth at 0, motion at 1, output at 4.
#define RENODX_VULKAN 1
#include "vk_binding.hlsli"
#include "control_mask_math.hlsli"

VK_BINDING(0) Texture2D<float> input_depth;
VK_BINDING(1) Texture2D<float2> input_motion;
VK_BINDING(4) RWTexture2D<float4> output_mask;
#if defined(NR_CONTROL_MASK_ESTIMATED_DEPTH)
VK_BINDING(5) RWTexture2D<float> estimated_depth_range;
#endif

PUSH_CONSTANTS(ControlMaskConstants) {
  uint width;
  uint height;
  uint mode;
  uint rect_width;
  uint rect_height;
  float red;
  float green;
  float blue;
  uint depth_base_x;
  uint depth_base_y;
  uint depth_width;
  uint depth_height;
  uint depth_encoding;
  float depth_near;
  float depth_far;
  uint motion_enabled;
  uint motion_base_x;
  uint motion_base_y;
  uint motion_width;
  uint motion_height;
  float motion_scale_x;
  float motion_scale_y;
  float motion_start;
  float motion_end;
  uint depth_range_pass;
  uint padding;
  uint2 packed_depth_view;
};

[numthreads(16, 16, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID) {
  const bool depth_enabled = mode == 5u && depth_width != 0 && depth_height != 0 && depth_far > depth_near;
#if defined(NR_CONTROL_MASK_ESTIMATED_DEPTH)
  const bool estimated_depth = depth_encoding == kControlMaskEstimatedDepth;
  const uint2 depth_first = ControlMaskDepthPoint(packed_depth_view.x);
  const uint2 depth_last = ControlMaskDepthPoint(packed_depth_view.y);
  if (depth_range_pass != 0u) {
    if (any(dispatch_id.xy != 0u) || !depth_enabled || !estimated_depth) return;
    float2 previous = 0.0;
    if (depth_range_pass == 1u) {
      previous = float2(estimated_depth_range[uint2(0, 0)], estimated_depth_range[uint2(1, 0)]);
    }
    const float2 limits = ControlMaskUpdateEstimatedDepthRange(input_depth, depth_first, depth_last, previous);
    estimated_depth_range[uint2(0, 0)] = limits.x;
    estimated_depth_range[uint2(1, 0)] = limits.y;
    return;
  }
#endif
  if (dispatch_id.x >= width || dispatch_id.y >= height) return;

  float4 value = float4(red, green, blue, 1.0);
  float depth_keep = 1.0;
  float motion_keep = 1.0;
  if (mode == 1) {
    value = 1.0;
  } else if (mode == 3 || mode == 4) {
    value = 1.0;
    if (dispatch_id.x < width / 2 && dispatch_id.y < height / 2) {
      if (mode == 3) {
        value.g = 0.0;
      } else {
        value.b = 0.0;
      }
    }
  } else if (mode == 2 && dispatch_id.x < rect_width && dispatch_id.y < rect_height) {
    value = float4(0.0, 0.0, 0.0, 1.0);
  } else if (depth_enabled) {
    const uint depth_x = depth_base_x + min(
        (uint)(((float)dispatch_id.x + 0.5) * (float)depth_width / (float)width), depth_width - 1);
    const uint depth_y = depth_base_y + min(
        (uint)(((float)dispatch_id.y + 0.5) * (float)depth_height / (float)height), depth_height - 1);
    const float depth = input_depth.Load(int3(depth_x, depth_y, 0));
#if defined(NR_CONTROL_MASK_ESTIMATED_DEPTH)
    if (!estimated_depth) {
      depth_keep = ControlMaskDepthKeep(depth, depth_encoding != 0u, depth_near, depth_far);
    } else if (all(uint2(depth_x, depth_y) >= depth_first) && all(uint2(depth_x, depth_y) < depth_last)) {
      const float2 limits = float2(estimated_depth_range[uint2(0, 0)], estimated_depth_range[uint2(1, 0)]);
      depth_keep = ControlMaskEstimatedDepthKeep(depth, limits, depth_near, depth_far);
    }
#else
    depth_keep = ControlMaskDepthKeep(depth, depth_encoding != 0u, depth_near, depth_far);
#endif
  }
  if (motion_enabled != 0 && motion_width != 0 && motion_height != 0 && motion_end > motion_start) {
    const uint motion_x = motion_base_x + min(
        (uint)(((float)dispatch_id.x + 0.5) * (float)motion_width / (float)width), motion_width - 1);
    const uint motion_y = motion_base_y + min(
        (uint)(((float)dispatch_id.y + 0.5) * (float)motion_height / (float)height), motion_height - 1);
    const float2 motion_vector = input_motion.Load(int3(motion_x, motion_y, 0));
    motion_keep = ControlMaskMotionKeep(motion_vector, float2(motion_scale_x, motion_scale_y),
                                        motion_start, motion_end);
  }
  value.r = ControlMaskRed(value.r, depth_keep, motion_keep);
  output_mask[dispatch_id.xy] = value;
}
