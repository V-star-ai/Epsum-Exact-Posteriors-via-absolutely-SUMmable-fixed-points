/** Native syntax and exact normalization for sequential ReDiP programs.
 * Natural literals retain monus semantics; rational literals are never rounded.
 * Program identifiers are kept separate from algebraic-ring variable names.
 */
#pragma once

#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace redip::frontend {

class FrontendError : public std::invalid_argument {
  public:
    using std::invalid_argument::invalid_argument;
};

struct Expr;
using ExprPtr = std::shared_ptr<const Expr>;

struct Expr {
    enum class Kind { Natural, Rational, Boolean, Variable, Unary, Binary, Call, Categorical };
    Kind kind;
    std::string text;
    std::vector<ExprPtr> args;
    std::vector<std::pair<ExprPtr, ExprPtr>> outcomes;
};

/** Construct normalized syntax nodes. No evaluation or mutation is performed. */
ExprPtr expression(Expr::Kind kind, std::string text = {}, std::vector<ExprPtr> args = {});
ExprPtr natural(const std::string &value);
ExprPtr natural(unsigned long value);
ExprPtr variable(const std::string &name);
ExprPtr boolean(bool value);
ExprPtr unary(const std::string &operation, ExprPtr argument);
ExprPtr binary(const std::string &operation, ExprPtr left, ExprPtr right);

struct Instruction {
    enum class Kind { Skip, Assignment, If, Choice };
    Kind kind = Kind::Skip;
    std::string target;
    ExprPtr expr;
    std::vector<Instruction> lhs;
    std::vector<Instruction> rhs;
};

struct Loop {
    ExprPtr guard;
    std::vector<Instruction> body;
};

using Statement = std::variant<Instruction, Loop>;

struct Program {
    std::vector<std::string> variables;
    std::vector<Instruction> initializers;
    std::vector<Statement> statements;
    std::string source;
    // Original literal RHS assignments, counted before normalization or lowering.
    size_t literal_assignments_initialization = 0;
    size_t literal_assignments_body = 0;
};

struct ProgramBlock {
    ExprPtr guard;
    std::vector<Instruction> body;

    bool is_loop() const { return static_cast<bool>(guard); }
};

/** Exact scalar evaluation; a type/domain error raises FrontendError. */
std::string natural_constant(const ExprPtr &expr);
std::string rational_constant(const ExprPtr &expr);
/** Checked conversion for algorithms whose degree representation is bounded. */
unsigned long natural_ulong(const ExprPtr &expr);
/** Calls returned by parse_program already contain bound positional arguments. */
const std::vector<ExprPtr> &call_arguments(const ExprPtr &expr);
/** Normalize guards to Boolean combinations of variable-versus-natural '<'. */
ExprPtr normalize_guard(const ExprPtr &expr);
ExprPtr negate(const ExprPtr &expr);
Program parse_program(const std::string &code, const std::string &source = {});
Program parse_file(const std::string &path);
/** Group adjacent loop-free statements and keep each top-level loop separate. */
std::vector<ProgramBlock> split_program(const Program &program);

} // namespace redip::frontend
