#include "semantics/transformer.hpp"
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace redip;
using namespace redip::frontend;
using redip::semantics::Transformer;

namespace {
int completed = 0;
void require(bool value, const std::string &message) {
    if (!value)
        throw std::runtime_error(message);
}
void test(const std::string &name, const std::function<void()> &action) {
    try {
        action();
        ++completed;
    } catch (const std::exception &error) {
        throw std::runtime_error(name + ": " + error.what());
    }
}
void equal(const RationalFunction &actual, const RationalFunction &expected) {
    require(actual == expected, "Expected " + expected.str() + ", received " + actual.str());
}
struct Fixture {
    RingPtr ring = make_ring({"X", "Y", "A", "B"});
    RationalFunction X{Poly::variable(ring, 0)}, Y{Poly::variable(ring, 1)};
    RationalFunction A{Poly::variable(ring, 2)}, B{Poly::variable(ring, 3)};
    RationalFunction c(long n) const {
        return RationalFunction(ring, Scalar(n));
    }
    RationalFunction c(long n, unsigned long d) const {
        return RationalFunction(ring, Scalar(n, d));
    }
    Transformer transformer() const {
        return Transformer(ring, {"x", "y"});
    }
    std::vector<Instruction> statements(const std::string &code) const {
        return split_program(parse_program("nat x:=0; nat y:=0; " + code)).front().body;
    }
    ExprPtr guard(const std::string &code) const {
        return split_program(parse_program("nat x:=0; nat y:=0; while(" + code + "){skip;}"))
            .front().guard;
    }
    RationalFunction assignment(const std::string &code, const RationalFunction &initial) const {
        auto t = transformer();
        return t.transform(statements(code), initial);
    }
};
bool condition_present(const Transformer &t, const Poly &expected) {
    auto value = expected.is_zero() ? expected : expected.monic();
    for (const auto &condition : t.validity)
        if (condition == value)
            return true;
    return false;
}
} // namespace

