// Complete coefficient matching and exact parameter preprocessing. Constant
// pivots divide only by nonzero rational numbers, preserving zero components.
#include "synthesis/synthesis.hpp"
#include <algorithm>
#include <chrono>
#include <flint/fmpq_mat.h>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>

namespace redip::synthesis {
namespace {
double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
Poly canonical(const Poly &p) {
    return p.is_zero() ? p : p.monic();
}
std::vector<Poly> unique(const std::vector<Poly> &values, bool nonzero = false) {
    std::vector<Poly> result;
    // Reserved storage keeps the borrowed keys valid. Only exact canonical
    // polynomials determine identity; presentation names never enter this path.
    result.reserve(values.size());
    auto less = [](const Poly *a, const Poly *b) { return a->compare(*b) < 0; };
    std::set<const Poly *, decltype(less)> seen(less);
    for (const auto &value : values) {
        Poly p = canonical(value);
        if ((nonzero && p.is_one()) || (!nonzero && p.is_zero()))
            continue;
        if ((nonzero && p.is_zero()) || (!nonzero && p.is_one()))
            return {p};
        if (seen.find(&p) == seen.end()) {
            result.push_back(std::move(p));
            seen.insert(&result.back());
        }
    }
    return result;
}
bool impossible(const ConstraintSystem &s) {
    return (s.equations.size() == 1 && s.equations[0].is_one()) ||
           (s.nonzero.size() == 1 && s.nonzero[0].is_zero());
}
// A rational affine row with one parameter determines that parameter exactly.
std::optional<std::pair<size_t, Scalar>> forced_scalar(const Poly &p) {
    if (!p.is_rational() || p.length() > 2 || p.is_constant())
        return {};
    std::optional<size_t> index;
    Scalar coefficient, constant;
    for (const auto &[powers, value] : p.terms()) {
        std::optional<size_t> variable;
        for (size_t j = 0; j < powers.size(); ++j) {
            if (!powers[j])
                continue;
            if (powers[j] != 1 || variable)
                return {};
            variable = j;
        }
        if (!variable)
            constant = value;
        else {
            if (index)
                return {};
            index = variable;
            coefficient = value;
        }
    }
    if (!index || coefficient.is_zero())
        return {};
    return std::pair{*index, -constant / coefficient};
}
Poly substitute_forced(const Poly &p, const std::map<size_t, Scalar> &forced) {
    std::map<size_t, Scalar> relevant;
    for (auto index : p.active_variables()) {
        auto found = forced.find(index);
        if (found != forced.end())
            relevant.emplace(*found);
    }
    return relevant.empty() ? p : p.substitute_scalars(relevant);
}
// A false return retains the last equivalent committed state when a resource
// bound prevents another complete batch. Subsequent preprocessors must stop.
bool propagate_forced_scalars(ConstraintSystem &state, double deadline, size_t term_limit) {
    const auto expired = [&] { return deadline > 0 && now() >= deadline; };
    std::set<size_t> active(state.parameters.begin(), state.parameters.end());
    while (!impossible(state)) {
        if (expired())
            return false;
        std::map<size_t, Scalar> forced;
        for (const auto &equation : state.equations) {
            if (expired())
                return false;
            auto value = forced_scalar(equation);
            if (!value)
                continue;
            const auto &[index, scalar] = *value;
            if (!active.count(index))
                throw std::logic_error("Eliminated parameter remains in constraints.");
            const auto [found, inserted] = forced.emplace(index, scalar);
            if (!inserted && found->second != scalar) {
                if (expired())
                    return false;
                state.equations = {Poly(equation.ring(), Scalar(1))};
                return true;
            }
        }
        if (forced.empty())
            return !expired();
        ConstraintSystem updated;
        updated.equations.reserve(state.equations.size());
        for (const auto &p : state.equations) {
            if (expired())
                return false;
            updated.equations.push_back(substitute_forced(p, forced));
        }
        updated.equations = unique(updated.equations);
        size_t terms = 0;
        for (const auto &p : updated.equations) {
            if (p.length() > term_limit - terms)
                return false;
            terms += p.length();
        }
        updated.nonzero.reserve(state.nonzero.size());
        for (const auto &p : state.nonzero) {
            if (expired())
                return false;
            updated.nonzero.push_back(substitute_forced(p, forced));
        }
        updated.nonzero = unique(updated.nonzero, true);
        for (const auto &[index, value] : state.reconstruction) {
            if (expired())
                return false;
            // Reconstruction records a value, so its scalar factor is retained.
            updated.reconstruction.emplace(index, substitute_forced(value, forced));
        }
        const auto ring = state.equations.front().ring();
        for (const auto &[index, value] : forced)
            updated.reconstruction.emplace(index, Poly(ring, value));
        for (auto index : state.parameters)
            if (!forced.count(index))
                updated.parameters.push_back(index);
        if (expired())
            return false;
        state = std::move(updated);
        for (const auto &[index, value] : forced)
            active.erase(index);
    }
    return true;
}
std::optional<ConstraintSystem> linear_batch(const ConstraintSystem &original) {
    if (original.equations.empty())
        return original;
    const auto ring = original.equations.front().ring();
    size_t width = original.parameters.size() + 1;
    if (width > 1000000 || original.equations.size() > 1000000 / width)
        return {};
    std::map<size_t, size_t> columns;
    for (size_t i = 0; i < original.parameters.size(); ++i)
        columns.emplace(original.parameters[i], i);
    // Validate before allocating the matrix; nonlinear systems use sparse pivots.
    std::vector<std::map<size_t, Scalar>> rows;
    for (const auto &equation : original.equations) {
        std::map<size_t, Scalar> row;
        for (const auto &[powers, coefficient] : equation.terms()) {
            if (!coefficient.is_rational())
                return {};
            size_t column = width - 1;
            for (size_t index = 0; index < powers.size(); ++index) {
                if (!powers[index])
                    continue;
                if (powers[index] != 1 || column != width - 1)
                    return {};
                auto found = columns.find(index);
                if (found == columns.end())
                    throw std::logic_error("Eliminated parameter remains in constraints.");
                column = found->second;
            }
            row[column] = row.count(column) ? row.at(column) + coefficient : coefficient;
        }
        rows.push_back(std::move(row));
    }
    fmpq_mat_t matrix;
    fmpq_mat_init(matrix, static_cast<slong>(rows.size()), static_cast<slong>(width));
    for (size_t i = 0; i < rows.size(); ++i)
        for (const auto &[j, coefficient] : rows[i])
            fmpq_set(fmpq_mat_entry(matrix, i, j), coefficient.rational_data());
    slong rank = fmpq_mat_rref(matrix, matrix);
    std::vector<size_t> pivots;
    for (slong i = 0; i < rank; ++i) {
        size_t j = 0;
        while (j < width && fmpq_is_zero(fmpq_mat_entry(matrix, i, j)))
            ++j;
        if (j == width - 1) {
            fmpq_mat_clear(matrix);
            auto result = original;
            result.equations = {Poly(ring, Scalar(1))};
            return result;
        }
        if (j < width - 1)
            pivots.push_back(j);
    }
    std::set<size_t> pivot_set(pivots.begin(), pivots.end());
    std::vector<size_t> free;
    for (size_t j = 0; j + 1 < width; ++j)
        if (!pivot_set.count(j))
            free.push_back(j);
    std::map<size_t, Poly> replacement;
    for (size_t i = 0; i < pivots.size(); ++i) {
        Terms terms;
        Exponent zero(ring->size());
        Scalar constant = -Scalar::from_fmpq(fmpq_mat_entry(matrix, i, width - 1));
        if (!constant.is_zero())
            terms.emplace(zero, constant);
        for (size_t column : free) {
            Scalar value = -Scalar::from_fmpq(fmpq_mat_entry(matrix, i, column));
            if (value.is_zero())
                continue;
            auto powers = zero;
            powers[original.parameters[column]] = 1;
            terms.emplace(std::move(powers), std::move(value));
        }
        replacement.emplace(original.parameters[pivots[i]], Poly(ring, terms));
    }
    fmpq_mat_clear(matrix);
    ConstraintSystem result{{}, {}, {}, {}};
    for (size_t j : free)
        result.parameters.push_back(original.parameters[j]);
    for (const auto &q : original.nonzero)
        result.nonzero.push_back(q.substitute(replacement));
    result.nonzero = unique(result.nonzero, true);
    for (const auto &[p, value] : original.reconstruction)
        result.reconstruction.emplace(p, value.substitute(replacement));
    result.reconstruction.insert(replacement.begin(), replacement.end());
    return result;
}
// An unchanged row keeps its canonical polynomial, support and pivot choices.
// Sharing is local to one preprocessing call and never outlives its rings.
struct Row {
    Poly polynomial;
    std::set<size_t> support;
    std::map<size_t, Scalar> candidates;
    long cost = -2;

