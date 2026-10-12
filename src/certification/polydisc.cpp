#include "certification/detail.hpp"
#include <algorithm>
#include <exception>
#include <numeric>
#include <sstream>
#include <tuple>
#include <utility>

namespace redip::certification {
using namespace detail;
const char *decision_name(Decision decision) {
    switch (decision) {
    case Decision::zero_free:
        return "zero_free";
    case Decision::has_zero:
        return "has_zero";
    case Decision::unknown:
        return "unknown";
    }
    return "unknown";
}
const char *method_name(Method method) {
    switch (method) {
    case Method::none:
        return "none";
    case Method::basic:
        return "basic";
    case Method::compression:
        return "support_compression";
    case Method::elementary_screen:
        return "elementary_screen";
    case Method::coefficient_dominance:
        return "coefficient_dominance";
    case Method::exact_point:
        return "exact_point";
    case Method::real_sign_change:
        return "real_sign_change";
    case Method::cache:
        return "exact_cache";
    case Method::schur:
        return "schur";
    case Method::factorization:
        return "factorization";
    case Method::polynomial_inverse:
        return "polynomial_inverse";
    case Method::nra_direct:
        return "nra_direct";
    case Method::nra_affine:
        return "nra_affine";
    case Method::count:
        break;
    }
    return "none";
}

struct Certifier::Prepared {
    Poly polynomial;
    Terms terms;
    unsigned long degree = 0;
    bool fully_factored = false;
    explicit Prepared(const Poly &input, bool factored = false)
        : polynomial(input), fully_factored(factored) {}

