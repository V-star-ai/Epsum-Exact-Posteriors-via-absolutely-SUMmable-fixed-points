// Batch construction of fixed rectangular templates with D(0)=1.
#include "synthesis/synthesis.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace redip::synthesis {
void validate_degree_bounds(size_t variables, const std::vector<int> &n,
                            const std::vector<int> &d) {
    if (!variables || n.size() != variables || d.size() != variables)
        throw std::invalid_argument(
            "Each degree tuple must contain one bound per declared variable.");
    for (const auto *bounds : {&n, &d}) {
        size_t count = 1;
        for (int degree : *bounds) {
            if (degree < 0)
                throw std::invalid_argument("Degree bounds must be nonnegative integers.");
            if (count > std::numeric_limits<size_t>::max() / (static_cast<size_t>(degree) + 1))
                throw CapacityError("The requested degree rectangle exceeds addressable memory.");
            count *= static_cast<size_t>(degree) + 1;
        }
    }
}
static std::vector<Exponent> rectangle(const std::vector<int> &bounds) {
    std::vector<Exponent> terms;
    Exponent powers(bounds.size());
    const auto visit = [&](auto &&self, size_t index) -> void {
        if (index == bounds.size()) {
            terms.push_back(powers);
            return;
        }
        for (unsigned long p = 0; p <= static_cast<unsigned long>(bounds[index]); ++p) {
            powers[index] = p;
            self(self, index + 1);
        }
    };
    visit(visit, 0);
    return terms;
}
RationalTemplate make_template(size_t k, const std::vector<int> &n, const std::vector<int> &d) {
    validate_degree_bounds(k, n, d);
    auto ns = rectangle(n), ds = rectangle(d);
    const Exponent zero(k, 0);
    const size_t denominator_parameters = ds.size() - 1;
    if (ns.size() > std::numeric_limits<size_t>::max() - denominator_parameters)
        throw CapacityError("The template parameter count exceeds addressable memory.");
    const size_t pcount = ns.size() + denominator_parameters;
    if (pcount > std::numeric_limits<size_t>::max() - k)
        throw CapacityError("The template generator count exceeds addressable memory.");
    std::vector<std::string> vars, params;
    for (size_t i = 0; i < k; ++i)
        vars.push_back("X" + std::to_string(i));
    for (size_t i = 0; i < pcount; ++i)
        params.push_back("theta_" + std::to_string(i));
    auto names = vars;
    names.insert(names.end(), params.begin(), params.end());
    auto ring = make_ring(names), variable_ring = make_ring(vars),
         parameter_ring = make_ring(params);
    size_t next = k;
    const auto build = [&](const std::vector<Exponent> &selected, bool numerator) {
        size_t previous = names.size();
        return Poly::generate(ring, selected.size(),
                              [&](size_t index, Exponent &monomial, Scalar &coefficient) {
                                  // Only one full-width exponent is temporary. Keeping one
                                  // per term makes large rectangles quadratic in parameters.
                                  if (previous != names.size())
                                      monomial[previous] = 0;
                                  const auto &powers = selected[index];
                                  std::copy(powers.begin(), powers.end(), monomial.begin());
                                  previous = names.size();
                                  if (numerator || powers != zero) {
                                      previous = next++;
                                      monomial[previous] = 1;
                                  }
                                  coefficient = Scalar(1);
                              });
    };
    auto numerator = build(ns, true), denominator = build(ds, false);
    return {k,
            n,
            d,
            ring,
            variable_ring,
            parameter_ring,
            std::move(numerator),
            std::move(denominator),
            ns.size(),
            pcount};
}
RationalFunction RationalTemplate::expr() const {
    return RationalFunction(numerator, denominator, false);
}
RationalFunction RationalTemplate::instantiate(const std::map<size_t, Scalar> &valuation) const {
    if (valuation.size() != parameter_count)
        throw std::invalid_argument("Candidate valuation does not cover the complete template.");
    std::map<size_t, Scalar> indexed;
    for (size_t p = 0; p < parameter_count; ++p)
        indexed.emplace(variable_count + p, valuation.at(p));
    std::vector<int> indices(ring->size(), -1);
    for (size_t i = 0; i < variable_count; ++i)
        indices[i] = static_cast<int>(i);
    // Specialization can create new common factors, even if the symbolic
    // template is reduced. normalized_at_origin performs the required exact
    // reduction before scaling; do not repeat that GCD in this constructor.
    return RationalFunction(numerator.substitute_scalars(indexed).rebind(variable_ring, indices),
                            denominator.substitute_scalars(indexed).rebind(variable_ring, indices),
                            false)
        .normalized_at_origin();
}
} // namespace redip::synthesis
