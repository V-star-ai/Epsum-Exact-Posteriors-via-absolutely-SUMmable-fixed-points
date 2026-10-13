// A zero-free reduced denominator certifies PAST and the exact exit measure.
// Identifying the fixed point with the occupation measure additionally needs UAST.
#include "driver/inference.hpp"
#include "certification/polydisc.hpp"
#include "frontend/program.hpp"
#include "semantics/transformer.hpp"
#include "synthesis/synthesis.hpp"
#include <algorithm>
#include <cmath>
#include <exception>
#include <filesystem>
#include <limits>
#include <memory>
#include <numeric>

namespace redip::driver {
namespace {
using namespace synthesis;
using certification::Certifier;
using certification::Decision;
using nlohmann::json;
using semantics::Transformer;
struct SearchState {
    size_t searches = 0, candidates = 0;
};
struct LoopResult {
    std::string status;
    std::optional<std::string> certificate;
    std::optional<RationalFunction> posterior;
};

RationalFunction transform(const std::vector<std::string> &variables,
                           const std::vector<frontend::Instruction> &instructions,
                           const RationalFunction &input, PhaseClock &clock) {
    clock.set_stage(Stage::Transformation);
    Transformer transformer(input.ring(), variables);
    auto output = transformer.transform(instructions, input).reduced();
    for (const auto &condition : transformer.validity)
        if (condition.is_zero())
            throw semantics::SemanticError("A loop-free transformation is undefined at the origin.");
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
json denominator_shape(const certification::DenominatorShape &shape) {
    return {{"coefficient_domain", shape.rational ? "rational" : "real_algebraic"},
            {"terms", shape.terms},
            {"variables", shape.variables},
            {"active_variables",
             shape.active_variables ? json(*shape.active_variables) : json(nullptr)},
            {"degrees", shape.degrees ? json(*shape.degrees) : json(nullptr)}};
}
json certification_report(const certification::CertificationReport &report, double seconds) {
    json stages = json::array(), counts = json::object();
    for (const auto &stage : report.stages)
        stages.push_back(
            {{"method", certification::method_name(stage.method)},
             {"decisive_method", stage.decisive_method == certification::Method::none
                                     ? json(nullptr)
                                     : json(certification::method_name(stage.decisive_method))},
             {"decision", certification::decision_name(stage.decision)},
             {"completed", stage.completed},
             {"seconds", stage.seconds},
             {"scope", stage.scope},
             {"parent_scope", stage.parent_scope}});
    for (size_t index = 0; index < report.counters.size(); ++index) {
        const auto &count = report.counters[index];
        if (count.attempts || count.completed || count.zero_free || count.has_zero)
            counts[certification::method_name(static_cast<certification::Method>(index))] = {
                {"attempts", count.attempts},
                {"completed", count.completed},
                {"zero_free", count.zero_free},
                {"has_zero", count.has_zero}};
    }
    return {{"decision", certification::decision_name(report.decision)},
            {"method", certification::method_name(report.method)},
            {"seconds", seconds},
            {"method_counts", std::move(counts)},
            {"denominator",
             {{"before", denominator_shape(report.denominator_before)},
              {"after", report.denominator_after ? denominator_shape(*report.denominator_after)
                                                 : json(nullptr)}}},
            {"stages", std::move(stages)},
            {"stages_complete", true}};
}
LoopResult search(const std::vector<std::string> &variables, const frontend::ProgramBlock &block,
                  const RationalFunction &input, size_t block_id, const std::vector<int> &n,
                  const std::vector<int> &d, PhaseClock &clock, Certifier &certifier,
                  SearchState &state) {
    clock.enter_phase(Phase::Synthesis);
    const size_t search_id = state.searches++;
    clock.begin_search(search_id);
    std::optional<RationalTemplate> templ;
    std::unique_ptr<CandidateSolver> solver;
    const double setup_started = clock.snapshot().first;
    clock.event("search_started", {{"search", search_id}, {"block", block_id}});
    {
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
        clock.set_stage(Stage::Transformation);
        std::vector<int> indices(variables.size());
        std::iota(indices.begin(), indices.end(), 0);
        auto g = input.rebind(templ->ring, indices);
        Transformer body(templ->ring, variables);
        auto continuation =
            body.transform(block.body, body.restrict(templ->expr(), block.guard));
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
        clock.set_stage(Stage::Solver);
        solver = std::make_unique<CandidateSolver>(*templ, *system, clock.deadline());
        solver->set_check_observer([&clock](const SolverCheckStatistics &checks) {
            clock.set_smt_checks(checks.started, checks.completed);
        });
        system.reset();
    }
    clock.event("search_prepared", {{"search", search_id},
                                    {"candidate_source", solver->candidate_source()},
                                    {"setup_seconds", clock.snapshot().first - setup_started}});
    size_t calls = 0;
    for (;;) {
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
        if (!candidate) {
            auto summary = clock.search_progress();
            summary.update({{"status", generated.status}, {"reason", generated.reason}});
            clock.event("search_finished", std::move(summary));
            return {generated.status == "unsat" ? "notfound" : generated.status, {}, {}};
        }
        // Instantiation has reduced the candidate. Everything until the next
        // synthesis attempt, including the final exit measure, is certification.
        clock.enter_phase(Phase::Certification);
        const size_t candidate_id = state.candidates++;
        clock.set_stage(Stage::Candidate);
        const double render_started = monotonic_seconds();
        const std::string rendered = candidate->str();
        clock.add_statistics_seconds(monotonic_seconds() - render_started);
        clock.event("candidate_ready", {{"index", candidate_id},
                                        {"search", search_id},
                                        {"block", block_id},
                                        {"candidate_request", calls},
                                        {"candidate_source", solver->candidate_source()},
                                        {"certificate", rendered},
                                        {"generation_seconds", generation_seconds},
                                        {"certification",
                                         {{"decision", "pending"},
                                          {"method", "none"},
                                          {"seconds", nullptr},
                                          {"stages", json::array()},
                                          {"stages_complete", false}}}});
        Decision decision;
        clock.set_stage(Stage::Certification);
        clock.begin_certification();
        const double certification_started = monotonic_seconds();
        decision = certifier.certify(candidate->denominator, clock.deadline(),
                                     solver->existing_context());
        const double seconds = monotonic_seconds() - certification_started;
        clock.set_stage(Stage::Candidate);
        const double report_started = monotonic_seconds();
        auto report = certification_report(certifier.last_report(), seconds);
        clock.add_statistics_seconds(monotonic_seconds() - report_started);
        clock.event("candidate_decision",
                    {{"index", candidate_id}, {"certification", std::move(report)}});
        clock.end_certification();
        clock.check_deadline();
        if (decision == Decision::unknown) {
            auto summary = clock.search_progress();
            summary["status"] = "unknown";
            clock.event("search_finished", std::move(summary));
            return {"unknown", {}, {}};
        }
        if (decision == Decision::zero_free) {
            std::optional<RationalFunction> posterior;
            {
                clock.set_stage(Stage::Exit);
                Transformer exit(candidate->ring(), variables);
                posterior = (*candidate - exit.restrict(*candidate, block.guard)).reduced();
            }
            auto summary = clock.search_progress();
            summary["status"] = "success";
            clock.event("search_finished", std::move(summary));
            return {"success", rendered, std::move(posterior)};
        }
        {
            clock.enter_phase(Phase::Synthesis);
            clock.set_stage(Stage::Blocking);
            solver->block_candidate(candidate->numerator, candidate->denominator);
        }
    }
}
} // namespace
InferenceResult infer_worker(const std::string &program_file, const std::vector<int> &numerator,
                             const std::vector<int> &denominator, PhaseClock &clock,
                             bool lightweight) {
    clock.event("configuration", {{"program", program_file},
                                  {"numerator_degrees", numerator},
                                  {"denominator_degrees", denominator},
                                  {"lightweight", lightweight}});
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
    const double initialization_started = clock.snapshot().first;
    auto distribution = transform(program.variables, program.initializers,
                                  RationalFunction(make_ring(generators), Scalar(1)), clock);
    std::string posterior = render(distribution, clock);
    clock.event("input_ready", {{"distribution", posterior},
                                {"synthesis_seconds",
                                 clock.snapshot().first - initialization_started}});
    Certifier certifier(lightweight);
    std::vector<certification::Method> stages;
    certifier.set_stage_observer([&](certification::Method method, size_t, size_t, bool beginning) {
        if (beginning)
            stages.push_back(method);
        else if (!stages.empty())
            stages.pop_back();
        if (std::uncaught_exceptions() > 0)
            return;
        if (stages.empty())
            clock.set_certification_stage(static_cast<int>(certification::Method::none));
        else {
            clock.set_certification_stage(static_cast<int>(stages.back()));
        }
    });
    SearchState state;
    std::optional<std::string> certificate;
    size_t last_loop = 0;
    for (size_t index = 0; index < blocks.size(); ++index)
        if (blocks[index].is_loop())
            last_loop = index;
    for (size_t index = 0; index < blocks.size(); ++index) {
        // A prefix of a later loop belongs to its synthesis. A suffix after
        // the final certified loop remains in the final certification interval.
        if (index <= last_loop)
            clock.enter_phase(Phase::Synthesis);
        clock.check_deadline();
        const auto &block = blocks[index];
        clock.event("block_started", {{"index", index}, {"input", posterior}});
        const auto started = clock.snapshot();
        std::optional<std::string> block_certificate;
        std::string status = "success";
        if (block.is_loop()) {
            auto result = search(program.variables, block, distribution, index, numerator,
                                 denominator, clock, certifier, state);
            status = result.status;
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
        clock.event("block_finished", {{"index", index},
                                      {"status", status},
                                      {"posterior", status == "success" ? json(posterior)
                                                                       : json(nullptr)},
                                      {"certificate", block_certificate ? json(*block_certificate)
                                                                         : json(nullptr)},
                                      {"synthesis_seconds", finished.first - started.first},
                                      {"certification_seconds", finished.second - started.second}});
        if (status != "success")
            return {status, {}, {}};
    }
    clock.check_deadline();
    clock.set_stage(Stage::Complete);
    return {"success", std::move(certificate), std::move(posterior)};
}
nlohmann::json infer(const std::string &program_file, const InferenceOptions &options) {
    if (program_file.empty())
        throw std::invalid_argument("A program file is required.");
    if (!std::isfinite(options.timeout_seconds) || options.timeout_seconds <= 0)
        throw std::invalid_argument("The timeout must be a positive finite number of seconds.");
    for (const auto &degrees : {options.numerator_degrees, options.denominator_degrees})
        if (std::any_of(degrees.begin(), degrees.end(), [](int degree) { return degree < 0; }))
            throw std::invalid_argument("Template degree bounds must be nonnegative.");
    namespace fs = std::filesystem;
    if (!fs::is_regular_file(program_file))
        throw std::invalid_argument("The program must be an existing regular file: " +
                                    program_file);
    if (!options.log_file.empty() && fs::exists(options.log_file) &&
        fs::equivalent(program_file, options.log_file))
        throw std::invalid_argument("The statistics log must not overwrite the program file.");
    return run_supervised(
        [&](PhaseClock &clock) {
            return result_json(infer_worker(program_file, options.numerator_degrees,
                                            options.denominator_degrees, clock,
                                            options.lightweight));
        },
        options.timeout_seconds, options.memory_limit_bytes, options.log_file);
}
nlohmann::json result_json(const InferenceResult &r) {
    return {
        {"status", r.status},
        {"certificate", r.certificate ? nlohmann::json(*r.certificate) : nlohmann::json(nullptr)},
        {"posterior", r.posterior ? nlohmann::json(*r.posterior) : nlohmann::json(nullptr)}};
}
} // namespace redip::driver
