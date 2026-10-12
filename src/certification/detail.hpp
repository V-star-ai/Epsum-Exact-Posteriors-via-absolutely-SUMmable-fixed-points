#pragma once
#include "certification/polydisc.hpp"
#include <chrono>
#include <optional>

namespace redip::certification::detail {
inline double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
inline bool expired(double deadline) {
    return now() >= deadline;
}
inline Scalar absolute(const Scalar &value) {
    return value.sign() < 0 ? -value : value;
}
inline unsigned long total_degree(const Exponent &exponent) {
    unsigned long total = 0;
    for (auto power : exponent) {
        if (power > std::numeric_limits<unsigned long>::max() - total)
            return std::numeric_limits<unsigned long>::max();
        total += power;
    }
    return total;
}
std::optional<size_t> affine_variable(const Terms &, size_t variables);
} // namespace redip::certification::detail
