#pragma once
// Fixed rectangular templates, exact coefficient constraints, and real models.
// Parameter indices are local to parameter_ring; generating variables precede
// parameters only in the template ring used by the semantic transformer.
#include "algebra/algebra.hpp"
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace redip::synthesis {
struct RationalTemplate {
    size_t variable_count;
    std::vector<int> numerator_degrees, denominator_degrees;
    RingPtr ring, variable_ring, parameter_ring;
    Poly numerator, denominator;
    size_t numerator_parameter_count, parameter_count;
    RationalFunction expr() const;
    // The result is reduced after specialization and normalized at the origin.
    RationalFunction instantiate(const std::map<size_t, Scalar> &valuation) const;
};
void validate_degree_bounds(size_t variables, const std::vector<int> &numerator,
                            const std::vector<int> &denominator);
RationalTemplate make_template(size_t variables, const std::vector<int> &numerator,
                               const std::vector<int> &denominator);
struct ConstraintSystem {
    std::vector<Poly> equations, nonzero;
    std::map<size_t, Poly> reconstruction;
    std::vector<size_t> parameters;
};
struct ConstraintStatistics {
    size_t raw_equations = 0, raw_nonzero = 0, raw_parameters = 0, raw_terms = 0;
    bool raw_terms_saturated = false;
};
// Every generating-variable coefficient is retained. Gamma is supplied before
// semantic cancellation and is never inferred from an already reduced result.
ConstraintSystem
generate_constraints(const RationalTemplate &, const RationalFunction &rhs,
                     const std::vector<Poly> &validity, bool preprocess = true, double deadline = 0,
                     ConstraintStatistics *statistics = nullptr,
                     const std::function<void(const ConstraintStatistics &)> &raw_observer = {});
ConstraintSystem preprocess_constraints(ConstraintSystem, double deadline = 0,
                                        size_t pivot_term_limit = 25000);
// Optional two-second exact small-ideal preconditioner. An exhausted local
// budget retains the complete original constraint system atomically.
ConstraintSystem groebner_precondition(ConstraintSystem, double deadline = 0);
struct CandidateResult {
    std::string status;
    std::map<size_t, Scalar> valuation;
    std::string reason;
};
struct SolverCheckStatistics {
    size_t started = 0, completed = 0;
};
class CandidateSolver {
    struct Impl;
    std::unique_ptr<Impl> impl_;

  public:
    CandidateSolver(const RationalTemplate &, const ConstraintSystem &, double deadline = 0);
    ~CandidateSolver();
    CandidateSolver(const CandidateSolver &) = delete;
    CandidateSolver &operator=(const CandidateSolver &) = delete;
    CandidateResult next_candidate();
    // A source request may reconstruct a unique valuation without any SMT call.
    // Counts cover only solver.check(), including checks returning no candidate.
    const char *candidate_source() const noexcept;
    const SolverCheckStatistics &check_statistics() const noexcept;
    // Observe the boundary immediately before each check and after its return.
    // A started check with no completed boundary remains incomplete on interruption.
    void set_check_observer(std::function<void(const SolverCheckStatistics &)>);
    // Borrow an already materialized context without allocating one. Fully
    // reconstructed candidates need no synthesis context. The pointer remains
    // valid only while this candidate source is alive; null is permitted.
    z3::context *existing_context() const noexcept;
    // Use only after a definitive polydisc rejection. All representations of
    // the rejected rational function are excluded, including removable factors.
    void block_candidate(const Poly &numerator, const Poly &denominator);
};
} // namespace redip::synthesis
