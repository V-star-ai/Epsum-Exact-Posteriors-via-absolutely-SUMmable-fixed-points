// Exact row-identity, incremental metadata and atomic-substitution regressions.
#include "synthesis/synthesis.hpp"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <limits>
#include <numeric>
#include <random>
#include <stdexcept>
using namespace redip;
using namespace redip::synthesis;
namespace {
double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
ConstraintSystem system(std::vector<Poly> equations, std::vector<Poly> validity, size_t count) {
    ConstraintSystem result{std::move(equations), std::move(validity), {}, {}};
    result.parameters.resize(count);
    std::iota(result.parameters.begin(), result.parameters.end(), size_t(0));
    return result;
}
void equivalent(const ConstraintSystem &original, const ConstraintSystem &processed, size_t count) {
    z3::context context;
    z3::solver solver(context, "QF_NRA");
    solver.set("timeout", 5000u);
    std::vector<z3::expr> variables;
    for (size_t i = 0; i < count; ++i)
        variables.push_back(context.real_const(("p" + std::to_string(i)).c_str()));
    const auto formula = [&](const ConstraintSystem &s) {
        z3::expr result = context.bool_val(true);
        for (const auto &p : s.equations)
            result = result && p.to_z3(context, variables) == 0;
        for (const auto &p : s.nonzero)
            result = result && p.to_z3(context, variables) != 0;
        for (const auto &[index, p] : s.reconstruction)
            result = result && variables[index] == p.to_z3(context, variables);
        return result;
    };
    solver.add(formula(original) != formula(processed));
    require(solver.check() == z3::unsat,
            "Incremental rows changed the complete real solution set.");
    for (const auto &[index, p] : processed.reconstruction) {
        require(std::find(processed.parameters.begin(), processed.parameters.end(), index) ==
                    processed.parameters.end(),
                "An eliminated parameter remains active.");
        for (auto dependency : p.active_variables())
            require(std::find(processed.parameters.begin(), processed.parameters.end(),
                              dependency) != processed.parameters.end(),
                    "Reconstruction retains an eliminated parameter.");
    }
}
} // namespace
int main() {
    try {
        auto ring = make_ring({"p0", "p1", "p2", "p3"});
        auto a = Poly::variable(ring, 0), b = Poly::variable(ring, 1), c = Poly::variable(ring, 2),
             d = Poly::variable(ring, 3), one = Poly(ring, Scalar(1));
        // Sparse row ties retain input order, including after canonical dedup.
        auto ties = system({a + b.pow(2), c + d.pow(2), (a + b.pow(2)) * Scalar(7)}, {}, 4);
        auto tied = preprocess_constraints(ties);
        require(tied.parameters == std::vector<size_t>({1, 3}) &&
                    tied.reconstruction.at(0) == -b.pow(2) &&
                    tied.reconstruction.at(2) == -d.pow(2),
                "Pivot ties or reconstructed scales changed.");
        equivalent(ties, tied, 4);
        // A rejected term-growth update must not modify Gamma or reconstruction.
        auto capped = system({a + b + c, a.pow(3) + d}, {a + one}, 4);
        capped.reconstruction.emplace(4, b + c); // Value outside the active template is retained.
        auto limited = preprocess_constraints(capped, 0, 0);
        require(limited.equations == capped.equations && limited.nonzero == capped.nonzero &&
                    limited.reconstruction == capped.reconstruction &&
                    limited.parameters == capped.parameters,
                "A rejected pivot partially committed mathematical state.");
        // Algebraic conjugates must not collide when printable defining
        // polynomials coincide. Both equations together are inconsistent.
        auto root = Scalar::root(Scalar(2), 2);
        auto conjugates =
            system({a - Poly(ring, root), a + Poly(ring, root), b.pow(2) - one}, {}, 4);
        equivalent(conjugates, preprocess_constraints(conjugates), 4);
        // Same-named generators retain native ring index identity.
        auto repeated_names = make_ring({"p", "p"});
        auto x = Poly::variable(repeated_names, 0), y = Poly::variable(repeated_names, 1);
        auto distinct = system({x.pow(2) - Poly(repeated_names, Scalar(1)),
                                y.pow(2) - Poly(repeated_names, Scalar(1))},
                               {}, 2);
        auto distinct_reduced = preprocess_constraints(distinct);
        require(distinct_reduced.equations.size() == 2, "Presentation names merged distinct rows.");
        equivalent(distinct, distinct_reduced, 2);
        // Deterministic small exact systems cover rows affected by multiple
        // pivots, unchanged rows, duplicate rows, Gamma factors and zero models.
        std::mt19937 random(20260920);
        for (unsigned trial = 0; trial < 96; ++trial) {
            Scalar k(static_cast<long>(random() % 5) - 2), l(static_cast<long>(random() % 5) - 2);
            std::vector<Poly> equations{a + b.pow(2) * k + c, c + d.pow(2) * l, b * d * (b - one)};
            if (trial % 2)
                equations.push_back(equations[0] * Scalar(-3));
            std::vector<Poly> validity;
            if (trial % 3)
                validity.push_back(b);
            if (trial % 4)
                validity.push_back(a + d + one);
            auto original = system(equations, validity, 4);
            auto processed = preprocess_constraints(original, 0, trial % 5 ? 25000 : 2);
            equivalent(original, processed, 4);
        }
        // Forced rational constants are propagated together, while nonlinear
        // residual constraints and their genuinely free parameters remain.
        auto simultaneous =
            system({a - one * Scalar(2), b + one * Scalar(3), c * d + a + b}, {c + b}, 4);
        auto simultaneous_result = preprocess_constraints(simultaneous);
        require(simultaneous_result.parameters == std::vector<size_t>({2, 3}) &&
                    simultaneous_result.reconstruction.at(0) == one * Scalar(2) &&
                    simultaneous_result.reconstruction.at(1) == one * Scalar(-3),
                "Forced constants changed free parameter identities.");
        equivalent(simultaneous, simultaneous_result, 4);
        auto chain = system({a - one * Scalar(2), b - a.pow(2), c - b * Scalar(3), d.pow(2) - c},
                            {d + one}, 4);
        auto chained = preprocess_constraints(chain);
        require(chained.parameters == std::vector<size_t>({3}) &&
                    chained.reconstruction.at(0) == one * Scalar(2) &&
                    chained.reconstruction.at(1) == one * Scalar(4) &&
                    chained.reconstruction.at(2) == one * Scalar(12),
                "Successive scalar batches did not reconstruct transitively.");
        equivalent(chain, chained, 4);
        auto conflict = system({a - one, a - one * Scalar(2), b.pow(2) - c}, {}, 4);
        auto conflicting = preprocess_constraints(conflict);
        require(conflicting.equations.size() == 1 && conflicting.equations[0].is_one(),
                "Conflicting forced values were not contradictory.");
        equivalent(conflict, conflicting, 4);
        auto zero_gamma = system({a - one, b.pow(2) - c}, {a - one}, 4);
        auto contradicted = preprocess_constraints(zero_gamma);
        require(contradicted.nonzero.size() == 1 && contradicted.nonzero[0].is_zero(),
                "A scalar substitution discarded a zero Gamma condition.");
        equivalent(zero_gamma, contradicted, 4);
        auto reconstruction = system({a - one * Scalar(2), b - a.pow(2), c.pow(2) - one}, {}, 3);
        reconstruction.reconstruction.emplace(3, a * Scalar(3) - b * Scalar(2) + one * Scalar(7));
        auto reconstructed = preprocess_constraints(reconstruction);
        require(reconstructed.reconstruction.at(3) == one * Scalar(5),
                "Existing reconstruction lost its scalar factors.");
        equivalent(reconstruction, reconstructed, 4);
        auto algebraic = system({a - Poly(ring, root), b - one * Scalar(3), c.pow(2) - a}, {}, 4);
        auto exact_algebraic = preprocess_constraints(algebraic);
        require(exact_algebraic.reconstruction.at(0) == Poly(ring, root) &&
                    exact_algebraic.reconstruction.at(1) == one * Scalar(3),
                "Rational batches changed exact algebraic fallback values.");
        equivalent(algebraic, exact_algebraic, 4);
        // Resource stops retain the last complete equivalent state, including
        // reconstruction and Gamma; a later preprocessor cannot bypass a stop.
        auto bounded = system({a - one, b.pow(2) + c}, {a + c}, 3);
        bounded.reconstruction.emplace(3, a * Scalar(3) + b * Scalar(2));
        for (const auto &stopped :
             {preprocess_constraints(bounded, now() - 1), preprocess_constraints(bounded, 0, 1)}) {
            require(stopped.equations == bounded.equations && stopped.nonzero == bounded.nonzero &&
                        stopped.parameters == bounded.parameters &&
                        stopped.reconstruction == bounded.reconstruction,
                    "An interrupted or oversized scalar batch partially committed.");
            equivalent(bounded, stopped, 4);
        }
        auto at_limit = preprocess_constraints(bounded, 0, 2);
        require(at_limit.reconstruction.at(0).is_one(),
                "An exact term-boundary batch was rejected.");
        equivalent(bounded, at_limit, 4);
        // Tiny budgets exercise different interruption points without requiring
        // a machine-dependent count of completed operations.
        auto deadline_ring = make_ring({"t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7"});
        std::vector<Poly> deadline_rows;
        for (size_t i = 0; i < 7; ++i) {
            auto current = Poly::variable(deadline_ring, i);
            auto previous =
                i ? Poly::variable(deadline_ring, i - 1) : Poly(deadline_ring, Scalar(2));
            deadline_rows.push_back(current - previous.pow(2));
        }
        deadline_rows.push_back(Poly::variable(deadline_ring, 7).pow(2) -
                                Poly::variable(deadline_ring, 6));
        auto deadline_system = system(deadline_rows, {Poly::variable(deadline_ring, 7)}, 8);
        for (double budget : {0.000001, 0.00001, 0.0001, 0.001})
            equivalent(deadline_system, preprocess_constraints(deadline_system, now() + budget), 8);
        // Scalar propagation does not narrow a supported exponent to signed
        // long. The first equation makes every power in the second vanish.
        auto wide_ring = make_ring({"u"});
        auto u = Poly::variable(wide_ring, 0);
        auto high_power = Poly::monomial(wide_ring, {std::numeric_limits<unsigned long>::max()});
        auto wide = preprocess_constraints(system({u, high_power}, {}, 1));
        require(wide.equations.empty() && wide.parameters.empty() &&
                    wide.reconstruction.at(0).is_zero(),
                "A supported wide exponent prevented exact scalar propagation.");
        Scalar large("123456789012345678901234567890123456789/9876543210987654321");
        auto large_rational = system({a - Poly(ring, large), b * c - a}, {}, 4);
        auto large_result = preprocess_constraints(large_rational);
        require(large_result.reconstruction.at(0) == Poly(ring, large),
                "A forced rational constant was narrowed to a machine word.");
        equivalent(large_rational, large_result, 4);
        std::cout << "Constraint row regressions: 115 exact cases passed.\n";
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
