// How long a part's open may take: one that takes longer went wrong. For the parts' records (installed.h WentWrong) and for the change of an engine beside a film (platform/core/change_over.h); measured 12-16 on an RTX 5090: 0.4 to 4 s
#pragma once
#include <cstdint>

namespace pm::components {

inline constexpr uint64_t kStuckMs = 20000;

}  // namespace pm::components