int main() {
    try {
        Fixture f;
        const auto &X = f.X, &Y = f.Y, &A = f.A, &B = f.B;
        auto C = [&](long n) { return f.c(n); };
        test("running example fixed point and posterior", [&] {
            auto program = parse_program("nat x:=1; nat y:=0; while(x>0) {"
                                         "{x:=x-1; y:=y+1;} [2/3] {x:=x+1; y:=0;} }");
            const auto loop = split_program(program).front();
            auto t = f.transformer();
            auto candidate = (C(6) * X + C(4) * Y - C(2) * X * Y) / ((C(2) - X) * (C(3) - Y));
            auto initial = t.transform(program.initializers, C(1));
            auto continuation = t.transform(loop.body, t.restrict(candidate, loop.guard));
            equal(initial + continuation, candidate);
            equal(candidate - t.restrict(candidate, loop.guard), C(2) * Y / (C(3) - Y));
        });
        test("reset records remaining-variable constant coefficient", [&] {
            auto t = f.transformer();
            auto initial = (A * X + B) / (C(1) + X + A * Y);
            equal(t.transform(f.statements("y:=2;"), initial),
                  Y.pow(2) * (A * X + B) / (C(1) + X + A));
            require(condition_present(t, (C(1) + A).numerator),
                    "Missing reset validity condition.");
        });
        test("specialization does not hide reset validity", [&] {
            auto t = f.transformer();
            auto value =
                t.transform(f.statements("y:=0;"), (C(1) + A * Y) / (C(1) + A * Y + X));
            equal(value, (C(1) + A) / (C(1) + A + X));
            require(condition_present(t, (C(1) + A).numerator),
                    "Missing specialization condition.");
        });
        test("saturated decrement multiple low states", [&] {
            equal(f.assignment("x:=x-2;", C(1) + C(2) * X + C(3) * X.pow(2) + C(4) * X.pow(3)),
                  C(6) + C(4) * X);
        });
        test("signed measure saturated decrement", [&] {
            equal(f.assignment("x:=x-1;", C(2) - C(3) * X + C(5) * X.pow(2)), C(-1) + C(5) * X);
        });
        test("Boolean union and finite recurrence", [&] {
            auto t = f.transformer();
            auto actual = t.restrict(C(1) / ((C(2) - X) * (C(3) - Y)), f.guard("x<2 || y=0"));
            auto expected = (f.c(1, 2) + X / C(4)) / (C(3) - Y) + X.pow(2) / (C(12) * (C(2) - X));
            equal(actual, expected);
        });
        test("Boolean intersection and complement", [&] {
            auto t = f.transformer();
            auto initial = C(1) / ((C(2) - X) * (C(3) - Y));
            equal(t.restrict(initial, f.guard("x<2 & y<1")), f.c(1, 6) + X / C(12));
            equal(t.restrict(initial, f.guard("not (x<2 & y<1)")), initial - f.c(1, 6) - X / C(12));
        });
        test("direct iid uses old distinct source", [&] {
            equal(f.assignment("x:=iid(bernoulli(1/2),y);", X.pow(3) * Y.pow(2)),
                  Y.pow(2) * ((C(1) + X) / C(2)).pow(2));
        });
        test("direct iid reads old target count", [&] {
            equal(f.assignment("x:=iid(bernoulli(1/2),x);", X.pow(2) * Y),
                  Y * ((C(1) + X) / C(2)).pow(2));
        });
        test("additive iid reads old target count", [&] {
            equal(f.assignment("x:=x+iid(bernoulli(1/2),x);", X.pow(2) * Y),
                  X.pow(2) * Y * ((C(1) + X) / C(2)).pow(2));
        });
        test("nested stochastic increment reads one original state", [&] {
            equal(f.assignment("x:=x+y+iid(bernoulli(1/2),x)+geometric(1/2);", X.pow(2) * Y.pow(3)),
                  X.pow(5) * Y.pow(3) * ((C(1) + X) / C(2)).pow(2) / (C(2) - X));
        });
        test("deterministic iid with affine increment", [&] {
            equal(f.assignment("x:=x+iid(2,y)+3*x+1;", X.pow(2) * Y.pow(3)), X.pow(15) * Y.pow(3));
        });
        test("geometric is zero based",
             [&] { equal(f.assignment("x:=geometric(1/2);", X.pow(7) * Y), Y / (C(2) - X)); });
        test("zero branch imposes no reset obligation", [&] {
            auto t = f.transformer();
            auto initial = C(1) / (C(1) + A * Y);
            equal(t.transform(f.statements("{y:=0;} [0.0] {skip;}"), initial), initial);
            require(t.validity.empty(), "Zero-probability branch contributed Gamma.");
        });
        test("unit branch ignores other reset obligation", [&] {
            auto t = f.transformer();
            auto initial = C(1) / (C(1) + A * Y);
            equal(t.transform(f.statements("{skip;} [1.0] {y:=0;}"), initial), initial);
            require(t.validity.empty(), "Unreachable probabilistic branch contributed Gamma.");
        });
        test("rational sum decrement and reset", [&] {
            auto initial = C(1) / (C(2) - X) + C(1) / (C(3) - X);
            equal(f.assignment("x:=x-1;", initial),
                  f.c(5, 6) + C(1) / (C(2) * (C(2) - X)) + C(1) / (C(3) * (C(3) - X)));
            equal(f.assignment("x:=1;", initial), C(3) * X / C(2));
        });
        test("impossible marginal domain survives", [&] {
            auto t = f.transformer();
            equal(t.transform(f.statements("y:=0;"), (X + C(1)) / (Y - C(1))), C(0));
            require(condition_present(t, Poly(f.ring)), "Lost identically false Gamma.");
        });
        test("identity increment retains symbolic denominator", [&] {
            auto t = f.transformer();
            auto initial = A / (A + X);
            equal(t.transform(f.statements("x:=x+1;"), initial), A * X / (A + X));
            require(condition_present(t, A.numerator), "Lost unchanged domain.");
        });
        test("zero measure reset and increment", [&] {
            for (const auto &instruction : {"y:=0;", "x:=x+1;"}) {
                auto t = f.transformer();
                equal(t.transform(f.statements(instruction), C(0)), C(0));
                require(t.validity.empty(), "Zero measure acquired a false obligation.");
            }
        });
        test("binomial and inclusive uniform distributions", [&] {
            equal(f.assignment("x:=binomial(3,1/3);", Y), Y * ((C(2) + X) / C(3)).pow(3));
            equal(f.assignment("x:=unif(2,4);", Y), Y * (X.pow(2) + X.pow(3) + X.pow(4)) / C(3));
        });
        test("direct literal-count iid resets target", [&] {
            equal(f.assignment("x:=iid(bernoulli(1/2),2);", X.pow(4) * Y),
                  Y * ((C(1) + X) / C(2)).pow(2));
            equal(f.assignment("x:=x+iid(bernoulli(1/2),2);", X.pow(4) * Y),
                  X.pow(4) * Y * ((C(1) + X) / C(2)).pow(2));
        });
        test("categorical direct and iid semantics", [&] {
            auto pgf = (C(1) + C(2) * X.pow(2)) / C(3);
            equal(f.assignment("x:=0:1/3+2:2/3;", X.pow(7) * Y), pgf * Y);
            equal(f.assignment("x:=iid(0:1/3+2:2/3,y);", X.pow(7) * Y.pow(3)),
                  pgf.pow(3) * Y.pow(3));
        });
        test("finite signed measures satisfy the explicit transition kernel", [&] {
            for (unsigned long amount = 0; amount < 6; ++amount) {
                auto input = C(0), expected = C(0);
                for (unsigned long state = 0; state < 8; ++state) {
                    auto weight = f.c(state % 2 ? -static_cast<long>(state + 1)
                                                : static_cast<long>(state + 1),
                                      7);
                    input = input + weight * X.pow(state) * Y.pow(state % 3);
                    expected = expected + weight * X.pow(state >= amount ? state - amount : 0) *
                                              Y.pow(state % 3);
                }
                equal(f.assignment("x:=x-" + std::to_string(amount) + ";", input), expected);
            }
        });
        test("program variable names and order are independent of ring print names", [&] {
            auto program = parse_program("nat right:=2; nat left:=3; "
                                         "while (false) {skip;}");
            Transformer t(f.ring, program.variables);
            equal(t.transform(program.initializers, C(1)), X.pow(2) * Y.pow(3));
            auto renamed = parse_program("nat north:=2; nat west:=3; "
                                         "while (false) {skip;}");
            Transformer u(f.ring, renamed.variables);
            equal(u.transform(renamed.initializers, C(1)), X.pow(2) * Y.pow(3));
        });
        test("affine assignment reads source and old target", [&] {
            equal(f.assignment("x:=x+x+3*y+1;", X.pow(2) * Y.pow(3)), X.pow(14) * Y.pow(3));
            equal(f.assignment("x:=x+y;", X.pow(2) * Y.pow(3)), X.pow(5) * Y.pow(3));
        });
        test("conditional partitions measure", [&] {
            equal(
                f.assignment("if (x<2) {x:=0;} else {x:=x-1;}", C(1) + C(2) * X + C(3) * X.pow(2)),
                C(3) + C(3) * X);
        });
        test("Taylor coefficient identity with parameter denominators", [&] {
            std::vector<std::pair<RationalFunction, unsigned long>> examples = {
                {(C(1) + A * X + B * X.pow(3)) / (C(1) - X - X.pow(2)), 8},
                {(A + X * Y) / (A + Y + B * X + X.pow(3)), 5},
                {(C(1) + X.pow(2)) / (C(1) - Y * X).pow(3), 7},
                {(X + Y) / (C(1) + X.pow(10)), 6}};
            for (const auto &[value, count] : examples) {
                auto t = f.transformer();
                auto coeffs = t.coefficients(value, 0, count);
                for (unsigned long i = 0; i < count; ++i) {
                    auto residual = C(0);
                    for (unsigned long j = 0; j <= i; ++j)
                        residual =
                            residual +
                            RationalFunction(value.denominator.coefficient(0, j)) * coeffs[i - j];
                    equal(residual, RationalFunction(value.numerator.coefficient(0, i)));
                }
            }
        });
        test("Taylor Gamma before constant cancellation", [&] {
            auto t = f.transformer();
            auto values = t.coefficients((A * (C(1) + Y) + X) / (A * (C(1) + Y)), 0, 2);
            equal(values[0], C(1));
            equal(values[1], C(1) / (A * (C(1) + Y)));
            require(condition_present(t, A.numerator), "Taylor division lost Gamma.");
        });
        test("undefined Taylor denominator is explicit error", [&] {
            auto t = f.transformer();
            bool caught = false;
            try {
                t.coefficients(C(1) / X, 0, 2);
            } catch (const redip::semantics::SemanticError &) {
                caught = true;
            }
            require(caught && condition_present(t, Poly(f.ring)), "Undefined FPS was accepted.");
        });
        test("restriction independently matches truncated product", [&] {
            std::vector<std::pair<RationalFunction, unsigned long>> examples = {
                {(C(1) + A * X + B * X.pow(4)) / (C(1) - X - X.pow(2)), 6},
                {(A + X * Y) / (A + Y + B * X + X.pow(3)), 4},
                {(A + X * Y + B * X.pow(7)) / (A + Y).pow(2), 5},
                {(C(1) + X) / (C(1) + X.pow(10)), 6}};
            for (const auto &[value, bound] : examples) {
                auto t = f.transformer();
                auto actual = t.below(value, 0, bound);
                require(actual.denominator.degree(0) <= 0,
                        "Restriction denominator depends on bounded variable.");
                require(actual.numerator.degree(0) < static_cast<long>(bound),
                        "Restriction exceeds bound.");
                auto residual = actual * RationalFunction(value.denominator) -
                                RationalFunction(value.numerator);
                for (unsigned long i = 0; i < bound; ++i)
                    require(residual.numerator.coefficient(0, i).is_zero(),
                            "Truncated product disagrees with numerator.");
            }
        });
        test("zero numerator restriction preserves raw domain", [&] {
            auto t = f.transformer();
            RationalFunction raw(Poly(f.ring), (A + Y).numerator, false);
            equal(t.below(raw, 0, 3), C(0));
            require(condition_present(t, A.numerator), "Raw zero cancellation lost domain.");
        });
        test("exact algebraic series and signed arithmetic", [&] {
            auto t = f.transformer();
            Scalar alpha = Scalar::root(Scalar(2), 2);
            auto a = RationalFunction(f.ring, alpha);
            auto values = t.coefficients(C(1) / (C(1) - a * X), 0, 5);
            equal(values[0], C(1));
            equal(values[1], a);
            equal(values[2], C(2));
            equal(values[3], C(2) * a);
            equal(values[4], C(4));
            equal(t.below(C(1) / (C(1) - a * X), 0, 4),
                  C(1) + a * X + C(2) * X.pow(2) + C(2) * a * X.pow(3));
            equal(f.assignment("x:=x+1;", (a * a - C(2)) * X + C(1)), X);
        });
        test("distinct generators with identical printable names", [&] {
            auto ring = make_ring({"X", "a", "a"});
            RationalFunction x(Poly::variable(ring, 0)), a(Poly::variable(ring, 1)),
                b(Poly::variable(ring, 2));
            RationalFunction one(ring, Scalar(1));
            Transformer t(ring, {"x"});
            auto values = t.coefficients((a + x * b) / (one - x), 0, 3);
            equal(values[0], a);
            equal(values[1], a + b);
            equal(values[2], a + b);
        });
        std::cout << "Semantic tests passed: " << completed << "\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "Semantic regression failed: " << error.what() << "\n";
        return 1;
    }
}
