#include "certification/detail.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <unordered_map>

namespace redip::certification {
using namespace detail;
namespace {
using Complex = std::pair<z3::expr, z3::expr>;
Complex multiply(const Complex &a, const Complex &b) {
    return {a.first * b.first - a.second * b.second, a.first * b.second + a.second * b.first};
}
class QueryEncoder {
    z3::context &context_;
    const std::vector<z3::expr> &reals_, &imags_;
    std::map<std::pair<size_t, unsigned long>, Complex> powers_;
    std::unordered_map<std::string, z3::expr> constants_;
    Complex power(size_t j, unsigned long exponent) {
        const auto key = std::make_pair(j, exponent);
        const auto found = powers_.find(key);
        if (found != powers_.end())
            return found->second;
        Complex value(context_.real_val(1), context_.real_val(0));
        if (exponent == 1)
            value = {reals_[j], imags_[j]};
        else if (exponent > 1) {
            auto half = power(j, exponent / 2);
            value = multiply(half, half);
            if (exponent % 2)
                value = multiply(value, power(j, 1));
        }
        powers_.emplace(key, value);
        return value;
    }
    z3::expr constant(const Scalar &coefficient) {
        const auto key = coefficient.str();
        const auto found = constants_.find(key);
        if (found != constants_.end())
            return found->second;
        auto value = coefficient.to_z3(context_);
        constants_.emplace(key, value);
        return value;
    }

  public:
    QueryEncoder(z3::context &context, const std::vector<z3::expr> &reals,
                 const std::vector<z3::expr> &imags)
        : context_(context), reals_(reals), imags_(imags) {}
    Complex encode(const Terms &terms) {
        z3::expr_vector real(context_), imag(context_);
        for (const auto &[exponent, coefficient] : terms) {
            Complex value(constant(coefficient), context_.real_val(0));
            for (size_t j = 0; j < exponent.size(); ++j)
                if (exponent[j])
                    value = multiply(value, power(j, exponent[j]));
            real.push_back(value.first);
            imag.push_back(value.second);
        }
        return {real.empty() ? context_.real_val(0) : z3::sum(real).simplify(),
                imag.empty() ? context_.real_val(0) : z3::sum(imag).simplify()};
    }
};
bool add_exponents(const Exponent &a, const Exponent &b, Exponent &result) {
    for (size_t j = 0; j < a.size(); ++j) {
        if (b[j] > std::numeric_limits<unsigned long>::max() - a[j])
            return false;
        result[j] = a[j] + b[j];
    }
    return true;
}
size_t saturated_square(size_t value) {
    return value && value > std::numeric_limits<size_t>::max() / value
               ? std::numeric_limits<size_t>::max()
               : value * value;
}
size_t saturated_add(size_t a, size_t b) {
    return b > std::numeric_limits<size_t>::max() - a ? std::numeric_limits<size_t>::max() : a + b;
}
} // namespace

std::optional<size_t> detail::affine_variable(const Terms &terms, size_t variables) {
    std::optional<size_t> selected;
    size_t best = std::numeric_limits<size_t>::max();
    if (variables <= 1)
        return selected;
    for (size_t j = 0; j < variables; ++j) {
        size_t left = 0;
        bool affine = true, occurs = false;
        for (const auto &[exponent, coefficient] : terms) {
            (void)coefficient;
            if (exponent[j] > 1) {
                affine = false;
                break;
            }
            occurs |= exponent[j] == 1;
            left += exponent[j] == 0;
        }
        if (!affine || !occurs)
            continue;
        const size_t right = terms.size() - left;
        const size_t score = saturated_add(saturated_square(left), saturated_square(right));
        // Squaring dense parts can dwarf the original two polynomial equations.
        // Preserve the existing balance score for small inputs and skip only
        // clearly large expansions; the direct exact query remains available.
        const size_t allowance = terms.size() > std::numeric_limits<size_t>::max() / 16
                                     ? std::numeric_limits<size_t>::max()
                                     : terms.size() * 16;
        if (score <= std::max<size_t>(64, allowance) && score < best) {
            selected = j;
            best = score;
        }
    }
    return selected;
}

Decision schur(const Poly &polynomial, double deadline) {
    if (expired(deadline))
        return Decision::unknown;
    if (polynomial.constant().is_zero())
        return Decision::has_zero;
    const auto active = polynomial.active_variables();
    if (active.empty())
        return Decision::zero_free;
    if (active.size() != 1)
        throw std::invalid_argument("Schur recursion requires a univariate polynomial");
    const auto j = active.front();
    const auto terms = polynomial.terms();
    unsigned long degree = 0;
    for (const auto &[exponent, coefficient] : terms) {
        (void)coefficient;
        degree = std::max(degree, exponent[j]);
    }
    // A sparse high exponent must not trigger an unbounded dense allocation.
    if (degree > 4096)
        return Decision::unknown;
    std::vector<Scalar> coefficients(static_cast<size_t>(degree) + 1, Scalar(0));
    for (const auto &[exponent, coefficient] : terms)
        coefficients[degree - exponent[j]] = coefficient;
    while (coefficients.size() > 1) {
        if (expired(deadline))
            return Decision::unknown;
        const Scalar first = coefficients.front(), last = coefficients.back();
        if ((last * last - first * first).sign() <= 0)
            return Decision::has_zero;
        const size_t n = coefficients.size() - 1;
        std::vector<Scalar> reduced;
        reduced.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            if (i % 64 == 0 && expired(deadline))
                return Decision::unknown;
            reduced.push_back(last * coefficients[i + 1] - first * coefficients[n - i - 1]);
        }
        const Scalar scale = reduced.back();
        for (auto &coefficient : reduced)
            coefficient = coefficient / scale;
        coefficients = std::move(reduced);
    }
    return Decision::zero_free;
}

