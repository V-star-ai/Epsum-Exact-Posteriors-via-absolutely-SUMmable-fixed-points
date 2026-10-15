// Exact posteriors, certification failure stages, and sequential statistics.
#include "algebra/algebra.hpp"
#include "baseline.hpp"
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

using nlohmann::json;
using redip::baseline::InferenceOptions;
namespace fs = std::filesystem;
namespace {
size_t checks = 0;
void check(bool condition, const std::string &message) {
    ++checks;
    if (!condition)
        throw std::runtime_error(message);
}
class TemporaryDirectory {
  public:
    fs::path path;
    TemporaryDirectory() {
        std::string pattern = (fs::temp_directory_path() / "esop-inference-XXXXXX").string();
        const char *created = mkdtemp(pattern.data());
        if (!created)
            throw std::runtime_error("Cannot create test directory.");
        path = created;
    }
    ~TemporaryDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    fs::path program(const std::string &name, const std::string &source) const {
        const auto file = path / name;
        std::ofstream output(file);
        output << source;
        if (!output)
            throw std::runtime_error("Cannot write test program.");
        return file;
    }
};
void timing_consistent(const json &result) {
    const auto &statistics = result.at("statistics");
    const auto &timing = statistics.at("timing");
    for (const auto &[name, seconds] : timing.items())
        check(seconds.is_number() && seconds.get<double>() >= 0 &&
                  std::isfinite(seconds.get<double>()),
              "Invalid timing: " + name);
    check(timing.at("total_seconds").get<double>() ==
              timing.at("synthesis_seconds").get<double>() +
                  timing.at("certification_seconds").get<double>(),
          "Internal phases do not partition total time.");
    check(timing.at("certification_seconds").get<double>() + 1e-12 >=
              timing.at("positivity_seconds").get<double>() +
                  timing.at("finite_mass_seconds").get<double>() +
                  timing.at("runtime_setup_seconds").get<double>(),
          "Certification time excludes a diagnostic interval.");
    check(result.at("failure_stage") == statistics.at("failure_stage"), "Failure stages disagree.");
    for (const auto &candidate : statistics.at("candidates")) {
        check(candidate.at("generation_seconds").get<double>() >= 0,
              "Candidate generation time is absent.");
        check(candidate.at("certification").at("seconds").get<double>() >= 0,
              "Candidate certification time is absent.");
        check(candidate.at("positivity").at("seconds").get<double>() >= 0,
              "Positivity time is absent.");
        check(candidate.at("positivity").at("kernel_seconds").get<double>() >= 0,
              "Python kernel time is absent.");
    }
}
void fixed_dense_search(const json &result, const std::vector<int> &n, const std::vector<int> &d,
                        size_t expected_requests = 1) {
    const auto &statistics = result.at("statistics");
    check(statistics.at("template").at("numerator_degrees") == n &&
              statistics.at("template").at("denominator_degrees") == d,
          "Requested per-variable bounds changed.");
    size_t numerator_count = 1, denominator_count = 1;
    for (int degree : n)
        numerator_count *= static_cast<size_t>(degree) + 1;
    for (int degree : d)
        denominator_count *= static_cast<size_t>(degree) + 1;
    for (const auto &search : statistics.at("searches")) {
        check(search.at("numerator_parameters") == numerator_count &&
                  search.at("denominator_parameters") == denominator_count - 1 &&
                  search.at("template_parameters") == numerator_count + denominator_count - 1,
              "The requested dense rectangle was not constructed.");
        check(search.at("completed") == true, "Search completion was not recorded.");
        check(search.at("candidate_requests").at("started") == expected_requests &&
                  search.at("candidate_requests").at("completed") == expected_requests,
              "Baseline made an incorrect number of candidate requests per loop.");
        check(search.at("smt_checks").at("started") == search.at("smt_checks").at("completed"),
              "Completed SMT check counters disagree.");
        const auto &constraints = search.at("constraints");
        check(constraints.at("raw").contains("terms") &&
                  constraints.at("raw").contains("parameters") &&
                  constraints.at("preprocessed").contains("equation_terms") &&
                  constraints.at("preprocessed").contains("parameters"),
              "Raw or preprocessed constraint statistics are absent.");
    }
}
void failure(const json &result, const std::string &status, const std::string &stage) {
    check(result.at("status") == status && result.at("failure_stage") == stage,
          "Incorrect failure status or stage: " + result.dump());
    check(result.at("posterior").is_null() && result.at("certificate").is_null(),
          "Uncertified inference returned a posterior or accepted certificate.");
    timing_consistent(result);
}
} // namespace

