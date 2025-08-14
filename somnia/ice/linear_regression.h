#pragma once

#include "somnia/ice/bloom_filter.h"
#include "somnia/ice/common.h"
#include "somnia/ice/parameters.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/blake.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"

namespace somnia::ice::internal {

struct Line2D {
  double gradient = 0.0;
  double intercept = 0.0;

  double Evaluate(double x) const {
    return x * gradient + intercept;
  }
};

struct StreamingLinearRegression {
  void AddSample(double x, double y) {
    num_samples++;
    sum_x += x;
    sum_x2 += x * x;
    sum_xy += x * y;
    sum_y += y;
    sum_y2 += y * y;
  }

  Line2D Finalise() const {
    double denom = (static_cast<double>(num_samples) * sum_x2 - (sum_x * sum_x));
    if (denom == 0) {
      // This is a singular matrix.
      return Line2D{};
    }

    double gradient = (static_cast<double>(num_samples) * sum_xy - sum_x * sum_y) / denom;
    double intercept = (sum_y * sum_x2 - sum_x * sum_xy) / denom;
    return Line2D{gradient, intercept};
  }

private:
  std::size_t num_samples = 0;
  double sum_x = 0.0;
  double sum_x2 = 0.0;
  double sum_xy = 0.0;
  double sum_y = 0.0;
  double sum_y2 = 0.0;
};

}  // namespace somnia::ice::internal