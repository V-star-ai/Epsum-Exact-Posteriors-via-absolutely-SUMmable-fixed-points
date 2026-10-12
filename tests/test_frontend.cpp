/** Native parser regressions for exact typing and the complete supported fragment. */
#include "frontend/program.hpp"

#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace redip::frontend;
namespace {
std::size_t checks = 0;
void check(bool condition, const std::string &message) {
    ++checks;
    if (!condition)
        throw std::runtime_error(message);
}
void rejected(const std::string &source) {
    try {
        (void)parse_program(source);
    } catch (const FrontendError &) {
        ++checks;
        return;
    }
    throw std::runtime_error("Unexpectedly accepted: " + source);
}
bool evaluate_guard(const ExprPtr &expr, const std::map<std::string, unsigned long> &state) {
    if (expr->kind == Expr::Kind::Boolean)
        return expr->text == "true";
    if (expr->kind == Expr::Kind::Unary)
        return !evaluate_guard(expr->args[0], state);
    if (expr->text == "and")
        return evaluate_guard(expr->args[0], state) && evaluate_guard(expr->args[1], state);
    if (expr->text == "or")
        return evaluate_guard(expr->args[0], state) || evaluate_guard(expr->args[1], state);
    if (expr->text == "<")
        return state.at(expr->args[0]->text) < natural_ulong(expr->args[1]);
    throw std::runtime_error("Non-normalized guard.");
}
Instruction assignment(const std::string &expr) {
    return std::get<Instruction>(parse_program("nat x:=0; nat y:=0; x := " + expr + ";")
                                     .statements.front());
}
const Loop &first_loop(const Program &program) {
    for (const auto &statement : program.statements)
        if (const auto *loop = std::get_if<Loop>(&statement))
            return *loop;
    throw std::runtime_error("Expected a loop.");
}
} // namespace

