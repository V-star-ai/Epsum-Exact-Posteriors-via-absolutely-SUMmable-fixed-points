#include "semantics/transformer.hpp"
#include <algorithm>
#include <limits>

namespace redip::semantics {
using frontend::Expr;
using frontend::ExprPtr;
using frontend::Instruction;

namespace {
constexpr size_t cache_capacity = 128;

unsigned long checked_add(unsigned long a, unsigned long b) {
    if (b > std::numeric_limits<unsigned long>::max() - a)
        throw CapacityError("An assignment exponent exceeds the native degree range.");
    return a + b;
}

unsigned long checked_multiply(unsigned long a, unsigned long b) {
    if (b && a > std::numeric_limits<unsigned long>::max() / b)
        throw CapacityError("An assignment exponent exceeds the native degree range.");
    return a * b;
}

bool same_pair(const RationalFunction &a, const RationalFunction &b) {
    return a.numerator == b.numerator && a.denominator == b.denominator;
}

std::vector<Poly> coefficient_blocks(const Poly &polynomial, size_t variable, unsigned long count) {
    std::vector<Terms> blocks(count);
    for (const auto &[exponent, coefficient] : polynomial.terms()) {
        if (exponent[variable] >= count)
            continue;
        auto remaining = exponent;
        unsigned long degree = remaining[variable];
        remaining[variable] = 0;
        blocks[degree].emplace(std::move(remaining), coefficient);
    }
    std::vector<Poly> result;
    result.reserve(count);
    for (const auto &terms : blocks)
        result.emplace_back(polynomial.ring(), terms);
    return result;
}

RationalFunction add_distinct_coefficients(const RationalFunction &left,
                                           const RationalFunction &right) {
    if (left.is_zero())
        return right;
    if (left.denominator == right.denominator)
        return RationalFunction(left.numerator + right.numerator, left.denominator, false);
    auto common = gcd(left.denominator, right.denominator);
    auto lhs = exact_quotient(left.denominator, common);
    auto rhs = exact_quotient(right.denominator, common);
    return RationalFunction(left.numerator * rhs + right.numerator * lhs, left.denominator * rhs,
                            false);
}
} // namespace

Transformer::Transformer(RingPtr ring, const std::vector<std::string> &names)
    : ring_(std::move(ring)), generating_count_(names.size()) {
    if (generating_count_ > ring_->size())
        throw SemanticError("The polynomial ring has too few generating variables.");
    for (size_t i = 0; i < names.size(); ++i) {
        if (!names_.emplace(names[i], i).second)
            throw SemanticError("Generating-variable names must be distinct.");
        origin_.emplace(i, Scalar(0));
    }
}

RationalFunction Transformer::constant(const Scalar &value) const {
    return RationalFunction(ring_, value);
}

RationalFunction Transformer::variable(size_t index) const {
    return RationalFunction(Poly::variable(ring_, index));
}

void Transformer::condition(const Poly &polynomial) {
    if (polynomial.is_constant() && !polynomial.is_zero())
        return;
    Poly normalized = polynomial.is_zero() ? polynomial : polynomial.monic();
    if (std::find(validity.begin(), validity.end(), normalized) == validity.end())
        validity.push_back(std::move(normalized));
}

void Transformer::record(const Poly &denominator) {
    if (std::find(denominator_seen_.begin(), denominator_seen_.end(), denominator) !=
        denominator_seen_.end())
        return;
    condition(denominator.substitute_scalars(origin_));
    // This is only a bounded memo table; eviction does not discard Gamma.
    if (denominator_seen_.size() == cache_capacity)
        denominator_seen_.erase(denominator_seen_.begin());
    denominator_seen_.push_back(denominator);
}

void Transformer::record(const RationalFunction &denominator) {
    // A rational substitution can make a denominator itself rational. Its
    // numerator and denominator must both remain defined and nonzero at zero.
    record(denominator.numerator);
    record(denominator.denominator);
}

RationalFunction Transformer::finish(Poly numerator, Poly denominator) {
    record(denominator);
    if (denominator.is_zero())
        return constant(0);
    return RationalFunction(std::move(numerator), std::move(denominator));
}

RationalFunction Transformer::combine(const RationalFunction &left, const RationalFunction &right,
                                      int sign) {
    record(left.denominator);
    record(right.denominator);
    // Native rational addition constructs an LCM denominator.
    return sign == 1 ? left + right : left - right;
}

RationalFunction Transformer::substitute(const RationalFunction &expression,
                                         const std::map<size_t, RationalFunction> &replacements) {
    std::map<size_t, RationalFunction> effective;
    for (const auto &[index, value] : replacements) {
        if (expression.numerator.degree(index) <= 0 && expression.denominator.degree(index) <= 0)
            continue;
        if (same_pair(value, variable(index)))
            continue;
        effective.emplace(index, value);
    }
    if (effective.empty()) {
        record(expression.denominator);
        return expression;
    }
    // Substitutions are simultaneous: an iid count always reads the old state.
    auto denominator = expression.denominator.substitute(effective);
    record(denominator);
    if (denominator.is_zero())
        return constant(0);
    auto numerator = expression.numerator.substitute(effective);
    return finish(numerator.numerator * denominator.denominator,
                  numerator.denominator * denominator.numerator);
}

std::vector<RationalFunction> Transformer::coefficients(const RationalFunction &expression,
                                                        size_t index, unsigned long count) {
    if (!count)
        return {};
    for (const auto &cached : coefficient_cache_)
        if (cached.variable == index && cached.count == count &&
            same_pair(cached.input, expression))
            return cached.output;
    auto p = coefficient_blocks(expression.numerator, index, count);
    auto q = coefficient_blocks(expression.denominator, index, count);
    record(q[0]);
    if (q[0].is_zero())
        throw SemanticError("The rational expression is not a formal power series.");
    std::vector<RationalFunction> result;
    result.reserve(count);
    for (unsigned long i = 0; i < count; ++i) {
        RationalFunction residual(p[i]);
        for (unsigned long j = 1; j <= i; ++j)
            if (!q[j].is_zero())
                residual = residual - RationalFunction(q[j]) * result[i - j];
        result.push_back(finish(residual.numerator, residual.denominator * q[0]));
    }
    if (coefficient_cache_.size() == cache_capacity)
        coefficient_cache_.erase(coefficient_cache_.begin());
    coefficient_cache_.push_back({expression, index, count, result});
    return result;
}

RationalFunction Transformer::below(const RationalFunction &expression, size_t index,
                                    unsigned long bound) {
    if (!bound)
        return constant(0);
    for (const auto &cached : restriction_cache_)
        if (cached.variable == index && cached.bound == bound &&
            same_pair(cached.input, expression))
            return cached.output;
    auto result = constant(0);
    if (expression.denominator.degree(index) <= 0) {
        // Filtering numerator support is exact when this variable is absent from D.
        record(expression.denominator);
        Terms terms;
        for (const auto &[powers, value] : expression.numerator.terms())
            if (powers[index] < bound)
                terms.emplace(powers, value);
        result = finish(Poly(ring_, terms), expression.denominator);
    } else {
        auto values = coefficients(expression, index, bound);
        for (unsigned long i = 0; i < bound; ++i) {
            if (values[i].is_zero())
                continue;
            if (i > static_cast<unsigned long>(std::numeric_limits<long>::max()))
                throw CapacityError("A restriction degree exceeds the native shift range.");
            // The reduced coefficients occupy distinct powers of this variable.
            // Their LCM denominator remains coprime to the reconstructed numerator.
            result = add_distinct_coefficients(
                result, RationalFunction(values[i].numerator.shifted(index, static_cast<long>(i)),
                                         values[i].denominator, false));
        }
    }
    if (restriction_cache_.size() == cache_capacity)
        restriction_cache_.erase(restriction_cache_.begin());
    restriction_cache_.push_back({expression, index, bound, result});
    return result;
}

RationalFunction Transformer::restrict(const RationalFunction &expression, const ExprPtr &guard) {
    if (guard->kind == Expr::Kind::Boolean)
        return guard->text == "true" ? expression : constant(0);
    if (guard->kind == Expr::Kind::Unary && guard->text == "not")
        return combine(expression, restrict(expression, guard->args[0]), -1);
    if (guard->kind == Expr::Kind::Binary) {
        if (guard->text == "and")
            return restrict(restrict(expression, guard->args[0]), guard->args[1]);
        if (guard->text == "or") {
            auto left = restrict(expression, guard->args[0]);
            return combine(left, restrict(combine(expression, left, -1), guard->args[1]));
        }
        if (guard->text == "<" && guard->args[0]->kind == Expr::Kind::Variable)
            return below(expression, names_.at(guard->args[0]->text),
                         frontend::natural_ulong(guard->args[1]));
    }
    throw SemanticError("Unsupported normalized guard.");
}

RationalFunction Transformer::transform(const std::vector<Instruction> &instructions,
                                        const RationalFunction &expression) {
    auto value = expression;
    record(value.denominator);
    for (const auto &instruction : instructions) {
        switch (instruction.kind) {
        case Instruction::Kind::Skip:
            break;
        case Instruction::Kind::Assignment:
            value = assignment(value, instruction.target, instruction.expr);
            break;
        case Instruction::Kind::If: {
            auto positive = restrict(value, instruction.expr);
            auto negative = combine(value, positive, -1);
            auto left = transform(instruction.lhs, positive);
            auto right = transform(instruction.rhs, negative);
            value = combine(left, right);
            break;
        }
        case Instruction::Kind::Choice: {
            Scalar probability(frontend::rational_constant(instruction.expr));
            if (probability < Scalar(0) || probability > Scalar(1))
                throw SemanticError("A choice probability must lie in [0, 1].");
            if (probability.is_zero())
                value = transform(instruction.rhs, value);
            else if (probability.is_one())
                value = transform(instruction.lhs, value);
            else {
                auto left = transform(instruction.lhs, value) * constant(probability);
                auto right = transform(instruction.rhs, value) * constant(Scalar(1) - probability);
                value = combine(left, right);
            }
            break;
        }
        }
    }
    return value;
}

RationalFunction Transformer::distribution(const ExprPtr &expression, size_t index) {
    auto x = variable(index);
    if (expression->kind == Expr::Kind::Natural)
        return x.pow(frontend::natural_ulong(expression));
    if (expression->kind == Expr::Kind::Categorical) {
        Terms terms;
        for (const auto &[outcome, weight] : expression->outcomes) {
            Exponent exponent(ring_->size(), 0);
            exponent[index] = frontend::natural_ulong(outcome);
            Scalar probability(frontend::rational_constant(weight));
            auto it = terms.find(exponent);
            if (it == terms.end())
                terms.emplace(std::move(exponent), probability);
            else
                it->second = it->second + probability;
        }
        return RationalFunction(Poly(ring_, terms));
    }
    if (expression->kind != Expr::Kind::Call)
        throw SemanticError("Unsupported distribution expression.");
    const auto &args = frontend::call_arguments(expression);
    const auto &name = expression->text;
    if (name == "geometric" || name == "bernoulli") {
        Scalar p(frontend::rational_constant(args[0]));
        if (p < Scalar(0) || p > Scalar(1) || (name == "geometric" && p.is_zero()))
            throw SemanticError("Invalid distribution probability.");
        return name == "geometric" ? constant(p) / (constant(1) - constant(Scalar(1) - p) * x)
                                   : constant(Scalar(1) - p) + constant(p) * x;
    }
    if (name == "binomial") {
        unsigned long count = frontend::natural_ulong(args[0]);
        Scalar p(frontend::rational_constant(args[1]));
        if (p < Scalar(0) || p > Scalar(1))
            throw SemanticError("Invalid binomial probability.");
        return (constant(Scalar(1) - p) + constant(p) * x).pow(count);
    }
    if (name == "unif" || name == "unif_d" || name == "uniform") {
        unsigned long lower = frontend::natural_ulong(args[0]);
        unsigned long upper = frontend::natural_ulong(args[1]);
        if (lower > upper)
            throw SemanticError("Uniform bounds must be ordered.");
        unsigned long width = checked_add(upper - lower, 1);
        Scalar probability = Scalar(1) / Scalar(std::to_string(width));
        Terms terms;
        for (unsigned long j = lower;; ++j) {
            Exponent exponent(ring_->size(), 0);
            exponent[index] = j;
            terms.emplace(std::move(exponent), probability);
            if (j == upper)
                break;
        }
        return RationalFunction(Poly(ring_, terms));
    }
    throw SemanticError("Unsupported rational distribution: " + name);
}

Transformer::Affine Transformer::linear(const ExprPtr &expression) const {
    if (expression->kind == Expr::Kind::Natural)
        return {frontend::natural_ulong(expression), {}};
    if (expression->kind == Expr::Kind::Variable)
        return {0, {{expression->text, 1}}};
    if (expression->kind == Expr::Kind::Binary) {
        if (expression->text == "+") {
            auto [lc, lv] = linear(expression->args[0]);
            auto [rc, rv] = linear(expression->args[1]);
            for (const auto &[name, coefficient] : rv)
                lv[name] = checked_add(lv[name], coefficient);
            return {checked_add(lc, rc), std::move(lv)};
        }
        if (expression->text == "*") {
            auto [lc, lv] = linear(expression->args[0]);
            auto [rc, rv] = linear(expression->args[1]);
            if (lv.empty()) {
                for (auto &[name, coefficient] : rv)
                    coefficient = checked_multiply(lc, coefficient);
                return {checked_multiply(lc, rc), std::move(rv)};
            }
            if (rv.empty()) {
                for (auto &[name, coefficient] : lv)
                    coefficient = checked_multiply(rc, coefficient);
                return {checked_multiply(lc, rc), std::move(lv)};
            }
        }
    }
    throw SemanticError("Unsupported nonnegative integral affine expression.");
}

Transformer::Increment Transformer::increment_factors(const ExprPtr &expression, size_t target) {
    auto x = variable(target);
    if (expression->kind == Expr::Kind::Natural)
        return {x.pow(frontend::natural_ulong(expression)), {}};
    if (expression->kind == Expr::Kind::Variable)
        return {constant(1), {{expression->text, x}}};
    if (expression->kind == Expr::Kind::Categorical)
        return {distribution(expression, target), {}};
    if (expression->kind == Expr::Kind::Call) {
        if (expression->text != "iid")
            return {distribution(expression, target), {}};
        const auto &args = frontend::call_arguments(expression);
        auto pgf = distribution(args[0], target);
        if (args[1]->kind == Expr::Kind::Natural)
            return {pgf.pow(frontend::natural_ulong(args[1])), {}};
        if (args[1]->kind == Expr::Kind::Variable)
            return {constant(1), {{args[1]->text, pgf}}};
        throw SemanticError("An iid count must be a natural literal or a variable.");
    }
    if (expression->kind == Expr::Kind::Binary && expression->text == "+") {
        auto [lc, lv] = increment_factors(expression->args[0], target);
        auto [rc, rv] = increment_factors(expression->args[1], target);
        for (const auto &[name, factor] : rv) {
            auto it = lv.find(name);
            if (it == lv.end())
                lv.emplace(name, factor);
            else
                it->second = it->second * factor;
        }
        return {lc * rc, std::move(lv)};
    }
    auto [scalar, coefficients] = linear(expression);
    std::map<std::string, RationalFunction> factors;
    for (const auto &[name, coefficient] : coefficients)
        factors.emplace(name, x.pow(coefficient));
    return {x.pow(scalar), std::move(factors)};
}

RationalFunction Transformer::iid(const RationalFunction &expression, size_t target,
                                  const ExprPtr &call, bool additive) {
    const auto &args = frontend::call_arguments(call);
    auto pgf = distribution(args[0], target);
    if (args[1]->kind == Expr::Kind::Natural) {
        auto value = additive ? expression : substitute(expression, {{target, constant(1)}});
        auto multiplier = pgf.pow(frontend::natural_ulong(args[1]));
        return finish(value.numerator * multiplier.numerator,
                      value.denominator * multiplier.denominator);
    }
    if (args[1]->kind != Expr::Kind::Variable)
        throw SemanticError("An iid count must be a natural literal or a variable.");
    size_t source = names_.at(args[1]->text);
    if (source == target)
        return substitute(expression, {{target, additive ? variable(target) * pgf : pgf}});
    std::map<size_t, RationalFunction> replacements = {{source, variable(source) * pgf}};
    if (!additive)
        replacements.emplace(target, constant(1));
    return substitute(expression, replacements);
}

RationalFunction Transformer::assignment(const RationalFunction &expression,
                                         const std::string &identifier, const ExprPtr &rhs) {
    size_t target = names_.at(identifier);
    if (rhs->kind == Expr::Kind::Categorical || rhs->kind == Expr::Kind::Call) {
        if (rhs->kind == Expr::Kind::Call && rhs->text == "iid")
            return iid(expression, target, rhs, false);
        auto marginal = substitute(expression, {{target, constant(1)}});
        auto pgf = distribution(rhs, target);
        return finish(marginal.numerator * pgf.numerator, marginal.denominator * pgf.denominator);
    }
    if (rhs->kind == Expr::Kind::Binary && rhs->text == "-") {
        if (rhs->args[0]->kind != Expr::Kind::Variable || rhs->args[0]->text != identifier)
            throw SemanticError("Saturated decrement must update its own variable.");
        unsigned long amount = frontend::natural_ulong(rhs->args[1]);
        if (!amount)
            return expression;
        if (amount > static_cast<unsigned long>(std::numeric_limits<long>::max()))
            throw CapacityError("A decrement exceeds the native shift range.");
        auto lower = below(expression, target, amount);
        auto tail = combine(expression, lower, -1);
        // Exact numerator division avoids introducing an inadmissible FPS pole.
        auto shifted =
            finish(tail.numerator.shifted(target, -static_cast<long>(amount)), tail.denominator);
        return combine(substitute(lower, {{target, constant(1)}}), shifted);
    }
    if (rhs->kind == Expr::Kind::Binary && rhs->text == "+") {
        for (size_t side = 0; side < 2; ++side) {
            const auto &retained = rhs->args[side];
            if (retained->kind != Expr::Kind::Variable || retained->text != identifier)
                continue;
            auto [multiplier, factors] = increment_factors(rhs->args[1 - side], target);
            std::map<size_t, RationalFunction> replacements;
            for (const auto &[name, factor] : factors) {
                size_t index = names_.at(name);
                replacements.emplace(index, variable(index) * factor);
            }
            auto transformed = substitute(expression, replacements);
            if (multiplier.denominator.is_one() && multiplier.numerator.length() == 1) {
                // State-independent deterministic increments multiply by a monomial;
                // the retained FPS domain condition justifies reusing coprimality.
                record(transformed.denominator);
                return RationalFunction(transformed.numerator * multiplier.numerator,
                                        transformed.denominator, false);
            }
            return finish(transformed.numerator * multiplier.numerator,
                          transformed.denominator * multiplier.denominator);
        }
    }
    auto [offset, coefficients] = linear(rhs);
    auto x = variable(target);
    std::map<size_t, RationalFunction> replacements = {{target, x.pow(coefficients[identifier])}};
    for (const auto &[name, coefficient] : coefficients)
        if (name != identifier && coefficient) {
            size_t source = names_.at(name);
            replacements.emplace(source, variable(source) * x.pow(coefficient));
        }
    auto result = substitute(expression, replacements);
    if (!offset)
        return result;
    if (offset > static_cast<unsigned long>(std::numeric_limits<long>::max()))
        throw CapacityError("An increment exceeds the native shift range.");
    // Under the retained D(0) != 0 condition a monomial shift cannot introduce
    // a common factor, so the known reduced denominator can be reused.
    record(result.denominator);
    return RationalFunction(result.numerator.shifted(target, static_cast<long>(offset)),
                            result.denominator, false);
}

} // namespace redip::semantics
