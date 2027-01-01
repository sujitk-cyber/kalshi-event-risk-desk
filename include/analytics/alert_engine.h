#pragma once

#include "analytics/models.h"

#include <unordered_map>
#include <vector>

namespace analytics {

// Thresholds are in cents (see models.h): a 5.0 jump threshold fires when the
// mid moves by 5c ($0.05, i.e. 5 probability points) between snapshots.
// Not thread-safe; callers must serialize Evaluate().
class AlertEngine {
 public:
  AlertEngine(double jump_threshold = 5.0, double spread_threshold = 10.0);
  std::vector<Alert> Evaluate(const FeatureRow &feature);

 private:
  double jump_threshold_;
  double spread_threshold_;
  std::unordered_map<std::string, FeatureRow> last_feature_;
};

}  // namespace analytics