int main(int argc, char **argv) {
    try {
        const fs::path root = argc > 1
                                  ? fs::absolute(argv[1])
                                  : fs::path(__FILE__).parent_path().parent_path().parent_path();
        const auto programs = root / "tests/programs";
        TemporaryDirectory temporary;
        auto run = [&](const fs::path &file, std::vector<int> n, std::vector<int> d,
                       const fs::path &log = {}) {
            InferenceOptions options;
            options.numerator_degrees = std::move(n);
            options.denominator_degrees = std::move(d);
            options.timeout_seconds = 20;
            options.positivity_file = (root / "baseline/src/positivity.py").string();
            options.log_file = log.string();
            return redip::baseline::infer(file.string(), options);
        };
        check(InferenceOptions{}.timeout_seconds == 60.0,
              "The public API default deadline changed.");
        const auto one_ring = redip::make_ring({"X0"});
        const redip::RationalFunction one(one_ring, redip::Scalar(1));
        const redip::RationalFunction X(redip::Poly::variable(one_ring, 0));
        const auto reset = run(programs / "deterministic_reset.pgcl", {3}, {0});
        check(reset.at("status") == "success" && reset.at("failure_stage").is_null(),
              "Deterministic reset was not certified.");
        check(reset.at("posterior") == one.str() &&
                  reset.at("certificate") == (one + X.pow(3)).str() &&
                  reset.at("statistics").at("input").at("distribution") == X.pow(3).str(),
              "Exact reset input, invariant, or posterior changed.");
        check(reset.at("statistics").at("candidates").at(0).at("finite_mass").at("mass") == "2",
              "Finite occupation mass was not recorded exactly.");
        timing_consistent(reset);
        fixed_dense_search(reset, {3}, {0});

        const auto adapter = temporary.program("timed_positivity.py", R"PY(
import json
import sys
import time
time.sleep(0.05)
print(json.dumps({"ready": True}), flush=True)
for line in sys.stdin:
    json.loads(line)
    time.sleep(0.15)
    print(json.dumps({"prepared": True}), flush=True)
    assert json.loads(sys.stdin.readline()) == {"check": True}
    started = time.monotonic()
    time.sleep(0.02)
    print(json.dumps({"decision": "accepted", "reason": "test adapter",
                      "seconds": time.monotonic() - started}), flush=True)
)PY");
        InferenceOptions staged;
        staged.numerator_degrees = {3};
        staged.denominator_degrees = {0};
        staged.positivity_file = adapter.string();
        const auto handoff = redip::baseline::infer(
            (programs / "deterministic_reset.pgcl").string(), staged);
        check(handoff.at("status") == "success", "Prepared positivity handoff failed.");
        timing_consistent(handoff);
        const auto &handoff_timing = handoff.at("statistics").at("timing");
        check(handoff_timing.at("runtime_setup_seconds").get<double>() >= 0.049,
              "Python initialization was not included in its setup interval.");
        check(handoff_timing.at("certification_seconds").get<double>() >=
                  handoff_timing.at("runtime_setup_seconds").get<double>() + 0.169,
              "Backend setup and candidate conversion were not charged to certification.");
        check(handoff_timing.at("positivity_seconds").get<double>() >= 0.019,
              "The prepared positivity call was not charged to certification.");
        check(handoff.at("statistics").at("candidates").at(0).at("certification")
                      .at("seconds").get<double>() >=
                  handoff_timing.at("runtime_setup_seconds").get<double>() + 0.169,
              "Candidate certification time excludes backend setup or conversion.");

        const auto waiting_adapter = temporary.program("waiting_positivity.py", R"PY(
import json
import sys
import time
print(json.dumps({"ready": True}), flush=True)
json.loads(sys.stdin.readline())
while True:
    time.sleep(1)
)PY");
        staged.positivity_file = waiting_adapter.string();
        staged.timeout_seconds = 1;
        const auto conversion_timeout = redip::baseline::infer(
            (programs / "deterministic_reset.pgcl").string(), staged);
        check(conversion_timeout.at("status") == "timeout" &&
                  conversion_timeout.at("failure_stage") == "certification",
              "Conversion timeout has an incorrect status or failure stage.");
        const auto &interrupted = conversion_timeout.at("statistics");
        const auto &partial_timing = interrupted.at("timing");
        check(partial_timing.at("total_seconds").get<double>() ==
                  partial_timing.at("synthesis_seconds").get<double>() +
                      partial_timing.at("certification_seconds").get<double>(),
              "Interrupted conversion phases do not partition total time.");
        check(interrupted.at("termination").at("phase") == "certification" &&
                  interrupted.at("candidates").at(0).at("certification").at("decision") ==
                      "interrupted" &&
                  interrupted.at("candidates").at(0).at("certification").at("seconds")
                          .get<double>() > 0 &&
                  interrupted.at("timing").at("positivity_seconds") == 0 &&
                  interrupted.at("timing").at("finite_mass_seconds") == 0,
              "Conversion timeout was not attributed to the certification phase.");

        const auto small = run(programs / "deterministic_reset.pgcl", {0}, {0});
        failure(small, "notfound", "synthesis");
        fixed_dense_search(small, {0}, {0});
        check(small.at("statistics").at("candidates").empty() &&
                  !small.at("statistics").contains("positivity_runtime") &&
                  small.at("statistics").at("timing").at("certification_seconds") == 0,
              "An unsatisfiable template invoked certification.");

        const auto infinite = temporary.program("infinite.pgcl", "nat x:=0; while(true){x:=x+1;}");
        const auto mass = run(infinite, {0}, {1});
        failure(mass, "unknown", "finite_mass");
        fixed_dense_search(mass, {0}, {1}, 2);
        check(mass.at("statistics").at("candidates").size() == 1 &&
                  mass.at("reason").get<std::string>().find("exhaust") != std::string::npos,
              "Finite-mass rejection did not exhaust the remaining template candidates.");
        const auto &mass_candidate = mass.at("statistics").at("candidates").at(0);
        check(mass_candidate.at("positivity").at("decision") == "accepted" &&
                  mass_candidate.at("finite_mass").at("decision") == "unknown" &&
                  mass_candidate.at("finite_mass").at("pole") == "1",
              "The pole at one was not attributed to finite-mass certification.");

        const auto gap =
            temporary.program("gap.pgcl", "nat x:=1; nat y:=0; while(x=1){"
                                          "if(y=0){y:=2;}else{{x:=0;}[1/2]{y:=y+1;}}}");
        const auto positive = run(gap, {1, 2}, {0, 1});
        failure(positive, "unknown", "positivity");
        fixed_dense_search(positive, {1, 2}, {0, 1}, 2);
        check(positive.at("statistics").at("candidates").size() == 1 &&
                  positive.at("reason").get<std::string>().find("exhaust") != std::string::npos,
              "Inconclusive positivity did not exhaust the remaining template candidates.");
        const auto &positive_candidate = positive.at("statistics").at("candidates").at(0);
        check(positive_candidate.at("positivity").at("decision") == "unknown" &&
                  positive_candidate.at("finite_mass").at("decision") == "not_run" &&
                  positive.at("statistics").at("timing").at("finite_mass_seconds") == 0,
              "Finite-mass certification ran after a positivity failure.");

        const auto two_ring = redip::make_ring({"X0", "X1"});
        const redip::RationalFunction A(redip::Poly::variable(two_ring, 0));
        const redip::RationalFunction B(redip::Poly::variable(two_ring, 1));
        const redip::RationalFunction unit(two_ring, redip::Scalar(1));
        const redip::RationalFunction half(two_ring, redip::Scalar(1, 2));
        const auto geometric = run(programs / "geometric_counter.pgcl", {1, 0}, {0, 1});
        check(geometric.at("status") == "success" &&
                  geometric.at("posterior") == (half / (unit - half * B)).str(),
              "The geometric loop returned an incorrect rational posterior.");
        check(geometric.at("statistics").at("candidates").at(0).at("finite_mass").at("mass") == "3",
              "The geometric occupation mass was not evaluated exactly.");
        timing_consistent(geometric);
        fixed_dense_search(geometric, {1, 0}, {0, 1});
        const auto log = temporary.path / "sequential.jsonl";
        const auto sequential = run(programs / "sequential_distribution.pgcl", {1, 1}, {0, 0}, log);
        check(sequential.at("status") == "success" &&
                  sequential.at("posterior") == ((unit + A) * half).str(),
              "Sequential loops lost the random input distribution.");
        const auto &blocks = sequential.at("statistics").at("blocks");
        check(blocks.size() == 2 && blocks.at(0).at("kind") == "loop" &&
                  blocks.at(1).at("kind") == "loop" &&
                  blocks.at(0).at("posterior") == ((unit + B) * half).str() &&
                  blocks.at(1).at("input") == blocks.at(0).at("posterior"),
              "Sequential loop handoff changed the exact joint distribution.");
        check(blocks.at(0).at("runtime_setup_seconds").get<double>() > 0 &&
                  blocks.at(1).at("runtime_setup_seconds") == 0,
              "The positivity runtime was restarted for the second loop.");
        check(sequential.at("statistics").at("searches").size() == 2 &&
                  sequential.at("statistics").at("candidates").size() == 2,
              "Sequential loops did not use one fixed-template search each.");
        timing_consistent(sequential);
        fixed_dense_search(sequential, {1, 1}, {0, 0});
        std::ifstream stream(log);
        std::string line;
        size_t runtime_events = 0, result_events = 0;
        while (std::getline(stream, line)) {
            const auto record = json::parse(line);
            if (record.at("event") == "positivity_runtime")
                ++runtime_events;
            if (record.at("event") == "result") {
                ++result_events;
                check(record.at("data") == sequential, "Logged and returned results differ.");
            }
        }
        check(runtime_events == 1 && result_events == 1,
              "The event log lost the single runtime setup or final result.");

        const auto free = run(programs / "loop_free_reset.pgcl", {}, {});
        check(free.at("status") == "success" && free.at("posterior") == B.str(),
              "Loop-free reset did not reduce the distribution to its exact polynomial.");
        const auto &free_statistics = free.at("statistics");
        check(free_statistics.at("blocks").size() == 1 &&
                  free_statistics.at("blocks").at(0).at("kind") == "loop_free" &&
                  free_statistics.at("blocks").at(0).at("statement_count") == 2 &&
                  free_statistics.at("searches").empty() &&
                  free_statistics.at("candidates").empty() &&
                  !free_statistics.contains("positivity_runtime") &&
                  free_statistics.at("timing").at("certification_seconds") == 0 &&
                  free_statistics.at("timing").at("runtime_setup_seconds") == 0 &&
                  free_statistics.at("timing").at("synthesis_seconds").get<double>() > 0,
              "Loop-free execution incorrectly invoked synthesis search or certification.");
        timing_consistent(free);
        std::cout << checks << " baseline inference checks passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "baseline inference: " << error.what() << '\n';
        return 1;
    }
}
