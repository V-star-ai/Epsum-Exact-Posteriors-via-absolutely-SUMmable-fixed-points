// Native exact arithmetic and specialization-safe multivariate reduction.
#include "algebra.hpp"
#include <algorithm>
#include <cctype>
#include <flint/fmpq_mpoly_factor.h>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <z3_algebraic.h>

namespace redip {
namespace {
z3::context &coefficient_context() {
    // All algebraic coefficients share one owner, whose lifetime encloses theirs.
    static z3::context context;
    return context;
}
void compatible(const Poly &a, const Poly &b) {
    if (a.ring().get() != b.ring().get())
        throw std::invalid_argument("Polynomial ring identity mismatch.");
}
std::string trim(const std::string &text) {
    const auto first = text.find_first_not_of(" \t\r\n\f\v");
    if (first == std::string::npos)
        return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n\f\v") - first + 1);
}
bool digits(const std::string &text) {
    return !text.empty() && std::all_of(text.begin(), text.end(),
                                        [](unsigned char c) { return c >= '0' && c <= '9'; });
}
bool signed_integer(const std::string &text) {
    const size_t start = !text.empty() && (text[0] == '+' || text[0] == '-') ? 1 : 0;
    return digits(text.substr(start));
}
unsigned long checked_add(unsigned long a, unsigned long b) {
    if (b > std::numeric_limits<unsigned long>::max() - a)
        throw CapacityError("Polynomial exponent exceeds unsigned-long capacity.");
    return a + b;
}
unsigned long decimal_magnitude(const std::string &text) {
    // Validate the entire token before interpreting its magnitude.
    if (!digits(text))
        throw std::invalid_argument("Invalid exact decimal exponent.");
    unsigned long result = 0;
    for (char c : text) {
        const unsigned digit = static_cast<unsigned>(c - '0');
        if (result > (std::numeric_limits<unsigned long>::max() - digit) / 10)
            throw CapacityError("Exact decimal exponent exceeds supported capacity.");
        result = result * 10 + digit;
    }
    return result;
}
std::string rational_text(const std::string &text) {
    std::string value = trim(text);
    const auto slash = value.find('/');
    if (slash != std::string::npos) {
        auto numerator = trim(value.substr(0, slash));
        auto denominator = trim(value.substr(slash + 1));
        if (!signed_integer(numerator) || !signed_integer(denominator))
            throw std::invalid_argument("Invalid exact rational.");
        if (numerator.front() == '+')
            numerator.erase(0, 1);
        if (denominator.front() == '+')
            denominator.erase(0, 1);
        return numerator + "/" + denominator;
    }
    const auto ep = value.find_first_of("eE");
    const std::string exponent = ep == std::string::npos ? "0" : value.substr(ep + 1);
    if (!signed_integer(exponent))
        throw std::invalid_argument("Invalid exact decimal exponent.");
    if (ep != std::string::npos)
        value.erase(ep);
    const bool negative = !value.empty() && value.front() == '-';
    if (!value.empty() && (value.front() == '+' || value.front() == '-'))
        value.erase(0, 1);
    const auto point = value.find('.');
    size_t fractional_digits = 0;
    if (point != std::string::npos) {
        fractional_digits = value.size() - point - 1;
        value.erase(point, 1);
    }
    if (!digits(value))
        throw std::invalid_argument("Invalid exact number.");
    const bool negative_exponent = exponent.front() == '-';
    const size_t exponent_start = exponent.front() == '-' || exponent.front() == '+' ? 1 : 0;
    const unsigned long magnitude = decimal_magnitude(exponent.substr(exponent_start));
    if (fractional_digits > std::numeric_limits<unsigned long>::max())
        throw CapacityError("Exact decimal scale exceeds supported capacity.");
    const auto fraction = static_cast<unsigned long>(fractional_digits);
    unsigned long scale;
    bool denominator;
    if (negative_exponent) {
        if (magnitude > std::numeric_limits<unsigned long>::max() - fraction)
            throw CapacityError("Exact decimal scale exceeds supported capacity.");
        scale = fraction + magnitude;
        denominator = true;
    } else {
        denominator = fraction >= magnitude;
        scale = denominator ? fraction - magnitude : magnitude - fraction;
    }
    // Check the exact-decimal capacity before allocating the expanded value.
    if (scale > 1000000)
        throw CapacityError("Exact decimal scale exceeds the 1000000-digit capacity.");
    if (negative)
        value.insert(value.begin(), '-');
    if (denominator)
        return value + "/1" + std::string(static_cast<size_t>(scale), '0');
    return value + std::string(static_cast<size_t>(scale), '0');
}
void check_native_exponents(const fmpq_mpoly_struct *p, const Ring &ring) {
    // The common small-exponent case is decided directly by FLINT's fit query.
    if (fmpq_mpoly_degrees_fit_si(p, ring.native))
        return;
    for (slong i = 0; i < fmpq_mpoly_length(p, ring.native); ++i)
        if (!fmpq_mpoly_term_exp_fits_ui(p, i, ring.native))
            throw CapacityError("Polynomial exponent exceeds unsigned-long capacity.");
}
void add_term(Terms &terms, const Exponent &e, const Scalar &c) {
    if (c.is_zero())
        return;
    auto found = terms.find(e);
    if (found == terms.end())
        terms.emplace(e, c);
    else {
        found->second = found->second + c;
        if (found->second.is_zero())
            terms.erase(found);
    }
}
} // namespace

Scalar::Scalar(long n) {
    fmpq_init(q_);
    fmpq_set_si(q_, n, 1);
}
Scalar::Scalar(long n, unsigned long d) {
    if (d == 0)
        throw std::domain_error("Zero rational denominator.");
    fmpq_init(q_);
    fmpq_set_si(q_, n, d);
}
Scalar::Scalar(const std::string &text) : Scalar(0) {
    const std::string input = trim(text);
    if (input.rfind("RootOf(", 0) == 0) {
        // RootOf([q0,...,qn],i), with rational coefficients and a positive,
        // one-based real-root index. Parse every delimiter before enumeration.
        if (input.rfind("RootOf([", 0) != 0 || input.back() != ')')
            throw std::invalid_argument("Invalid exact RootOf coefficient.");
        const auto end = input.find(']');
        if (end == std::string::npos || end + 2 >= input.size() || input[end + 1] != ',')
            throw std::invalid_argument("Invalid exact RootOf separator.");
        const auto index_text = trim(input.substr(end + 2, input.size() - end - 3));
        if (!digits(index_text))
            throw std::invalid_argument("Invalid exact RootOf root index.");
        unsigned long index;
        try {
            index = decimal_magnitude(index_text);
        } catch (const CapacityError &) {
            throw std::invalid_argument("Invalid exact RootOf root index.");
        }
        std::vector<Scalar> coefficients;
        const auto list = input.substr(8, end - 8);
        size_t begin = 0;
        do {
            const auto comma = list.find(',', begin);
            const auto token =
                list.substr(begin, comma == std::string::npos ? comma : comma - begin);
            const auto exact = rational_text(token);
            coefficients.emplace_back(exact);
            if (comma == std::string::npos)
                break;
            begin = comma + 1;
        } while (true);
        while (!coefficients.empty() && coefficients.back().is_zero())
            coefficients.pop_back();
        if (coefficients.size() < 2 || index == 0 || index >= coefficients.size() ||
            index > std::numeric_limits<unsigned>::max())
            throw std::invalid_argument("Invalid exact RootOf polynomial or root index.");
        auto &ctx = coefficient_context();
        z3::expr x(ctx, Z3_mk_bound(ctx, 0, ctx.real_sort()));
        z3::expr p = ctx.real_val(0);
        for (auto i = coefficients.rbegin(); i != coefficients.rend(); ++i)
            p = p * x + i->to_z3(ctx);
        z3::ast_vector roots(ctx, Z3_algebraic_roots(ctx, p, 0, nullptr));
        if (index > roots.size())
            throw std::invalid_argument("Invalid exact RootOf root index.");
        *this = Scalar(z3::expr(ctx, roots[static_cast<unsigned>(index - 1)]));
        return;
    }
    const std::string value = rational_text(input);
    if (fmpq_set_str(q_, value.c_str(), 10) != 0 || fmpz_is_zero(fmpq_denref(q_)))
        throw std::invalid_argument("Invalid exact rational: " + text);
    fmpq_canonicalise(q_);
}
Scalar::Scalar(const z3::expr &value) : Scalar(0) {
    // Rational model values need no translation or shared algebraic context.
    z3::expr simplified = value.is_numeral() ? value : value.simplify();
    if (simplified.is_numeral() && !simplified.is_algebraic()) {
        if (fmpq_set_str(q_, Z3_get_numeral_string(simplified.ctx(), simplified), 10) != 0)
            throw std::invalid_argument("Nonrational Z3 numeral.");
        fmpq_canonicalise(q_);
        return;
    }
    if (!simplified.is_algebraic() || !Z3_algebraic_is_value(simplified.ctx(), simplified))
        throw std::invalid_argument("A coefficient must be an exact real algebraic value.");
    auto &ctx = coefficient_context();
    z3::expr local = (&simplified.ctx() == &ctx)
                         ? simplified
                         : z3::expr(ctx, Z3_translate(simplified.ctx(), simplified, ctx));
    algebraic_ = std::make_shared<z3::expr>(local);
}
Scalar::Scalar(const Scalar &other) : algebraic_(other.algebraic_) {
    fmpq_init(q_);
    fmpq_set(q_, other.q_);
}
Scalar::Scalar(Scalar &&other) noexcept : algebraic_(std::move(other.algebraic_)) {
    fmpq_init(q_);
    fmpq_swap(q_, other.q_);
}
Scalar &Scalar::operator=(const Scalar &other) {
    if (this != &other) {
        fmpq_set(q_, other.q_);
        algebraic_ = other.algebraic_;
    }
    return *this;
}
Scalar &Scalar::operator=(Scalar &&other) noexcept {
    if (this != &other) {
        fmpq_swap(q_, other.q_);
        algebraic_ = std::move(other.algebraic_);
    }
    return *this;
}
Scalar::~Scalar() {
    fmpq_clear(q_);
}
bool Scalar::is_zero() const {
    return is_rational() ? fmpq_is_zero(q_)
                         : Z3_algebraic_is_zero(coefficient_context(), *algebraic_);
}
bool Scalar::is_one() const {
    return is_rational() ? fmpq_is_one(q_) : *this == Scalar(1);
}
int Scalar::sign() const {
    return is_rational() ? fmpq_sgn(q_) : Z3_algebraic_sign(coefficient_context(), *algebraic_);
}
const fmpq *Scalar::rational_data() const {
    if (!is_rational())
        throw std::domain_error("The coefficient is not rational.");
    return q_;
}
Scalar Scalar::from_fmpq(const fmpq *value) {
    Scalar result;
    fmpq_set(result.q_, value);
    return result;
}
std::string Scalar::str() const {
    if (is_rational()) {
        char *text = fmpq_get_str(nullptr, 10, q_);
        std::string result(text);
        flint_free(text);
        return result;
    }
    auto &ctx = coefficient_context();
    z3::ast_vector polynomial(ctx, Z3_algebraic_get_poly(ctx, *algebraic_));
    std::string result = "RootOf([";
    for (unsigned i = 0; i < polynomial.size(); ++i) {
        if (i)
            result += ",";
        result += Z3_get_numeral_string(ctx, polynomial[i]);
    }
    return result + "]," + std::to_string(Z3_algebraic_get_i(ctx, *algebraic_)) + ")";
}
z3::expr Scalar::to_z3(z3::context &ctx) const {
    if (is_rational())
        return ctx.real_val(str().c_str());
    if (&ctx == &coefficient_context())
        return *algebraic_;
    return z3::expr(ctx, Z3_translate(coefficient_context(), *algebraic_, ctx));
}
Scalar Scalar::root(const Scalar &value, unsigned degree) {
    if (degree == 0 || (degree % 2 == 0 && value.sign() < 0))
        throw std::domain_error("Invalid real algebraic root.");
    auto &ctx = coefficient_context();
    auto v = value.to_z3(ctx);
    return Scalar(z3::expr(ctx, Z3_algebraic_root(ctx, v, degree)));
}
Scalar Scalar::pow(unsigned long exponent) const {
    Scalar base = *this, result(1);
    while (exponent) {
        if (exponent & 1)
            result = result * base;
        exponent >>= 1;
        if (exponent)
            base = base * base;
    }
    return result;
}
Scalar operator+(const Scalar &a, const Scalar &b) {
    if (a.is_rational() && b.is_rational()) {
        Scalar r;
        fmpq_add(r.q_, a.q_, b.q_);
        return r;
    }
    auto &ctx = coefficient_context();
    auto x = a.to_z3(ctx), y = b.to_z3(ctx);
    return Scalar(z3::expr(ctx, Z3_algebraic_add(ctx, x, y)));
}
Scalar operator-(const Scalar &a, const Scalar &b) {
    if (a.is_rational() && b.is_rational()) {
        Scalar r;
        fmpq_sub(r.q_, a.q_, b.q_);
        return r;
    }
    auto &ctx = coefficient_context();
    auto x = a.to_z3(ctx), y = b.to_z3(ctx);
    return Scalar(z3::expr(ctx, Z3_algebraic_sub(ctx, x, y)));
}
Scalar operator*(const Scalar &a, const Scalar &b) {
    if (a.is_rational() && b.is_rational()) {
        Scalar r;
        fmpq_mul(r.q_, a.q_, b.q_);
        return r;
    }
    auto &ctx = coefficient_context();
    auto x = a.to_z3(ctx), y = b.to_z3(ctx);
    return Scalar(z3::expr(ctx, Z3_algebraic_mul(ctx, x, y)));
}
Scalar operator/(const Scalar &a, const Scalar &b) {
    if (b.is_zero())
        throw std::domain_error("Division by zero coefficient.");
    if (a.is_rational() && b.is_rational()) {
        Scalar r;
        fmpq_div(r.q_, a.q_, b.q_);
        return r;
    }
    auto &ctx = coefficient_context();
    auto x = a.to_z3(ctx), y = b.to_z3(ctx);
    return Scalar(z3::expr(ctx, Z3_algebraic_div(ctx, x, y)));
}
Scalar Scalar::operator-() const {
    return Scalar(0) - *this;
}
bool operator==(const Scalar &a, const Scalar &b) {
    if (a.is_rational() && b.is_rational())
        return fmpq_equal(a.q_, b.q_);
    auto &ctx = coefficient_context();
    auto x = a.to_z3(ctx), y = b.to_z3(ctx);
    return Z3_algebraic_eq(ctx, x, y);
}
bool operator<(const Scalar &a, const Scalar &b) {
    if (a.is_rational() && b.is_rational())
        return fmpq_cmp(a.q_, b.q_) < 0;
    auto &ctx = coefficient_context();
    auto x = a.to_z3(ctx), y = b.to_z3(ctx);
    return Z3_algebraic_lt(ctx, x, y);
}

Ring::Ring(std::vector<std::string> labels) : names(std::move(labels)) {
    if (names.size() > static_cast<size_t>(std::numeric_limits<slong>::max()))
        throw CapacityError("Polynomial generator count exceeds native signed-long capacity.");
    fmpq_mpoly_ctx_init(native, static_cast<slong>(names.size()), ORD_LEX);
}
Ring::~Ring() {
    fmpq_mpoly_ctx_clear(native);
}
RingPtr make_ring(const std::vector<std::string> &names) {
    return std::make_shared<Ring>(names);
}
Poly::Poly(RingPtr ring, const Scalar &c) : ring_(std::move(ring)) {
    if (!ring_)
        throw std::invalid_argument("Null polynomial ring.");
    fmpq_mpoly_init(value_, ring_->native);
    if (c.is_rational())
        fmpq_mpoly_set_fmpq(value_, c.rational_data(), ring_->native);
    else {
        algebraic_.emplace();
        algebraic_->emplace(Exponent(ring_->size(), 0), c);
    }
}
Poly::Poly(RingPtr ring, const Terms &terms) : Poly(std::move(ring)) {
    bool rational = true;
    for (const auto &[e, c] : terms) {
        if (e.size() != ring_->size())
            throw std::invalid_argument("Incorrect exponent vector length.");
        rational = rational && c.is_rational();
    }
    if (rational) {
        for (const auto &[e, c] : terms)
            if (!c.is_zero())
                fmpq_mpoly_push_term_fmpq_ui(value_, c.rational_data(), e.data(), ring_->native);
        fmpq_mpoly_sort_terms(value_, ring_->native);
        fmpq_mpoly_combine_like_terms(value_, ring_->native);
    } else {
        algebraic_.emplace();
        for (const auto &[e, c] : terms)
            if (!c.is_zero())
                algebraic_->emplace(e, c);
    }
}
Poly::Poly(const Poly &other) : ring_(other.ring_), algebraic_(other.algebraic_) {
    fmpq_mpoly_init(value_, ring_->native);
    fmpq_mpoly_set(value_, other.value_, ring_->native);
}
Poly::Poly(Poly &&other) noexcept : ring_(other.ring_), algebraic_(std::move(other.algebraic_)) {
    fmpq_mpoly_init(value_, ring_->native);
    fmpq_mpoly_swap(value_, other.value_, ring_->native);
}
Poly &Poly::operator=(const Poly &other) {
    if (this != &other) {
        Poly copy(other);
        *this = std::move(copy);
    }
    return *this;
}
Poly &Poly::operator=(Poly &&other) noexcept {
    if (this != &other) {
        fmpq_mpoly_clear(value_, ring_->native);
        ring_ = other.ring_;
        fmpq_mpoly_init(value_, ring_->native);
        fmpq_mpoly_swap(value_, other.value_, ring_->native);
        algebraic_ = std::move(other.algebraic_);
    }
    return *this;
}
Poly::~Poly() {
    fmpq_mpoly_clear(value_, ring_->native);
}
bool Poly::is_zero() const {
    return is_rational() ? fmpq_mpoly_is_zero(value_, ring_->native) : algebraic_->empty();
}
bool Poly::is_one() const {
    return is_rational() ? fmpq_mpoly_is_one(value_, ring_->native)
                         : is_constant() && constant().is_one();
}
bool Poly::is_constant() const {
    if (is_rational())
        return fmpq_mpoly_is_fmpq(value_, ring_->native);
    if (algebraic_->empty())
        return true;
    if (algebraic_->size() != 1)
        return false;
    const auto &e = algebraic_->begin()->first;
    return std::all_of(e.begin(), e.end(), [](auto d) { return d == 0; });
}
size_t Poly::length() const {
    return is_rational() ? static_cast<size_t>(fmpq_mpoly_length(value_, ring_->native))
                         : algebraic_->size();
}
long Poly::degree(size_t variable) const {
    if (variable >= ring_->size())
        throw std::out_of_range("Polynomial generator index.");
    if (is_rational()) {
        if (fmpq_mpoly_degrees_fit_si(value_, ring_->native))
            return fmpq_mpoly_degree_si(value_, static_cast<slong>(variable), ring_->native);
        fmpz_t degree;
        fmpz_init(degree);
        fmpq_mpoly_degree_fmpz(degree, value_, static_cast<slong>(variable), ring_->native);
        if (!fmpz_fits_si(degree)) {
            fmpz_clear(degree);
            throw CapacityError("Polynomial degree exceeds signed-long capacity.");
        }
        const long result = fmpz_get_si(degree);
        fmpz_clear(degree);
        return result;
    }
    long result = -1;
    for (const auto &[e, c] : *algebraic_) {
        if (e[variable] > static_cast<unsigned long>(std::numeric_limits<long>::max()))
            throw CapacityError("Polynomial degree exceeds signed-long capacity.");
        result = std::max(result, static_cast<long>(e[variable]));
    }
    return result;
}
std::vector<size_t> Poly::active_variables() const {
    std::vector<size_t> result;
    std::vector<int> used(ring_->size(), 0);
    if (is_rational())
        fmpq_mpoly_used_vars(used.data(), value_, ring_->native);
    else
        for (const auto &[e, c] : *algebraic_)
            for (size_t i = 0; i < e.size(); ++i)
                used[i] |= (e[i] != 0);
    for (size_t i = 0; i < used.size(); ++i)
        if (used[i])
            result.push_back(i);
    return result;
}
Terms Poly::terms() const {
    if (!is_rational())
        return *algebraic_;
    Terms result;
    fmpq_t c;
    fmpq_init(c);
    Exponent e(ring_->size());
    for (slong i = 0; i < fmpq_mpoly_length(value_, ring_->native); ++i) {
        if (!fmpq_mpoly_term_exp_fits_ui(value_, i, ring_->native)) {
            fmpq_clear(c);
            throw CapacityError("Polynomial exponent exceeds unsigned-long capacity.");
        }
        fmpq_mpoly_get_term_exp_ui(e.data(), value_, i, ring_->native);
        fmpq_mpoly_get_term_coeff_fmpq(c, value_, i, ring_->native);
        result.emplace(e, Scalar::from_fmpq(c));
    }
    fmpq_clear(c);
    return result;
}
Scalar Poly::constant() const {
    return coefficient(Exponent(ring_->size(), 0));
}
Scalar Poly::leading_coefficient() const {
    if (is_zero())
        return Scalar(0);
    if (!is_rational())
        return algebraic_->rbegin()->second;
    fmpq_t coefficient;
    fmpq_init(coefficient);
    fmpq_mpoly_get_term_coeff_fmpq(coefficient, value_, 0, ring_->native);
    Scalar result = Scalar::from_fmpq(coefficient);
    fmpq_clear(coefficient);
    return result;
}
Scalar Poly::coefficient(const Exponent &e) const {
    if (e.size() != ring_->size())
        throw std::invalid_argument("Incorrect exponent vector length.");
    if (is_rational()) {
        fmpq_t q;
        fmpq_init(q);
        fmpq_mpoly_get_coeff_fmpq_ui(q, value_, e.data(), ring_->native);
        Scalar result = Scalar::from_fmpq(q);
        fmpq_clear(q);
        return result;
    }
    auto i = algebraic_->find(e);
    return i == algebraic_->end() ? Scalar(0) : i->second;
}
Poly Poly::coefficient(size_t variable, unsigned long degree) const {
    if (variable >= ring_->size())
        throw std::out_of_range("Polynomial generator index.");
    if (is_rational()) {
        Poly result(ring_);
        const slong index = static_cast<slong>(variable);
        fmpq_mpoly_get_coeff_vars_ui(result.value_, value_, &index, &degree, 1, ring_->native);
        return result;
    }
    Terms result;
    for (const auto &[e, c] : terms())
        if (e[variable] == degree) {
            auto exponent = e;
            exponent[variable] = 0;
            result.emplace(std::move(exponent), c);
        }
    return Poly(ring_, result);
}
Poly Poly::monic() const {
    if (is_zero())
        return *this;
    if (is_rational()) {
        Poly result(ring_);
        fmpq_mpoly_make_monic(result.value_, value_, ring_->native);
        return result;
    }
    return *this / algebraic_->rbegin()->second;
}
Poly Poly::pow(unsigned long exponent) const {
    if (is_rational()) {
        Poly result(ring_);
        if (!fmpq_mpoly_pow_ui(result.value_, value_, exponent, ring_->native))
            throw CapacityError("Native polynomial power exceeds supported capacity.");
        check_native_exponents(result.value_, *ring_);
        return result;
    }
    Poly base = *this, result(ring_, Scalar(1));
    while (exponent) {
        if (exponent & 1)
            result = result * base;
        exponent >>= 1;
        if (exponent)
            base = base * base;
    }
    return result;
}
Poly Poly::shifted(size_t variable, long amount) const {
    if (variable >= ring_->size())
        throw std::out_of_range("Polynomial generator index.");
    Terms result;
    // -(LONG_MIN) is not representable as long; form its magnitude without
    // signed negation or narrowing an existing unsigned exponent.
    const unsigned long magnitude = amount < 0 ? static_cast<unsigned long>(-(amount + 1)) + 1
                                               : static_cast<unsigned long>(amount);
    for (const auto &[e, c] : terms()) {
        if (amount < 0 && e[variable] < magnitude)
            throw std::domain_error("Inexact guarded monomial division.");
        auto exponent = e;
        exponent[variable] =
            amount < 0 ? e[variable] - magnitude : checked_add(e[variable], magnitude);
        result.emplace(std::move(exponent), c);
    }
    return Poly(ring_, result);
}
Poly Poly::substitute(const std::map<size_t, Poly> &replacements) const {
    if (replacements.empty())
        return *this;
    for (const auto &[i, p] : replacements) {
        if (i >= ring_->size())
            throw std::out_of_range("Polynomial generator index.");
        compatible(*this, p);
    }
    if (replacements.size() == 1 && is_rational()) {
        const auto &[i, replacement] = *replacements.begin();
        // Larger supported unsigned exponents retain the general path without
        // narrowing to the native signed-degree interface.
        if (replacement.is_rational() && fmpq_mpoly_degrees_fit_si(value_, ring_->native)) {
            const long d = fmpq_mpoly_degree_si(value_, static_cast<slong>(i), ring_->native);
            if (d <= 0)
                return *this;
            if (d == 1)
                return coefficient(i, 0) + coefficient(i, 1) * replacement;
        }
    }
    std::map<std::pair<size_t, unsigned long>, Poly> powers;
    Poly result(ring_);
    for (const auto &[e, c] : terms()) {
        Exponent kept = e;
        Poly term(ring_, c);
        for (const auto &[i, p] : replacements) {
            if (e[i]) {
                auto key = std::make_pair(i, e[i]);
                auto found = powers.find(key);
                if (found == powers.end())
                    found = powers.emplace(key, p.pow(e[i])).first;
                term = term * found->second;
            }
            kept[i] = 0;
        }
        result = result + term * Poly::monomial(ring_, kept);
    }
    return result;
}
Poly Poly::substitute_scalars(const std::map<size_t, Scalar> &replacements) const {
    for (const auto &[i, c] : replacements)
        if (i >= ring_->size())
            throw std::out_of_range("Polynomial generator index.");
    Terms result;
    std::map<std::pair<size_t, unsigned long>, Scalar> powers;
    for (const auto &[e, c] : terms()) {
        Exponent kept = e;
        Scalar value = c;
        for (const auto &[i, a] : replacements) {
            if (e[i]) {
                auto key = std::make_pair(i, e[i]);
                auto found = powers.find(key);
                if (found == powers.end())
                    found = powers.emplace(key, a.pow(e[i])).first;
                value = value * found->second;
            }
            kept[i] = 0;
            if (value.is_zero())
                break;
        }
        add_term(result, kept, value);
    }
    return Poly(ring_, result);
}
Poly Poly::rebind(RingPtr target, const std::vector<int> &indices) const {
    if (!target)
        throw std::invalid_argument("Null target polynomial ring.");
    if (indices.size() != ring_->size())
        throw std::invalid_argument("Incorrect generator map length.");
    Terms result;
    for (const auto &[e, c] : terms()) {
        Exponent mapped(target->size(), 0);
        bool zero = false;
        for (size_t i = 0; i < e.size(); ++i)
            if (e[i] && indices[i] < 0) {
                zero = true;
                break;
            }
        if (zero)
            continue;
        for (size_t i = 0; i < e.size(); ++i)
            if (e[i]) {
                if (static_cast<size_t>(indices[i]) >= target->size())
                    throw std::out_of_range("Target generator index.");
                auto &exponent = mapped[static_cast<size_t>(indices[i])];
                exponent = checked_add(exponent, e[i]);
            }
        add_term(result, mapped, c);
    }
    return Poly(std::move(target), result);
}
const fmpq_mpoly_struct *Poly::native() const {
    if (!is_rational())
        throw std::domain_error("Algebraic coefficients have no rational native polynomial.");
    return value_;
}
Poly Poly::from_native(RingPtr ring, const fmpq_mpoly_struct *p) {
    Poly result(std::move(ring));
    check_native_exponents(p, *result.ring_);
    fmpq_mpoly_set(result.value_, p, result.ring_->native);
    return result;
}
Poly Poly::variable(RingPtr ring, size_t index) {
    if (index >= ring->size())
        throw std::out_of_range("Polynomial generator index.");
    Poly result(std::move(ring));
    fmpq_mpoly_gen(result.value_, static_cast<slong>(index), result.ring_->native);
    return result;
}
Poly Poly::monomial(RingPtr ring, const Exponent &e, const Scalar &c) {
    return Poly(std::move(ring), Terms{{e, c}});
}
Poly Poly::generate(RingPtr ring, size_t count,
                    const std::function<void(size_t, Exponent &, Scalar &)> &fill) {
    Poly result(std::move(ring));
    if (count > static_cast<size_t>(std::numeric_limits<slong>::max()))
        throw CapacityError("Polynomial term count exceeds native signed-long capacity.");
    Exponent exponent(result.ring_->size(), 0);
    Scalar coefficient;
    for (size_t i = 0; i < count; ++i) {
        fill(i, exponent, coefficient);
        if (exponent.size() != result.ring_->size())
            throw std::invalid_argument("Incorrect generated exponent vector length.");
        if (coefficient.is_zero())
            continue;
        if (result.is_rational() && !coefficient.is_rational()) {
            fmpq_mpoly_sort_terms(result.value_, result.ring_->native);
            fmpq_mpoly_combine_like_terms(result.value_, result.ring_->native);
            result.algebraic_ = result.terms();
            fmpq_mpoly_zero(result.value_, result.ring_->native);
        }
        if (result.is_rational())
            fmpq_mpoly_push_term_fmpq_ui(result.value_, coefficient.rational_data(),
                                         exponent.data(), result.ring_->native);
        else
            add_term(*result.algebraic_, exponent, coefficient);
    }
    if (result.is_rational()) {
        fmpq_mpoly_sort_terms(result.value_, result.ring_->native);
        fmpq_mpoly_combine_like_terms(result.value_, result.ring_->native);
        return result;
    }
    // Cancellation may have made every coefficient rational again.
    return Poly(result.ring_, *result.algebraic_);
}
Poly operator+(const Poly &a, const Poly &b) {
    compatible(a, b);
    if (a.is_rational() && b.is_rational()) {
        Poly result(a.ring_);
        fmpq_mpoly_add(result.value_, a.value_, b.value_, a.ring_->native);
        return result;
    }
    Terms result = a.terms();
    for (const auto &[e, c] : b.terms())
        add_term(result, e, c);
    return Poly(a.ring_, result);
}
Poly operator-(const Poly &a, const Poly &b) {
    compatible(a, b);
    if (a.is_rational() && b.is_rational()) {
        Poly result(a.ring_);
        fmpq_mpoly_sub(result.value_, a.value_, b.value_, a.ring_->native);
        return result;
    }
    Terms result = a.terms();
    for (const auto &[e, c] : b.terms())
        add_term(result, e, -c);
    return Poly(a.ring_, result);
}
Poly operator*(const Poly &a, const Poly &b) {
    compatible(a, b);
    if (a.is_rational() && b.is_rational()) {
        Poly result(a.ring_);
        fmpq_mpoly_mul(result.value_, a.value_, b.value_, a.ring_->native);
        check_native_exponents(result.value_, *a.ring_);
        return result;
    }
    Terms result;
    for (const auto &[ea, ca] : a.terms())
        for (const auto &[eb, cb] : b.terms()) {
            Exponent e(ea.size());
            for (size_t i = 0; i < e.size(); ++i)
                e[i] = checked_add(ea[i], eb[i]);
            add_term(result, e, ca * cb);
        }
    return Poly(a.ring_, result);
}
Poly operator*(const Poly &a, const Scalar &b) {
    if (a.is_rational() && b.is_rational()) {
        Poly result(a.ring_);
        fmpq_mpoly_scalar_mul_fmpq(result.value_, a.value_, b.rational_data(), a.ring_->native);
        return result;
    }
    Terms result;
    if (!b.is_zero())
        for (const auto &[e, c] : a.terms())
            result.emplace(e, c * b);
    return Poly(a.ring_, result);
}
Poly operator/(const Poly &a, const Scalar &b) {
    return a * (Scalar(1) / b);
}
Poly Poly::operator-() const {
    return *this * Scalar(-1);
}
bool operator==(const Poly &a, const Poly &b) {
    compatible(a, b);
    if (a.is_rational() && b.is_rational())
        return fmpq_mpoly_equal(a.value_, b.value_, a.ring_->native);
    return a.terms() == b.terms();
}
int Poly::compare(const Poly &other) const {
    compatible(*this, other);
    if (is_rational() && other.is_rational())
        return fmpq_mpoly_cmp(value_, other.value_, ring_->native);
    // Canonical construction moves all-rational term maps to FLINT storage.
    // Keeping coefficient domains ordered makes this compatible with FLINT's
    // fixed rational-polynomial order without imposing its internals on K[X].
    if (is_rational() != other.is_rational())
        return is_rational() ? -1 : 1;
    auto left = algebraic_->begin(), right = other.algebraic_->begin();
    while (left != algebraic_->end() && right != other.algebraic_->end()) {
        if (left->first != right->first)
            return left->first < right->first ? -1 : 1;
        if (left->second != right->second)
            return left->second < right->second ? -1 : 1;
        ++left;
        ++right;
    }
    return left != algebraic_->end() ? 1 : right != other.algebraic_->end() ? -1 : 0;
}
std::string Poly::str() const {
    if (is_zero())
        return "0";
    std::string result;
    for (const auto &[e, c] : terms()) {
        if (!result.empty())
            result += " + ";
        bool nonconstant = std::any_of(e.begin(), e.end(), [](auto d) { return d != 0; });
        bool have = false;
        if (!c.is_one() || !nonconstant) {
            result += "(" + c.str() + ")";
            have = true;
        }
        for (size_t i = 0; i < e.size(); ++i)
            if (e[i]) {
                if (have)
                    result += "*";
                result += ring_->names[i];
                if (e[i] != 1)
                    result += "**" + std::to_string(e[i]);
                have = true;
            }
    }
    return result;
}
z3::expr Poly::to_z3(z3::context &ctx, const std::vector<z3::expr> &variables) const {
    if (variables.size() != ring_->size())
        throw std::invalid_argument("Incorrect Z3 generator vector length.");
    z3::expr result = ctx.real_val(0);
    std::map<std::pair<size_t, unsigned long>, z3::expr> powers;
    for (const auto &[e, c] : terms()) {
        z3::expr term = c.to_z3(ctx);
        for (size_t i = 0; i < e.size(); ++i)
            if (e[i]) {
                auto key = std::make_pair(i, e[i]);
                auto found = powers.find(key);
                if (found == powers.end()) {
                    z3::expr p = ctx.real_val(1), b = variables[i];
                    auto n = e[i];
                    while (n) {
                        if (n & 1)
                            p = p * b;
                        n >>= 1;
                        if (n)
                            b = b * b;
                    }
                    found = powers.emplace(key, p).first;
                }
                term = term * found->second;
            }
        result = result + term;
    }
    return result;
}

Poly exact_quotient(const Poly &a, const Poly &b) {
    compatible(a, b);
    if (b.is_zero())
        throw std::domain_error("Division by zero polynomial.");
    if (a.is_zero())
        return a;
    if (b.is_constant())
        return a / b.constant();
    if (a.is_rational() && b.is_rational()) {
        fmpq_mpoly_t q;
        fmpq_mpoly_init(q, a.ring()->native);
        int success = fmpq_mpoly_divides(q, a.native(), b.native(), a.ring()->native);
        Poly result = Poly::from_native(a.ring(), q);
        fmpq_mpoly_clear(q, a.ring()->native);
        if (!success)
            throw std::domain_error("Inexact polynomial quotient.");
        return result;
    }
    Terms remainder = a.terms(), divisor = b.terms(), quotient;
    const auto &[eb, cb] = *divisor.rbegin();
    while (!remainder.empty()) {
        auto [ea, ca] = *remainder.rbegin();
        Exponent eq(ea.size());
        for (size_t i = 0; i < ea.size(); ++i) {
            if (ea[i] < eb[i])
                throw std::domain_error("Inexact algebraic polynomial quotient.");
            eq[i] = ea[i] - eb[i];
        }
        Scalar cq = ca / cb;
        add_term(quotient, eq, cq);
        for (const auto &[ed, cd] : divisor) {
            Exponent e(ed.size());
            for (size_t i = 0; i < e.size(); ++i)
                e[i] = checked_add(eq[i], ed[i]);
            add_term(remainder, e, -(cq * cd));
        }
    }
    return Poly(a.ring(), quotient);
}
namespace {
// The primitive pseudo-remainder sequence is performed in K[x_1,...,x_n],
// where K is the exact field of real algebraic numbers. Recursive contents
// decrease the number of active variables; no numerical embedding is used.
Poly polynomial_content(const Poly &p, size_t variable) {
    Poly result(p.ring());
    std::set<unsigned long> exponents;
    for (const auto &[e, c] : p.terms())
        exponents.insert(e[variable]);
    for (unsigned long i : exponents) {
        Poly coefficient = p.coefficient(variable, i);
        if (!coefficient.is_zero()) {
            result = gcd(result, coefficient);
            if (result.is_one())
                return result;
        }
    }
    return result;
}
Poly primitive_part(const Poly &p, size_t variable) {
    if (p.is_zero())
        return p;
    return exact_quotient(p, polynomial_content(p, variable)).monic();
}
Poly pseudo_remainder(Poly a, const Poly &b, size_t variable) {
    const long db = b.degree(variable);
    const Poly lb = b.coefficient(variable, static_cast<unsigned long>(db));
    while (!a.is_zero() && a.degree(variable) >= db) {
        const long da = a.degree(variable);
        Poly la = a.coefficient(variable, static_cast<unsigned long>(da));
        a = lb * a - la * b.shifted(variable, da - db);
    }
    return a;
}
} // namespace
namespace {
Poly native_rational_gcd(const Poly &a, const Poly &b) {
    fmpq_mpoly_t g;
    fmpq_mpoly_init(g, a.ring()->native);
    const int success = fmpq_mpoly_gcd(g, a.native(), b.native(), a.ring()->native);
    Poly result = Poly::from_native(a.ring(), g);
    fmpq_mpoly_clear(g, a.ring()->native);
    if (!success)
        throw std::runtime_error("Native rational polynomial GCD failed.");
    return result.monic();
}
std::optional<Poly> denominator_content_gcd(const Poly &numerator, const Poly &denominator) {
    const size_t width = numerator.ring()->size();
    if (width < 32)
        return std::nullopt;
    const auto active = denominator.active_variables();
    if (active.empty() || active.size() * 2 >= width)
        return std::nullopt;
    std::vector<std::string> names;
    std::vector<int> project(width, -1), lift;
    for (size_t index : active) {
        project[index] = static_cast<int>(names.size());
        names.push_back(numerator.ring()->names[index]);
        lift.push_back(static_cast<int>(index));
    }
    RingPtr small = make_ring(names);
    Poly divisor = denominator.rebind(small, project).monic();
    // A divisor independent of the omitted indeterminates divides N exactly
    // when it divides every coefficient of N in those indeterminates.
    using OmittedMonomial = std::vector<std::pair<size_t, unsigned long>>;
    std::map<OmittedMonomial, Terms> coefficients;
    for (const auto &[e, c] : numerator.terms()) {
        OmittedMonomial key;
        Exponent monomial(active.size());
        for (size_t i = 0; i < width; ++i) {
            if (project[i] >= 0)
                monomial[static_cast<size_t>(project[i])] = e[i];
            else if (e[i])
                key.emplace_back(i, e[i]);
        }
        coefficients[std::move(key)].emplace(std::move(monomial), c);
    }
    for (const auto &[key, terms] : coefficients) {
        divisor = native_rational_gcd(divisor, Poly(small, terms));
        if (divisor.is_constant())
            return Poly(numerator.ring(), Scalar(1));
    }
    return divisor.rebind(numerator.ring(), lift);
}
} // namespace
Poly gcd(const Poly &a, const Poly &b) {
    compatible(a, b);
    if (a.is_zero())
        return b.monic();
    if (b.is_zero())
        return a.monic();
    if (a.is_constant() || b.is_constant())
        return Poly(a.ring(), Scalar(1));
    if (a.is_rational() && b.is_rational()) {
        if (auto small = denominator_content_gcd(a, b))
            return *small;
        return native_rational_gcd(a, b);
    }
    size_t variable = 0;
    for (size_t i = 0; i < a.ring()->size(); ++i)
        if (a.degree(i) > 0 || b.degree(i) > 0)
            variable = i;
    Poly ca = polynomial_content(a, variable), cb = polynomial_content(b, variable);
    Poly contents = gcd(ca, cb);
    Poly u = exact_quotient(a, ca).monic(), v = exact_quotient(b, cb).monic();
    if (u.degree(variable) < v.degree(variable))
        std::swap(u, v);
    while (!v.is_zero()) {
        Poly r = primitive_part(pseudo_remainder(u, v, variable), variable);
        u = std::move(v);
        v = std::move(r);
    }
    return (contents * primitive_part(u, variable)).monic();
}
FactorizationResult full_factorization(const Poly &p) {
    if (p.is_zero() || !p.is_rational())
        return {};
    if (p.is_constant())
        return {FactorizationStatus::complete, p.constant(), {}};
    struct NativeFactors {
        fmpq_mpoly_factor_t value;
        const Ring &ring;
        explicit NativeFactors(const Ring &r) : ring(r) {
            fmpq_mpoly_factor_init(value, ring.native);
        }
        ~NativeFactors() {
            fmpq_mpoly_factor_clear(value, ring.native);
        }
    } factor(*p.ring());
    const auto failed = [] {
        return FactorizationResult{FactorizationStatus::failed, Scalar(0), {}};
    };
    if (!fmpq_mpoly_factor(factor.value, p.native(), p.ring()->native))
        return failed();
    // Output is valid only after the full factorization call succeeds.
    const slong count = fmpq_mpoly_factor_length(factor.value, p.ring()->native);
    if (count <= 0 || fmpq_is_zero(factor.value->constant))
        return failed();
    FactorizationResult result{
        FactorizationStatus::complete, Scalar::from_fmpq(factor.value->constant), {}};
    result.factors.reserve(static_cast<size_t>(count));
    for (slong i = 0; i < count; ++i) {
        const fmpz *exponent = factor.value->exp + i;
        if (fmpz_sgn(exponent) <= 0 || !fmpz_abs_fits_ui(exponent))
            return failed();
        Poly base = Poly::from_native(p.ring(), factor.value->poly + i);
        if (base.is_constant())
            return failed();
        result.factors.push_back({std::move(base), fmpz_get_ui(exponent)});
    }
    return result;
}

RationalFunction::RationalFunction(RingPtr ring, const Scalar &c)
    : numerator(ring, c), denominator(std::move(ring), Scalar(1)) {}
RationalFunction::RationalFunction(const Poly &n)
    : numerator(n), denominator(n.ring(), Scalar(1)) {}
RationalFunction::RationalFunction(Poly n, Poly d, bool reduce)
    : numerator(std::move(n)), denominator(std::move(d)) {
    compatible(numerator, denominator);
    if (denominator.is_zero())
        throw std::domain_error("Zero rational-function denominator.");
    if (reduce)
        *this = reduced();
}
RationalFunction RationalFunction::reduced() const {
    if (denominator.is_zero())
        throw std::domain_error("Zero rational-function denominator.");
    if (numerator.is_zero())
        return RationalFunction(ring());
    if (denominator.is_one())
        return *this;
    Poly common = gcd(numerator, denominator);
    Poly n = exact_quotient(numerator, common), d = exact_quotient(denominator, common);
    Scalar leading = d.leading_coefficient();
    return RationalFunction(n / leading, d / leading, false);
}
RationalFunction RationalFunction::normalized_at_origin() const {
    auto result = reduced();
    Scalar constant = result.denominator.constant();
    if (constant.is_zero())
        throw std::domain_error("Reduced denominator is not invertible at the origin.");
    return RationalFunction(result.numerator / constant, result.denominator / constant, false);
}
RationalFunction RationalFunction::pow(unsigned long exponent) const {
    return RationalFunction(numerator.pow(exponent), denominator.pow(exponent), false);
}
RationalFunction Poly::substitute(const std::map<size_t, RationalFunction> &replacements) const {
    if (replacements.empty())
        return RationalFunction(*this);
    bool polynomial = true;
    std::map<size_t, Poly> pp;
    for (const auto &[i, r] : replacements) {
        if (i >= ring_->size())
            throw std::out_of_range("Polynomial generator index.");
        compatible(*this, r.numerator);
        polynomial = polynomial && r.denominator.is_one();
        pp.emplace(i, r.numerator);
    }
    if (polynomial)
        return RationalFunction(substitute(pp));
    // Clearing a single common denominator avoids repeated fraction sums.
    std::map<size_t, unsigned long> degrees;
    for (const auto &[i, r] : replacements)
        degrees.emplace(i, static_cast<unsigned long>(std::max(0L, degree(i))));
    Poly common(ring_, Scalar(1)), result(ring_);
    std::map<std::pair<size_t, unsigned long>, Poly> numerators, denominators;
    for (const auto &[i, r] : replacements)
        common = common * r.denominator.pow(degrees.at(i));
    for (const auto &[e, c] : terms()) {
        Exponent kept = e;
        Poly term(ring_, c);
        for (const auto &[i, r] : replacements) {
            auto nk = std::make_pair(i, e[i]), dk = std::make_pair(i, degrees.at(i) - e[i]);
            auto n = numerators.find(nk);
            if (n == numerators.end())
                n = numerators.emplace(nk, r.numerator.pow(nk.second)).first;
            auto d = denominators.find(dk);
            if (d == denominators.end())
                d = denominators.emplace(dk, r.denominator.pow(dk.second)).first;
            term = term * n->second * d->second;
            kept[i] = 0;
        }
        result = result + term * Poly::monomial(ring_, kept);
    }
    return RationalFunction(result, common);
}
RationalFunction
RationalFunction::substitute(const std::map<size_t, RationalFunction> &substitutions) const {
    return numerator.substitute(substitutions) / denominator.substitute(substitutions);
}
RationalFunction
RationalFunction::substitute_scalars(const std::map<size_t, Scalar> &substitutions) const {
    return RationalFunction(numerator.substitute_scalars(substitutions),
                            denominator.substitute_scalars(substitutions));
}
RationalFunction RationalFunction::rebind(RingPtr target, const std::vector<int> &indices) const {
    return RationalFunction(numerator.rebind(target, indices), denominator.rebind(target, indices));
}
std::string RationalFunction::str() const {
    if (denominator.is_one())
        return numerator.str();
    return "(" + numerator.str() + ")/(" + denominator.str() + ")";
}
RationalFunction operator+(const RationalFunction &a, const RationalFunction &b) {
    compatible(a.numerator, b.numerator);
    if (a.is_zero())
        return b;
    if (b.is_zero())
        return a;
    if (a.denominator == b.denominator)
        return RationalFunction(a.numerator + b.numerator, a.denominator);
    Poly common = gcd(a.denominator, b.denominator);
    Poly da = exact_quotient(a.denominator, common), db = exact_quotient(b.denominator, common);
    return RationalFunction(a.numerator * db + b.numerator * da, a.denominator * db);
}
RationalFunction operator-(const RationalFunction &a, const RationalFunction &b) {
    return a + (-b);
}
RationalFunction operator*(const RationalFunction &a, const RationalFunction &b) {
    compatible(a.numerator, b.numerator);
    if (a.is_zero() || b.is_zero())
        return RationalFunction(a.ring());
    Poly g1 = gcd(a.numerator, b.denominator), g2 = gcd(b.numerator, a.denominator);
    return RationalFunction(exact_quotient(a.numerator, g1) * exact_quotient(b.numerator, g2),
                            exact_quotient(a.denominator, g2) * exact_quotient(b.denominator, g1),
                            false);
}
RationalFunction operator/(const RationalFunction &a, const RationalFunction &b) {
    if (b.is_zero())
        throw std::domain_error("Division by zero rational function.");
    return (a * RationalFunction(b.denominator, b.numerator, false)).reduced();
}
RationalFunction RationalFunction::operator-() const {
    return RationalFunction(-numerator, denominator, false);
}
bool operator==(const RationalFunction &a, const RationalFunction &b) {
    return a.numerator * b.denominator == b.numerator * a.denominator;
}
} // namespace redip
