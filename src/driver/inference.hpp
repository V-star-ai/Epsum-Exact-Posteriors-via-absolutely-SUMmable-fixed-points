#pragma once
// Sequential inference with fixed rectangular loop templates and one global deadline.
#include "driver/runtime.hpp"
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>
namespace redip::driver {
struct InferenceOptions {
    std::vector<int> numerator_degrees;
    std::vector<int> denominator_degrees;
    double timeout_seconds = 60.0;
    size_t memory_limit_bytes = 0;
    std::string log_file;
    bool lightweight = true;
};
// Each loop uses the same degree bounds; loop-free programs need no bounds.
// One complete inference, including supervision and its own block history.
// Invalid input and infrastructure failures throw; mathematical outcomes are returned.
nlohmann::json infer(const std::string &program_file, const InferenceOptions &options);

struct InferenceResult {
    std::string status;
    std::optional<std::string> certificate;
    std::optional<std::string> posterior;
};
InferenceResult infer_worker(const std::string &program_file,
                             const std::vector<int> &numerator_degrees,
                             const std::vector<int> &denominator_degrees,
                             PhaseClock &clock, bool lightweight = true);
nlohmann::json result_json(const InferenceResult &result);
} // namespace redip::driver
