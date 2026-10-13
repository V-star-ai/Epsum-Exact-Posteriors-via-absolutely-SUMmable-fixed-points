// End-to-end mathematical and operational tests through the native watchdog.
#include "driver/inference.hpp"
#include "driver/runtime.hpp"
#include "frontend/program.hpp"
#include "semantics/transformer.hpp"
#include "synthesis/synthesis.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>
using namespace redip::driver;
namespace fs = std::filesystem;
void check(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}
nlohmann::json run(const fs::path &file, std::vector<int> n, std::vector<int> d,
                   double timeout = 10, bool lightweight = true) {
    auto result = infer(file.string(),
                        InferenceOptions{std::move(n), std::move(d), timeout, 0, {}, lightweight});
    const auto &timing = result.at("statistics").at("timing");
    const double synthesis = timing.at("synthesis_seconds").get<double>();
    const double certification = timing.at("certification_seconds").get<double>();
    check(synthesis >= 0 && certification >= 0 &&
              timing.at("total_seconds").get<double>() == synthesis + certification,
          "phase totals do not partition the internal elapsed time");
    return result;
}
void check_direct_certification(const nlohmann::json &result) {
    const auto &statistics = result.at("statistics");
    check(statistics["template"]["lightweight"] == false,
          "direct-only configuration was not recorded");
    check(!statistics["candidates"].empty(), "direct-only inference checked no candidates");
    for (const auto &candidate : statistics["candidates"]) {
        const auto &certification = candidate.at("certification");
        check(certification["method"] == "nra_direct" &&
                  certification["method_counts"].size() == 1 &&
                  certification["method_counts"]["nra_direct"]["attempts"] == 1 &&
                  certification["method_counts"]["nra_direct"]["completed"] == 1 &&
                  certification["stages"].size() == 1 &&
                  certification["stages"][0]["method"] == "nra_direct" &&
                  certification["stages"][0]["completed"] == true,
              "direct-only API call used a lightweight certification method");
    }
}
int main(int argc, char **argv) {
    try {
        fs::path root =
            argc > 1 ? fs::path(argv[1]) : fs::path(__FILE__).parent_path().parent_path();
        auto program = root / "tests/programs";
        auto reset = run(program / "reset_walk.pgcl", {1, 1}, {1, 1});
        check(reset["status"] == "success", "running example did not succeed");
        check(reset.size() == 5 && reset["schema_version"] == 2, "public result schema changed");
        check(reset["statistics"]["timing"]["synthesis_seconds"].get<double>() > 0 &&
                  reset["statistics"]["timing"]["certification_seconds"].get<double>() > 0,
              "phase times absent");
        const auto &reset_stats = reset.at("statistics");
        check(InferenceOptions{}.lightweight && reset_stats["template"]["lightweight"] == true,
              "lightweight certification is not enabled by default");
        check(reset_stats["template"]["numerator_degrees"] == std::vector<int>({1, 1}),
              "requested template degrees absent from statistics");
        check(reset_stats["template"]["variable_count"] == 2, "program dimensions absent");
        check(reset_stats["template"]["literal_assignments"] ==
                  nlohmann::json{{"initialization", 2}, {"body", 1}},
              "literal assignments were not counted from source syntax");
        check(!reset_stats["searches"].empty() && !reset_stats["candidates"].empty(),
              "constraint or candidate records absent");
        for (const auto &candidate : reset_stats["candidates"]) {
            check(candidate["generation_seconds"].get<double>() >= 0,
                  "candidate generation time absent");
            check(candidate["certification"]["seconds"].get<double>() >= 0,
                  "candidate certification time absent");
            check(candidate["certification"]["method"] != "none", "candidate method absent");
            check(candidate.contains("candidate_request") && candidate.contains("candidate_source"),
                  "candidate request/source absent");
            check(!candidate["certification"]["method_counts"].empty(), "method counts absent");
            check(candidate["certification"]["denominator"]["before"]["terms"].get<size_t>() > 0,
                  "candidate denominator shape absent");
        }
        check(reset_stats["candidates"].back()["certification"]["decision"] == "zero_free",
              "accepted candidate was not recorded");
        check(reset_stats["candidates"].back()["certificate"] == reset["certificate"],
              "final certificate differs from candidate history");
        check(!reset.contains("synthesis_seconds") && !reset.contains("certification_seconds"),
              "phase times duplicated outside statistics");
        check(reset_stats["candidates"].size() >= 2 &&
                  reset_stats["candidates"][0]["certification"]["decision"] == "has_zero",
              "single-call candidate rejection/continuation was lost");
        auto reset_direct = run(program / "reset_walk.pgcl", {1, 1}, {1, 1}, 10, false);
        check(reset_direct["status"] == "success" &&
                  reset_direct["posterior"] == reset["posterior"],
              "direct-only certification changed the exact posterior");
        check_direct_certification(reset_direct);
        for (const auto &search : reset_stats["searches"]) {
            check(search["completed"] == true, "finished search lacks completion marker");
            check(search["candidate_requests"]["started"] ==
                      search["candidate_requests"]["completed"],
                  "finished candidate requests are incomplete");
            check(search["smt_checks"]["started"] == search["smt_checks"]["completed"],
                  "finished SMT checks are incomplete");
        }
        // A constant template fixes the sole parameter exactly.
        auto empty = run(program / "empty_guard.pgcl", {0}, {0});
        check(empty["status"] == "success", "empty guard failed");
        check(empty["statistics"]["candidates"].size() == 1 &&
                  empty["statistics"]["candidates"][0]["index"] == 0,
              "independent API calls leaked candidate histories");
        check(empty["statistics"]["searches"][0]["candidate_source"] == "exact_reconstruction" &&
                  empty["statistics"]["searches"][0]["smt_checks"]["started"] == 0,
              "exact reconstruction was counted as SMT");
        check(InferenceOptions{}.timeout_seconds == 60.0, "wrong API default timeout");
        const auto literal_syntax = redip::frontend::parse_program(
            "const c:=3; nat x:=0; x:=1+2; x:=c; x:=bernoulli(1/2); "
            "while(x<1){if(x=0){x:=7;}else{x:=x+1;} x:=0;}");
        check(literal_syntax.literal_assignments_initialization == 1 &&
                  literal_syntax.literal_assignments_body == 2,
              "literal counts include normalized constants or sampling");
        {
            const auto isolated =
                fs::temp_directory_path() / ("redip-one-call-" + std::to_string(getpid()));
            fs::create_directory(isolated);
            const auto original = fs::current_path();
            const auto fixture = fs::absolute(program / "empty_guard.pgcl");
            fs::current_path(isolated);
            auto once = infer(fixture.string(), InferenceOptions{{1}, {0}});
            fs::current_path(original);
            check(once["status"] == "success" && fs::is_empty(isolated),
                  "one-call API created unrequested benchmark output");
            fs::remove(isolated);
        }
        auto bad = run(program / "nonterminating.pgcl", {1}, {1});
        check(bad["status"] == "notfound", "nontermination confused with success");
        auto small = run(program / "reset_walk.pgcl", {0, 0}, {0, 0});
        check(small["status"] == "notfound", "insufficient fixed template did not report UNSAT");
        auto algebraic = run(program / "algebraic_walk.pgcl", {1}, {1});
        check(algebraic["status"] == "success", "algebraic candidate inference failed");
        check(algebraic["certificate"].get<std::string>().find("RootOf") != std::string::npos,
              "algebraic model was not exact");
        auto finite_reset = run(program / "deterministic_reset.pgcl", {3}, {0});
        check(finite_reset["status"] == "success", "rectangular search failed");
        bool invalid = false;
        try {
            run(program / "reset_walk.pgcl", {1}, {1});
        } catch (const std::invalid_argument &) {
            invalid = true;
        }
        check(invalid, "wrong degree tuple was not an input error");
        {
            const auto path = fs::temp_directory_path() /
                              ("redip-capacity-" + std::to_string(getpid()) + ".pgcl");
            std::ofstream file(path);
            file << "nat x:=1; x:=x+18446744073709551615; while(false){skip;}";
            file.close();
            auto capacity = run(path, {1}, {0});
            fs::remove(path);
            check(capacity["status"] == "unknown" && capacity.size() == 5,
                  "valid oversized exponents must report inconclusive capacity");
            check(capacity["certificate"].is_null() && capacity["posterior"].is_null(),
                  "capacity failure returned a false certificate");
        }
        auto sequential = run(program / "sequential_loops.pgcl", {2, 2}, {0, 0});
        check(sequential["status"] == "success", "sequential counting loops failed");
        const auto &blocks = sequential["statistics"]["blocks"];
        check(blocks.size() == 4 && blocks[0]["kind"] == "loop" &&
                  blocks[1]["kind"] == "loop_free" && blocks[2]["kind"] == "loop" &&
                  blocks[3]["kind"] == "loop_free",
              "sequential program was not split into four ordered blocks");
        auto ring = redip::make_ring({"X0", "X1"});
        redip::RationalFunction X(redip::Poly::variable(ring, 0));
        redip::RationalFunction Y(redip::Poly::variable(ring, 1));
        redip::RationalFunction one(ring, redip::Scalar(1));
        check(sequential["posterior"] == Y.pow(3).str(),
              "sequential composition returned the wrong final distribution");
        check(blocks[0]["posterior"] == Y.pow(2).str() &&
                  blocks[1]["posterior"] == X.pow(2).str() &&
                  blocks[2]["posterior"] == Y.pow(2).str(),
              "block outputs did not preserve the intermediate distributions");
        for (size_t index = 0; index < blocks.size(); ++index) {
            check(blocks[index]["status"] == "success", "completed block lacks success status");
            if (index > 0)
                check(blocks[index]["input"] == blocks[index - 1]["posterior"],
                      "a block did not receive the preceding output");
        }
        check(blocks[1]["certification_seconds"] == 0 &&
                  blocks[1]["synthesis_seconds"].get<double>() > 0 &&
                  blocks[3]["synthesis_seconds"] == 0 &&
                  blocks[3]["certification_seconds"].get<double>() > 0 &&
                  blocks[1]["certificate"].is_null() && blocks[3]["certificate"].is_null(),
              "intermediate work or final output work was charged to the wrong phase");
        auto stochastic = run(program / "sequential_distribution.pgcl", {1, 1}, {0, 0});
        check(stochastic["status"] == "success" &&
                  stochastic["posterior"] == ((one + X) / (one + one)).reduced().str() &&
                  stochastic["statistics"]["blocks"][0]["posterior"] ==
                      ((one + Y) / (one + one)).reduced().str(),
              "sequential loops lost a stochastic intermediate distribution");
        auto rational = run(program / "sequential_rational.pgcl", {1, 1}, {1, 1});
        check(rational["status"] == "success" && rational["posterior"] == one.str(),
              "rational intermediate distribution failed sequential inference");
        check(rational["statistics"]["blocks"][0]["posterior"] ==
                  (one / (one + one - Y)).reduced().str() &&
                  rational["statistics"]["blocks"][1]["posterior"] ==
                      (Y / (one + one - Y)).reduced().str(),
              "infinite-support block outputs were not passed exactly");
        auto rational_direct = run(program / "sequential_rational.pgcl", {1, 1}, {1, 1}, 10, false);
        check(rational_direct["status"] == "success" &&
                  rational_direct["posterior"] == rational["posterior"],
              "direct-only sequential inference changed the exact posterior");
        check_direct_certification(rational_direct);
        for (size_t index = 0; index < rational["statistics"]["blocks"].size(); ++index)
            check(rational_direct["statistics"]["blocks"][index]["posterior"] ==
                      rational["statistics"]["blocks"][index]["posterior"],
                  "direct-only sequential inference changed an intermediate distribution");
        auto direct = run(program / "loop_free.pgcl", {}, {});
        check(direct["status"] == "success" &&
                  direct["posterior"] == (X * Y.pow(3) / (one + one - X)).reduced().str(),
              "loop-free inference did not transform the independent input");
        check(direct["certificate"].is_null() &&
                  direct["statistics"]["blocks"].size() == 1 &&
                  direct["statistics"]["blocks"][0]["kind"] == "loop_free" &&
                  direct["statistics"]["timing"]["certification_seconds"] == 0 &&
                  direct["statistics"]["timing"]["synthesis_seconds"].get<double>() > 0 &&
                  direct["statistics"]["candidates"].empty() &&
                  direct["statistics"]["searches"].empty(),
              "loop-free inference has incorrect synthesis or certification accounting");
        check(direct["statistics"]["input"]["distribution"] ==
                  (Y / (one + one - X)).reduced().str(),
              "independent declaration inputs were not recorded");
        auto reduced = run(program / "loop_free_reset.pgcl", {}, {});
        check(reduced["status"] == "success" && reduced["posterior"] == Y.str(),
              "loop-free reset did not reduce the rational posterior");
        auto failure = run(program / "sequential_failure.pgcl", {1}, {0});
        check(failure["status"] == "notfound" && failure["posterior"].is_null(),
              "failure in the second loop returned a final posterior");
        const auto &failed_blocks = failure["statistics"]["blocks"];
        check(failed_blocks.size() == 4 && failed_blocks[0]["status"] == "success" &&
                  failed_blocks[1]["status"] == "success" &&
                  failed_blocks[2]["status"] == "notfound" &&
                  failed_blocks[3]["status"] == "pending",
              "failed sequential inference lost completed or unexecuted block records");
        auto timed = run_supervised(
            [](PhaseClock &clock) -> nlohmann::json {
                clock.enter_phase(Phase::Synthesis);
                for (;;) {
                }
            },
            0.02);
        check(timed["status"] == "timeout", "watchdog did not interrupt computation");
        check(timed["statistics"]["timing"]["synthesis_seconds"].get<double>() > 0 &&
                  timed["statistics"]["timing"]["certification_seconds"] == 0,
              "interrupted phase accounting failed");
        std::cout << "Native complete-inference tests passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
