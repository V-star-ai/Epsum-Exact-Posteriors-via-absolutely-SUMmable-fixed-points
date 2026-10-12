#pragma once
// Exact rational and real-algebraic polynomial arithmetic. Generator indices,
// rather than printable names, determine symbolic identity within each ring.
#include <cstddef>
#include <flint/fmpq.h>
#include <flint/fmpq_mpoly.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include <z3++.h>

namespace redip {
// The input is valid, but this exact computation exceeds a machine-word or
// explicitly documented representation limit. This is inconclusive, not UNSAT.
class CapacityError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

class Scalar {
    fmpq_t q_;
    std::shared_ptr<z3::expr> algebraic_;

  public:
    Scalar(long n = 0);
    Scalar(long numerator, unsigned long denominator);
    explicit Scalar(const std::string &exact_rational);
    explicit Scalar(const z3::expr &exact_value);
    Scalar(const Scalar &);
    Scalar(Scalar &&) noexcept;
    Scalar &operator=(const Scalar &);
    Scalar &operator=(Scalar &&) noexcept;
    ~Scalar();
    bool is_rational() const {
        return !algebraic_;
    }
    bool is_zero() const;
    bool is_one() const;
    int sign() const;
    // RootOf([c0,...,cn],i) uses ascending polynomial coefficients and a
    // one-based index among its increasing real roots.
    std::string str() const;
    z3::expr to_z3(z3::context &) const;
    const fmpq *rational_data() const;
    static Scalar from_fmpq(const fmpq *);
    static Scalar root(const Scalar &, unsigned degree);
    Scalar pow(unsigned long) const;
    friend Scalar operator+(const Scalar &, const Scalar &);
    friend Scalar operator-(const Scalar &, const Scalar &);
    friend Scalar operator*(const Scalar &, const Scalar &);
    friend Scalar operator/(const Scalar &, const Scalar &);
    Scalar operator-() const;
    friend bool operator==(const Scalar &, const Scalar &);
    friend bool operator<(const Scalar &, const Scalar &);
    friend bool operator!=(const Scalar &a, const Scalar &b) {
        return !(a == b);
    }
    friend bool operator>(const Scalar &a, const Scalar &b) {
        return b < a;
    }
    friend bool operator<=(const Scalar &a, const Scalar &b) {
        return !(b < a);
    }
    friend bool operator>=(const Scalar &a, const Scalar &b) {
        return !(a < b);
    }
};
class Ring {
  public:
    std::vector<std::string> names;
    fmpq_mpoly_ctx_t native;
    explicit Ring(std::vector<std::string> names);
    ~Ring();
    Ring(const Ring &) = delete;
    Ring &operator=(const Ring &) = delete;
    size_t size() const {
        return names.size();
    }
};
using RingPtr = std::shared_ptr<Ring>;
RingPtr make_ring(const std::vector<std::string> &names);
using Exponent = std::vector<unsigned long>;
using Terms = std::map<Exponent, Scalar>;
class RationalFunction;

class Poly {
    RingPtr ring_;
    fmpq_mpoly_t value_;
    std::optional<Terms> algebraic_;

