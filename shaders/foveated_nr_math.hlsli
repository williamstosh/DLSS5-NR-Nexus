#ifndef NR_NEXUS_FOVEATED_NR_MATH_HLSLI
#define NR_NEXUS_FOVEATED_NR_MATH_HLSLI

#ifdef __cplusplus
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
namespace renodx::addons::dlss5::foveated_nr {
using std::abs;
using std::sqrt;
#define NR_FOVEATED_INLINE inline
#else
#define NR_FOVEATED_INLINE
#endif

// The normalized source interval is mapped to [0, 1] on the work surface.
// Density is continuous at both shoulders; the inverse needs only one sqrt.
struct FoveatedAxis {
  float focus;
  float core_half;
  float shoulder;
  float outer_density;
  float support_begin;
  float support_end;
  float weighted_begin;
  float weighted_extent;
};

NR_FOVEATED_INLINE float IntegrateDensity(float offset, FoveatedAxis axis) {
  const float radius = abs(offset);
  const float shoulder_end = axis.core_half + axis.shoulder;
  const float drop = 1.0f - axis.outer_density;
  float integral;
  if (radius <= axis.core_half) {
    integral = radius;
  } else if (radius < shoulder_end) {
    const float t = radius - axis.core_half;
    integral = axis.core_half + t * (1.0f - 0.5f * drop * t / axis.shoulder);
  } else {
    integral = axis.core_half + axis.shoulder * (1.0f - 0.5f * drop)
        + (radius - shoulder_end) * axis.outer_density;
  }
  return offset < 0.0f ? -integral : integral;
}

NR_FOVEATED_INLINE float MapToWork(float source, FoveatedAxis axis) {
  float work = (source - axis.support_begin) / (axis.support_end - axis.support_begin);
  if (axis.outer_density != 1.0f) {
    work = (IntegrateDensity(source - axis.focus, axis) - axis.weighted_begin) / axis.weighted_extent;
  }
  return work;
}

NR_FOVEATED_INLINE float MapToSource(float work, FoveatedAxis axis) {
  float source = axis.support_begin + work * (axis.support_end - axis.support_begin);
  if (axis.outer_density != 1.0f) {
    const float integral = axis.weighted_begin + work * axis.weighted_extent;
    const float radius = abs(integral);
    const float drop = 1.0f - axis.outer_density;
    const float shoulder_integral = axis.core_half + axis.shoulder * (1.0f - 0.5f * drop);
    float offset;
    if (radius <= axis.core_half) {
      offset = radius;
    } else if (radius < shoulder_integral) {
      const float d = radius - axis.core_half;
      // Rationalized root avoids cancellation near the inner edge.
      offset = axis.core_half + 2.0f * d / (1.0f + sqrt(1.0f - 2.0f * drop * d / axis.shoulder));
    } else {
      offset = axis.core_half + axis.shoulder + (radius - shoulder_integral) / axis.outer_density;
    }
    source = axis.focus + (integral < 0.0f ? -offset : offset);
  }
  return source;
}

#ifdef __cplusplus
inline FoveatedAxis MakeAxis(float focus, float core_half, float shoulder, float outer_density,
                             float support_begin = 0.0f, float support_end = 1.0f) {
  FoveatedAxis axis{
      .focus = focus,
      .core_half = core_half,
      .shoulder = shoulder,
      .outer_density = outer_density,
      .support_begin = support_begin,
      .support_end = support_end,
      .weighted_begin = 0.0f,
      .weighted_extent = 0.0f,
  };
  axis.weighted_begin = IntegrateDensity(support_begin - focus, axis);
  axis.weighted_extent = IntegrateDensity(support_end - focus, axis) - axis.weighted_begin;
  return axis;
}

struct LayoutSettings {
  uint32_t center_x = 56u;
  uint32_t center_y = 43u;
  uint32_t center_size = 100u;
  uint32_t transition = 11u;
  uint32_t outer_density = 100u;