    void compress(CertificationReport *report) {
        terms = polynomial.terms();
        const size_t n = polynomial.ring()->size();
        Exponent divisors(n, 0);
        Exponent degrees(report ? n : 0, 0);
        for (const auto &[exponent, coefficient] : terms) {
            (void)coefficient;
            for (size_t j = 0; j < n; ++j) {
                divisors[j] = std::gcd(divisors[j], exponent[j]);
                if (report)
                    degrees[j] = std::max(degrees[j], exponent[j]);
            }
        }
        std::vector<size_t> active;
        for (size_t j = 0; j < n; ++j)
            if (divisors[j])
                active.push_back(j);
        if (report) {
            report->denominator_before.active_variables = active.size();
            report->denominator_before.degrees = std::move(degrees);
        }
        if (active.empty())
            return;
        bool changed = active.size() != n;
        for (auto j : active)
            changed |= divisors[j] != 1;
        if (changed) {
            Terms mapped;
            for (const auto &[exponent, coefficient] : terms) {
                Exponent powers;
                powers.reserve(active.size());
                for (auto j : active)
                    powers.push_back(exponent[j] / divisors[j]);
                mapped.emplace(std::move(powers), coefficient);
            }
            terms = std::move(mapped);
        }
        // A rank-one support is an exact univariate monomial image. Use only
        // nonnegative integer multiples of one verified primitive vector.
        if (active.size() > 1) {
            Exponent beta;
            for (const auto &[exponent, coefficient] : terms) {
                (void)coefficient;
                const auto divisor = std::accumulate(exponent.begin(), exponent.end(), 0UL,
                                                     [](auto a, auto b) { return std::gcd(a, b); });
                if (divisor) {
                    beta = exponent;
                    for (auto &power : beta)
                        power /= divisor;
                    break;
                }
            }
            const auto pivot = static_cast<size_t>(
                std::find_if(beta.begin(), beta.end(), [](auto power) { return power != 0; }) -
                beta.begin());
            Terms mapped;
            bool rank_one = pivot < beta.size();
            for (const auto &[exponent, coefficient] : terms) {
                if (!rank_one)
                    break;
                if (exponent[pivot] % beta[pivot]) {
                    rank_one = false;
                    break;
                }
                const auto ratio = exponent[pivot] / beta[pivot];
                for (size_t j = 0; j < beta.size(); ++j)
                    if (beta[j] ? (exponent[j] % beta[j] || exponent[j] / beta[j] != ratio)
                                : exponent[j] != 0) {
                        rank_one = false;
                        break;
                    }
                if (rank_one)
                    mapped.emplace(Exponent{ratio}, coefficient);
            }
            if (rank_one) {
                terms = std::move(mapped);
                active.erase(active.begin() + 1, active.end());
                changed = true;
            }
        }
        if (changed) {
            std::vector<std::string> names;
            for (size_t j = 0; j < active.size(); ++j)
                names.push_back("_disc_" + std::to_string(j));
            polynomial = Poly(make_ring(names), terms);
        }
        if (report)
            degrees.assign(polynomial.ring()->size(), 0);
        for (const auto &[exponent, coefficient] : terms) {
            (void)coefficient;
            degree = std::max(degree, total_degree(exponent));
            if (report)
                for (size_t j = 0; j < exponent.size(); ++j)
                    degrees[j] = std::max(degrees[j], exponent[j]);
        }
        if (report)
            report->denominator_after =
                DenominatorShape{polynomial.is_rational(), terms.size(), polynomial.ring()->size(),
                                 active.size(), std::move(degrees)};
        // Irreducibility survives these injective monomial substitutions:
        // a factorization after compression would pull back to the input.
    }
    std::pair<Decision, Method> screen(CertificationReport &report) const {
        auto &dominance = report.counters[static_cast<size_t>(Method::coefficient_dominance)];
        ++dominance.attempts;
        const Scalar constant = polynomial.constant();
        const auto n = polynomial.ring()->size();
        Scalar norm(0), one(0), minus_one(0);
        std::vector<Scalar> plus(n, constant), minus(n, constant), imaginary_real(n, constant),
            imaginary_imag(n, Scalar(0));
        for (const auto &[exponent, coefficient] : terms) {
            size_t axis = n, support = 0;
            bool odd = false;
            for (size_t j = 0; j < n; ++j) {
                odd ^= exponent[j] % 2 != 0;
                if (exponent[j]) {
                    axis = j;
                    ++support;
                }
            }
            one = one + coefficient;
            minus_one = minus_one + (odd ? -coefficient : coefficient);
            if (!support)
                continue;
            norm = norm + absolute(coefficient);
            if (support != 1)
                continue;
            plus[axis] = plus[axis] + coefficient;
            minus[axis] = minus[axis] + (exponent[axis] % 2 ? -coefficient : coefficient);
            switch (exponent[axis] % 4) {
            case 0:
                imaginary_real[axis] = imaginary_real[axis] + coefficient;
                break;
            case 1:
                imaginary_imag[axis] = imaginary_imag[axis] + coefficient;
                break;
            case 2:
                imaginary_real[axis] = imaginary_real[axis] - coefficient;
                break;
            case 3:
                imaginary_imag[axis] = imaginary_imag[axis] - coefficient;
                break;
            }
        }
        const bool dominates = (absolute(constant) - norm).sign() > 0;
        ++dominance.completed;
        if (dominates) {
            ++dominance.zero_free;
            return {Decision::zero_free, Method::coefficient_dominance};
        }
        auto &point = report.counters[static_cast<size_t>(Method::exact_point)];
        auto &sign_change = report.counters[static_cast<size_t>(Method::real_sign_change)];
        ++point.attempts;
        bool sign_attempted = false;
        // Count one invocation of each applicable check, rather than each
        // evaluated point. Their arithmetic collection is the same fused scan.
        struct FinishChecks {
            MethodCounts &point, &sign_change;
            bool &sign_attempted;
            int exceptions = std::uncaught_exceptions();
            ~FinishChecks() {
                if (std::uncaught_exceptions() != exceptions)
                    return;
                ++point.completed;
                if (sign_attempted)
                    ++sign_change.completed;
            }
        } finish_checks{point, sign_change, sign_attempted};
        const int origin_sign = constant.sign();
        auto segment = [&](const Scalar &value) -> std::pair<Decision, Method> {
            const int sign = value.sign();
            if (!sign) {
                ++point.has_zero;
                return {Decision::has_zero, Method::exact_point};
            }
            if (!sign_attempted) {
                ++sign_change.attempts;
                sign_attempted = true;
            }
            if (sign != origin_sign) {
                ++sign_change.has_zero;
                return {Decision::has_zero, Method::real_sign_change};
            }
            return {Decision::unknown, Method::none};
        };
        for (const Scalar *value : {&one, &minus_one}) {
            const auto answer = segment(*value);
            if (answer.first != Decision::unknown)
                return answer;
        }
        for (size_t j = 0; j < n; ++j) {
            for (const Scalar *value : {&plus[j], &minus[j]}) {
                const auto answer = segment(*value);
                if (answer.first != Decision::unknown)
                    return answer;
            }
            if (imaginary_real[j].is_zero() && imaginary_imag[j].is_zero()) {
                ++point.has_zero;
                return {Decision::has_zero, Method::exact_point};
            }
        }
        return {Decision::unknown, Method::none};
    }
    std::string key() const {
        // Algebraic root representations are deliberately not cache identities.
        // Rational coefficients divided by q(0) have a unique exact spelling;
        // unordered_map also checks complete key equality after hashing.
        if (!polynomial.is_rational() || terms.size() > 512)
            return {};
        std::ostringstream out;
        out << "Q:" << polynomial.ring()->size() << ';';
        const auto constant = polynomial.constant();
        for (const auto &[exponent, coefficient] : terms) {
            for (auto power : exponent)
                out << power << ',';
            const auto scalar = (coefficient / constant).str();
            out << '=' << scalar.size() << ':' << scalar << ';';
            if (out.tellp() > 16384)
                return {};
        }
        return out.str();
    }
};

struct Certifier::QueryContext {
    z3::context *borrowed;
    std::unique_ptr<z3::context> owned;
    CertificationReport &report;
    StageObserver &observer;
    InverseBudget inverse_budget;
    size_t next_scope = 1;