bool inverse_certificate(const Poly &polynomial, double deadline, InverseBudget *shared_budget) {
    InverseBudget local;
    auto &allowance = shared_budget ? *shared_budget : local;
    if (!polynomial.is_rational() || expired(deadline) || allowance.remaining_seconds <= 0 ||
        !allowance.remaining_operations || !allowance.max_monomials || !allowance.max_degree)
        return false;
    const double started = now();
    struct ChargeTime {
        InverseBudget &allowance;
        double start;
        ~ChargeTime() {
            allowance.remaining_seconds =
                std::max(0.0, allowance.remaining_seconds - (now() - start));
        }
    } charge{allowance, started};
    const double budget = std::min(deadline, started + allowance.remaining_seconds);
    const auto terms = polynomial.terms();
    const Scalar constant = polynomial.constant();
    if (constant.is_zero())
        return false;
    const Exponent origin(polynomial.ring()->size(), 0);
    Terms inverse{{origin, Scalar(1) / constant}};
    std::vector<Terms> layers{inverse};
    for (unsigned long degree = 1; degree <= std::min(8UL, allowance.max_degree); ++degree) {
        if (expired(budget))
            return false;
        Terms current;
        for (const auto &[monomial, coefficient] : terms) {
            const auto qdegree = total_degree(monomial);
            if (!qdegree || qdegree > degree)
                continue;
            for (const auto &[previous, value] : layers[degree - qdegree]) {
                if (!allowance.remaining_operations || expired(budget))
                    return false;
                --allowance.remaining_operations;
                Exponent exponent(origin);
                if (!add_exponents(monomial, previous, exponent))
                    return false;
                current[exponent] = current[exponent] - coefficient * value / constant;
            }
        }
        std::erase_if(current, [](const auto &term) { return term.second.is_zero(); });
        layers.push_back(current);
        inverse.insert(current.begin(), current.end());
        if (inverse.size() > allowance.max_monomials)
            return false;
        if (degree != 1 && degree != 2 && degree != 4 && degree != 8)
            continue;
        if (!inverse.empty() && terms.size() > allowance.remaining_operations / inverse.size())
            return false;
        Terms residual{{origin, Scalar(1)}};
        for (const auto &[monomial, coefficient] : terms)
            for (const auto &[previous, value] : inverse) {
                if (expired(budget))
                    return false;
                Exponent exponent(origin);
                if (!add_exponents(monomial, previous, exponent))
                    return false;
                residual[exponent] = residual[exponent] - coefficient * value;
                --allowance.remaining_operations;
            }
        // Fully collect QH, including all terms above the inverse truncation.
        Scalar norm(0);
        for (const auto &[exponent, coefficient] : residual) {
            (void)exponent;
            norm = norm + absolute(coefficient);
            if (norm >= Scalar(1))
                break;
        }
        if (norm < Scalar(1))
            return true;
    }
    return false;
}

Decision raw_nra(const Poly &polynomial, double deadline, bool affine, Statistics *statistics,
                 z3::context *borrowed_context) {
    if (expired(deadline))
        return Decision::unknown;
    if (statistics)
        ++statistics->nra_calls;
    const auto terms = polynomial.terms();
    const auto selected = affine ? affine_variable(terms, polynomial.ring()->size()) : std::nullopt;
    if (selected && statistics)
        ++statistics->affine_eliminations;
    try {
        std::unique_ptr<z3::context> owned_context;
        if (!borrowed_context) {
            owned_context = std::make_unique<z3::context>();
            if (statistics)
                ++statistics->owned_context_creations;
        }
        auto &context = borrowed_context ? *borrowed_context : *owned_context;
        z3::solver solver(context, "QF_NRA");
        const size_t n = polynomial.ring()->size() - (selected ? 1 : 0);
        std::vector<z3::expr> reals, imags;
        for (size_t j = 0; j < n; ++j) {
            reals.push_back(context.real_const(("__disc_re_" + std::to_string(j)).c_str()));
            imags.push_back(context.real_const(("__disc_im_" + std::to_string(j)).c_str()));
            solver.add(reals.back() * reals.back() + imags.back() * imags.back() <= 1);
        }
        QueryEncoder encoder(context, reals, imags);
        if (!selected) {
            auto [real, imag] = encoder.encode(terms);
            solver.add(real == 0);
            solver.add(imag == 0);
        } else {
            Terms parts[2];
            for (const auto &[exponent, coefficient] : terms) {
                Exponent reduced(exponent);
                reduced.erase(reduced.begin() + *selected);
                parts[exponent[*selected]].emplace(std::move(reduced), coefficient);
            }
            auto [ar, ai] = encoder.encode(parts[0]);
            auto [br, bi] = encoder.encode(parts[1]);
            // A common coefficient scale is retained; B=0 requires A=0.
            solver.add(ar * ar + ai * ai <= br * br + bi * bi);
        }
        if (expired(deadline))
            return Decision::unknown;
        if (std::isfinite(deadline)) {
            const double milliseconds = (deadline - now()) * 1000;
            if (milliseconds <= 0)
                return Decision::unknown;
            solver.set("timeout", static_cast<unsigned>(std::min(
                                      std::max(1.0, milliseconds),
                                      static_cast<double>(std::numeric_limits<unsigned>::max()))));
        }
        const auto answer = solver.check();
        if (answer == z3::sat)
            return Decision::has_zero;
        if (answer == z3::unsat)
            return Decision::zero_free;
        return Decision::unknown;
    } catch (const z3::exception &) {
        return Decision::unknown;
    }
}
} // namespace redip::certification
