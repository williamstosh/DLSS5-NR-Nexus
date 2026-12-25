// SPDX-License-Identifier: GPL-3.0-only
#pragma once

namespace veyra::core {
// The Veyra backend only consumes these six upstream scene-cut thresholds.
struct SceneCadenceAnalyzer {
  struct Config {
    double sceneCutHistogramThreshold = 0.5;
    double sceneCutSadThreshold = 0.3;
    double replacementHistogramThreshold = 0.9;
    double replacementSadThreshold = 0.08;
    double flashHistogramThreshold = 0.1;
    double flashSadThreshold = 0.5;
  };
};
}
