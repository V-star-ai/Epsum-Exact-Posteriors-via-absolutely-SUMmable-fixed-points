// Exact field, specialization, and multivariate reduction regressions.
#include "algebra/algebra.hpp"
#include <flint/fmpq_mpoly_factor.h>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
namespace {
bool fail_next_factorization = false;
unsigned factorization_calls = 0;
} // namespace
extern "C" int __real_fmpq_mpoly_factor(fmpq_mpoly_factor_t, const fmpq_mpoly_t,
                                        const fmpq_mpoly_ctx_t);
extern "C" int __wrap_fmpq_mpoly_factor(fmpq_mpoly_factor_t factors, const fmpq_mpoly_t input,
                                        const fmpq_mpoly_ctx_t context) {
    ++factorization_calls;
    const int result = __real_fmpq_mpoly_factor(factors, input, context);
    if (fail_next_factorization) {
        fail_next_factorization = false;
        // A failed backend may leave plausible output; none of it is a result.
        return 0;
    }
    return result;
}
using namespace redip;
namespace {
unsigned checks = 0;
void check(bool condition, const char *message) {
    ++checks;
    if (!condition)
        throw std::runtime_error(message);
}
void rejects(const std::function<void()> &action, const char *message) {
    bool rejected = false;
    try {
        action();
    } catch (const std::exception &) {
        rejected = true;
    }
    check(rejected, message);
}
template <class Exception>
void rejects_as(const std::function<void()> &action, const char *message) {
    bool rejected = false;
    try {
        action();
    } catch (const Exception &) {
        rejected = true;
    }
    check(rejected, message);
}
Poly term_substitution(const Poly &input, const std::map<size_t, Poly> &replacements) {
    Poly result(input.ring());
    for (const auto &[exponent, coefficient] : input.terms()) {
        auto kept = exponent;
        Poly term(input.ring(), coefficient);
        for (const auto &[index, replacement] : replacements) {
            term = term * replacement.pow(exponent.at(index));
            kept.at(index) = 0;
        }
        result = result + term * Poly::monomial(input.ring(), kept);
    }
    return result;
}
void check_substitution(const Poly &input, const std::map<size_t, Poly> &replacements,
                        const char *message) {
    check(input.substitute(replacements) == term_substitution(input, replacements), message);
}
} // namespace
int main() {
    try {
        check(Scalar("12/18") == Scalar(2, 3), "Canonical rational coefficient.");
        check(Scalar("0.125") == Scalar(1, 8), "Exact decimal coefficient.");
        check(Scalar("1.25e-2") == Scalar(1, 80), "Exact decimal exponent.");
        check(Scalar("-5e2") == Scalar(-500), "Exact integer exponent.");
        check(Scalar("+.125e+1") == Scalar(5, 4), "Signed decimal scientific form.");
        check(Scalar(" -2. ") == Scalar(-2), "Trailing decimal point.");
        check(Scalar(" 12 / -18 ") == Scalar(-2, 3), "Signed rational denominator.");
        for (const std::string text : {"", "1e", "1e+", "1e-2junk", "1e2e3", "1.2.3", "1 2", "--2",
                                       "1/2/3", "1/", ".", "1e2.5"})
            rejects_as<std::invalid_argument>([&] { (void)Scalar(text); },
                                              "Malformed exact number is rejected completely.");
        for (const std::string text :
             {"1e-9223372036854775808", "1e9223372036854775808", "1e-18446744073709551615",
              "1.0e-18446744073709551615", "1e999999999999999999999999999999", "1e1000001"})
            rejects_as<CapacityError>([&] { (void)Scalar(text); },
                                      "Valid scientific capacity excess is explicit.");
        rejects_as<std::invalid_argument>([] { (void)Scalar("1e999999999999999999999junk"); },
                                          "Malformed suffix is validated before scale magnitude.");
        check((Scalar(1, 3) + Scalar(1, 6)) == Scalar(1, 2), "Exact rational sum.");
        check(Scalar(2, 3).pow(4) == Scalar(16, 81), "Exact rational power.");
        rejects([] { (void)Scalar(1, 0); }, "Zero rational denominator rejected.");
        rejects([] { (void)(Scalar(1) / Scalar(0)); }, "Division by zero rejected.");
        Scalar s = Scalar::root(Scalar(2), 2), t = Scalar::root(Scalar(3), 2);
        for (const std::string text :
             {"RootOf([-2,0,1],2junk)", "RootOf([-2,0,1]x2)", "RootOf([-2,0,1],2))",
              "RootOf([-2,0,1],0)", "RootOf([-2,0,1],-1)", "RootOf([-2,0,1],3)",
              "RootOf([-2,0,1],18446744073709551616)", "RootOf([-2,0,1],)", "RootOf([-2,0,1],+2)",
              "RootOf([-2,0,1,],2)", "RootOf([,0,1],1)", "RootOf([],1)", "RootOf([0,0],1)",
              "RootOf([2],1)", "RootOf([-2,0,1],2)tail", "RootOf([-2,0,1],2.0)"})
            rejects_as<std::invalid_argument>([&] { (void)Scalar(text); },
                                              "RootOf grammar and complete index are enforced.");
        check(Scalar("RootOf([-1, 0, 0.5], 2)") == s,
              "Rational RootOf coefficients and surrounding whitespace remain exact.");
        check(Scalar("RootOf([-2,0,1,0],2)") == s, "Redundant zero leading coefficient.");
        check(Scalar("RootOf([-2,0,1],1)") == -s, "Conjugate real roots remain distinct.");
        Scalar interior("RootOf([1,-3,0,1],2)");
        check(interior.pow(3) - Scalar(3) * interior + Scalar(1) == Scalar(0),
              "Interior cubic root satisfies its polynomial.");
        check(interior > Scalar(0) && interior < Scalar(1), "Interior ordered root is preserved.");
        Scalar quintic("RootOf([-1,-1,0,0,0,1],1)");
        check(quintic.pow(5) - quintic - Scalar(1) == Scalar(0), "Irreducible quintic exact root.");
        check(Scalar(quintic.str()) == quintic && Scalar(interior.str()) == interior,
              "Higher-degree exact root round trips.");
        Scalar retained_model;
        check(!s.is_rational() && s.sign() == 1, "Positive square root is algebraic.");
        check(s * s == Scalar(2), "Algebraic square reduces rationally.");
        check((s * s).is_rational(), "Rational algebraic result returns rational path.");
        check(Scalar::root(Scalar(8), 2) == Scalar(2) * s, "Dependent algebraic generators.");
        check(Scalar(s.str()) == s, "Positive algebraic root serialization round trip.");
        check(Scalar((-s).str()) == -s, "Negative algebraic root serialization round trip.");
        check(Scalar((s + t).str()) == s + t, "Composite extension serialization round trip.");
        check((s + t) * (s - t) == Scalar(-1),
              "Distinct algebraic generators share exact arithmetic.");
        check(s / s == Scalar(1) && s < Scalar(2) && s > Scalar(1),
              "Algebraic division and order.");
        check(Scalar::root(Scalar(-8), 3) == Scalar(-2), "Odd negative root.");
        rejects([] { (void)Scalar::root(Scalar(-1), 2); }, "Nonreal root rejected.");
        {
            z3::context z;
            check(Scalar(s.to_z3(z)) == s && Scalar((-s).to_z3(z)) == -s,
                  "Z3 algebraic translation preserves root.");
            z3::expr u = z.real_const("u");
            z3::solver solver(z, "QF_NRA");
            solver.add(u * u == 2 && u < 0);
            check(solver.check() == z3::sat, "Exact algebraic model available.");
            Scalar model(solver.get_model().eval(u));
            check(model == -s, "Negative model root is exact.");
            retained_model = model;
            rejects([&] { (void)Scalar(u); }, "Symbolic expression cannot become coefficient.");
        }
        check(retained_model == -s && Scalar(retained_model.str()) == -s,
              "Coefficient outlives its solver context.");
        auto ring = make_ring({"X", "Y", "Z"});
        Poly X = Poly::variable(ring, 0), Y = Poly::variable(ring, 1), Z = Poly::variable(ring, 2);
        Poly one(ring, Scalar(1)), zero(ring);
        check(Poly::generate(ring, 4,
                             [](size_t i, Exponent &e, Scalar &c) {
                                 e = {static_cast<unsigned long>(i % 2), 0, 0};
                                 c = Scalar(1);
                             }) == (one + X) * Scalar(2),
              "Streaming rational terms are sorted and combined exactly.");
        check(Poly::generate(ring, 4,
                             [&](size_t i, Exponent &e, Scalar &c) {
                                 e = {1, 0, 0};
                                 c = i < 2 ? Scalar(1) : i == 2 ? s : -s;
                             }) == X * Scalar(2),
              "Streaming algebraic cancellation preserves prior duplicate rational terms.");
        auto generated_algebraic = Poly::generate(ring, 2, [&](size_t i, Exponent &e, Scalar &c) {
            e = {static_cast<unsigned long>(i), 0, 0};
            c = i == 0 ? s : t;
        });
        check(generated_algebraic == one * s + X * t,
              "Streaming terms preserve distinct exact algebraic embeddings.");
        check(Poly::generate(ring, 0, [](size_t, Exponent &, Scalar &) {}).is_zero(),
              "Empty streaming polynomial.");
        auto specialized =
            RationalFunction(one + X * Y, one - X).substitute_scalars({{1, Scalar(-1)}});
        check(specialized.numerator.is_one() && specialized.denominator.is_one(),
              "Specialization creates a rational common factor.");
        check(RationalFunction(zero, X).reduced().denominator.is_one(),
              "Zero rational function has unit denominator.");
        {
            auto repeated_names = make_ring({"a", "a"});
            z3::context ctx;
            auto difference = Poly::variable(repeated_names, 0) - Poly::variable(repeated_names, 1);
            check(Scalar(difference.to_z3(ctx, {ctx.real_val(2), ctx.real_val(3)}).simplify()) ==
                      Scalar(-1),
                  "Same-named generator identities remain distinct.");
            rejects([&] { (void)difference.to_z3(ctx, {}); },
                    "Unbound polynomial generators are rejected.");
        }
        Poly a = X * X - one * Scalar(2), b = X - one * s;
        check(gcd(a, b) == b.monic(), "Algebraic specialization common factor.");
        auto quotient = RationalFunction(a, b).reduced();
        check(quotient.denominator.is_one() && quotient.numerator == X + one * s,
              "(X squared minus 2)/(X minus sqrt 2).");
        Poly common = X + Y * s + one * t;
        Poly left = common * (X * Y + Z + one);
        Poly right = common * (Y * Z + X + one * s);
        check(gcd(left, right) == common.monic(),
              "Multivariate GCD with multiple algebraic generators.");
        check(exact_quotient(left, common) == X * Y + Z + one,
              "Exact multivariate algebraic quotient.");
        check(gcd(zero, common) == common.monic(), "Zero polynomial GCD.");
        check(gcd(common, one).is_one(), "Constant polynomial GCD.");
        check(gcd(common, common * common) == common.monic(), "Repeated algebraic factor GCD.");
        rejects([&] { (void)exact_quotient(X, Y); }, "Inexact rational quotient rejected.");
        rejects([&] { (void)exact_quotient(X + one * s, Y); },
                "Inexact algebraic quotient rejected.");
        rejects([&] { (void)exact_quotient(X, zero); }, "Zero polynomial divisor rejected.");
        check((X * Y).shifted(0, -1) == Y, "Exact guarded monomial division.");
        {
            const auto umax = std::numeric_limits<unsigned long>::max();
            const auto lmax = std::numeric_limits<long>::max();
            const auto lmin = std::numeric_limits<long>::min();
            const auto magnitude = static_cast<unsigned long>(-(lmin + 1)) + 1;
            auto source = make_ring({"x", "y"});
            auto target = make_ring({"z"});
            auto boundary = Poly::monomial(source, {umax, 0});
            check(boundary.terms().begin()->first[0] == umax,
                  "Unsigned exponent boundary is retained exactly.");
            check(boundary.rebind(source, {0, 1}) == boundary,
                  "Injective map preserves boundary exponent.");
            check(Poly::monomial(source, {umax - 1, 1}).rebind(target, {0, 0}) ==
                      Poly::monomial(target, {umax}),
                  "Noninjective exponent sum at boundary is exact.");
            rejects_as<CapacityError>(
                [&] { (void)Poly::monomial(source, {umax, 1}).rebind(target, {0, 0}); },
                "Noninjective exponent overflow cannot wrap to zero.");
            auto three = make_ring({"x", "y", "w"});
            check(Poly::monomial(three, {umax, 1, 1}).rebind(target, {0, 0, -1}).is_zero(),
                  "A zero-specialized term is discarded before unused exponent sums.");
            check(Poly::monomial(source, {static_cast<unsigned long>(lmax), 0})
                          .shifted(0, 1)
                          .terms()
                          .begin()
                          ->first[0] == static_cast<unsigned long>(lmax) + 1,
                  "Positive shift across signed boundary remains exact.");
            check(boundary.shifted(0, 0) == boundary, "Zero shift preserves unsigned boundary.");
            rejects_as<CapacityError>([&] { (void)boundary.shifted(0, 1); },
                                      "Positive shift exceeding unsigned boundary is explicit.");
            check(Poly::monomial(source, {magnitude, 0}).shifted(0, lmin).is_one(),
                  "LONG_MIN shift divides an exact matching monomial.");
            check(boundary.shifted(0, lmin).terms().begin()->first[0] == umax - magnitude,
                  "LONG_MIN shift avoids signed negation and exponent narrowing.");
            rejects_as<std::domain_error>(
                [&] { (void)Poly::monomial(source, {magnitude - 1, 0}).shifted(0, lmin); },
                "Inexact LONG_MIN monomial division is rejected.");
            check(Poly(source).shifted(0, lmin).is_zero(), "LONG_MIN shift of zero.");
            rejects_as<CapacityError>([&] { (void)boundary.degree(0); },
                                      "Signed degree narrowing is guarded.");
            check(boundary.degree(1) == 0, "Representable degree survives another huge degree.");
            rejects_as<CapacityError>(
                [&] { (void)(boundary * Scalar::root(Scalar(2), 2)).degree(0); },
                "Algebraic signed degree narrowing is guarded.");
            rejects_as<CapacityError>([&] { (void)(boundary * Poly::variable(source, 0)); },
                                      "Rational product exponent capacity is explicit.");
            rejects_as<CapacityError>([&] { (void)(boundary * (Poly::variable(source, 0) * s)); },
                                      "Algebraic exponent addition is checked.");
            rejects_as<CapacityError>([&] { (void)boundary.pow(2); },
                                      "Rational exponent multiplication is checked.");
            rejects_as<CapacityError>([&] { (void)(boundary * s).pow(2); },
                                      "Algebraic exponent multiplication is checked.");
            fmpq_mpoly_t external;
            fmpq_mpoly_init(external, source->native);
            fmpq_mpoly_mul(external, boundary.native(), boundary.native(), source->native);
            rejects_as<CapacityError>([&] { (void)Poly::from_native(source, external); },
                                      "Native-to-wrapper exponent narrowing is guarded.");
            fmpq_mpoly_clear(external, source->native);
        }
        check(zero.shifted(0, -3).is_zero(), "Guarded division of zero.");
        rejects([&] { (void)(X + one).shifted(0, -1); },
                "Guarded division cannot drop low coefficients.");
        check((X * X * Y + X * Z + one).coefficient(0, 1) == Z, "Exact coefficient projection.");
        check((X + Y).substitute(std::map<size_t, Poly>{{0, Y}, {1, X}}) == X + Y,
              "Simultaneous polynomial substitution.");
        check((X + Y).substitute(std::map<size_t, Poly>{{0, Y}, {1, one}}) == Y + one,
              "Inserted terms are not substituted twice.");
        {
            const std::vector<Poly> variables{X, Y, Z};
            for (size_t i = 0; i < variables.size(); ++i) {
                const auto &v = variables[i];
                const auto &u = variables[(i + 1) % variables.size()];
                const auto &w = variables[(i + 2) % variables.size()];
                for (long seed = -3; seed <= 3; ++seed) {
                    const Poly p0 = u.pow(2) * Scalar(seed, 3) + w + one * Scalar(seed + 1);
                    const Poly p1 = u * w * Scalar(seed - 1, 2) + u + one;
                    const Poly input = p0 + v * p1;
                    for (const Poly &replacement :
                         {zero, one, one * Scalar(-2, 3), v, v + u, v * v - u * w, -p0})
                        check_substitution(input, {{i, replacement}},
                                           "Degree-one substitution equals exact term expansion.");
                    check_substitution(p0, {{i, v + w}},
                                       "Independent polynomial survives a validated substitution.");
                    check_substitution(
                        input + v.pow(3), {{i, v + u}},
                        "Higher-degree substitution retains the exact general path.");
                    check_substitution(input * s, {{i, v + u}},
                                       "Algebraic input retains the exact general path.");
                    check_substitution(input, {{i, v * s + u * t}},
                                       "Algebraic replacement retains the exact general path.");
                }
            }
            check_substitution(zero, {{0, X + Y}}, "Zero polynomial substitution.");
            check_substitution(one * Scalar(3, 7), {{1, X * Y}},
                               "Constant polynomial substitution.");
            check_substitution(Y + X, {{0, -Y}}, "Coefficient blocks cancel exactly.");
            check_substitution(X + X * Y + Z, {{0, Y}, {1, X + Z}},
                               "Multiple replacements retain simultaneous semantics.");
            check_substitution(X + Y * Z, {}, "Empty substitution preserves the polynomial.");
            check((one + X * Y).substitute(std::map<size_t, Poly>{{0, X + Y}}) == one + (X + Y) * Y,
                  "The replacement's original generator is not recursively substituted.");
            rejects_as<std::out_of_range>(
                [&] { (void)zero.substitute(std::map<size_t, Poly>{{3, one}}); },
                "Zero input does not bypass generator validation.");
            rejects_as<std::out_of_range>(
                [&] { (void)one.substitute(std::map<size_t, Poly>{{3, one}}); },
                "Constant input does not bypass generator validation.");
            auto unrelated = make_ring({"X", "Y", "Z"});
            rejects_as<std::invalid_argument>(
                [&] {
                    (void)zero.substitute(std::map<size_t, Poly>{{0, Poly(unrelated, Scalar(1))}});
                },
                "Zero input does not bypass ring identity validation.");
            rejects_as<std::invalid_argument>(
                [&] {
                    (void)Y.substitute(std::map<size_t, Poly>{{0, Poly(unrelated, Scalar(1))}});
                },
                "Independent input does not bypass ring identity validation.");
            const auto maximum = std::numeric_limits<unsigned long>::max();
            const Poly high = Poly::monomial(ring, {maximum, 0, 0});
            check_substitution(high, {{0, X}}, "Unsigned-boundary identity substitution.");
            check_substitution(high, {{0, one}}, "Unsigned-boundary constant substitution.");
            check_substitution(high, {{0, zero}}, "Unsigned-boundary zero substitution.");
            check_substitution(high, {{1, X + Y}},
                               "Unsigned degree in another generator preserves the fallback.");
            const Poly high_linear = Poly::monomial(ring, {1, maximum, 0}) + Z;
            check_substitution(high_linear, {{0, X}},
                               "Degree-one input with another unsigned-boundary degree.");
            rejects_as<CapacityError>(
                [&] { (void)high_linear.substitute(std::map<size_t, Poly>{{0, Y}}); },
                "Degree-one substitution retains exponent-capacity checks.");
        }
        check((X + Y).substitute_scalars({{0, s}, {1, -s}}).is_zero(),
              "Exact algebraic specialization cancellation.");
        check((X + Y).compare(Y + X) == 0, "Native identity ignores construction order.");
        check((X * s).compare(X * (-s)) != 0, "Native identity distinguishes real conjugates.");
        check((X * s).compare(X * (Scalar::root(Scalar(8), 2) / Scalar(2))) == 0,
              "Native identity preserves equivalent algebraic embeddings.");
        check((X * s + X * (-s)).compare(zero) == 0,
              "Rationalized coefficient maps return canonical rational identity.");
        const std::vector<Poly> ordered_samples{zero, one, X, Y, X + Y, X * s, X * (-s), X * t};
        for (const auto &a : ordered_samples)
            for (const auto &b : ordered_samples) {
                check((a.compare(b) == 0) == (a == b), "Exact comparator agrees with equality.");
                check((a.compare(b) < 0) == (b.compare(a) > 0), "Exact comparator antisymmetry.");
                for (const auto &c : ordered_samples)
                    if (a.compare(b) < 0 && b.compare(c) < 0)
                        check(a.compare(c) < 0, "Exact comparator transitivity across domains.");
            }
        auto small = make_ring({"renamed"});
        check((X * Y + Z).rebind(small, {0, 0, -1}) == Poly::variable(small, 0).pow(2),
              "Generator rebinding and zero specialization.");
        rejects([&] { (void)(X + Poly::variable(make_ring({"X", "Y", "Z"}), 0)); },
                "Different symbol identities cannot alias by printed names.");
        RationalFunction geometric(one, one - X * Scalar(1, 2));
        RationalFunction rf =
            (X * X + one).substitute(std::map<size_t, RationalFunction>{{0, geometric}});
        check(rf == geometric * geometric + RationalFunction(one),
              "Rational composition uses exact common denominator.");
        RationalFunction ratio(X + Y, one - X);
        check(ratio.normalized_at_origin().denominator.constant().is_one(),
              "FPS normalization at origin.");
        rejects([&] { (void)RationalFunction(one, X).normalized_at_origin(); },
                "Noninvertible FPS denominator rejected.");
        {
            const unsigned before = factorization_calls;
            auto factor_zero = full_factorization(zero);
            check(factor_zero.status == FactorizationStatus::not_applicable &&
                      factor_zero.factors.empty(),
                  "Zero never yields an empty successful factorization.");
            for (const Scalar &scalar : {Scalar(1), Scalar(-7, 3)}) {
                auto constant = full_factorization(Poly(ring, scalar));
                check(constant.status == FactorizationStatus::complete &&
                          constant.constant == scalar && constant.factors.empty(),
                      "A nonzero rational constant has a complete scalar factorization.");
            }
            for (const Poly &input : {common, Poly(ring, s)}) {
                auto algebraic = full_factorization(input);
                check(algebraic.status == FactorizationStatus::not_applicable &&
                          algebraic.factors.empty(),
                      "Nonrational coefficient factorization is explicitly inapplicable.");
            }
            check(factorization_calls == before,
                  "Constants, zero, and algebraic inputs do not enter rational factorization.");
            const Poly repeated = (one - X).pow(3) * (one + Y).pow(2) * Scalar(-7, 11);
            for (const Poly &input :
                 {repeated, (X * Scalar(2) + one).pow(2) * (Y * Scalar(3) - one) * Scalar(5, 7),
                  X.pow(4), one + X.pow(2) + Y.pow(2)}) {
                auto factors = full_factorization(input);
                check(factors.status == FactorizationStatus::complete &&
                          !factors.constant.is_zero() && !factors.factors.empty(),
                      "Nonconstant rational full factorization has nonempty complete output.");
                Poly product(ring, factors.constant);
                for (size_t i = 0; i < factors.factors.size(); ++i) {
                    const auto &factor = factors.factors[i];
                    check(!factor.base.is_constant() && factor.multiplicity > 0,
                          "Full factorization has only nonconstant positive-multiplicity bases.");
                    for (size_t j = 0; j < i; ++j)
                        check(factor.base.monic() != factors.factors[j].base.monic(),
                              "Repeated irreducible factors occur only once.");
                    product = product * factor.base.pow(factor.multiplicity);
                }
                check(product == input, "Scalar and multiplicities reconstruct the exact input.");
            }
            auto factors = full_factorization(repeated);
            check(factors.factors.size() == 2, "Repeated product has two distinct bases.");
            for (const auto &factor : factors.factors) {
                if (factor.base.monic() == (one - X).monic())
                    check(factor.multiplicity == 3, "First repeated factor retains multiplicity.");
                else {
                    check(factor.base.monic() == (one + Y).monic(),
                          "Second factor has the expected exact base.");
                    check(factor.multiplicity == 2, "Second repeated factor retains multiplicity.");
                }
            }
            fail_next_factorization = true;
            auto failed = full_factorization(repeated);
            check(!fail_next_factorization && failed.status == FactorizationStatus::failed &&
                      failed.factors.empty() && failed.constant.is_zero(),
                  "Failed backend output is discarded even if it contains plausible factors.");
            check(full_factorization(repeated).status == FactorizationStatus::complete,
                  "A failed attempt does not affect subsequent factorization.");
        }
        {
            auto empty = make_ring({});
            Poly c(empty, s), d(empty, Scalar(2));
            check((c * c) == d, "Zero-generator coefficient ring.");
        }
        {
            std::vector<std::string> names;
            for (int i = 0; i < 40; ++i)
                names.push_back("v" + std::to_string(i));
            auto wide = make_ring(names);
            Poly x = Poly::variable(wide, 0), y = Poly::variable(wide, 1);
            Poly p = Poly::variable(wide, 2), q = Poly::variable(wide, 39);
            Poly factor = x + y;
            Poly numerator = factor * (p * x + q * y + p * q);
            check(gcd(numerator, factor) == factor.monic(), "Wide-ring coefficient-content GCD.");
            check(gcd(p * factor * x + q * y, factor).is_one(),
                  "Every omitted-parameter coefficient participates in GCD.");
            check(gcd(p * p * factor + p * q * factor * x + q.pow(3) * factor * y, factor) ==
                      factor.monic(),
                  "Distinct parameter monomials remain distinct coefficient groups.");
            check(exact_quotient(numerator, gcd(numerator, factor)) == p * x + q * y + p * q,
                  "Content GCD lifts with exact original symbol identities.");
        }
        // Generated exact-factor cases exercise recursive contents as well as
        // primitive remainders, including factors independent of the main variable.
        for (int i = 1; i <= 8; ++i) {
            Poly f = X + Y * s + Z * Scalar(i) + one * t;
            Poly g = X * Y + one * Scalar(i + 1);
            Poly h = Z * Z + one * Scalar(i + 2);
            check(gcd(f * g, f * h) == f.monic(), "Generated three-variable algebraic GCD.");
            Poly content = Y + one * (s + Scalar(i));
            check(gcd(content * (X + one), content * (X + one * Scalar(2))) == content.monic(),
                  "Recursive polynomial content.");
            check(exact_quotient(f * f * g, f * g) == f, "Generated exact algebraic quotient.");
        }
        std::cout << "Algebra: " << checks << " checks passed.\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "Algebra failure after " << checks << " checks: " << e.what() << '\n';
        return 1;
    }
}
