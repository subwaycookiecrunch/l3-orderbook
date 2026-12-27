#pragma once

#include "types.hpp"

#include <algorithm>
#include <vector>

namespace l3 {

struct LatencyStats {
    double min_ns{0.0};
    double p50_ns{0.0};
    double p95_ns{0.0};
    double p99_ns{0.0};
    double p999_ns{0.0};
    double max_ns{0.0};
};

inline LatencyStats compute_latency_stats(std::vector<double>& samples_ns) {
    if (samples_ns.empty()) {
        return {};
    }
    std::sort(samples_ns.begin(), samples_ns.end());
    const std::size_t n = samples_ns.size();
    auto pct = [&](double q) -> double {
        const double pos = q * static_cast<double>(n - 1);
        return samples_ns[static_cast<std::size_t>(pos)];
    };
    return LatencyStats{
        samples_ns.front(),
        pct(0.50),
        pct(0.95),
        pct(0.99),
        pct(0.999),
        samples_ns.back(),
    };
}

} // namespace l3
