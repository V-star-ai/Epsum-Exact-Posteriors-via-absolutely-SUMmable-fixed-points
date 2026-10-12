// Public fixed-template inference CLI. Non-success decisions have exit status 1.
#include "driver/inference.hpp"
#include "driver/options.hpp"
#include <iostream>

namespace {
void usage(std::ostream &out) {
    out << "Usage: redip-infer PROGRAM [--numerator N1,N2,... --denominator D1,D2,...]\n"
           "                   [--timeout 60]\n"
           "                   [--memory-mb 0] [--log FILE] [--lightweight true|false]\n"
           "Exact fixed-template posterior inference with unified certification.\n";
}
} // namespace
int main(int argc, char **argv) {
    using namespace redip::driver;
    try {
        std::string path;
        InferenceOptions options;
        const auto arguments = normalize_options(argc, argv);
        for (size_t i = 1; i < arguments.size(); ++i) {
            const std::string option = arguments[i];
            if (option == "--help" || option == "-h") {
                usage(std::cout);
                return 0;
            }
            if (option == "--numerator" || option == "--denominator" || option == "--timeout" ||
                option == "--log" || option == "--memory-mb" || option == "--lightweight") {
                if (++i >= arguments.size())
                    throw std::invalid_argument("Missing value for " + option + ".");
                if (option == "--numerator")
                    options.numerator_degrees = parse_degrees(arguments[i]);
                if (option == "--denominator")
                    options.denominator_degrees = parse_degrees(arguments[i]);
                if (option == "--timeout")
                    options.timeout_seconds = parse_timeout(arguments[i]);
                if (option == "--log") {
                    if (arguments[i].empty())
                        throw std::invalid_argument("The statistics log path must not be empty.");
                    options.log_file = arguments[i];
                }
                if (option == "--memory-mb")
                    options.memory_limit_bytes = parse_memory_limit(arguments[i]);
                if (option == "--lightweight") {
                    if (arguments[i] != "true" && arguments[i] != "false")
                        throw std::invalid_argument("Lightweight must be true or false.");
                    options.lightweight = arguments[i] == "true";
                }
                continue;
            }
            if (!option.empty() && option.front() == '-')
                throw std::invalid_argument("Unknown option: " + option);
            if (!path.empty())
                throw std::invalid_argument("Expected one program file.");
            path = option;
        }
        const auto result = infer(path, options);
        std::cout << result.dump(2) << '\n';
        return result.at("status") == "success" ? 0 : 1;
    } catch (const std::invalid_argument &error) {
        std::cerr << "redip-infer: " << error.what() << '\n';
        usage(std::cerr);
        return 2;
    } catch (const std::exception &error) {
        std::cerr << "redip-infer: internal error: " << error.what() << '\n';
        return 1;
    }
}
