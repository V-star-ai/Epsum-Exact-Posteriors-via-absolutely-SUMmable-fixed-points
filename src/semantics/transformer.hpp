#pragma once
// Signed rational generating-function semantics and pre-cancellation validity.
#include "algebra/algebra.hpp"
#include "frontend/program.hpp"
#include <map>
#include <stdexcept>
#include <vector>

namespace redip::semantics {

class SemanticError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

/** Generating variables occupy the first names.size() generators of ring.
 * Other generators are symbolic real template parameters. Every required
 * denominator condition is recorded before a simplifying cancellation.
 */
class Transformer {
  public:
    Transformer(RingPtr ring, const std::vector<std::string> &names);
    std::vector<Poly> validity;

    RationalFunction transform(const std::vector<frontend::Instruction> &instructions,
                               const RationalFunction &expression);
    RationalFunction restrict(const RationalFunction &expression, const frontend::ExprPtr &guard);
    std::vector<RationalFunction> coefficients(const RationalFunction &expression, size_t variable,
                                               unsigned long count);
    RationalFunction below(const RationalFunction &expression, size_t variable,
                           unsigned long bound);
    RationalFunction distribution(const frontend::ExprPtr &expression, size_t variable);

  private:
    RingPtr ring_;
    size_t generating_count_;
    std::map<std::string, size_t> names_;
    std::map<size_t, Scalar> origin_;
    std::vector<Poly> denominator_seen_;
    struct RestrictionEntry {
        RationalFunction input;
        size_t variable;
        unsigned long bound;
        RationalFunction output;
    };
    struct CoefficientEntry {
        RationalFunction input;
        size_t variable;
        unsigned long count;
        std::vector<RationalFunction> output;
    };
    std::vector<RestrictionEntry> restriction_cache_;
    std::vector<CoefficientEntry> coefficient_cache_;
    void condition(const Poly &polynomial);
    void record(const Poly &denominator);
    void record(const RationalFunction &denominator);
    RationalFunction finish(Poly numerator, Poly denominator);
    RationalFunction combine(const RationalFunction &left, const RationalFunction &right,
                             int sign = 1);
    RationalFunction substitute(const RationalFunction &expression,
                                const std::map<size_t, RationalFunction> &replacements);
    RationalFunction assignment(const RationalFunction &expression, const std::string &target,
                                const frontend::ExprPtr &rhs);
    RationalFunction iid(const RationalFunction &expression, size_t target,
                         const frontend::ExprPtr &call, bool additive);
    using Affine = std::pair<unsigned long, std::map<std::string, unsigned long>>;
    Affine linear(const frontend::ExprPtr &expression) const;
    using Increment = std::pair<RationalFunction, std::map<std::string, RationalFunction>>;
    Increment increment_factors(const frontend::ExprPtr &expression, size_t target);
    RationalFunction constant(const Scalar &value) const;
    RationalFunction variable(size_t index) const;
};

} // namespace redip::semantics
