// Native QF_NRA solving with exact real-algebraic models and complete rational-
// function-class blocking. No candidate-specific or benchmark-specific tactics.
#include "synthesis/synthesis.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace redip::synthesis {
namespace {
double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
} // namespace
struct CandidateSolver::Impl {
    struct Backend {
        z3::context context;
        z3::solver solver;
        std::vector<z3::expr> mapping;
        Backend(const RationalTemplate &t, const ConstraintSystem &system)
            : solver(context, "QF_NRA") {
            for (size_t i = 0; i < t.parameter_count; ++i)
                mapping.push_back(context.real_const(("theta_" + std::to_string(i)).c_str()));
            for (const auto &p : system.equations)
                solver.add(p.to_z3(context, mapping) == 0);
            for (const auto &p : system.nonzero)
                solver.add(p.to_z3(context, mapping) != 0);
        }
    };
    enum class ExactState { absent, ready, pending, exhausted };
    RationalTemplate templ;
    ConstraintSystem system;
    double deadline;
    std::unique_ptr<Backend> backend;
    ExactState exact_state = ExactState::absent;
    std::map<size_t, Scalar> exact_valuation;
    SolverCheckStatistics checks;
    std::function<void(const SolverCheckStatistics &)> check_observer;
    Impl(const RationalTemplate &t, const ConstraintSystem &s, double end)
        : templ(t), system(s), deadline(end) {
        if (system.parameters.empty() && system.equations.empty() && system.nonzero.empty()) {
            if (system.reconstruction.size() != t.parameter_count)
                throw std::logic_error(
                    "Exact reconstruction does not cover every template parameter.");
            for (size_t p = 0; p < t.parameter_count; ++p) {
                const auto found = system.reconstruction.find(p);
                if (found == system.reconstruction.end() || !found->second.is_constant())
                    throw std::logic_error(
                        "Exact reconstruction must contain every parameter as a constant.");
                exact_valuation.emplace(p, found->second.constant());
            }
            exact_state = ExactState::ready;
        }
    }
    Backend &materialize() {
        if (!backend)
            backend = std::make_unique<Backend>(templ, system);
        return *backend;
    }
};
CandidateSolver::CandidateSolver(const RationalTemplate &t, const ConstraintSystem &s, double end)
    : impl_(std::make_unique<Impl>(t, s, end)) {}
CandidateSolver::~CandidateSolver() = default;
const char *CandidateSolver::candidate_source() const noexcept {
    return impl_->exact_state == Impl::ExactState::absent ? "nlsat" : "exact_reconstruction";
}
const SolverCheckStatistics &CandidateSolver::check_statistics() const noexcept {
    return impl_->checks;
}
void CandidateSolver::set_check_observer(
    std::function<void(const SolverCheckStatistics &)> observer) {
    impl_->check_observer = std::move(observer);
}
z3::context *CandidateSolver::existing_context() const noexcept {
    return impl_->backend ? &impl_->backend->context : nullptr;
}
CandidateResult CandidateSolver::next_candidate() {
    auto &self = *impl_;
    if (self.deadline > 0 && now() >= self.deadline)
        return {"timeout", {}, "The global deadline has elapsed."};
    if (self.exact_state != Impl::ExactState::absent) {
        if (self.exact_state == Impl::ExactState::exhausted)
            return {"unsat", {}, {}};
        if (self.exact_state == Impl::ExactState::pending)
            return {"unknown", {}, "The unique candidate has no conclusive rejection."};
        self.exact_state = Impl::ExactState::pending;
        return {"sat", self.exact_valuation, {}};
    }
    auto &backend = self.materialize();
    if (self.deadline > 0) {
        double remaining = self.deadline - now();
        if (remaining <= 0)
            return {"timeout", {}, "The global deadline has elapsed."};
        backend.solver.set("timeout", static_cast<unsigned>(std::min<double>(
                                          std::numeric_limits<unsigned>::max(),
                                          std::max<double>(1, std::ceil(1000 * remaining)))));
    }
    ++self.checks.started;
    if (self.check_observer)
        self.check_observer(self.checks);
    auto decision = backend.solver.check();
    ++self.checks.completed;
    if (self.check_observer)
        self.check_observer(self.checks);
    if (decision == z3::unsat)
        return {"unsat", {}, {}};
    if (decision != z3::sat)
        return {self.deadline > 0 && now() >= self.deadline ? "timeout" : "unknown",
                {},
                backend.solver.reason_unknown()};
    auto model = backend.solver.get_model();
    std::map<size_t, Scalar> valuation;
    for (size_t p : self.system.parameters)
        valuation.emplace(p, Scalar(model.eval(backend.mapping.at(p), true)));
    for (const auto &[p, expression] : self.system.reconstruction) {
        Poly value = expression.substitute_scalars(valuation);
        if (!value.is_constant())
            throw std::logic_error("Parameter reconstruction is incomplete.");
        valuation.emplace(p, value.constant());
    }
    if (valuation.size() != self.templ.parameter_count)
        throw std::logic_error("The exact model does not cover every template parameter.");
    return {"sat", std::move(valuation), {}};
}
void CandidateSolver::block_candidate(const Poly &numerator, const Poly &denominator) {
    auto &self = *impl_;
    const auto &t = self.templ;
    if (numerator.ring()->size() != t.variable_count ||
        denominator.ring()->size() != t.variable_count)
        throw std::invalid_argument("Rejected candidates must use the generating-variable ring.");
    std::vector<int> indices(t.variable_count);
    for (size_t i = 0; i < t.variable_count; ++i)
        indices[i] = static_cast<int>(i);
    Poly residual = t.numerator * denominator.rebind(t.ring, indices) -
                    t.denominator * numerator.rebind(t.ring, indices);
    std::map<Exponent, Terms, std::greater<Exponent>> grouped;
    for (const auto &[powers, c] : residual.terms()) {
        Exponent degree(powers.begin(), powers.begin() + t.variable_count);
        Exponent parameters(powers.begin() + t.variable_count, powers.end());
        auto &terms = grouped[degree];
        auto found = terms.find(parameters);
        if (found == terms.end())
            terms.emplace(std::move(parameters), c);
        else
            found->second = found->second + c;
    }
    std::vector<Poly> coefficients;
    for (const auto &[degree, terms] : grouped) {
        Poly coefficient(t.parameter_ring, terms);
        coefficient = coefficient.substitute(self.system.reconstruction);
        if (!coefficient.is_zero())
            coefficients.push_back(std::move(coefficient));
    }
    if (self.exact_state != Impl::ExactState::absent) {
        // Constant reconstruction makes this the exact function-class block.
        // Merely emitting a candidate never proves exhaustion, and blocking a
        // different rational function cannot exclude the unique valuation.
        if (coefficients.empty())
            self.exact_state = Impl::ExactState::exhausted;
        return;
    }
    auto &backend = self.materialize();
    z3::expr_vector alternatives(backend.context);
    for (const auto &coefficient : coefficients)
        alternatives.push_back(coefficient.to_z3(backend.context, backend.mapping) != 0);
    backend.solver.add(z3::mk_or(alternatives));
}
} // namespace redip::synthesis
