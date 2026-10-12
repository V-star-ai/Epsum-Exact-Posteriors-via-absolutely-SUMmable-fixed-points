#pragma once
#include <cstddef>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace redip::baseline {
struct InferenceOptions {
    std::vector<int> numerator_degrees;
    std::vector<int> denominator_degrees;
    double timeout_seconds = 60.0;
    size_t memory_limit_bytes = 0;
    std::string log_file;
    std::string python_executable = "python3";
    std::string positivity_file;
};

// Fixed dense templates, sequential composition and one global deadline.
// Unsuccessful positivity or finite-mass certification returns unknown.
nlohmann::json infer(const std::string &program_file, const InferenceOptions &options);
} // namespace redip::baseline