  public:
    explicit Poly(RingPtr ring, const Scalar &constant = Scalar(0));
    Poly(RingPtr ring, const Terms &terms);
    Poly(const Poly &);
    Poly(Poly &&) noexcept;
    Poly &operator=(const Poly &);
    Poly &operator=(Poly &&) noexcept;
    ~Poly();
    const RingPtr &ring() const {
        return ring_;
    }
    bool is_rational() const {
        return !algebraic_.has_value();
    }
    bool is_zero() const;
    bool is_one() const;
    bool is_constant() const;
    // A fixed exact total order within one ring; no presentation strings or
    // approximate algebraic values participate in identity.
    int compare(const Poly &) const;
    size_t length() const;
    long degree(size_t variable) const;
    std::vector<size_t> active_variables() const;
    Terms terms() const;
    Scalar constant() const;
    Scalar leading_coefficient() const;
    Scalar coefficient(const Exponent &) const;
    Poly coefficient(size_t variable, unsigned long degree) const;
    Poly monic() const;
    Poly pow(unsigned long exponent) const;
    Poly shifted(size_t variable, long amount) const;
    Poly substitute(const std::map<size_t, Poly> &replacements) const;
    Poly substitute_scalars(const std::map<size_t, Scalar> &replacements) const;
    RationalFunction substitute(const std::map<size_t, RationalFunction> &replacements) const;
    // Map every old generator to a new index, or -1 when specializing it to 0.
    Poly rebind(RingPtr target, const std::vector<int> &indices) const;
    std::string str() const;
    z3::expr to_z3(z3::context &, const std::vector<z3::expr> &variables) const;
    const fmpq_mpoly_struct *native() const;
    static Poly from_native(RingPtr, const fmpq_mpoly_struct *);
    static Poly variable(RingPtr ring, size_t index);
    static Poly monomial(RingPtr ring, const Exponent &, const Scalar &coefficient = Scalar(1));
    // Batch construction without a map of full exponent vectors. The callback
    // sets the next complete term using shared, initially zero scratch values.
    static Poly generate(RingPtr ring, size_t count,
                         const std::function<void(size_t, Exponent &, Scalar &)> &fill);
    friend Poly operator+(const Poly &, const Poly &);
    friend Poly operator-(const Poly &, const Poly &);
    friend Poly operator*(const Poly &, const Poly &);
    friend Poly operator*(const Poly &, const Scalar &);
    friend Poly operator*(const Scalar &a, const Poly &b) {
        return b * a;
    }
    friend Poly operator/(const Poly &, const Scalar &);
    Poly operator-() const;
    friend bool operator==(const Poly &, const Poly &);
    friend bool operator!=(const Poly &a, const Poly &b) {
        return !(a == b);
    }
};
Poly gcd(const Poly &, const Poly &);
Poly exact_quotient(const Poly &numerator, const Poly &denominator);
enum class FactorizationStatus { not_applicable, failed, complete };
struct PolynomialFactor {
    Poly base;
    unsigned long multiplicity;
};
struct FactorizationResult {
    FactorizationStatus status = FactorizationStatus::not_applicable;
    Scalar constant;
    std::vector<PolynomialFactor> factors;
};
// A complete result represents constant * product(base^multiplicity), with a
// nonzero rational scalar and distinct nonconstant irreducible bases over Q.
// Only nonzero rational constants have a complete result with no bases. Zero
// and nonrational coefficient domains are inapplicable; failure has no factors.
FactorizationResult full_factorization(const Poly &);

class RationalFunction {
  public:
    Poly numerator;
    Poly denominator;
    explicit RationalFunction(RingPtr ring, const Scalar &constant = Scalar(0));
    explicit RationalFunction(const Poly &numerator);
    RationalFunction(Poly numerator, Poly denominator, bool reduce = true);
    const RingPtr &ring() const {
        return numerator.ring();
    }
    bool is_zero() const {
        return numerator.is_zero();
    }
    RationalFunction reduced() const;
    RationalFunction normalized_at_origin() const;
    RationalFunction pow(unsigned long exponent) const;
    RationalFunction substitute(const std::map<size_t, RationalFunction> &) const;
    RationalFunction substitute_scalars(const std::map<size_t, Scalar> &) const;
    RationalFunction rebind(RingPtr target, const std::vector<int> &indices) const;
    std::string str() const;
    friend RationalFunction operator+(const RationalFunction &, const RationalFunction &);
    friend RationalFunction operator-(const RationalFunction &, const RationalFunction &);
    friend RationalFunction operator*(const RationalFunction &, const RationalFunction &);
    friend RationalFunction operator/(const RationalFunction &, const RationalFunction &);
    RationalFunction operator-() const;
    friend bool operator==(const RationalFunction &, const RationalFunction &);
};
} // namespace redip
