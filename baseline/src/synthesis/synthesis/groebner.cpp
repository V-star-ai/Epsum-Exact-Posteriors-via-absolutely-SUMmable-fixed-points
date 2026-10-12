// Bounded exact Buchberger preconditioning over Q. The accepted ideal and all
// disequalities are unchanged; local limits retain the complete input system.
#include "synthesis/synthesis.hpp"
#include <algorithm>
#include <chrono>
#include <deque>
#include <numeric>
#include <stdexcept>

namespace redip::synthesis {
namespace {
double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
struct BudgetExceeded {};
struct Budget {
    double end;
    size_t steps = 0;
    void check(const Poly *p = nullptr) {
        if (++steps > 200000 || now() >= end || (p && p->length() > 25000))
            throw BudgetExceeded{};
    }
};
bool greater_grevlex(const Exponent &a, const Exponent &b) {
    auto da = std::accumulate(a.begin(), a.end(), 0UL),
         db = std::accumulate(b.begin(), b.end(), 0UL);
    if (da != db)
        return da > db;
    for (size_t i = a.size(); i-- > 0;)
        if (a[i] != b[i])
            return a[i] < b[i];
    return false;
}
std::pair<Exponent, Scalar> leading(const Poly &p) {
    auto terms = p.terms();
    auto best = terms.begin();
    for (auto it = std::next(terms.begin()); it != terms.end(); ++it)
        if (greater_grevlex(it->first, best->first))
            best = it;
    return *best;
}
bool divides(const Exponent &divisor, const Exponent &multiple) {
    for (size_t i = 0; i < divisor.size(); ++i)
        if (divisor[i] > multiple[i])
            return false;
    return true;
}
Poly monic_grevlex(const Poly &p) {
    return p.is_zero() ? p : p / leading(p).second;
}
Poly normal_form(Poly value, const std::vector<Poly> &basis, Budget &budget) {
    Poly remainder(value.ring());
    std::vector<std::pair<Exponent, Scalar>> heads;
    for (const auto &g : basis)
        heads.push_back(leading(g));
    while (!value.is_zero()) {
        budget.check(&value);
        auto head = leading(value);
        bool reduced = false;
        for (size_t i = 0; i < basis.size(); ++i)
            if (divides(heads[i].first, head.first)) {
                auto powers = head.first;
                for (size_t j = 0; j < powers.size(); ++j)
                    powers[j] -= heads[i].first[j];
                value =
                    value -
                    Poly::monomial(value.ring(), powers, head.second / heads[i].second) * basis[i];
                reduced = true;
                break;
            }
        if (!reduced) {
            Poly term = Poly::monomial(value.ring(), head.first, head.second);
            remainder = remainder + term;
            value = value - term;
        }
    }
    return remainder;
}
std::vector<Poly> buchberger(const std::vector<Poly> &equations, Budget &budget) {
    std::vector<Poly> basis;
    std::deque<std::pair<size_t, size_t>> pairs;
    const auto append = [&](const Poly &value) {
        size_t j = basis.size();
        basis.push_back(monic_grevlex(value));
        for (size_t i = 0; i < j; ++i)
            pairs.emplace_back(i, j);
    };
    for (const auto &equation : equations) {
        auto reduced = normal_form(equation, basis, budget);
        if (!reduced.is_zero()) {
            if (reduced.is_constant())
                return {Poly(equation.ring(), Scalar(1))};
            append(reduced);
        }
    }
    while (!pairs.empty()) {
        budget.check();
        auto [i, j] = pairs.front();
        pairs.pop_front();
        auto left = leading(basis[i]), right = leading(basis[j]);
        Exponent a(left.first.size()), b(a.size());
        bool relatively_prime = true;
        for (size_t k = 0; k < a.size(); ++k) {
            unsigned long lcm = std::max(left.first[k], right.first[k]);
            a[k] = lcm - left.first[k];
            b[k] = lcm - right.first[k];
            if (left.first[k] && right.first[k])
                relatively_prime = false;
        }
        if (relatively_prime)
            continue;
        Poly s = Poly::monomial(basis[i].ring(), a, Scalar(1) / left.second) * basis[i] -
                 Poly::monomial(basis[j].ring(), b, Scalar(1) / right.second) * basis[j];
        auto reduced = normal_form(std::move(s), basis, budget);
        if (!reduced.is_zero()) {
            if (reduced.is_constant())
                return {Poly(basis[i].ring(), Scalar(1))};
            if (basis.size() >= 512)
                throw BudgetExceeded{};
            append(reduced);
        }
    }
    // Remove redundant leading monomials before reducing tails; the resulting
    // reduced basis represents exactly the original equality ideal.
    std::vector<Poly> minimal;
    for (size_t i = 0; i < basis.size(); ++i) {
        auto head = leading(basis[i]).first;
        bool redundant = false;
        for (size_t j = 0; j < basis.size(); ++j)
            if (i != j) {
                auto other = leading(basis[j]).first;
                if (divides(other, head) && (other != head || j < i)) {
                    redundant = true;
                    break;
                }
            }
        if (!redundant)
            minimal.push_back(basis[i]);
    }
    std::vector<Poly> result;
    for (size_t i = 0; i < minimal.size(); ++i) {
        std::vector<Poly> other;
        for (size_t j = 0; j < minimal.size(); ++j)
            if (i != j)
                other.push_back(minimal[j]);
        auto reduced = normal_form(minimal[i], other, budget);
        if (!reduced.is_zero())
            result.push_back(monic_grevlex(reduced));
    }
    std::sort(result.begin(), result.end(), [](const Poly &a, const Poly &b) {
        return greater_grevlex(leading(a).first, leading(b).first);
    });
    return result;
}
} // namespace
ConstraintSystem groebner_precondition(ConstraintSystem original, double deadline) {
    size_t variables = original.parameters.size();
    if (variables < 2 || variables > 8 || original.equations.size() <= variables ||
        original.equations.size() > 64 ||
        (original.nonzero.size() == 1 && original.nonzero.front().is_zero()))
        return original;
    size_t terms = 0;
    unsigned long max_degree = 0;
    for (const auto &equation : original.equations) {
        if (!equation.is_rational())
            return original;
        terms += equation.length();
        for (const auto &[powers, c] : equation.terms()) {
            max_degree = std::max(max_degree, std::accumulate(powers.begin(), powers.end(), 0UL));
            if (fmpz_bits(fmpq_numref(c.rational_data())) > 256 ||
                fmpz_bits(fmpq_denref(c.rational_data())) > 256)
                return original;
        }
    }
    if (terms > 768 || max_degree < 2 || max_degree > 6)
        return original;
    double end = now() + 2;
    if (deadline > 0)
        end = std::min(end, deadline);
    Budget budget{end};
    auto full_ring = original.equations.front().ring();
    std::vector<std::string> names;
    std::vector<int> compact(full_ring->size(), -1), expand;
    for (size_t i = 0; i < variables; ++i) {
        compact[original.parameters[i]] = static_cast<int>(i);
        expand.push_back(static_cast<int>(original.parameters[i]));
        names.push_back(full_ring->names[original.parameters[i]]);
    }
    auto ring = make_ring(names);
    try {
        std::vector<Poly> equations;
        for (const auto &p : original.equations)
            equations.push_back(p.rebind(ring, compact));
        auto basis = buchberger(equations, budget);
        size_t output_terms = 0;
        for (const auto &p : basis)
            output_terms += p.length();
        if (output_terms >= terms)
            return original;
        ConstraintSystem result = original;
        result.equations.clear();
        for (const auto &p : basis)
            result.equations.push_back(p.rebind(full_ring, expand));
        return preprocess_constraints(std::move(result), deadline);
    } catch (const BudgetExceeded &) {
        return original;
    }
}
} // namespace redip::synthesis