    explicit Row(Poly p) : polynomial(std::move(p)) {
        std::set<size_t> nonlinear;
        for (const auto &[powers, coefficient] : polynomial.terms()) {
            // Costs above 40 are ineligible. Saturation prevents narrow integer
            // overflow without changing the order of any eligible pivot.
            unsigned long degree = 0;
            for (auto exponent : powers)
                degree = std::min(42UL, degree + std::min(42UL, exponent));
            cost = std::min(41L, cost + static_cast<long>(degree) + 1);
            for (size_t index = 0; index < powers.size(); ++index)
                if (powers[index]) {
                    support.insert(index);
                    if (degree == 1 && coefficient.is_rational())
                        candidates.insert_or_assign(index, coefficient);
                    else
                        nonlinear.insert(index);
                }
        }
        for (auto index : nonlinear)
            candidates.erase(index);
    }
};
using RowPtr = std::shared_ptr<const Row>;
using Rows = std::vector<RowPtr>;
struct RowLess {
    bool operator()(const RowPtr &a, const RowPtr &b) const {
        return a->polynomial.compare(b->polynomial) < 0;
    }
};
RowPtr make_row(Poly polynomial) {
    return std::make_shared<Row>(canonical(polynomial));
}
Rows make_rows(std::vector<Poly> polynomials) {
    Rows rows;
    rows.reserve(polynomials.size());
    for (auto &p : polynomials)
        rows.push_back(std::make_shared<Row>(std::move(p)));
    return rows;
}
Rows unique_rows(Rows rows, bool nonzero = false) {
    Rows result;
    result.reserve(rows.size());
    std::set<RowPtr, RowLess> seen;
    for (auto &row : rows) {
        const auto &p = row->polynomial;
        if ((nonzero && p.is_one()) || (!nonzero && p.is_zero()))
            continue;
        if ((nonzero && p.is_zero()) || (!nonzero && p.is_one()))
            return {std::move(row)};
        if (seen.insert(row).second)
            result.push_back(std::move(row));
    }
    return result;
}
RowPtr substitute_row(const RowPtr &row, size_t index, const Poly &replacement,
                      bool normalize = true) {
    if (!row->support.count(index))
        return row;
    Poly polynomial =
        replacement.is_constant()
            ? row->polynomial.substitute_scalars({{index, replacement.constant()}})
            : row->polynomial.substitute(std::map<size_t, Poly>{{index, replacement}});
    // Reconstruction stores values, rather than zero/nonzero constraints, so
    // its polynomials must retain their scalar factor.
    return normalize ? make_row(std::move(polynomial))
                     : std::make_shared<Row>(std::move(polynomial));
}
Rows remove_nonzero_factors(const Rows &equations, const Rows &validity) {
    if (validity.empty())
        return equations;
    Rows out;
    out.reserve(equations.size());
    for (const auto &row : equations) {
        std::optional<Poly> changed;
        for (const auto &condition : validity) {
            if (condition->polynomial.is_constant())
                continue;
            for (;;) {
                const auto &p = changed ? *changed : row->polynomial;
                if (p.is_constant())
                    break;
                Poly common = gcd(p, condition->polynomial);
                if (common.is_constant())
                    break;
                changed = exact_quotient(p, common);
            }
        }
        out.push_back(changed ? make_row(std::move(*changed)) : row);
    }
    return unique_rows(std::move(out));
}
bool impossible(const Rows &equations, const Rows &validity) {
    return (equations.size() == 1 && equations[0]->polynomial.is_one()) ||
           (validity.size() == 1 && validity[0]->polynomial.is_zero());
}
} // namespace

ConstraintSystem preprocess_constraints(ConstraintSystem state, double deadline,
                                        size_t term_limit) {
    state.equations = unique(state.equations);
    state.nonzero = unique(state.nonzero, true);
    if (impossible(state))
        return state;
    if (!propagate_forced_scalars(state, deadline, term_limit) || impossible(state))
        return state;
    if (auto linear = linear_batch(state))
        return *linear;
    std::set<size_t> active(state.parameters.begin(), state.parameters.end());
    Rows equations = make_rows(std::move(state.equations)),
         validity = make_rows(std::move(state.nonzero));
    std::map<size_t, RowPtr> reconstruction;
    for (auto &[index, value] : state.reconstruction)
        reconstruction.emplace(index, std::make_shared<Row>(std::move(value)));
    state.reconstruction.clear();
    while (!active.empty() && !impossible(equations, validity)) {
        if (deadline > 0 && now() >= deadline)
            break;
        std::optional<std::tuple<long, size_t, size_t, Poly>> pivot;
        for (size_t row = 0; row < equations.size(); ++row) {
            const auto &data = *equations[row];
            if (data.cost > 40)
                continue;
            for (const auto &[index, coefficient] : data.candidates) {
                if (!active.count(index))
                    continue;
                if (!pivot || data.cost < std::get<0>(*pivot)) {
                    Poly replacement =
                        -(data.polynomial -
                          Poly::variable(data.polynomial.ring(), index) * coefficient) /
                        coefficient;
                    pivot.emplace(data.cost, row, index, std::move(replacement));
                }
                if (std::get<0>(*pivot) == 0)
                    break;
            }
            if (pivot && std::get<0>(*pivot) == 0)
                break;
        }
        if (!pivot) {
            auto reduced = remove_nonzero_factors(equations, validity);
            if (reduced == equations)
                break;
            equations = std::move(reduced);
            continue;
        }
        const auto &[cost, row, index, replacement] = *pivot;
        (void)cost;
        Rows updated;
        updated.reserve(equations.size() - 1);
        for (size_t i = 0; i < equations.size(); ++i)
            if (i != row)
                updated.push_back(substitute_row(equations[i], index, replacement));
        updated = unique_rows(std::move(updated));
        size_t terms = 0;
        bool exceeds_limit = false;
        for (const auto &p : updated) {
            if (p->polynomial.length() > term_limit - terms) {
                exceeds_limit = true;
                break;
            }
            terms += p->polynomial.length();
        }
        if (exceeds_limit)
            break;
        Rows next_validity;
        next_validity.reserve(validity.size());
        for (const auto &p : validity)
            next_validity.push_back(substitute_row(p, index, replacement));
        next_validity = unique_rows(std::move(next_validity), true);
        std::map<size_t, RowPtr> next_reconstruction;
        for (const auto &[p, value] : reconstruction)
            next_reconstruction.emplace(p, substitute_row(value, index, replacement, false));
        next_reconstruction.emplace(index, std::make_shared<Row>(replacement));
        // Commit all affected mathematical state only after the growth test.
        equations = std::move(updated);
        validity = std::move(next_validity);
        reconstruction = std::move(next_reconstruction);
        active.erase(index);
    }
    state.equations.clear();
    state.equations.reserve(equations.size());
    for (const auto &row : equations)
        state.equations.push_back(row->polynomial);
    state.nonzero.clear();
    state.nonzero.reserve(validity.size());
    for (const auto &row : validity)
        state.nonzero.push_back(row->polynomial);
    state.reconstruction.clear();
    for (const auto &[index, row] : reconstruction)
        state.reconstruction.emplace(index, row->polynomial);
    state.parameters.assign(active.begin(), active.end());
    return state;
}

ConstraintSystem
generate_constraints(const RationalTemplate &t, const RationalFunction &rhs,
                     const std::vector<Poly> &validity, bool preprocess, double deadline,
                     ConstraintStatistics *statistics,
                     const std::function<void(const ConstraintStatistics &)> &raw_observer) {
    ConstraintStatistics local_statistics;
    if (!statistics)
        statistics = &local_statistics;
    if (statistics)
        *statistics = {};
    RationalFunction residual = (t.expr() - rhs).reduced();
    std::map<Exponent, Terms, std::greater<Exponent>> grouped;
    for (const auto &[powers, coefficient] : residual.numerator.terms()) {
        Exponent degree(powers.begin(), powers.begin() + t.variable_count);
        Exponent params(powers.begin() + t.variable_count, powers.end());
        auto &terms = grouped[degree];
        auto found = terms.find(params);
        if (found == terms.end())
            terms.emplace(std::move(params), coefficient);
        else
            found->second = found->second + coefficient;
    }
    ConstraintSystem result;
    const auto count_terms = [&](const Poly &p) {
        if (!statistics)
            return;
        const auto count = static_cast<size_t>(p.length());
        if (count > std::numeric_limits<size_t>::max() - statistics->raw_terms) {
            statistics->raw_terms = std::numeric_limits<size_t>::max();
            statistics->raw_terms_saturated = true;
        } else {
            statistics->raw_terms += count;
        }
    };
    for (const auto &[degree, terms] : grouped) {
        result.equations.emplace_back(t.parameter_ring, terms);
        count_terms(result.equations.back());
    }
    std::vector<int> indices(t.ring->size(), -1);
    for (size_t i = 0; i < t.parameter_count; ++i)
        indices[t.variable_count + i] = static_cast<int>(i);
    for (const auto &q : validity) {
        for (size_t i = 0; i < t.variable_count; ++i)
            if (q.degree(i) > 0)
                throw std::invalid_argument(
                    "Validity conditions must contain template parameters only.");
        result.nonzero.push_back(q.rebind(t.parameter_ring, indices));
        count_terms(result.nonzero.back());
    }
    result.parameters.resize(t.parameter_count);
    std::iota(result.parameters.begin(), result.parameters.end(), size_t(0));
    if (statistics) {
        statistics->raw_equations = result.equations.size();
        statistics->raw_nonzero = result.nonzero.size();
        statistics->raw_parameters = result.parameters.size();
    }
    if (raw_observer)
        raw_observer(*statistics);
    if (preprocess) {
        // Do not reject a shrinking substitution merely because the input
        // already exceeds the nominal absolute allowance.
        const size_t pivot_term_limit = std::max<size_t>(25000, statistics->raw_terms);
        return groebner_precondition(
            preprocess_constraints(std::move(result), deadline, pivot_term_limit), deadline);
    }
    result.equations = unique(result.equations);
    result.nonzero = unique(result.nonzero, true);
    return result;
}
} // namespace redip::synthesis
