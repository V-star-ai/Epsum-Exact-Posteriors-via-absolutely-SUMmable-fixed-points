#pragma once
// Exact CLI value validation, shared by the inference and benchmark executables.
#include <charconv>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace redip::driver {
inline std::vector<std::string> normalize_options(int argc, char **argv) {
    std::vector<std::string> result;
    for (int i = 0; i < argc; ++i) {
        std::string argument = argv[i];
        const auto equals = argument.find('=');
        if (argument.starts_with("--") && equals != std::string::npos) {
            result.push_back(argument.substr(0, equals));
            result.push_back(argument.substr(equals + 1));
        } else
            result.push_back(std::move(argument));
    }
    return result;
}
inline std::vector<int> parse_degrees(const std::string &text) {
    std::vector<int> result;
    size_t begin = 0;
    do {
        const size_t end = text.find(',', begin);
        std::string token = text.substr(begin, end == std::string::npos ? end : end - begin);
        const auto first = token.find_first_not_of(" \t\r\n");
        if (first != std::string::npos)
            token = token.substr(first, token.find_last_not_of(" \t\r\n") - first + 1);
        if (!token.empty() && token[0] == '+') {
            token.erase(0, 1);
            if (!token.empty() && token[0] == '-')
                throw std::invalid_argument(
                    "Degrees must be comma-separated nonnegative integers.");
        }
        int value = 0;
        const auto [last, error] =
            std::from_chars(token.data(), token.data() + token.size(), value);
        if (error != std::errc() || last != token.data() + token.size() || value < 0)
            throw std::invalid_argument("Degrees must be comma-separated nonnegative integers.");
        result.push_back(value);
        if (end == std::string::npos)
            break;
        begin = end + 1;
    } while (true);
    return result;
}
inline double parse_timeout(const std::string &value) {
    size_t used = 0;
    double timeout;
    try {
        timeout = std::stod(value, &used);
    } catch (...) {
        throw std::invalid_argument("The timeout must be a positive finite number of seconds.");
    }
    if (used != value.size() || !std::isfinite(timeout) || timeout <= 0)
        throw std::invalid_argument("The timeout must be a positive finite number of seconds.");
    return timeout;
}
inline size_t parse_memory_limit(const std::string &value) {
    size_t mib = 0;
    const auto [last, error] = std::from_chars(value.data(), value.data() + value.size(), mib);
    constexpr size_t unit = 1024 * 1024;
    if (error != std::errc() || last != value.data() + value.size() ||
        mib > std::numeric_limits<size_t>::max() / unit)
        throw std::invalid_argument("Memory must be a nonnegative integer number of MiB.");
    return mib * unit;
}
} // namespace redip::driver