    template <class Function>
    Decision run(Method method, size_t scope, size_t parent, Function &&function) {
        const size_t index = report.stages.size();
        report.stages.push_back({method, Decision::unknown, 0, scope, parent});
        auto &counts = report.counters[static_cast<size_t>(method)];
        ++counts.attempts;
        if (observer)
            observer(method, scope, parent, true);
        struct Finish {
            QueryContext &context;
            size_t index;
            Method method;
            size_t scope, parent;
            double start;
            ~Finish() {
                context.report.stages[index].seconds = now() - start;
                if (context.observer)
                    context.observer(method, scope, parent, false);
            }
        } finish{*this, index, method, scope, parent, now()};
        const auto result = function();
        auto &stage = report.stages[index];
        stage.decision = result;
        stage.completed = true;
        ++counts.completed;
        if (result == Decision::zero_free)
            ++counts.zero_free;
        if (result == Decision::has_zero)
            ++counts.has_zero;
        if (result != Decision::unknown && method != Method::elementary_screen &&
            method != Method::factorization)
            stage.decisive_method = method;
        if (result != Decision::unknown &&
            !(method == Method::factorization && result == Decision::has_zero))
            report.method = method == Method::elementary_screen ? stage.decisive_method : method;
        return result;
    }
    Decision check(const Poly &polynomial, double deadline, bool affine, Statistics &statistics) {
        if (expired(deadline))
            return Decision::unknown;
        try {
            if (!borrowed && !owned) {
                owned = std::make_unique<z3::context>();
                ++statistics.owned_context_creations;
            }
            return raw_nra(polynomial, deadline, affine, &statistics,
                           borrowed ? borrowed : owned.get());
        } catch (const z3::exception &) {
            return Decision::unknown;
        }
    }
};

Decision Certifier::prepare(Prepared &prepared, double deadline, QueryContext &context,
                            size_t scope, size_t parent) {
    if (expired(deadline))
        return Decision::unknown;
    const auto basic = context.run(Method::basic, scope, parent, [&] {
        if (prepared.polynomial.constant().is_zero())
            return Decision::has_zero;
        if (prepared.polynomial.is_constant())
            return Decision::zero_free;
        return Decision::unknown;
    });
    if (basic != Decision::unknown)
        return basic;
    context.run(Method::compression, scope, parent, [&] {
        prepared.compress(scope == 0 ? &report_ : nullptr);
        return Decision::unknown;
    });
    if (expired(deadline))
        return Decision::unknown;
    ++statistics_.coefficient_dominance_calls;
    const size_t index = report_.stages.size();
    return context.run(Method::elementary_screen, scope, parent, [&] {
        const auto [decision, method] = prepared.screen(report_);
        report_.stages[index].decisive_method = method;
        return decision;
    });
}

Decision Certifier::certify(const Poly &polynomial, double deadline,
                            z3::context *borrowed_context) {
    report_.decision = Decision::unknown;
    report_.method = Method::none;
    report_.stages.clear();
    report_.counters = {};
    report_.denominator_before = {
        polynomial.is_rational(), polynomial.length(), polynomial.ring()->size(), {}, {}};
    report_.denominator_after.reset();
    if (polynomial.is_constant()) {
        report_.denominator_before.active_variables = 0;
        report_.denominator_before.degrees = Exponent(polynomial.ring()->size(), 0);
    }
    if (report_.stages.capacity() < 16)
        report_.stages.reserve(16);
    QueryContext context{borrowed_context, nullptr, report_, observer_, {}, 1};
    if (!lightweight_) {
        report_.decision = context.run(Method::nra_direct, 0, 0, [&] {
            return context.check(polynomial, deadline, false, statistics_);
        });
        return report_.decision;
    }
    Prepared prepared(polynomial);
    auto decision = prepare(prepared, deadline, context, 0, 0);
    if (decision == Decision::unknown && !expired(deadline))
        decision = certify_impl(prepared, deadline, context, 0, 0);
    report_.decision = decision;
    if (decision == Decision::unknown)
        report_.method = Method::none;
    return decision;
}

Decision Certifier::certify_impl(Prepared &prepared, double deadline, QueryContext &context,
                                 size_t scope, size_t parent) {
    if (expired(deadline))
        return Decision::unknown;
    const auto key = prepared.key();
    if (!key.empty()) {
        const auto found = cache_.find(key);
        if (found != cache_.end()) {
            ++statistics_.cache_hits;
            return context.run(Method::cache, scope, parent, [&] { return found->second; });
        }
    }
    auto finish = [&](Decision decision) {
        if (decision != Decision::unknown && !key.empty() && cache_.size() < 4096 &&
            key.size() <= 8 * 1024 * 1024 - cache_bytes_) {
            if (cache_.emplace(key, decision).second)
                cache_bytes_ += key.size();
        }
        return decision;
    };
    auto &polynomial = prepared.polynomial;
    if (polynomial.ring()->size() == 1) {
        ++statistics_.schur_calls;
        const auto result =
            context.run(Method::schur, scope, parent, [&] { return schur(polynomial, deadline); });
        if (result != Decision::unknown)
            return finish(result);
    }
    if (!prepared.fully_factored && polynomial.is_rational() && prepared.terms.size() <= 64 &&
        prepared.degree <= 16 && !expired(deadline)) {
        ++statistics_.factorization_calls;
        bool split = false;
        const auto aggregate = context.run(Method::factorization, scope, parent, [&] {
            const auto decomposition = full_factorization(polynomial);
            if (decomposition.status != FactorizationStatus::complete ||
                decomposition.factors.empty())
                return Decision::unknown;
            prepared.fully_factored = true;
            split =
                decomposition.factors.size() > 1 || decomposition.factors.front().multiplicity > 1;
            if (!split)
                return Decision::unknown;
            struct Child {
                Prepared prepared;
                size_t scope;
                explicit Child(const Poly &poly, size_t id) : prepared(poly, true), scope(id) {}
            };
            std::vector<Child> unresolved;
            unresolved.reserve(decomposition.factors.size());
            // Screen every distinct base before allowing any hard factor query.
            for (const auto &factor : decomposition.factors) {
                if (expired(deadline))
                    return Decision::unknown;
                Child child(factor.base, context.next_scope++);
                const auto result = prepare(child.prepared, deadline, context, child.scope, scope);
                if (result == Decision::has_zero)
                    return result;
                if (result == Decision::unknown)
                    unresolved.push_back(std::move(child));
            }
            std::stable_sort(
                unresolved.begin(), unresolved.end(), [](const Child &a, const Child &b) {
                    return std::make_tuple(a.prepared.polynomial.ring()->size(), a.prepared.degree,
                                           a.prepared.terms.size()) <
                           std::make_tuple(b.prepared.polynomial.ring()->size(), b.prepared.degree,
                                           b.prepared.terms.size());
                });
            Decision result = Decision::zero_free;
            for (auto &child : unresolved) {
                const auto answer =
                    certify_impl(child.prepared, deadline, context, child.scope, scope);
                if (answer == Decision::has_zero)
                    return answer;
                if (answer == Decision::unknown)
                    result = Decision::unknown;
            }
            return result;
        });
        if (split)
            return finish(aggregate);
    }
    if (expired(deadline))
        return Decision::unknown;
    if (polynomial.is_rational() && context.inverse_budget.remaining_seconds > 0 &&
        context.inverse_budget.remaining_operations) {
        ++statistics_.inverse_calls;
        const auto answer = context.run(Method::polynomial_inverse, scope, parent, [&] {
            return inverse_certificate(polynomial, deadline, &context.inverse_budget)
                       ? Decision::zero_free
                       : Decision::unknown;
        });
        if (answer != Decision::unknown)
            return finish(answer);
    }
    if (expired(deadline))
        return Decision::unknown;
    const bool affine = affine_variable(prepared.terms, polynomial.ring()->size()).has_value();
    return finish(context.run(affine ? Method::nra_affine : Method::nra_direct, scope, parent, [&] {
        return context.check(polynomial, deadline, affine, statistics_);
    }));
}
} // namespace redip::certification
