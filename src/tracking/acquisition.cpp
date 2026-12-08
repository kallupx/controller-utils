#include "acquisition.h"

namespace ct {
void AlignmentGuide::begin(double now) {
    started = now;
    completed.reset();
}
void AlignmentGuide::finish(double now) {
    started.reset();
    completed = now;
}
} // namespace ct
