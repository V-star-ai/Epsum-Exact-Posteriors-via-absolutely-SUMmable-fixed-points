#pragma once
// Exact zero-freeness on the closed unit polydisc. An inconclusive
// sufficient check never establishes a zero or rejects a candidate.
#include "algebra/algebra.hpp"
#include <array>
#include <cstddef>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace redip::certification {
enum class Decision { zero_free, has_zero, unknown };
const char *decision_name(Decision);
inline constexpr double no_deadline = std::numeric_limits<double>::infinity();

enum class Method {
    none,
    basic,
    compression,
    elementary_screen,
    coefficient_dominance,
    exact_point,
    real_sign_change,
    cache,
    schur,
    factorization,
    polynomial_inverse,
    nra_direct,
    nra_affine,
    count
};
inline constexpr size_t method_count = static_cast<size_t>(Method::count);
const char *method_name(Method);
struct MethodCounts {
    size_t attempts = 0;
    size_t completed = 0;
    size_t zero_free = 0;
    size_t has_zero = 0;
};
struct DenominatorShape {
    bool rational = true;
    size_t terms = 0;
    size_t variables = 0;
    // Unavailable until the existing support scan reaches this boundary.
    std::optional<size_t> active_variables;
    std::optional<Exponent> degrees;
};
struct StageRecord {
    Method method = Method::none;
    Decision decision = Decision::unknown;
    // Inclusive elapsed time: a factorization scope includes its child stages.
    double seconds = 0;
    size_t scope = 0;
    size_t parent_scope = 0;
    Method decisive_method = Method::none;
    bool completed = false;
};
struct CertificationReport {
    Decision decision = Decision::unknown;
    Method method = Method::none;
    std::vector<StageRecord> stages;
    // Invocation-local increments, including factor scopes. A cache hit is
    // counted only as a cache access, never as a rerun of its cached proof.
    std::array<MethodCounts, method_count> counters{};
    DenominatorShape denominator_before;
    std::optional<DenominatorShape> denominator_after;
};
using StageObserver =
    std::function<void(Method, size_t scope, size_t parent_scope, bool beginning)>;

struct Statistics {
    size_t cache_hits = 0;
    size_t coefficient_dominance_calls = 0;
    size_t inverse_calls = 0;
    size_t schur_calls = 0;
    size_t factorization_calls = 0;
    size_t nra_calls = 0;
    size_t owned_context_creations = 0;
    size_t affine_eliminations = 0;
};
struct InverseBudget {
    double remaining_seconds = 0.03;
    size_t remaining_operations = 30000;
    size_t max_monomials = 512;
    unsigned long max_degree = 8;
};

// The deadline is an absolute steady-clock time.
Decision schur(const Poly &, double deadline = no_deadline);
Decision raw_nra(const Poly &, double deadline = no_deadline, bool affine = false,
                 Statistics *statistics = nullptr, z3::context *borrowed_context = nullptr);
bool inverse_certificate(const Poly &, double deadline = no_deadline,
                         InverseBudget *shared_budget = nullptr);

class Certifier {
    struct Prepared;
    struct QueryContext;
    bool lightweight_;
    std::unordered_map<std::string, Decision> cache_;
    size_t cache_bytes_ = 0;
    Statistics statistics_;
    CertificationReport report_;
    StageObserver observer_;
    Decision prepare(Prepared &, double, QueryContext &, size_t, size_t);
    Decision certify_impl(Prepared &, double, QueryContext &, size_t, size_t);

  public:
    // Disabling lightweight checks sends the original polynomial directly to NRA.
    explicit Certifier(bool lightweight = true) : lightweight_(lightweight) {}
    // Contexts are borrowed only for this call; independent queries use fresh
    // solvers and share no assertions. The cache owns no context expressions.
    Decision certify(const Poly &, double deadline = no_deadline,
                     z3::context *borrowed_context = nullptr);
    void set_stage_observer(StageObserver observer) {
        observer_ = std::move(observer);
    }
    const CertificationReport &last_report() const {
        return report_;
    }
    const Statistics &statistics() const {
        return statistics_;
    }
    size_t cache_size() const {
        return cache_.size();
    }
};
} // namespace redip::certification
