// Exact closed-polydisc checks with independent direct-NRA reference queries.
#include "certification/polydisc.hpp"
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using redip::Poly;
using redip::Scalar;
using redip::certification::Certifier;
using redip::certification::Decision;
using redip::certification::Method;
namespace certification = redip::certification;
namespace {
size_t checks = 0;
double deadline(double seconds = 15) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
               .count() +
           seconds;
}
void require(bool predicate, const std::string &label) {
    ++checks;
    if (!predicate)
        throw std::runtime_error(label);
}
void expect(Decision actual, Decision expected, const std::string &label) {
    require(actual == expected, label + ": got " + certification::decision_name(actual) +
                                    ", expected " + certification::decision_name(expected));
}
} // namespace
int main() {
    try {
        const auto ring = redip::make_ring({"X", "Y", "Z"});
        const Poly X = Poly::variable(ring, 0), Y = Poly::variable(ring, 1),
                   Z = Poly::variable(ring, 2);
        const auto C = [&](long n) { return Poly(ring, Scalar(n)); };
        const Scalar root2 = Scalar::root(Scalar(2), 2);
        const auto free = Decision::zero_free, zero = Decision::has_zero;
        const std::vector<std::pair<Poly, Decision>> cases = {
            {C(0), zero},
            {C(2), free},
            {X, zero},
            {C(1) - X, zero},
            {C(1) + X, zero},
            {C(1) + X.pow(2) * Scalar(4), zero},
            {C(2) - X, free},
            {C(2) + X.pow(2), free},
            {(C(2) - X) * (C(3) - Y), free},
            {(C(1) - X) * (C(3) - Y), zero},
            {C(3) - X - Y, free},
            {C(2) - X - Y, zero},
            {C(1) - X / Scalar(2) - Y / Scalar(4), free},
            {C(1) - X - Y, zero},
            {C(2) - X.pow(100), free},
            {C(1) + X.pow(100), zero},
            {Poly(ring, root2) - X, free},
            {Poly(ring, root2 / Scalar(2)) - X, zero},
            {C(1) + X.pow(2) * root2, zero},
            {C(1) - X * Y * Scalar(2), zero},
            {C(1) + X * Y * Scalar(2), zero},
            {C(1) + X.pow(2), zero},
            {C(1) - X * Y * Scalar(4, 5) + X.pow(2) * Y.pow(2) * Scalar(3, 10), free},
            {C(1) + X * Scalar(2, 5) + X.pow(2) * Scalar(6, 5), zero}};
        for (size_t j = 0; j < cases.size(); ++j) {
            Certifier certifier;
            expect(certifier.certify(cases[j].first, deadline()), cases[j].second,
                   "closed-polydisc case " + std::to_string(j));
            require(certifier.last_report().decision == cases[j].second &&
                        certifier.last_report().method != Method::none,
                    "reported proof agrees with answer");
        }
        const std::vector<Poly> oracle_cases = {C(1) + X.pow(2) * Scalar(4),
                                                C(2) + X.pow(2),
                                                C(3) - X - Y,
                                                C(2) - X - Y,
                                                C(2) + X * Y - X - Y,
                                                C(2) + X * Y * Scalar(2) - X - Y,
                                                C(3) + X * Y - X - Y,
                                                (C(2) - X) * (C(3) - Y),
                                                Poly(ring, root2) - X,
                                                Poly(ring, root2) - X + Y / Scalar(10),
                                                C(1) - X * Y * Scalar(4, 5) +
                                                    X.pow(2) * Y.pow(2) * Scalar(3, 10)};
        for (size_t j = 0; j < oracle_cases.size(); ++j) {
            const auto raw = certification::raw_nra(oracle_cases[j], deadline());
            require(raw != Decision::unknown, "direct NRA decides reference " + std::to_string(j));
            expect(Certifier().certify(oracle_cases[j], deadline()), raw,
                   "unified policy agrees with direct NRA " + std::to_string(j));
        }
        Certifier dominance;
        expect(dominance.certify(C(3) - X - Y, deadline()), free, "strict coefficient dominance");
        require(dominance.last_report().method == Method::coefficient_dominance &&
                    dominance.statistics().nra_calls == 0 &&
                    dominance.statistics().owned_context_creations == 0,
                "dominance short-circuits without solver context");
        const auto &dominance_stage = dominance.last_report().stages.back();
        require(dominance_stage.method == Method::elementary_screen &&
                    dominance_stage.decisive_method == Method::coefficient_dominance &&
                    dominance_stage.completed,
                "shared scan interval is separate from the deciding check");
        const auto counts_for = [](const Certifier &certifier,
                                   Method method) -> const certification::MethodCounts & {
            return certifier.last_report().counters[static_cast<size_t>(method)];
        };
        Certifier direct(false);
        const std::vector<std::pair<Poly, Decision>> direct_cases = {
            {C(0), zero},
            {C(2), free},
            {C(1) - X, zero},
            {C(1) + X.pow(2) * Scalar(4), zero},
            {C(2) - X.pow(3), free},
            {C(2) + X * Y - X - Y, free},
            {Poly(ring, root2) - X, free},
            {C(3) - X * Scalar(3) + X.pow(2), free},
            {C(3) - X * Scalar(3) + X.pow(2), free}};
        for (size_t j = 0; j < direct_cases.size(); ++j) {
            expect(direct.certify(direct_cases[j].first, deadline()), direct_cases[j].second,
                   "direct-only certification " + std::to_string(j));
            const auto &report = direct.last_report();
            require(report.method == Method::nra_direct && report.stages.size() == 1 &&
                        report.stages[0].method == Method::nra_direct &&
                        report.stages[0].completed && !report.denominator_after,
                    "direct-only certification bypasses preprocessing and shortcuts");
            for (size_t method = 0; method < certification::method_count; ++method) {
                const auto &count = report.counters[method];
                const size_t expected = method == static_cast<size_t>(Method::nra_direct);
                require(count.attempts == expected && count.completed == expected &&
                            count.zero_free + count.has_zero == expected,
                        "direct-only counters contain only the NRA query");
            }
        }
        const auto &direct_stats = direct.statistics();
        require(direct.cache_size() == 0 && direct_stats.cache_hits == 0 &&
                    direct_stats.coefficient_dominance_calls == 0 &&
                    direct_stats.inverse_calls == 0 && direct_stats.schur_calls == 0 &&
                    direct_stats.factorization_calls == 0 &&
                    direct_stats.affine_eliminations == 0 &&
                    direct_stats.nra_calls == direct_cases.size(),
                "direct-only repeats neither reuse a cache nor enable affine elimination");
        Certifier direct_expired(false);
        expect(direct_expired.certify(C(2) - X, deadline(-1)), Decision::unknown,
               "direct-only certification respects an expired deadline");
        require(direct_expired.statistics().owned_context_creations == 0 &&
                    direct_expired.statistics().nra_calls == 0,
                "expired direct-only certification does not create a solver");
        Certifier shared_screen;
        expect(shared_screen.certify((C(1) - X / Scalar(2)) * (C(1) - Y / Scalar(3)), deadline()),
               free, "shared-screen factor fixture");
        size_t screens = 0, decisive_dominance = 0, factor_aggregates = 0;
        for (const auto &stage : shared_screen.last_report().stages) {
            require(stage.completed, "returned scan stages are completed");
            if (stage.method == Method::elementary_screen) {
                ++screens;
                decisive_dominance += stage.decisive_method == Method::coefficient_dominance;
                if (stage.decision == Decision::unknown)
                    require(stage.decisive_method == Method::none,
                            "inconclusive shared scan has no deciding method");
            }
            if (stage.method == Method::factorization) {
                ++factor_aggregates;
                require(stage.decisive_method == Method::none && stage.scope == 0 &&
                            stage.decision == free,
                        "factorization exports an aggregate, not a leaf proof");
            }
        }
        require(screens == 3 && decisive_dominance == 2 && factor_aggregates == 1 &&
                    counts_for(shared_screen, Method::coefficient_dominance).attempts == 3 &&
                    counts_for(shared_screen, Method::coefficient_dominance).completed == 3 &&
                    counts_for(shared_screen, Method::coefficient_dominance).zero_free == 2 &&
                    counts_for(shared_screen, Method::exact_point).attempts == 1 &&
                    counts_for(shared_screen, Method::real_sign_change).attempts == 1,
                "three dominance attempts remain visible although only two decide");
        const auto &shape_before = shared_screen.last_report().denominator_before;
        const auto &shape_after = shared_screen.last_report().denominator_after;
        require(shape_before.rational && shape_before.terms == 4 && shape_before.variables == 3 &&
                    shape_before.active_variables == 2 &&
                    shape_before.degrees == redip::Exponent{1, 1, 0} && shape_after &&
                    shape_after->variables == 2 && shape_after->active_variables == 2 &&
                    shape_after->degrees == redip::Exponent{1, 1},
                "support scan supplies original and compressed denominator shapes");
        Certifier signs;
        expect(signs.certify(C(1) - X * Y * Scalar(2), deadline()), zero, "real segment zero");
        require(signs.last_report().method == Method::real_sign_change, "sign-change attribution");
        expect(signs.certify((C(1) - X * Y * Scalar(2)) * Scalar(-17), deadline()), zero,
               "negative scaling preserves sign-change proof");
        Certifier points;
        expect(points.certify(C(1) + X.pow(2), deadline()), zero, "compressed boundary point");
        require(points.last_report().method == Method::exact_point &&
                    points.statistics().nra_calls == 0,
                "exact compressed point needs no approximate witness");
        const Poly stable = C(1) - X * Scalar(4, 5) + X.pow(2) * Scalar(3, 10);
        Certifier rank;
        expect(rank.certify(C(1) - X * Y * Scalar(4, 5) + X.pow(2) * Y.pow(2) * Scalar(3, 10),
                            deadline()),
               free, "rank-one monomial compression");
        require(rank.statistics().schur_calls == 1 && rank.statistics().factorization_calls == 0 &&
                    rank.statistics().nra_calls == 0,
                "rank-one compression reaches Schur before factorization");
        require(rank.last_report().denominator_before.degrees == redip::Exponent{2, 2, 0} &&
                    rank.last_report().denominator_after &&
                    rank.last_report().denominator_after->degrees == redip::Exponent{2} &&
                    rank.last_report().denominator_after->active_variables == 1,
                "rank-one shape reflects the exact monomial image");
        Certifier cache;
        expect(cache.certify(stable, deadline()), free, "non-dominant stable quadratic");
        const auto size = cache.cache_size();
        expect(cache.certify((C(1) - Y.pow(7) * Scalar(4, 5) + Y.pow(14) * Scalar(3, 10)) *
                                 Scalar(-13),
                             deadline()),
               free, "scalar, variable and exponent normalized cache");
        require(size == 1 && cache.cache_size() == size && cache.statistics().cache_hits == 1 &&
                    cache.last_report().method == Method::cache,
                "exact structural key reuse");
        require(counts_for(cache, Method::cache).attempts == 1 &&
                    counts_for(cache, Method::cache).completed == 1 &&
                    counts_for(cache, Method::cache).zero_free == 1 &&
                    counts_for(cache, Method::schur).attempts == 0 &&
                    counts_for(cache, Method::nra_direct).attempts == 0 &&
                    counts_for(cache, Method::coefficient_dominance).attempts == 1,
                "candidate-local cache counts do not copy earlier proof attempts");
        expect(cache.certify(C(1) - X * Scalar(4, 5) + X.pow(2) * Scalar(11, 10), deadline()), zero,
               "unequal coefficients never reuse cached zero-freeness");
        require(cache.statistics().cache_hits == 1, "unequal key remains distinct");
        Certifier repeated;
        const Poly product = stable.pow(2) * (C(1) - Y * Scalar(4, 5) + Y.pow(2) * Scalar(3, 10));
        expect(repeated.certify(product, deadline()), free, "distinct irreducible factor proofs");
        require(repeated.statistics().factorization_calls == 1 &&
                    repeated.statistics().schur_calls == 1 && repeated.statistics().cache_hits == 1,
                "multiplicity needs one proof; equivalent bases share exact cache");
        require(repeated.last_report().method == Method::factorization,
                "factorwise acceptance attribution");
        size_t child_stages = 0;
        for (const auto &stage : repeated.last_report().stages) {
            require(stage.seconds >= 0, "nonnegative measured stage time");
            child_stages += stage.scope != 0;
        }
        require(child_stages > 0, "factor proof scopes are retained");
        Certifier expired;
        for (unsigned j = 0; j < 2; ++j)
            expect(expired.certify(stable, deadline(-1)), Decision::unknown,
                   "expired deadline is inconclusive");
        require(expired.cache_size() == 0 && expired.statistics().owned_context_creations == 0,
                "expired calls neither cache unknown nor create contexts");
        require(expired.last_report().stages.empty() &&
                    counts_for(expired, Method::basic).attempts == 0 &&
                    !expired.last_report().denominator_before.degrees &&
                    !expired.last_report().denominator_after,
                "unreached shape and attempt boundaries remain unavailable");
        expect(expired.certify(stable, deadline()), free,
               "unknown attempts do not poison later proofs");
        const Poly finite_inverse = (C(1) + X / Scalar(2) + Y / Scalar(3)) / Scalar(6);
        const Poly exact_residual = C(1) - (C(2) - X) * (C(3) - Y) * finite_inverse;
        Scalar residual_norm(0);
        for (const auto &[exponent, coefficient] : exact_residual.terms()) {
            (void)exponent;
            residual_norm = residual_norm + (coefficient.sign() < 0 ? -coefficient : coefficient);
        }
        require(residual_norm == Scalar(2, 3),
                "finite inverse fixture retains all residual coefficients");
        require(certification::inverse_certificate((C(2) - X) * (C(3) - Y), deadline()),
                "finite inverse fixture has a full residual norm below one");
        require(certification::inverse_certificate(
                    (C(2) - X) * (C(3) - Y) + X.pow(2) * Y.pow(2) / Scalar(10), deadline()),
                "inverse handles perturbed multivariate denominator");
        require(!certification::inverse_certificate(C(1) - X * Scalar(2) - Y, deadline()),
                "complete residual prevents false acceptance");
        require(!certification::inverse_certificate(C(1) - X, deadline()),
                "inverse does not accept boundary zero");
        require(!certification::inverse_certificate(Poly(ring, root2) - X, deadline()),
                "inverse keeps rational applicability");
        for (unsigned limit = 0; limit < 4; ++limit) {
            certification::InverseBudget budget;
            if (limit == 0)
                budget.remaining_seconds = 0;
            if (limit == 1)
                budget.remaining_operations = 0;
            if (limit == 2)
                budget.max_monomials = 1;
            if (limit == 3)
                budget.max_degree = 0;
            require(
                !certification::inverse_certificate((C(2) - X) * (C(3) - Y), deadline(), &budget),
                "local inverse limit is inconclusive " + std::to_string(limit));
        }
        certification::InverseBudget shared_budget;
        shared_budget.remaining_operations = 30;
        const auto before = shared_budget.remaining_operations;
        certification::inverse_certificate((C(2) - X) * (C(3) - Y), deadline(), &shared_budget);
        require(shared_budget.remaining_operations < before &&
                    shared_budget.remaining_seconds < 0.03,
                "inverse allowance charges actual operations and time");
        const auto remaining = shared_budget.remaining_operations;
        certification::inverse_certificate(C(1) - X * Scalar(2) - Y, deadline(), &shared_budget);
        require(shared_budget.remaining_operations <= remaining,
                "later factors cannot reset inverse allowance");
        const std::vector<std::pair<Poly, Decision>> affine_cases = {
            {C(2) + X * Y - X - Y, free},  {C(3) + X * Y - X - Y, free}, {X + Y, zero},
            {C(1) + X * Y, zero},          {C(2) + X * Y, free},         {(C(1) - Y) * X, zero},
            {C(2) + (C(1) - Y) * X, zero}, {C(3) + (C(1) - Y) * X, free}};
        for (size_t j = 0; j < affine_cases.size(); ++j)
            for (bool affine : {false, true})
                expect(certification::raw_nra(affine_cases[j].first, deadline(), affine),
                       affine_cases[j].second,
                       "affine zero coefficient equivalence " + std::to_string(j));
        const std::vector<std::pair<Poly, Decision>> schur_cases = {
            {(C(2) - X).pow(12), free},
            {C(1) + X + X.pow(2), zero},
            {C(3) - X * Scalar(3) + X.pow(2), free},
            {X.pow(2) * Scalar(2) - X * Scalar(3) + C(1), zero},
            {X.pow(2) * root2 - X * Scalar(3) + C(3), free},
            {X.pow(2) * root2 - X * Scalar(3) + C(1), zero},
            {C(1) + X * Scalar(2, 5) + X.pow(2) * Scalar(6, 5), zero}};
        for (size_t j = 0; j < schur_cases.size(); ++j)
            expect(certification::schur(schur_cases[j].first, deadline()), schur_cases[j].second,
                   "exact Schur case " + std::to_string(j));
        const Poly enormous =
            C(1) + Poly::monomial(ring, {std::numeric_limits<unsigned long>::max(), 0, 0});
        expect(certification::schur(enormous, deadline()), Decision::unknown,
               "dense Schur size guard");
        expect(Certifier().certify(enormous, deadline()), zero,
               "wide exponent compression stays exact");
        z3::context context;
        const auto t = context.real_const("t");
        z3::solver solver(context, "QF_NRA");
        solver.add(t * t * t - t - 1 == 0);
        solver.add(t > 1 && t < 2);
        require(solver.check() == z3::sat, "isolated cubic algebraic root exists");
        const Scalar root(solver.get_model().eval(t, true));
        require(!root.is_rational(), "coefficient remains exact algebraic");
        expect(Certifier().certify(Poly(ring, root) - X, deadline()), free,
               "cubic root outside disc");
        expect(Certifier().certify(C(1) - X * root, deadline()), zero, "cubic root inside disc");
        expect(certification::raw_nra(Poly(ring, root) - X + Y / Scalar(20), deadline()), free,
               "selected cubic root translation in direct NRA");
        Certifier algebraic_cache;
        const Poly algebraic_quadratic = C(3) - X * Scalar(3) + X.pow(2) * root2;
        expect(algebraic_cache.certify(algebraic_quadratic, deadline()), free,
               "exact algebraic Schur path");
        expect(algebraic_cache.certify(algebraic_quadratic, deadline()), free,
               "algebraic repeat keeps exact semantics");
        require(algebraic_cache.cache_size() == 0,
                "algebraic display text is not a cache identity");
        Certifier borrowed;
        Certifier direct_borrowed(false);
        {
            z3::context existing;
            z3::solver unrelated(existing, "QF_NRA");
            unrelated.add(existing.real_const("__disc_re_0") == 500);
            const std::vector<Poly> borrowed_cases = {C(2) + X * Y - X - Y,
                                                      Poly(ring, root) - X + Y / Scalar(20)};
            for (const auto &polynomial : borrowed_cases) {
                const auto oracle = certification::raw_nra(polynomial, deadline());
                require(oracle != Decision::unknown, "borrowed reference is definitive");
                expect(borrowed.certify(polynomial, deadline(), &existing), oracle,
                       "borrowed context agreement");
                expect(direct_borrowed.certify(polynomial, deadline(), &existing), oracle,
                       "direct-only borrowed context agreement");
            }
            expect(certification::raw_nra(C(1) + X * Y, deadline(), true, nullptr, &existing), zero,
                   "borrowed NRA assertions remain isolated");
            require(borrowed.statistics().owned_context_creations == 0,
                    "borrowed queries own no extra context");
            require(direct_borrowed.statistics().owned_context_creations == 0 &&
                        direct_borrowed.statistics().affine_eliminations == 0 &&
                        direct_borrowed.statistics().nra_calls == borrowed_cases.size(),
                    "direct-only borrowed queries retain solver isolation");
            require(unrelated.check() == z3::sat, "query leaves unrelated assertions intact");
        }
        expect(borrowed.certify(C(2) + X * Y - X - Y, deadline()), free,
               "certifier outlives previously borrowed context");
        certification::Statistics standalone;
        expect(certification::raw_nra(C(3) - X - Y, deadline(), false, &standalone), free,
               "independent reference ignores optimized cache");
        require(standalone.nra_calls == 1 && standalone.owned_context_creations == 1,
                "standalone helper owns its context");
        Certifier observed;
        std::vector<std::tuple<Method, size_t, size_t>> stack;
        size_t events = 0;
        observed.set_stage_observer([&](Method method, size_t scope, size_t parent,
                                        bool beginning) {
            ++events;
            if (beginning)
                stack.emplace_back(method, scope, parent);
            else {
                require(!stack.empty() && stack.back() == std::make_tuple(method, scope, parent),
                        "stage observer nesting is balanced");
                stack.pop_back();
            }
        });
        expect(observed.certify(product, deadline()), free, "observed factor proof");
        require(stack.empty() && events == 2 * observed.last_report().stages.size(),
                "one begin/end pair per recorded stage");
        Certifier interrupted;
        interrupted.set_stage_observer([](Method method, size_t, size_t, bool beginning) {
            if (method == Method::schur && beginning)
                throw std::runtime_error("interrupted fixture");
        });
        bool interruption_seen = false;
        try {
            interrupted.certify(stable, deadline());
        } catch (const std::runtime_error &) {
            interruption_seen = true;
        }
        require(interruption_seen && counts_for(interrupted, Method::schur).attempts == 1 &&
                    counts_for(interrupted, Method::schur).completed == 0 &&
                    counts_for(interrupted, Method::schur).zero_free == 0 &&
                    !interrupted.last_report().stages.back().completed &&
                    interrupted.last_report().stages.back().decisive_method == Method::none,
                "interrupted stage preserves its started boundary without a completed proof");
        interrupted.set_stage_observer({});
        expect(interrupted.certify(stable, deadline()), free, "fresh report after interruption");
        require(counts_for(interrupted, Method::schur).attempts == 1 &&
                    counts_for(interrupted, Method::schur).completed == 1 &&
                    counts_for(interrupted, Method::coefficient_dominance).attempts == 1,
                "interrupted invocation counters never leak into the next candidate");
        Certifier constant_shape;
        expect(constant_shape.certify(C(2), deadline()), free, "constant denominator shape");
        require(constant_shape.last_report().denominator_before.active_variables == 0 &&
                    constant_shape.last_report().denominator_before.degrees ==
                        redip::Exponent{0, 0, 0} &&
                    !constant_shape.last_report().denominator_after,
                "constant shape is available without a support traversal");
        Certifier bounded;
        for (long j = 0; j < 4100; ++j) {
            const Poly q =
                C(1) - X * Scalar(4, 5) + X.pow(2) * (Scalar(3, 10) + Scalar(j, 1000000));
            expect(bounded.certify(q, deadline()), free, "bounded cache quadratic");
        }
        require(bounded.cache_size() == 4096, "per-inference exact cache has a fixed entry bound");
        require(Z.ring()->size() == 3,
                "inactive original coordinates are retained outside preparation");
        std::cout << "certification: " << checks << " exact checks passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "certification check failed after " << checks << " checks: " << error.what()
                  << '\n';
        return 1;
    }
}
