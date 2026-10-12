// Exact synthesis regressions: complete real solution sets, legality, native
// reconstruction, algebraic models, and rational-function-class exclusion.
#include "certification/polydisc.hpp"
#include "semantics/transformer.hpp"
#include "synthesis/synthesis.hpp"
#include <chrono>
#include <functional>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>
using namespace redip;
using namespace redip::synthesis;
namespace {
int completed = 0;
void require(bool p, const std::string &message) {
    if (!p)
        throw std::runtime_error(message);
}
void test(const std::string &name, const std::function<void()> &run) {
    try {
        run();
        ++completed;
    } catch (const std::exception &e) {
        throw std::runtime_error(name + ": " + e.what());
    }
}
double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
ConstraintSystem system(std::vector<Poly> equations, std::vector<Poly> validity, size_t count) {
    ConstraintSystem s{std::move(equations), std::move(validity), {}, {}};
    s.parameters.resize(count);
    std::iota(s.parameters.begin(), s.parameters.end(), size_t(0));
    return s;
}
void equivalent(const ConstraintSystem &original, const ConstraintSystem &reduced, size_t count) {
    z3::context c;
    z3::solver solver(c, "QF_NRA");
    solver.set("timeout", 5000u);
    std::vector<z3::expr> vars;
    for (size_t i = 0; i < count; ++i)
        vars.push_back(c.real_const(("p" + std::to_string(i)).c_str()));
    const auto formula = [&](const ConstraintSystem &s) {
        z3::expr result = c.bool_val(true);
        for (const auto &p : s.equations)
            result = result && p.to_z3(c, vars) == 0;
        for (const auto &p : s.nonzero)
            result = result && p.to_z3(c, vars) != 0;
        for (const auto &[i, p] : s.reconstruction)
            result = result && vars[i] == p.to_z3(c, vars);
        return result;
    };
    solver.add(formula(original) != formula(reduced));
    require(solver.check() == z3::unsat, "Preprocessing changed the complete real solution set.");
    for (const auto &[i, p] : reduced.reconstruction) {
        require(std::find(reduced.parameters.begin(), reduced.parameters.end(), i) ==
                    reduced.parameters.end(),
                "Reconstructed parameter remains active.");
        for (size_t j : p.active_variables())
            require(std::find(reduced.parameters.begin(), reduced.parameters.end(), j) !=
                        reduced.parameters.end(),
                    "Reconstruction contains an eliminated parameter.");
    }
}
} // namespace
int main() {
    try {
        test("Rectangular support and denominator normalization", [] {
            auto t = make_template(2, {2, 2}, {2, 2});
            require(t.parameter_count == 17 && t.numerator.length() == 9,
                    "Incorrect rectangular support.");
            require(t.denominator.substitute_scalars({{0, Scalar(0)}, {1, Scalar(0)}}).is_one(),
                    "D(0) is not one.");
            require(t.ring->names[0] != t.ring->names[2], "Symbol identities collide.");
        });
        test("Malformed degree tuples", [] {
            for (const auto &n : std::vector<std::vector<int>>{{-1}, {1, 0}, {}}) {
                bool rejected = false;
                try {
                    make_template(1, n, {0});
                } catch (const std::invalid_argument &) {
                    rejected = true;
                }
                require(rejected, "Malformed degree tuple accepted.");
            }
        });
        test("Streaming rectangular construction preserves parameter identities", [] {
            auto t = make_template(2, {1, 2}, {2, 1});
            auto X = Poly::variable(t.ring, 0), Y = Poly::variable(t.ring, 1);
            const auto theta = [&](size_t p) { return Poly::variable(t.ring, p + 2); };
            auto expected_n = theta(0) + theta(1) * Y + theta(2) * Y.pow(2) + theta(3) * X +
                              theta(4) * X * Y + theta(5) * X * Y.pow(2);
            auto expected_d = Poly(t.ring, Scalar(1)) + theta(6) * Y + theta(7) * X +
                              theta(8) * X * Y + theta(9) * X.pow(2) + theta(10) * X.pow(2) * Y;
            require(t.numerator_parameter_count == 6 && t.parameter_count == 11 &&
                        t.numerator == expected_n && t.denominator == expected_d,
                    "Streaming construction changed support or parameter identities.");
        });
        test("Oversized valid degree rectangles are inconclusive capacity failures", [] {
            bool capacity = false;
            try {
                const int largest = std::numeric_limits<int>::max();
                validate_degree_bounds(3, {largest, largest, largest}, {0, 0, 0});
            } catch (const CapacityError &) {
                capacity = true;
            }
            require(capacity, "An oversized valid rectangle was not a capacity failure.");
        });
        test("Fixed geometric equation", [] {
            auto t = make_template(1, {0}, {1});
            RationalFunction x(Poly::variable(t.ring, 0));
            auto rhs = RationalFunction(t.ring, Scalar(1)) +
                       x * t.expr() * RationalFunction(t.ring, Scalar(1, 2));
            ConstraintStatistics statistics;
            auto s = generate_constraints(t, rhs, {}, true, 0, &statistics);
            require(statistics.raw_parameters == 2 && statistics.raw_equations == 2 &&
                        statistics.raw_nonzero == 0 && statistics.raw_terms == 4 &&
                        !statistics.raw_terms_saturated && s.parameters.empty(),
                    "Constraint statistics do not describe the unreduced coefficient system.");
            CandidateSolver solver(t, s);
            require(!solver.existing_context(), "A solved system allocated a synthesis context.");
            auto model = solver.next_candidate();
            require(model.status == "sat", "Geometric system unsolved.");
            require(!solver.existing_context(), "A unique candidate required an SMT solve.");
            auto value = t.instantiate(model.valuation);
            auto X = Poly::variable(t.variable_ring, 0);
            require(value == RationalFunction(Poly(t.variable_ring, Scalar(2)),
                                              Poly(t.variable_ring, Scalar(2)) - X),
                    "Incorrect geometric fixed point.");
            certification::Certifier certifier;
            require(certifier.certify(value.denominator, certification::no_deadline,
                                      solver.existing_context()) ==
                        certification::Decision::zero_free,
                    "The unique geometric candidate was not certified.");
        });
        test("Raw statistics include legality rows before preprocessing", [] {
            auto t = make_template(1, {0}, {1});
            RationalFunction x(Poly::variable(t.ring, 0));
            auto rhs = RationalFunction(t.ring, Scalar(1)) +
                       x * t.expr() * RationalFunction(t.ring, Scalar(1, 2));
            auto gamma = Poly(t.ring, Scalar(1)) + Poly::variable(t.ring, 1);
            size_t callbacks = 0;
            auto result = generate_constraints(
                t, rhs, {gamma}, true, 0, nullptr, [&](const ConstraintStatistics &raw) {
                    ++callbacks;
                    require(raw.raw_parameters == 2 && raw.raw_equations == 2 &&
                                raw.raw_nonzero == 1 && raw.raw_terms == 6,
                            "Raw legality terms or callback statistics were lost.");
                });
            require(callbacks == 1 && result.parameters.empty() && result.nonzero.empty(),
                    "Statistics callback did not precede complete constraint reduction.");
        });
        test("Generated systems permit shrinking substitutions above the nominal term limit", [] {
            auto t = make_template(1, {2}, {0});
            auto x = Poly::variable(t.ring, 0), a = Poly::variable(t.ring, 1),
                 b = Poly::variable(t.ring, 2);
            constexpr size_t remaining_terms = 25001;
            auto dense = Poly::generate(t.ring, remaining_terms,
                                        [](size_t i, Exponent &powers, Scalar &coefficient) {
                                            powers[2] = 2 * (i % 159);
                                            powers[3] = 2 * (i / 159);
                                            coefficient = Scalar(1);
                                        });
            // Matching the x^3 coefficient forces a = 0. The other equation
            // then shrinks but remains above the direct preprocessor's limit.
            auto rhs = RationalFunction(t.numerator - (a * x.pow(3) + dense + a * b));
            const std::vector<Poly> validity{a + b};
            const auto same = [](const ConstraintSystem &left, const ConstraintSystem &right) {
                return left.equations == right.equations && left.nonzero == right.nonzero &&
                       left.reconstruction == right.reconstruction &&
                       left.parameters == right.parameters;
            };
            ConstraintStatistics raw_statistics;
            auto raw = generate_constraints(t, rhs, validity, false, 0, &raw_statistics);
            require(raw_statistics.raw_parameters == 3 && raw_statistics.raw_equations == 2 &&
                        raw_statistics.raw_nonzero == 1 &&
                        raw_statistics.raw_terms == remaining_terms + 4 &&
                        !raw_statistics.raw_terms_saturated && raw.reconstruction.empty(),
                    "The fixture must exceed the absolute limit before and after substitution.");
            require(same(raw, generate_constraints(t, rhs, validity, false)),
                    "Statistics changed the unpreprocessed constraint system.");
            require(same(raw, preprocess_constraints(raw)) &&
                        same(raw, preprocess_constraints(raw, 0, 25000)),
                    "Direct preprocessing no longer honors its absolute term limit.");
            auto expected_dense = dense.rebind(t.parameter_ring, {-1, 0, 1, 2});
            auto expected = system({expected_dense}, {Poly::variable(t.parameter_ring, 1)}, 3);
            expected.parameters = {1, 2};
            expected.reconstruction.emplace(0, Poly(t.parameter_ring, Scalar(0)));
            require(same(expected, preprocess_constraints(raw, 0, raw_statistics.raw_terms)),
                    "An explicit sufficient allowance lost exact reconstruction or Gamma.");
            for (bool report_statistics : {false, true}) {
                for (bool observe_raw : {false, true}) {
                    ConstraintStatistics statistics;
                    size_t callbacks = 0;
                    std::function<void(const ConstraintStatistics &)> observer;
                    if (observe_raw)
                        observer = [&](const ConstraintStatistics &observed) {
                            ++callbacks;
                            require(observed.raw_terms == raw_statistics.raw_terms &&
                                        observed.raw_parameters == 3 &&
                                        observed.raw_equations == 2 && observed.raw_nonzero == 1,
                                    "The raw observer saw a preprocessed system.");
                        };
                    auto result =
                        generate_constraints(t, rhs, validity, true, 0,
                                             report_statistics ? &statistics : nullptr, observer);
                    require(
                        same(result, expected),
                        "Input-sized preprocessing depends on optional statistics or observers.");
                    require(callbacks == static_cast<size_t>(observe_raw) &&
                                (!report_statistics ||
                                 statistics.raw_terms == raw_statistics.raw_terms),
                            "Raw statistics or observer delivery changed during preprocessing.");
                }
            }
        });
        test("Unique rejected candidate exhausts only after exact blocking", [] {
            auto t = make_template(1, {0}, {1});
            auto X = Poly::variable(t.ring, 0);
            auto s = generate_constraints(
                t, RationalFunction(Poly(t.ring, Scalar(1)), Poly(t.ring, Scalar(1)) - X), {});
            require(s.parameters.empty() && s.equations.empty() && s.nonzero.empty(),
                    "Fixture is not completely reconstructed.");
            CandidateSolver solver(t, s);
            size_t check_boundaries = 0;
            solver.set_check_observer([&](const SolverCheckStatistics &) { ++check_boundaries; });
            require(std::string(solver.candidate_source()) == "exact_reconstruction",
                    "A reconstructed source was described as nonlinear solving.");
            auto m = solver.next_candidate();
            require(m.status == "sat" && !solver.existing_context(),
                    "Unique reconstruction did not avoid SMT allocation.");
            auto value = t.instantiate(m.valuation);
            certification::Certifier certifier;
            require(certifier.certify(value.denominator) == certification::Decision::has_zero,
                    "Boundary zero was not rejected.");
            require(solver.next_candidate().status == "unknown",
                    "Candidate emission was mistaken for conclusive exhaustion.");
            solver.block_candidate(Poly(t.variable_ring, Scalar(2)),
                                   Poly(t.variable_ring, Scalar(1)));
            require(solver.next_candidate().status == "unknown",
                    "Blocking an unrelated function removed the unique valuation.");
            solver.block_candidate(value.numerator, value.denominator);
            require(solver.next_candidate().status == "unsat" && !solver.existing_context(),
                    "The conclusively rejected unique candidate did not exhaust the source.");
            require(check_boundaries == 0 && solver.check_statistics().started == 0 &&
                        solver.check_statistics().completed == 0,
                    "Reconstructed source requests were counted as actual SMT checks.");
        });
        test("Inconclusive unique certification never proves exhaustion", [] {
            auto t = make_template(1, {0}, {0});
            auto s = generate_constraints(t, RationalFunction(t.ring, Scalar(1)), {});
            CandidateSolver solver(t, s);
            auto m = solver.next_candidate();
            require(m.status == "sat", "Unique candidate missing.");
            certification::Certifier certifier;
            require(certifier.certify(t.instantiate(m.valuation).denominator, now() - 1) ==
                        certification::Decision::unknown,
                    "An expired certification deadline was treated as a decision.");
            require(solver.next_candidate().status == "unknown" && !solver.existing_context(),
                    "Inconclusive certification exhausted the unique candidate source.");
        });
        test("Exact reconstruction coverage is required", [] {
            auto t = make_template(1, {0}, {0});
            auto p = Poly::variable(t.parameter_ring, 0);
            for (const auto &reconstruction : std::vector<std::map<size_t, Poly>>{
                     {}, {{1, Poly(t.parameter_ring, Scalar(1))}}, {{0, p}}}) {
                bool rejected = false;
                try {
                    CandidateSolver solver(t, ConstraintSystem{{}, {}, reconstruction, {}});
                } catch (const std::logic_error &) {
                    rejected = true;
                }
                require(rejected, "Malformed complete reconstruction was accepted.");
            }
        });
        test("Constant algebraic reconstruction avoids synthesis SMT", [] {
            auto t = make_template(1, {0}, {0});
            Scalar root = Scalar::root(Scalar(2), 2);
            ConstraintSystem s{{}, {}, {{0, Poly(t.parameter_ring, root)}}, {}};
            CandidateSolver solver(t, s);
            auto m = solver.next_candidate();
            require(m.status == "sat" && m.valuation.at(0) == root && !solver.existing_context(),
                    "An exactly reconstructed algebraic coefficient was lost.");
        });
        test("Contradictory residual system remains unsatisfiable", [] {
            auto t = make_template(1, {0}, {0});
            auto s = system({Poly(t.parameter_ring, Scalar(1))}, {}, 1);
            CandidateSolver solver(t, s);
            require(!solver.existing_context(), "A residual solver was materialized before use.");
            require(solver.next_candidate().status == "unsat" && solver.existing_context(),
                    "The nontrivial contradictory system was not solved exactly.");
        });
        test("SMT boundaries retain checks that produce no candidate", [] {
            auto t = make_template(1, {0}, {0});
            auto p = Poly::variable(t.parameter_ring, 0);
            auto s = system({p - Poly(t.parameter_ring, Scalar(1))}, {}, 1);
            CandidateSolver solver(t, s);
            std::vector<SolverCheckStatistics> boundaries;
            solver.set_check_observer(
                [&](const SolverCheckStatistics &counts) { boundaries.push_back(counts); });
            require(std::string(solver.candidate_source()) == "nlsat" &&
                        solver.check_statistics().started == 0 &&
                        solver.check_statistics().completed == 0,
                    "A residual source started checks before its first request.");
            auto first = solver.next_candidate();
            require(first.status == "sat" && first.valuation.at(0) == Scalar(1) &&
                        solver.check_statistics().started == 1 &&
                        solver.check_statistics().completed == 1,
                    "The first SMT request did not preserve its exact result and counts.");
            auto value = t.instantiate(first.valuation);
            solver.block_candidate(value.numerator, value.denominator);
            require(solver.check_statistics().started == 1 &&
                        solver.check_statistics().completed == 1,
                    "Blocking was counted as a solver check.");
            require(solver.next_candidate().status == "unsat" &&
                        solver.check_statistics().started == 2 &&
                        solver.check_statistics().completed == 2,
                    "The final no-candidate SMT check was omitted.");
            require(boundaries.size() == 4 && boundaries[0].started == 1 &&
                        boundaries[0].completed == 0 && boundaries[1].started == 1 &&
                        boundaries[1].completed == 1 && boundaries[2].started == 2 &&
                        boundaries[2].completed == 1 && boundaries[3].started == 2 &&
                        boundaries[3].completed == 2,
                    "Started and completed SMT boundaries are not independently observable.");
        });
        test("A rejected member does not exhaust a free parameter family", [] {
            auto t = make_template(1, {1}, {1});
            auto a = Poly::variable(t.parameter_ring, 0), b = Poly::variable(t.parameter_ring, 1),
                 d = Poly::variable(t.parameter_ring, 2), one = Poly(t.parameter_ring, Scalar(1));
            // I=(1+bX)/(1-X/(1+b^2)). The b=0 model is rejected; every b!=0
            // gives a denominator whose root is strictly outside the disk.
            auto s = preprocess_constraints(system({a - one, d * (one + b.pow(2)) + one}, {}, 3));
            CandidateSolver solver(t, s);
            auto first = solver.next_candidate();
            require(first.status == "sat" && solver.existing_context(),
                    "A free parameter family bypassed the solver-backed path.");
            auto rejected = t.instantiate(first.valuation);
            certification::Certifier certifier;
            require(certifier.certify(rejected.denominator) == certification::Decision::has_zero,
                    "The intended first model is no longer the boundary-zero model.");
            solver.block_candidate(rejected.numerator, rejected.denominator);
            auto next = solver.next_candidate();
            require(next.status == "sat", "A free parameter family was incorrectly exhausted.");
            require(certifier.certify(t.instantiate(next.valuation).denominator) ==
                        certification::Decision::zero_free,
                    "The alternative free-parameter candidate was not certified.");
        });
        test("Undefined reset specialization excluded", [] {
            auto t = make_template(1, {1}, {1});
            auto X = Poly::variable(t.ring, 0);
            auto q = t.denominator.substitute_scalars({{0, Scalar(1)}});
            auto s = generate_constraints(
                t, RationalFunction(Poly(t.ring, Scalar(1)), Poly(t.ring, Scalar(1)) - X), {q});
            CandidateSolver solver(t, s);
            require(solver.next_candidate().status == "unsat",
                    "Illegal reset model survived Gamma.");
        });
        test("All common-factor representations blocked", [] {
            auto t = make_template(1, {1}, {1});
            auto s = generate_constraints(t, RationalFunction(t.ring, Scalar(1)), {});
            CandidateSolver solver(t, s);
            auto m = solver.next_candidate();
            require(m.status == "sat", "Constant model missing.");
            require(t.instantiate(m.valuation) == RationalFunction(t.variable_ring, Scalar(1)),
                    "Incorrect model.");
            solver.block_candidate(Poly(t.variable_ring, Scalar(1)),
                                   Poly(t.variable_ring, Scalar(1)));
            require(solver.next_candidate().status == "unsat",
                    "Function-class blocking missed removable factors.");
        });
        test("Exact real algebraic model", [] {
            auto t = make_template(1, {0}, {0});
            auto a = Poly::variable(t.parameter_ring, 0);
            auto s = system({a.pow(2) - Poly(t.parameter_ring, Scalar(2))}, {}, 1);
            CandidateSolver solver(t, s);
            auto m = solver.next_candidate();
            require(m.status == "sat" && m.valuation.at(0).pow(2) == Scalar(2),
                    "Algebraic model was rounded.");
            require(solver.existing_context(), "A nonlinear residual system bypassed SMT.");
            require(t.instantiate(m.valuation).numerator.constant().pow(2) == Scalar(2),
                    "Algebraic specialization failed.");
        });
        test("Unused parameters have exact complete values", [] {
            auto t = make_template(1, {1}, {1});
            auto s = generate_constraints(t, t.expr(), {});
            CandidateSolver solver(t, s);
            auto m = solver.next_candidate();
            require(m.status == "sat" && m.valuation.size() == t.parameter_count,
                    "Incomplete unconstrained model.");
        });
        test("Expired deadline does not solve", [] {
            auto t = make_template(1, {0}, {0});
            auto s = generate_constraints(t, RationalFunction(t.ring, Scalar(1)), {});
            CandidateSolver solver(t, s, now() - 1);
            require(solver.next_candidate().status == "timeout", "Expired deadline ignored.");
            require(solver.next_candidate().status == "timeout" && !solver.existing_context(),
                    "A deadline converted an unresolved unique source into exhaustion.");
        });
        test("An expired SMT source does not report a started check", [] {
            auto t = make_template(1, {0}, {0});
            auto p = Poly::variable(t.parameter_ring, 0);
            CandidateSolver solver(t, system({p.pow(2) - Poly(t.parameter_ring, Scalar(2))}, {}, 1),
                                   now() - 1);
            size_t check_boundaries = 0;
            solver.set_check_observer([&](const SolverCheckStatistics &) { ++check_boundaries; });
            require(std::string(solver.candidate_source()) == "nlsat" &&
                        solver.next_candidate().status == "timeout" && !solver.existing_context() &&
                        check_boundaries == 0 && solver.check_statistics().started == 0 &&
                        solver.check_statistics().completed == 0,
                    "A pre-check deadline fabricated SMT work.");
        });
        auto ring = make_ring({"a", "b", "c", "d"});
        auto a = Poly::variable(ring, 0), b = Poly::variable(ring, 1), c = Poly::variable(ring, 2),
             d = Poly::variable(ring, 3), one = Poly(ring, Scalar(1));
        const std::vector<ConstraintSystem> cases = {
            system({a * b, a * (b - one)}, {}, 4),
            system({a * b, c - a - b}, {b}, 4),
            system({a * Scalar(2) + b * c - one, b * (c - one)}, {a + c}, 4),
            system({a - b, a - one}, {b - one}, 4),
            system({a * Scalar(3) + b * Scalar(2) - c, a - b}, {b * c}, 4),
            system({a, b - c.pow(2), d - b.pow(2)}, {a + b, c + one}, 4),
            system({a - one * Scalar(2), b - a * c, d - b.pow(2)}, {a + c, d + one}, 4),
            system({a - b * c, d - a.pow(2), b.pow(2) - c}, {a + d, b}, 4),
            system({a, b - c.pow(2), d - b.pow(2)}, {a}, 4),
            system({a - b * c, b * c}, {d}, 4),
            system({a * Scalar(2) + b * Scalar(3) - c,
                    a * Scalar(4) + b * Scalar(6) - c * Scalar(2), b - d},
                   {(a - c) * (b + one), c.pow(2) + d}, 4),
            system({a + b, (a + b) * Scalar(2) + one}, {}, 4),
            system({a + b * Scalar::root(Scalar(2), 2) - one}, {b}, 4)};
        for (size_t i = 0; i < cases.size(); ++i)
            test("Exact preprocessing equivalence " + std::to_string(i),
                 [&, i] { equivalent(cases[i], preprocess_constraints(cases[i]), 4); });
        test("Atomic expression-growth cap", [&] {
            auto original = system({a - b.pow(2) - c, a.pow(2) + b * c}, {a - b, c}, 4);
            auto reduced = preprocess_constraints(original, 0, 2);
            require(reduced.reconstruction.empty(), "Oversized pivot partially committed.");
            equivalent(original, reduced, 4);
        });
        test("Only established nonzero factors divided out", [&] {
            auto original = system({a * b * (c + one)}, {a * (c + one)}, 4),
                 reduced = preprocess_constraints(original);
            equivalent(original, reduced, 4);
            require(reduced.reconstruction.at(1).is_zero(),
                    "Established nonzero factor not eliminated.");
            auto unproved = preprocess_constraints(system({a * b}, {}, 4));
            require(unproved.reconstruction.empty(), "Unproved parameter factor removed.");
        });
        test("Small ideal preserves singular components", [&] {
            auto original = system({a * b, a * (b - one), b * (b - one)}, {}, 4);
            original.parameters = {0, 1};
            original.reconstruction.emplace(2, a + b * Scalar(2));
            auto reduced = groebner_precondition(original);
            equivalent(original, reduced, 4);
            require(reduced.reconstruction.at(0).is_zero(), "Small ideal did not expose a=0.");
            require(reduced.reconstruction.at(2) == b * Scalar(2),
                    "Reconstruction not propagated through ideal reduction.");
        });
        test("Small ideal retains validity and local budget", [&] {
            auto original = system({a * b, a * (b - one), b * (b - one)}, {b}, 4);
            original.parameters = {0, 1};
            auto reduced = groebner_precondition(original);
            equivalent(original, reduced, 4);
            require(reduced.reconstruction.at(1).is_one(), "Disequality lost in ideal reduction.");
            auto expired = groebner_precondition(original, now() - 1);
            equivalent(original, expired, 4);
            require(expired.reconstruction.empty(), "Expired preconditioner changed the system.");
        });
        test("Specialization creates a common multivariate factor", [] {
            auto t = make_template(2, {1, 1}, {1, 1});
            // (1+X)(1+Y)/(1+X) must reduce after model specialization.
            std::map<size_t, Scalar> valuation;
            for (size_t i = 0; i < t.parameter_count; ++i)
                valuation.emplace(i, Scalar(0));
            for (size_t i = 0; i < 4; ++i)
                valuation.at(i) = Scalar(1);
            valuation.at(5) = Scalar(1);
            auto value = t.instantiate(valuation),
                 expected = RationalFunction(Poly(t.variable_ring, Scalar(1)) +
                                             Poly::variable(t.variable_ring, 1));
            require(value == expected && value.denominator.is_one(),
                    "Specialization-created common factor remains.");
        });
        test("Algebraic function-class blocking", [] {
            auto t = make_template(1, {1}, {1});
            auto a = Poly::variable(t.parameter_ring, 0), b = Poly::variable(t.parameter_ring, 1),
                 d = Poly::variable(t.parameter_ring, 2);
            auto s = system({a.pow(2) - Poly(t.parameter_ring, Scalar(2)), b - a * d}, {}, 3);
            CandidateSolver solver(t, s);
            auto m = solver.next_candidate();
            require(m.status == "sat", "Algebraic family missing.");
            auto candidate = t.instantiate(m.valuation);
            solver.block_candidate(candidate.numerator, candidate.denominator);
            auto next = solver.next_candidate();
            require(next.status == "sat", "Blocking excluded the other algebraic root.");
            auto other = t.instantiate(next.valuation);
            require(!(other == candidate), "Identical algebraic function not blocked.");
            solver.block_candidate(other.numerator, other.denominator);
            require(solver.next_candidate().status == "unsat",
                    "Algebraic conjugate families not exhausted.");
        });
        test("Reset walk retains two rational fixed points", [] {
            auto program = frontend::parse_program(
                "nat x:=1; nat y:=0; while(x>0) { {x:=x-1; y:=y+1;} [2/3] {x:=x+1; y:=0;} }");
            const auto loop = frontend::split_program(program).front();
            auto t = make_template(2, {1, 1}, {1, 1});
            semantics::Transformer init(t.ring, program.variables), tr(t.ring, program.variables);
            auto g = init.transform(program.initializers, RationalFunction(t.ring, Scalar(1)));
            auto rhs = g + tr.transform(loop.body, tr.restrict(t.expr(), loop.guard));
            auto validity = init.validity;
            validity.insert(validity.end(), tr.validity.begin(), tr.validity.end());
            auto s = generate_constraints(t, rhs, validity);
            CandidateSolver solver(t, s, now() + 15);
            auto X = Poly::variable(t.variable_ring, 0), Y = Poly::variable(t.variable_ring, 1),
                 one = Poly(t.variable_ring, Scalar(1));
            std::vector<RationalFunction> expected = {
                RationalFunction(X * Scalar(3) + Y * Scalar(2) - X * Y * Scalar(2),
                                 (one - X) * (one * Scalar(3) - Y * Scalar(2))),
                RationalFunction(X * Scalar(6) + Y * Scalar(4) - X * Y * Scalar(2),
                                 (one * Scalar(2) - X) * (one * Scalar(3) - Y))};
            for (size_t i = 0; i < 2; ++i) {
                auto m = solver.next_candidate();
                require(m.status == "sat", "A reset-walk candidate was lost.");
                auto value = t.instantiate(m.valuation);
                auto found = std::find(expected.begin(), expected.end(), value);
                require(found != expected.end(), "Unexpected reset-walk fixed point.");
                expected.erase(found);
                solver.block_candidate(value.numerator, value.denominator);
            }
            require(expected.empty() && solver.next_candidate().status == "unsat",
                    "Two-solution audit failed.");
        });
        std::cout << completed << " synthesis checks passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