int main(int argc, char **argv) {
    try {
        const std::vector<std::pair<std::string, std::function<bool(unsigned long)>>> guards = {
            {"x > 0", [](auto x) { return x > 0; }},
            {"2 >= x", [](auto x) { return x <= 2; }},
            {"x = 2", [](auto x) { return x == 2; }},
            {"not (x = 2)", [](auto x) { return x != 2; }},
            {"x >= 1 & x <= 3", [](auto x) { return x >= 1 && x <= 3; }},
            {"x = 1 || x >= 3", [](auto x) { return x == 1 || x >= 3; }},
            {"not not (x < 3)", [](auto x) { return x < 3; }},
            {"2 < x", [](auto x) { return x > 2; }},
            {"2 > x", [](auto x) { return x < 2; }},
            {"2 <= x", [](auto x) { return x >= 2; }},
            {"2 = x", [](auto x) { return x == 2; }},
            {"false || x = 2 & true", [](auto x) { return x == 2; }},
            {"1 - 2 < 1", [](auto) { return true; }},
            {"not false", [](auto) { return true; }}};
        for (const auto &[source, predicate] : guards) {
            const auto program = parse_program("nat x:=0; while (" + source + ") { x := 0; }");
            for (unsigned long x = 0; x < 7; ++x)
                check(evaluate_guard(first_loop(program).guard, {{"x", x}}) == predicate(x),
                      "Incorrect guard: " + source);
        }

        const auto named = parse_program(R"(
      nat y:=0; nat x:=0; const p := 0.125;
      x := geometric(p := p);
      while (x > 0) { x := x - 1; y := y + iid(bernoulli(p), x); }
    )");
        check(named.variables == std::vector<std::string>({"y", "x"}),
              "Declaration order was changed.");
        check(rational_constant(std::get<Instruction>(named.statements[0]).expr->args[0]) == "1/8",
              "Decimal was not exact.");
        const auto iid = first_loop(named).body[1].expr->args[1];
        check(iid->text == "iid" && iid->args[1]->text == "x", "Named iid count was changed.");
        check(rational_constant(iid->args[0]->args[0]) == "1/8", "Constant was not substituted.");

        const std::vector<std::pair<std::string, std::string>> naturals = {
            {"1-2", "0"},     {"1+2*3", "7"},
            {"2^3^2", "512"}, {"10%3", "1"},
            {"(6*1)/3", "2"}, {"1000000000000000000000000+1", "1000000000000000000000001"}};
        for (const auto &[source, expected] : naturals)
            check(natural_constant(assignment(source).expr) == expected,
                  "Incorrect natural scalar: " + source);
        const std::vector<std::pair<std::string, std::string>> scalars = {
            {"(1-2)+1", "1"},
            {"0.125", "1/8"},
            {"1e-3", "1/1000"},
            {".5", "1/2"},
            {"5.e-1", "1/2"},
            {"1/3", "1/3"},
            {"1.0-0.5", "1/2"},
            {"2^(-1)", "1/2"},
            {"(1-2)+0.5", "1/2"},
            {"(1.0-2.0)+1.0", "0"},
            {"0.00000000000000000001", "1/100000000000000000000"}};
        for (const auto &[source, expected] : scalars) {
            const auto program =
                parse_program("nat x:=0; while (true) { {skip;}[" + source + "]{skip;} }");
            check(rational_constant(first_loop(program).body[0].expr) == expected,
                  "Incorrect rational scalar: " + source);
        }

        for (const std::string source :
             {"geometric(1)", "bernoulli(0)", "binomial(p:=1/2,n:=3)", "unif_d(end:=4,start:=2)",
              "iid(var:=x,dist:=bernoulli(1/2))", "iid(1,0)", "0:0.5+1:0.5",
              "iid(0:1/2 + 3:1/2, y)", "x", "x-3", "x+2*y+1", "1+x", "x+x", "x+geometric(1/2)",
              "x+iid(bernoulli(1/2),x)"}) {
            check(assignment(source).kind == Instruction::Kind::Assignment,
                  "Supported assignment rejected: " + source);
        }
        const auto category = assignment("0:1/3 + 2:2/3").expr;
        check(category->kind == Expr::Kind::Categorical && category->outcomes.size() == 2,
              "Categorical node missing.");
        check(category->outcomes[1].first->text == "2" &&
                  category->outcomes[1].second->text == "2/3",
              "Categorical values changed.");
        const auto chain = parse_program("const a:=2; const b:=a+3; nat x:=0; x:=b; while(false){}");
        check(std::get<Instruction>(chain.statements[0]).expr->text == "5",
              "Sequential constant substitution failed.");
        const auto forward = parse_program("const a:=b+1; const b:=2; nat x:=0; x:=a; while(false){}");
        check(std::get<Instruction>(forward.statements[0]).expr->text == "3",
              "Forward constant substitution failed.");
        const auto typed = parse_program("const a:=1; nat x:=0; x:=a/1; while(false){}");
        check(std::get<Instruction>(typed.statements[0]).expr->text == "1",
              "Constant substitution changed rational-literal typing.");
        const auto bool_constant = parse_program("const b:=false; nat x:=0; while(b){skip;}");
        check(first_loop(bool_constant).guard->text == "false",
              "Boolean constant substitution failed.");
        const auto comments =
            parse_program("# comment\nnat x:=1 // comment\n while(x>0){if(x=1){x:=0}{skip}};");
        check(first_loop(comments).body[0].kind == Instruction::Kind::If,
              "Optional semicolons/else or comments rejected.");
        const auto collision =
            parse_program("nat X0:=0; nat a0:=0; nat x_0:=0; X0:=1; while(X0>0){X0:=X0-1;a0:=a0+x_0;}");
        check(collision.variables == std::vector<std::string>({"X0", "a0", "x_0"}),
              "Program names were conflated with algebra symbols.");

        const auto initialized = parse_program(R"(
            nat n:=geometric(p:=p); nat m:=k; nat c:=0:1/3+2:2/3;
            const p:=1/2; const k:=next+1; const next:=2;
        )", "initialized.pgcl");
        check(initialized.variables == std::vector<std::string>({"n", "m", "c"}) &&
                  initialized.initializers.size() == 3,
              "Initializers do not follow declaration order.");
        check(initialized.initializers[0].target == "n" &&
                  initialized.initializers[0].expr->text == "geometric" &&
                  rational_constant(initialized.initializers[0].expr->args[0]) == "1/2",
              "An initializer did not resolve its distribution parameter.");
        check(natural_constant(initialized.initializers[1].expr) == "3",
              "An initializer did not resolve forward constants.");
        check(initialized.initializers[2].expr->kind == Expr::Kind::Categorical &&
                  initialized.initializers[2].expr->outcomes[1].first->text == "2",
              "A categorical initializer changed its outcomes.");
        check(initialized.source == "initialized.pgcl" && split_program(initialized).empty(),
              "Declarations must not become executable program blocks.");

        const auto sequential = parse_program(R"(
            nat x:=0; nat y:=1;
            x:=x+1; x:=x-1;
            while(x>0){x:=x-1;}
            x:=x+y;
            while(y>0){y:=y-1;}
        )");
        const auto blocks = split_program(sequential);
        check(blocks.size() == 4 && !blocks[0].is_loop() && blocks[1].is_loop() &&
                  !blocks[2].is_loop() && blocks[3].is_loop(),
              "Sequential statements were not split into four ordered blocks.");
        check(blocks[0].body.size() == 2 && blocks[2].body.size() == 1 &&
                  blocks[0].body[0].expr->text == "+" &&
                  blocks[0].body[1].expr->text == "-" &&
                  blocks[2].body[0].expr->args[1]->text == "y" &&
                  blocks[1].body[0].target == "x" && blocks[3].body[0].target == "y",
              "Splitting changed the statement order.");
        const auto adjacent = split_program(parse_program(
            "nat x:=0; while(false){} while(x>0){x:=x-1;} skip; x:=1;"));
        check(adjacent.size() == 3 && adjacent[0].is_loop() && adjacent[1].is_loop() &&
                  !adjacent[2].is_loop() && adjacent[2].body.size() == 2,
              "Adjacent loops or trailing loop-free statements were grouped incorrectly.");
        const auto loop_free = split_program(parse_program(
            "nat x:=0; x:=2; if(x>0){x:=x-1;}else{skip;} {x:=0;}[1/2]{skip;}"));
        check(loop_free.size() == 1 && !loop_free[0].is_loop() &&
                  loop_free[0].body.size() == 3 &&
                  loop_free[0].body[1].kind == Instruction::Kind::If &&
                  loop_free[0].body[2].kind == Instruction::Kind::Choice,
              "A loop-free program must remain a single block.");
        const auto literals = parse_program(
            "nat x:=0; nat y:=1+1; x:=1; while(false){y:=2;} x:=3;");
        check(literals.literal_assignments_initialization == 1 &&
                  literals.literal_assignments_body == 3,
              "Literal assignments were not counted across declarations and program blocks.");

        const std::vector<std::string> invalid = {
            "nat x; while(false){}",
            "nat x:=0; nat y; skip;",
            "nat x:=0; nat y:=x;",
            "nat x:=binomial(y,1/2); nat y:=3;",
            "nat x:=geometric(x);",
            "nat x:=iid(1,x);",
            "nat x:=geometric(0);",
            "nat x:=0:1/4+1:1/4;",
            "nat x:=0; skip; nat y:=0;",
            "nat x:=0; while(true){while(true){}}",
            "nat x:=0; while(true){abort;}",
            "nat x:=0; while(true){observe(x=0);}",
            "nat x:=0; while(true){x:=poisson(1);}",
            "nat x:=0; nat y:=0; while(x<y){x:=0;}",
            "nat x:=0; nat y:=0; while(true){x:=x*y;}",
            "nat x:=0; while(true){x:=geometric(0);}",
            "nat x:=0; while(true){{skip;}[3/2]{skip;}}",
            "nat x:=0; while(true){x:=0:1/2+1;}",
            "nat x[0,3]; while(true){skip;}",
            "bool x; while(true){skip;}",
            "nat x:=0; rparam p; while(true){skip;}",
            "nat x:=0; while(false){abort;}",
            "nat x:=0; while(true){{skip;}[0]{observe(true);}}",
            "nat x:=0; while(true){if(false){x:=poisson(1);}else{skip;}}",
            "nat x:=0; nat x:=0; while(false){}",
            "const x:=1; nat x:=0; while(false){}",
            "nat x:=0; const a:=x; while(false){}",
            "nat x:=0; const a:=a; while(false){}",
            "nat x:=0; const a:=b; const b:=a; while(false){}",
            "nat x:=0; while(z<1){}",
            "nat x:=0; y:=0; while(false){}",
            "const c:=1; nat x:=0; c:=0; while(false){}",
            "nat x:=0; while(true){x:=y;}",
            "nat x:=0; nat y:=0; while(true){x:=y;}",
            "nat x:=0; x:=1/1; while(false){}",
            "nat x:=0; x:=2.0; while(false){}",
            "nat x:=0; x:=-1; while(false){}",
            "nat x:=0; x:=true; while(false){}",
            "nat x:=0; x:=unif(3,2); while(false){}",
            "nat x:=0; x:=binomial(2.0,1/2); while(false){}",
            "nat x:=0; x:=bernoulli(2); while(false){}",
            "nat x:=0; x:=geometric(); while(false){}",
            "nat x:=0; x:=geometric(1/2,1/2); while(false){}",
            "nat x:=0; x:=geometric(q:=1/2); while(false){}",
            "nat x:=0; x:=geometric(1/2,p:=1/2); while(false){}",
            "nat x:=0; x:=geometric(p:=1/2,p:=1/2); while(false){}",
            "nat x:=0; x:=binomial(p:=1/2,2); while(false){}",
            "nat x:=0; x:=iid(bernoulli(1/2)); while(false){}",
            "nat x:=0; x:=iid(iid(1,2),x); while(false){}",
            "nat x:=0; x:=iid(1,x+1); while(false){}",
            "nat x:=0; x:=0:1/4+1:1/4; while(false){}",
            "nat x:=0; x:=0:1; while(false){}",
            "nat x:=0; x:=0:0+1:1; while(false){}",
            "const p:=1/2; nat x:=0; x:=0:p+1:p; while(false){}",
            "nat x:=0; x:=1/0; while(false){}",
            "nat x:=0; while(x<1.0){}",
            "nat x:=0; while(x+1<3){}",
            "nat x:=0; while(not x<1){}",
            "nat x:=0; while(true){if(true){skip;}}",
            "nat x:=0; while(true){x:=uniform(0,1);}",
            "nat x:=0; while(true){tick(1);}",
            "nat x:=0; while(true){query{skip;}}",
            "nat x:=0; while(true){x:=sample{x};}",
            "nat true:=0; while(false){}",
            "nat x:=0; while(true){x:=x+0.5;}",
            "nat x:=0; while(true){x:=x+2*(x+1);}",
            "nat x:=0; while(true){x:=x-(1/1);}",
            "nat x:=0; while(true){x:=0:1/2+(1:1/2)*2;}",
            "nat x:=0; while(true){x:=1e-;}"};
        for (const auto &source : invalid)
            rejected(source);

        {
            const std::filesystem::path root(argc > 1 ? argv[1] : ".");
            std::ifstream bounds_file(root / "template_bounds.txt");
            const auto bounds = nlohmann::json::parse(bounds_file);
            std::set<std::filesystem::path> listed;
            for (const auto &input : bounds) {
                const auto path = root / input.at("path").get<std::string>();
                check(listed.insert(path.lexically_normal()).second,
                      "The template bounds contain a duplicate path.");
                const auto program = parse_file(path.string());
                check(program.variables == input.at("variables").get<std::vector<std::string>>() &&
                          first_loop(program).guard != nullptr,
                      "Benchmark declarations do not match the template bounds.");
                check(input.at("numerator_degrees").size() == program.variables.size() &&
                          input.at("denominator_degrees").size() == program.variables.size(),
                      "Benchmark degree dimensions do not match declarations.");
            }
            std::set<std::filesystem::path> stored;
            for (const auto &entry :
                 std::filesystem::recursive_directory_iterator(root / "benchmarks"))
                if (entry.path().extension() == ".txt")
                    stored.insert(entry.path().lexically_normal());
            check(!listed.empty() && listed == stored,
                  "The template bounds must cover every program file exactly once.");
            for (const auto &entry : std::filesystem::directory_iterator(root / "tests/programs"))
                if (entry.path().extension() == ".pgcl") {
                    (void)parse_file(entry.path().string());
                    ++checks;
                }
        }
        std::cout << "Frontend: " << checks << " checks passed.\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "Frontend regression failed: " << error.what() << '\n';
        return 1;
    }
}
