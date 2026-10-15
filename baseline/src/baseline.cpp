// Fixed-template synthesis with Prodigy positivity heuristics and finite-mass certification.
#include "baseline.hpp"
#include "driver/options.hpp"
#include "finite_mass.h"
#include "frontend/program.hpp"
#include "runtime.hpp"
#include "semantics/transformer.hpp"
#include "synthesis/synthesis.hpp"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

namespace redip::baseline {
namespace {
using namespace synthesis;
using nlohmann::json;
using semantics::Transformer;
namespace fs = std::filesystem;
struct SearchState {
    size_t searches = 0, candidates = 0;
};
struct LoopResult {
    std::string status;
    std::string failure_stage;
    std::string reason;
    std::optional<std::string> certificate;
    std::optional<RationalFunction> posterior;
};

class PositivityProcess {
    pid_t pid_ = -1;
    FILE *input_ = nullptr, *output_ = nullptr;
    json metadata_;

    json receive() {
        char *line = nullptr;
        size_t capacity = 0;
        const ssize_t count = getline(&line, &capacity, output_);
        std::unique_ptr<char, decltype(&std::free)> owned(line, &std::free);
        if (count < 0)
            throw std::runtime_error("The positivity worker returned no response.");
        return json::parse(line, line + count);
    }
    void send(const json &request) {
        const auto line = request.dump() + '\n';
        if (fwrite(line.data(), 1, line.size(), input_) != line.size() || fflush(input_) != 0)
            throw std::runtime_error("Cannot send the positivity query.");
    }
    void close() noexcept {
        if (input_) {
            fclose(input_);
            input_ = nullptr;
        }
        if (pid_ > 0) {
            kill(pid_, SIGTERM);
            while (waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {
            }
            pid_ = -1;
        }
        if (output_) {
            fclose(output_);
            output_ = nullptr;
        }
    }

  public:
    explicit PositivityProcess(const InferenceOptions &options) {
        int request[2], response[2];
        if (pipe2(request, O_CLOEXEC) != 0)
            throw std::runtime_error("Cannot create the positivity request pipe.");
        if (pipe2(response, O_CLOEXEC) != 0) {
            ::close(request[0]);
            ::close(request[1]);
            throw std::runtime_error("Cannot create the positivity response pipe.");
        }
        pid_ = fork();
        if (pid_ == 0) {
            if (dup2(request[0], STDIN_FILENO) < 0 || dup2(response[1], STDOUT_FILENO) < 0)
                _exit(126);
            ::close(request[0]);
            ::close(request[1]);
            ::close(response[0]);
            ::close(response[1]);
            execlp(options.python_executable.c_str(), options.python_executable.c_str(), "-B", "-u",
                   options.positivity_file.c_str(), static_cast<char *>(nullptr));
            _exit(127);
        }
        ::close(request[0]);
        ::close(response[1]);
        if (pid_ < 0) {
            ::close(request[1]);
            ::close(response[0]);
            throw std::runtime_error("Cannot start the positivity worker.");
        }
        signal(SIGPIPE, SIG_IGN);
        input_ = fdopen(request[1], "w");
        output_ = fdopen(response[0], "r");
        if (!input_)
            ::close(request[1]);
        if (!output_)
            ::close(response[0]);
        try {
            if (!input_ || !output_)
                throw std::runtime_error("Cannot open the positivity transport.");
            metadata_ = receive();
            if (!metadata_.value("ready", false))
                throw std::runtime_error("The positivity worker could not initialize.");
        } catch (...) {
            close();
            throw;
        }
    }
    ~PositivityProcess() {
        close();
    }
    PositivityProcess(const PositivityProcess &) = delete;
    PositivityProcess &operator=(const PositivityProcess &) = delete;
    const json &metadata() const {
        return metadata_;
    }
    json prepare(const std::string &expression) {
        send({{"expression", expression}});
        return receive();
    }
    json check() {
        send({{"check", true}});
        return receive();
    }
};

json finite_mass(const RationalFunction &candidate, double deadline) {
    z3::context context;
    Z3_set_error_handler(context, [](Z3_context, Z3_error_code) {});
    const auto numerator = candidate.numerator.terms(), denominator = candidate.denominator.terms();
    std::vector<z3::expr> coefficients;
    coefficients.reserve(numerator.size() + denominator.size());
    auto terms = [&](const Terms &polynomial) {
        std::vector<FiniteMassTerm> result;
        result.reserve(polynomial.size());
        for (const auto &[exponent, coefficient] : polynomial) {
            coefficients.push_back(coefficient.to_z3(context));
            result.push_back({coefficients.back(), exponent.data()});
        }
        return result;
    };
    const auto n = terms(numerator), d = terms(denominator);
    auto checked = finite_mass_check(context, candidate.ring()->size(), n.data(), n.size(),
                                     d.data(), d.size(), deadline);
    struct Release {
        Z3_context context;
        FiniteMassResult &result;
        ~Release() {
            finite_mass_result_clear(context, &result);
        }
    } release{context, checked};
    auto exact = [&](Z3_ast value) -> json {
        return value ? json(Scalar(z3::expr(context, value)).str()) : json(nullptr);
    };
    return {{"decision", checked.decision == FINITE_MASS_FINITE ? "accepted" : "unknown"},
            {"reason", checked.reason},
            {"mass", exact(checked.mass)},
            {"pole", exact(checked.pole)},
            {"diagonal_numerator_degree", checked.numerator_degree},
            {"diagonal_denominator_degree", checked.denominator_degree},
            {"real_roots", checked.real_roots},
            {"interval", "(0,1]"},
            {"method", "Z3_algebraic_roots"}};
}

RationalFunction transform(const std::vector<std::string> &variables,
                           const std::vector<frontend::Instruction> &instructions,
                           const RationalFunction &input, PhaseClock &clock) {
    clock.set_stage(Stage::Transformation);
    Transformer transformer(input.ring(), variables);
    auto output = transformer.transform(instructions, input).reduced();
    for (const auto &condition : transformer.validity)
        if (condition.is_zero())
            throw semantics::SemanticError(
                "A loop-free transformation is undefined at the origin.");
    return output;
}

std::string render(const RationalFunction &value, PhaseClock &clock) {
    const double started = monotonic_seconds();
    auto text = value.str();
    clock.add_statistics_seconds(monotonic_seconds() - started);
    return text;
}
json complexity(const ConstraintSystem &system) {
    auto term_count = [](const std::vector<Poly> &polynomials) {
        size_t terms = 0;
        bool saturated = false;
        for (const auto &polynomial : polynomials) {
            const auto count = polynomial.length();
            if (count > std::numeric_limits<size_t>::max() - terms) {
                saturated = true;
                terms = std::numeric_limits<size_t>::max();
            } else
                terms += count;
        }
        return std::pair(terms, saturated);
    };
    const auto [equation_terms, equation_saturated] = term_count(system.equations);
    const auto [nonzero_terms, nonzero_saturated] = term_count(system.nonzero);
    return {{"equations", system.equations.size()},
            {"nonzero", system.nonzero.size()},
            {"parameters", system.parameters.size()},
            {"equation_terms", equation_terms},
            {"nonzero_terms", nonzero_terms},
            {"terms_saturated", equation_saturated || nonzero_saturated}};
}

LoopResult search(const std::vector<std::string> &variables, const frontend::ProgramBlock &block,
                  const RationalFunction &input, size_t block_id, const std::vector<int> &n,
                  const std::vector<int> &d, PhaseClock &clock, const InferenceOptions &options,
                  std::unique_ptr<PositivityProcess> &positivity, SearchState &state) {
    clock.enter_phase(Phase::Synthesis);
    const size_t search_id = state.searches++;
    clock.begin_search(search_id);
    std::optional<RationalTemplate> templ;
    std::unique_ptr<CandidateSolver> solver;
    const double setup_started = clock.snapshot().synthesis;
    clock.event("search_started", {{"search", search_id}, {"block", block_id}});
    {
        clock.enter_phase(Phase::Synthesis);
        clock.set_stage(Stage::Template);
        templ.emplace(make_template(variables.size(), n, d));
    }
    clock.event("search_template", {{"search", search_id},
                                    {"template_parameters", templ->parameter_count},
                                    {"numerator_parameters", templ->numerator_parameter_count},
                                    {"denominator_parameters",
                                     templ->parameter_count - templ->numerator_parameter_count}});
    ConstraintStatistics raw;
    std::optional<ConstraintSystem> system;
    {
        clock.enter_phase(Phase::Synthesis);
        clock.set_stage(Stage::Transformation);
        std::vector<int> indices(variables.size());
        std::iota(indices.begin(), indices.end(), 0);
        auto g = input.rebind(templ->ring, indices);
        Transformer body(templ->ring, variables);
        auto continuation = body.transform(block.body, body.restrict(templ->expr(), block.guard));
        clock.set_stage(Stage::Constraints);
        auto observe_raw = [&](const ConstraintStatistics &counts) {
            clock.event("constraints_raw", {{"search", search_id},
                                            {"raw",
                                             {{"equations", counts.raw_equations},
                                              {"nonzero", counts.raw_nonzero},
                                              {"parameters", counts.raw_parameters},
                                              {"terms", counts.raw_terms},
                                              {"terms_saturated", counts.raw_terms_saturated}}}});
        };
        system.emplace(generate_constraints(*templ, g + continuation, body.validity, true,
                                            clock.deadline(), &raw, observe_raw));
    }
    const double statistics_started = monotonic_seconds();
    auto summary = complexity(*system);
    clock.add_statistics_seconds(monotonic_seconds() - statistics_started);
    clock.event("constraints_ready", {{"search", search_id}, {"preprocessed", std::move(summary)}});
    {
        clock.enter_phase(Phase::Synthesis);
        clock.set_stage(Stage::Solver);
        solver = std::make_unique<CandidateSolver>(*templ, *system, clock.deadline());
        solver->set_check_observer([&clock](const SolverCheckStatistics &checks) {
            clock.set_smt_checks(checks.started, checks.completed);
        });
        system.reset();
    }
    clock.event("search_prepared", {{"search", search_id},
                                    {"candidate_source", solver->candidate_source()},
                                    {"setup_seconds", clock.snapshot().synthesis - setup_started}});

    auto finish_search = [&](const std::string &status, const std::string &stage,
                             const std::string &reason) {
        auto progress = clock.search_progress();
        progress.update({{"status", status},
                         {"failure_stage", stage.empty() ? json(nullptr) : json(stage)},
                         {"reason", reason}});
        clock.event("search_finished", std::move(progress));
    };
    size_t calls = 0;
    std::string last_failure, last_reason;
    for (;;) {
        clock.enter_phase(Phase::Synthesis);
        clock.check_deadline();
        std::optional<RationalFunction> candidate;
        CandidateResult generated;
        const double generation_started = monotonic_seconds();
        {
            clock.set_stage(Stage::Solver);
            ++calls;
            clock.begin_candidate_request();
            generated = solver->next_candidate();
            if (generated.status == "sat")
                candidate = templ->instantiate(generated.valuation);
            generated.valuation.clear();
            clock.end_candidate_request();
        }
        const double generation_seconds = monotonic_seconds() - generation_started;
        clock.check_deadline();
        if (!candidate) {
            if (generated.status == "unsat" && !last_failure.empty()) {
                std::string reason =
                    "The fixed-template candidate search was exhausted after unsuccessful certification.";
                if (!last_reason.empty())
                    reason += " Last " + last_failure + " result: " + last_reason;
                finish_search("unknown", last_failure, reason);
                return {"unknown", last_failure, reason, {}, {}};
            }
            const auto status = generated.status == "unsat" ? "notfound" : generated.status;
            finish_search(status, "synthesis", generated.reason);
            return {status, "synthesis", generated.reason, {}, {}};
        }
        // Match Epsum's boundary: instantiation has reduced the candidate. Rendering,
        // backend setup and conversion belong to certification from this point.
        clock.enter_phase(Phase::Certification);
        const double certification_started = clock.snapshot().certification();
        clock.begin_certification();
        const size_t candidate_id = state.candidates++;
        clock.set_stage(Stage::Candidate);
        const std::string rendered = render(*candidate, clock);
        clock.event("candidate_ready",
                    {{"index", candidate_id},
                     {"search", search_id},
                     {"block", block_id},
                     {"candidate_request", calls},
                     {"candidate_source", solver->candidate_source()},
                     {"certificate", rendered},
                     {"generation_seconds", generation_seconds},
                     {"positivity", {{"decision", "pending"}, {"seconds", nullptr}}},
                     {"finite_mass", {{"decision", "not_run"}, {"seconds", nullptr}}},
                     {"certification", {{"decision", "pending"}, {"seconds", nullptr}}}});
        if (!positivity) {
            clock.set_stage(Stage::Setup);
            clock.enter_phase(Phase::Setup);
            positivity = std::make_unique<PositivityProcess>(options);
            clock.event("positivity_runtime", positivity->metadata());
            clock.enter_phase(Phase::Certification);
        }
        clock.set_stage(Stage::Candidate);
        const auto prepared = positivity->prepare(rendered);
        clock.check_deadline();
        auto certify_stage = [&](Phase kind, Stage stage, auto &&check) {
            clock.set_stage(stage);
            clock.enter_phase(kind);
            const double started = monotonic_seconds();
            auto result = check();
            const double seconds = monotonic_seconds() - started;
            clock.enter_phase(Phase::Certification);
            if (result.contains("seconds"))
                result["kernel_seconds"] = result["seconds"];
            result["seconds"] = seconds;
            return result;
        };
        json positive;
        if (prepared.value("prepared", false)) {
            positive = certify_stage(Phase::Positivity, Stage::Positivity,
                                     [&] { return positivity->check(); });
        } else {
            // Conversion is certification preparation, not a positivity kernel call.
            positive = prepared;
            positive.erase("prepared");
            positive["kernel_seconds"] = 0.0;
        }
        clock.event("candidate_decision", {{"index", candidate_id}, {"positivity", positive}});
        clock.check_deadline();
        json mass = {{"decision", "not_run"}, {"seconds", nullptr}};
        std::string failure;
        if (positive.at("decision") != "accepted")
            failure = "positivity";
        else {
            clock.event("candidate_decision",
                        {{"index", candidate_id},
                         {"finite_mass", {{"decision", "pending"}, {"seconds", nullptr}}}});
            mass = certify_stage(Phase::FiniteMass, Stage::FiniteMass,
                                 [&] { return finite_mass(*candidate, clock.deadline()); });
            clock.event("candidate_decision", {{"index", candidate_id}, {"finite_mass", mass}});
            clock.check_deadline();
            if (mass.at("decision") != "accepted")
                failure = "finite_mass";
        }
        const double certification_seconds = clock.snapshot().certification() - certification_started;
        clock.end_certification();
        clock.event("candidate_decision",
                    {{"index", candidate_id},
                     {"certification",
                      {{"decision", failure.empty() ? "accepted" : "unknown"},
                       {"seconds", certification_seconds},
                       {"failure_stage", failure.empty() ? json(nullptr) : json(failure)}}}});
        if (!failure.empty()) {
            last_failure = failure;
            last_reason = (failure == "positivity" ? positive : mass).value("reason", "");
            clock.enter_phase(Phase::Synthesis);
            clock.set_stage(Stage::Solver);
            clock.check_deadline();
            solver->block_candidate(candidate->numerator, candidate->denominator);
            continue;
        }
        std::optional<RationalFunction> posterior;
        {
            clock.set_stage(Stage::Exit);
            Transformer exit(candidate->ring(), variables);
            posterior = (*candidate - exit.restrict(*candidate, block.guard)).reduced();
        }
        finish_search("success", "", "");
        return {"success", "", "", rendered, std::move(posterior)};
    }
}

json worker(const std::string &program_file, const InferenceOptions &options, PhaseClock &clock) {
    const auto &numerator = options.numerator_degrees, &denominator = options.denominator_degrees;
    clock.event("configuration",
                {{"program", program_file},
                 {"numerator_degrees", numerator},
                 {"denominator_degrees", denominator},
                 {"certification", "Prodigy_positivity_portfolio_then_finite_mass"}});
    clock.set_stage(Stage::Parsing);
    auto program = frontend::parse_file(program_file);
    const auto blocks = frontend::split_program(program);
    const size_t loop_count = std::count_if(blocks.begin(), blocks.end(),
                                            [](const auto &block) { return block.is_loop(); });
    clock.event("program", {{"variables", program.variables},
                            {"variable_count", program.variables.size()},
                            {"block_count", blocks.size()},
                            {"loop_count", loop_count},
                            {"loop_free_count", blocks.size() - loop_count},
                            {"literal_assignments",
                             {{"initialization", program.literal_assignments_initialization},
                              {"body", program.literal_assignments_body}}}});
    json plan = json::array();
    for (size_t index = 0; index < blocks.size(); ++index)
        plan.push_back({{"index", index},
                        {"kind", blocks[index].is_loop() ? "loop" : "loop_free"},
                        {"statement_count", blocks[index].body.size()}});
    clock.event("blocks_planned", {{"blocks", std::move(plan)}});
    if (loop_count)
        validate_degree_bounds(program.variables.size(), numerator, denominator);
    clock.check_deadline();
    std::vector<std::string> generators;
    for (size_t index = 0; index < program.variables.size(); ++index)
        generators.push_back("X" + std::to_string(index));
    const double initialization_started = clock.snapshot().synthesis;
    auto distribution = transform(program.variables, program.initializers,
                                  RationalFunction(make_ring(generators), Scalar(1)), clock);
    std::string posterior = render(distribution, clock);
    clock.event("input_ready",
                {{"distribution", posterior},
                 {"synthesis_seconds", clock.snapshot().synthesis - initialization_started}});
    SearchState state;
    std::unique_ptr<PositivityProcess> positivity;
    std::optional<std::string> certificate;
    size_t loops_remaining = loop_count;
    for (size_t index = 0; index < blocks.size(); ++index) {
        const auto &block = blocks[index];
        if (loops_remaining > 0)
            clock.enter_phase(Phase::Synthesis);
        clock.check_deadline();
        clock.event("block_started", {{"index", index}, {"input", posterior}});
        const auto started = clock.snapshot();
        std::optional<std::string> block_certificate;
        std::string status = "success", failure, reason;
        if (block.is_loop()) {
            --loops_remaining;
            auto result = search(program.variables, block, distribution, index, numerator,
                                 denominator, clock, options, positivity, state);
            status = result.status;
            failure = result.failure_stage;
            reason = result.reason;
            if (result.posterior) {
                distribution = std::move(*result.posterior);
                block_certificate = std::move(result.certificate);
                certificate = block_certificate;
            }
        } else
            distribution = transform(program.variables, block.body, distribution, clock);
        const auto finished = clock.snapshot();
        if (status == "success")
            posterior = render(distribution, clock);
        clock.event(
            "block_finished",
            {{"index", index},
             {"status", status},
             {"failure_stage", failure.empty() ? json(nullptr) : json(failure)},
             {"posterior", status == "success" ? json(posterior) : json(nullptr)},
             {"certificate", block_certificate ? json(*block_certificate) : json(nullptr)},
             {"synthesis_seconds", finished.synthesis - started.synthesis},
             {"positivity_seconds", finished.positivity - started.positivity},
             {"finite_mass_seconds", finished.finite_mass - started.finite_mass},
             {"runtime_setup_seconds", finished.setup - started.setup},
             {"certification_seconds", finished.certification() - started.certification()}});
        if (status != "success")
            return {{"status", status},
                    {"failure_stage", failure},
                    {"reason", reason},
                    {"certificate", nullptr},
                    {"posterior", nullptr}};
    }
    clock.check_deadline();
    clock.set_stage(Stage::Complete);
    return {{"status", "success"},
            {"failure_stage", nullptr},
            {"reason", ""},
            {"certificate", certificate ? json(*certificate) : json(nullptr)},
            {"posterior", posterior}};
}

std::string positivity_path(const std::string &requested) {
    if (!requested.empty())
        return fs::absolute(requested).string();
    std::error_code error;
    const auto executable = fs::read_symlink("/proc/self/exe", error);
    const std::vector<fs::path> candidates = {
        executable.parent_path() / "../src/positivity.py",
        executable.parent_path() / "../baseline/src/positivity.py",
        fs::path(__FILE__).parent_path() / "positivity.py", fs::path("baseline/src/positivity.py"),
        fs::path("src/positivity.py")};
    for (const auto &candidate : candidates)
        if (fs::is_regular_file(candidate))
            return fs::absolute(candidate).lexically_normal().string();
    throw std::invalid_argument("Set positivity_file to baseline/src/positivity.py.");
}
} // namespace

nlohmann::json infer(const std::string &program_file, const InferenceOptions &requested) {
    InferenceOptions options = requested;
    if (program_file.empty() || !fs::is_regular_file(program_file))
        throw std::invalid_argument("The program must be an existing regular file.");
    if (!std::isfinite(options.timeout_seconds) || options.timeout_seconds <= 0)
        throw std::invalid_argument("The timeout must be a positive finite number of seconds.");
    for (const auto &degrees : {options.numerator_degrees, options.denominator_degrees})
        if (std::any_of(degrees.begin(), degrees.end(), [](int degree) { return degree < 0; }))
            throw std::invalid_argument("Template degree bounds must be nonnegative.");
    options.positivity_file = positivity_path(options.positivity_file);
    if (!fs::is_regular_file(options.positivity_file) || options.python_executable.empty())
        throw std::invalid_argument("The positivity module and a Python executable are required.");
    if (!options.log_file.empty() && fs::exists(options.log_file) &&
        (fs::equivalent(program_file, options.log_file) ||
         fs::equivalent(options.positivity_file, options.log_file)))
        throw std::invalid_argument("The statistics log must not overwrite an input file.");
    return run_supervised([&](PhaseClock &clock) { return worker(program_file, options, clock); },
                          options.timeout_seconds, options.memory_limit_bytes, options.log_file);
}
} // namespace redip::baseline

#ifdef EPSUM_BASELINE_MAIN
int main(int argc, char **argv) {
    try {
        redip::baseline::InferenceOptions options;
        std::string program;
        const auto args = redip::driver::normalize_options(argc, argv);
        for (size_t index = 1; index < args.size(); ++index) {
            const auto &option = args[index];
            if (option == "--help" || option == "-h") {
                std::cout
                    << "Usage: esop-infer PROGRAM [--numerator N1,N2,... --denominator D1,D2,...]\n"
                       "                  [--timeout 60] [--memory-mb 0] [--log FILE]\n"
                       "                  [--python PROGRAM] [--positivity FILE]\n";
                return 0;
            }
            if (option == "--numerator" || option == "--denominator" || option == "--timeout" ||
                option == "--memory-mb" || option == "--log" || option == "--python" ||
                option == "--positivity") {
                if (++index >= args.size())
                    throw std::invalid_argument("Missing value for " + option);
                if (option == "--numerator")
                    options.numerator_degrees = redip::driver::parse_degrees(args[index]);
                if (option == "--denominator")
                    options.denominator_degrees = redip::driver::parse_degrees(args[index]);
                if (option == "--timeout")
                    options.timeout_seconds = redip::driver::parse_timeout(args[index]);
                if (option == "--memory-mb")
                    options.memory_limit_bytes = redip::driver::parse_memory_limit(args[index]);
                if (option == "--log") {
                    if (args[index].empty())
                        throw std::invalid_argument("The log path must not be empty.");
                    options.log_file = args[index];
                }
                if (option == "--python")
                    options.python_executable = args[index];
                if (option == "--positivity")
                    options.positivity_file = args[index];
            } else {
                if (!option.empty() && option.front() == '-')
                    throw std::invalid_argument("Unknown option: " + option);
                if (!program.empty())
                    throw std::invalid_argument("Expected one program file.");
                program = option;
            }
        }
        const auto result = redip::baseline::infer(program, options);
        std::cout << result.dump(2) << '\n';
        return result.at("status") == "success" ? 0 : 1;
    } catch (const std::invalid_argument &error) {
        std::cerr << "esop-infer: " << error.what() << '\n';
        return 2;
    } catch (const std::exception &error) {
        std::cerr << "esop-infer: " << error.what() << '\n';
        return 1;
    }
}
#endif