  bool operator==(const LayoutSettings&) const = default;
};

using LayoutField = uint32_t LayoutSettings::*;

struct LayoutRange {
  uint32_t minimum;
  uint32_t maximum;
};

inline constexpr LayoutSettings kDefaultLayout{};
inline constexpr std::array<uint32_t, 2> kDefaultCoreHalfPercent{15u, 12u};
inline constexpr std::array<uint32_t, 2> kDefaultOuterDensityPercent{49u, 52u};
inline constexpr uint32_t kMinCenterSizePercent = 1u;
inline constexpr uint32_t kMaxOuterDensityScalePercent = [] {
  const auto least_dense = std::min(kDefaultOuterDensityPercent[0], kDefaultOuterDensityPercent[1]);
  return (10000u + least_dense - 1u) / least_dense;
}();

// Work in hundredths of one percent so the slider and the actual support
// agree at the frame edges, including fractional core widths after scaling.
inline constexpr LayoutRange RangeFor(const LayoutSettings& layout, LayoutField field) {
  if (field == &LayoutSettings::outer_density) return {1u, kMaxOuterDensityScalePercent};
  if (field == &LayoutSettings::center_x || field == &LayoutSettings::center_y) {
    const auto axis = (field == &LayoutSettings::center_x ? 0u : 1u);
    const auto margin = (kDefaultCoreHalfPercent[axis] * layout.center_size + 99u) / 100u + layout.transition;
    return {margin, 100u - margin};
  }
  const auto x_room = 100u * std::min(layout.center_x, 100u - layout.center_x);
  const auto y_room = 100u * std::min(layout.center_y, 100u - layout.center_y);
  if (field == &LayoutSettings::transition) {
    return {0u, std::min(x_room - kDefaultCoreHalfPercent[0] * layout.center_size,
                         y_room - kDefaultCoreHalfPercent[1] * layout.center_size) / 100u};
  }
  return {kMinCenterSizePercent, std::min((x_room - 100u * layout.transition) / kDefaultCoreHalfPercent[0],
                                         (y_room - 100u * layout.transition) / kDefaultCoreHalfPercent[1])};
}

inline std::array<FoveatedAxis, 2> MakeCenterAxes(const LayoutSettings& layout = kDefaultLayout) {
  const std::array position{layout.center_x, layout.center_y};
  const float scale = static_cast<float>(layout.center_size) / 100.f;
  const float transition = static_cast<float>(layout.transition) / 100.f;
  const float density_scale = static_cast<float>(layout.outer_density) / 100.f;
  std::array<FoveatedAxis, 2> axes{};
  for (std::size_t axis = 0; axis < axes.size(); ++axis) {
    axes[axis] = MakeAxis(static_cast<float>(position[axis]) / 100.f,
        (static_cast<float>(kDefaultCoreHalfPercent[axis]) / 100.f) * scale,
        transition, std::min(1.f, (static_cast<float>(kDefaultOuterDensityPercent[axis]) / 100.f) * density_scale));
  }
  return axes;
}

// Preserve the global controller's selected density at the center. Integrating
// the spatial density determines how many of those samples enter the model.
inline uint32_t CompactExtent(uint32_t global_extent, const FoveatedAxis& axis) {
  if (global_extent == 0 || !std::isfinite(axis.weighted_extent) || axis.weighted_extent <= 0.f) return global_extent;
  const double fraction = std::min(1.0, static_cast<double>(axis.weighted_extent));
  return std::max(1u, static_cast<uint32_t>(std::llround(global_extent * fraction)));
}
}  // namespace renodx::addons::dlss5::foveated_nr
#endif

#ifdef RENODX_VULKAN
// Full coverage has known support endpoints. Reconstruct the integration
// terms in the shader so two axes fit the core Vulkan push-constant budget.
FoveatedAxis FullCoverageAxis(float4 shape) {
  FoveatedAxis axis;
  axis.focus = shape.x;
  axis.core_half = shape.y;
  axis.shoulder = shape.z;
  axis.outer_density = shape.w;
  axis.support_begin = 0.f;
  axis.support_end = 1.f;
  axis.weighted_begin = 0.f;
  axis.weighted_extent = 0.f;
  axis.weighted_begin = IntegrateDensity(-axis.focus, axis);
  axis.weighted_extent = IntegrateDensity(1.f - axis.focus, axis) - axis.weighted_begin;
  return axis;
}
#endif

#undef NR_FOVEATED_INLINE
#endif
