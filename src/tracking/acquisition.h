#pragma once
#include <optional>

namespace ct {
class AlignmentGuide {
  public:
    std::optional<double> started, completed;
    void begin(double now);
    void finish(double now);
};

} // namespace ct
