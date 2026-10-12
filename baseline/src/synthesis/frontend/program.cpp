/** Exact scalar evaluation and native parsing of the supported probably syntax.
 * The precedence and literal typing follow the probably grammar.
 * Validation traverses every branch, including branches of probability zero.
 */
#include "frontend/program.hpp"
#include "algebra/algebra.hpp"

#include <gmpxx.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>

namespace redip::frontend {

ExprPtr expression(Expr::Kind kind, std::string text, std::vector<ExprPtr> args) {
    return std::make_shared<Expr>(Expr{kind, std::move(text), std::move(args), {}});
}
ExprPtr natural(const std::string &value) {
    return expression(Expr::Kind::Natural, value);
}
ExprPtr natural(unsigned long value) {
    return natural(std::to_string(value));
}
ExprPtr variable(const std::string &name) {
    return expression(Expr::Kind::Variable, name);
}
ExprPtr boolean(bool value) {
    return expression(Expr::Kind::Boolean, value ? "true" : "false");
}
ExprPtr unary(const std::string &op, ExprPtr arg) {
    return expression(Expr::Kind::Unary, op, {std::move(arg)});
}
ExprPtr binary(const std::string &op, ExprPtr lhs, ExprPtr rhs) {
    return expression(Expr::Kind::Binary, op, {std::move(lhs), std::move(rhs)});
}

namespace {
using Kind = Expr::Kind;

mpz_class checked_power(const mpz_class &base, const mpz_class &exponent) {
    if (exponent < 0)
        throw FrontendError("A constant exponent must be nonnegative.");
    if (!mpz_fits_ulong_p(exponent.get_mpz_t()))
        throw CapacityError("A constant exponent exceeds the native degree range.");
    mpz_class result;
    mpz_pow_ui(result.get_mpz_t(), base.get_mpz_t(), exponent.get_ui());
    return result;
}

mpz_class natural_value(const ExprPtr &expr) {
    if (expr->kind == Kind::Natural)
        return mpz_class(expr->text, 10);
    if (expr->kind != Kind::Binary)
        throw FrontendError("Expected a natural scalar constant.");
    const mpz_class a = natural_value(expr->args.at(0));
    const mpz_class b = natural_value(expr->args.at(1));
    if (expr->text == "+")
        return a + b;
    if (expr->text == "-")
        return a > b ? mpz_class(a - b) : mpz_class(0);
    if (expr->text == "*")
        return a * b;
    if (expr->text == "^")
        return checked_power(a, b);
    if (expr->text == "/" && b != 0 && a % b == 0)
        return a / b;
    if (expr->text == "%" && b != 0)
        return a % b;
    throw FrontendError("Expected a defined natural scalar constant.");
}

mpq_class rational_value(const ExprPtr &expr) {
    if (expr->kind == Kind::Natural || expr->kind == Kind::Rational) {
        mpq_class result(expr->text, 10);
        result.canonicalize();
        return result;
    }
    if (expr->kind == Kind::Unary && expr->text == "-")
        return -rational_value(expr->args.at(0));
    if (expr->kind != Kind::Binary)
        throw FrontendError("Expected a rational scalar constant.");
    // Natural subexpressions preserve saturated subtraction in scalar contexts.
    try {
        return mpq_class(natural_value(expr));
    } catch (const FrontendError &) {
    }
    const mpq_class a = rational_value(expr->args.at(0));
    const mpq_class b = rational_value(expr->args.at(1));
    if (expr->text == "+")
        return a + b;
    if (expr->text == "-")
        return a - b;
    if (expr->text == "*")
        return a * b;
    if (expr->text == "/") {
        if (b == 0)
            throw FrontendError("Division by zero in a scalar constant.");
        return a / b;
    }
    if (expr->text == "^" && b.get_den() == 1) {
        mpz_class exponent = b.get_num();
        const bool reciprocal = exponent < 0;
        if (reciprocal)
            exponent = -exponent;
        if (reciprocal && a == 0)
            throw FrontendError("A negative power of zero is undefined.");
        mpq_class result(checked_power(a.get_num(), exponent),
                         checked_power(a.get_den(), exponent));
        return reciprocal ? mpq_class(1) / result : result;
    }
    throw FrontendError("Expected a defined rational scalar constant.");
}

ExprPtr rational(const mpq_class &value) {
    return expression(Kind::Rational, value.get_str());
}

mpq_class decimal_value(const std::string &text) {
    const auto exponent_pos = text.find_first_of("eE");
    const std::string mantissa = text.substr(0, exponent_pos);
    mpz_class exponent = 0;
    if (exponent_pos != std::string::npos) {
        std::string exponent_text = text.substr(exponent_pos + 1);
        if (!exponent_text.empty() && exponent_text[0] == '+')
            exponent_text.erase(0, 1);
        exponent = mpz_class(exponent_text, 10);
    }
    std::string digits;
    std::size_t decimals = 0;
    bool after_point = false;
    for (char c : mantissa) {
        if (c == '.') {
            after_point = true;
            continue;
        }
        digits += c;
        if (after_point)
            ++decimals;
    }
    exponent -= mpz_class(static_cast<unsigned long>(decimals));
    mpz_class numerator(digits, 10), denominator(1);
    if (exponent >= 0)
        numerator *= checked_power(mpz_class(10), exponent);
    else
        denominator = checked_power(mpz_class(10), -exponent);
    mpq_class result(numerator, denominator);
    result.canonicalize();
    return result;
}

bool is_variable(const ExprPtr &expr, const std::string &name) {
    return expr->kind == Kind::Variable && expr->text == name;
}

void flatten_sum(const ExprPtr &expr, std::vector<ExprPtr> &terms) {
    if (expr->kind == Kind::Binary && expr->text == "+") {
        flatten_sum(expr->args[0], terms);
        flatten_sum(expr->args[1], terms);
    } else
        terms.push_back(expr);
}

ExprPtr sum_terms(const std::vector<ExprPtr> &terms) {
    if (terms.empty())
        return natural(0UL);
    ExprPtr result = terms.front();
    for (std::size_t i = 1; i < terms.size(); ++i)
        result = binary("+", result, terms[i]);
    return result;
}

ExprPtr normalize_distribution(const ExprPtr &expr, bool allow_iid = false) {
    if (expr->kind == Kind::Categorical) {
        auto result = std::make_shared<Expr>(Expr{Kind::Categorical, {}, {}, {}});
        mpq_class sum = 0;
        for (const auto &[value, probability] : expr->outcomes) {
            const mpq_class p = rational_value(probability);
            if (p < 0 || p > 1)
                throw FrontendError("Categorical probabilities must belong to [0, 1].");
            sum += p;
            result->outcomes.emplace_back(natural(natural_constant(value)), rational(p));
        }
        if (sum != 1)
            throw FrontendError("Categorical probabilities must sum to one.");
        return result;
    }
    if (expr->kind != Kind::Call)
        return natural(natural_constant(expr));
    const auto &args = call_arguments(expr);
    if (expr->text == "iid") {
        if (!allow_iid)
            throw FrontendError("Nested iid distribution calls are unsupported.");
        const ExprPtr count =
            args[1]->kind == Kind::Variable ? args[1] : natural(natural_constant(args[1]));
        return expression(Kind::Call, "iid", {normalize_distribution(args[0]), count});
    }
    if (expr->text == "unif" || expr->text == "unif_d") {
        const mpz_class lower = natural_value(args[0]), upper = natural_value(args[1]);
        if (lower > upper)
            throw FrontendError("A discrete uniform distribution requires start <= end.");
        return expression(Kind::Call, "unif", {natural(lower.get_str()), natural(upper.get_str())});
    }
    const mpq_class p = rational_value(args.back());
    if (p < 0 || p > 1 || (expr->text == "geometric" && p == 0))
        throw FrontendError("Invalid distribution probability.");
    if (expr->text == "binomial")
        return expression(Kind::Call, expr->text,
                          {natural(natural_constant(args[0])), rational(p)});
    return expression(Kind::Call, expr->text, {rational(p)});
}

ExprPtr normalize_increment(const ExprPtr &expr) {
    if (expr->kind == Kind::Call || expr->kind == Kind::Categorical)
        return normalize_distribution(expr, true);
    try {
        return natural(natural_constant(expr));
    } catch (const FrontendError &) {
    }
    if (expr->kind == Kind::Variable)
        return expr;
    if (expr->kind == Kind::Binary && expr->text == "+")
        return binary("+", normalize_increment(expr->args[0]), normalize_increment(expr->args[1]));
    if (expr->kind == Kind::Binary && expr->text == "*") {
        for (std::size_t i = 0; i < 2; ++i) {
            try {
                const auto scalar = natural(natural_constant(expr->args[i]));
                if (expr->args[1 - i]->kind == Kind::Variable)
                    return binary("*", scalar, expr->args[1 - i]);
            } catch (const FrontendError &) {
            }
        }
    }
    throw FrontendError("Expected an affine natural increment or rational sampling.");
}

ExprPtr normalize_assignment(const std::string &target, const ExprPtr &expr) {
    try {
        return natural(natural_constant(expr));
    } catch (const FrontendError &) {
    }
    if (is_variable(expr, target))
        return binary("+", expr, natural(0UL));
    if (expr->kind == Kind::Binary && expr->text == "-" && is_variable(expr->args[0], target))
        return binary("-", expr->args[0], natural(natural_constant(expr->args[1])));
    if (expr->kind == Kind::Binary && expr->text == "+") {
        std::vector<ExprPtr> terms;
        flatten_sum(expr, terms);
        for (std::size_t i = 0; i < terms.size(); ++i) {
            if (is_variable(terms[i], target)) {
                const auto retained = terms[i];
                terms.erase(terms.begin() + static_cast<std::ptrdiff_t>(i));
                return binary("+", retained, normalize_increment(sum_terms(terms)));
            }
        }
    }
    if (expr->kind == Kind::Call || expr->kind == Kind::Categorical)
        return normalize_distribution(expr, true);
    throw FrontendError("Unsupported assignment to " + target + ".");
}

const std::map<std::string, std::vector<std::string>> parameters = {
    {"geometric", {"p"}},       {"bernoulli", {"p"}},         {"binomial", {"n", "p"}},
    {"unif", {"start", "end"}}, {"unif_d", {"start", "end"}}, {"iid", {"dist", "var"}}};

struct Token {
    std::string text;
    std::size_t line;
    std::size_t column;
};

std::vector<Token> tokenize(const std::string &code) {
    std::vector<Token> tokens;
    std::size_t i = 0, line = 1, column = 1;
    auto advance = [&]() {
        if (code[i] == '\n') {
            ++line;
            column = 1;
        } else
            ++column;
        ++i;
    };
    while (i < code.size()) {
        const auto c = static_cast<unsigned char>(code[i]);
        if (std::isspace(c) || c == ';') {
            advance();
            continue;
        }
        if (c == '#' || (c == '/' && i + 1 < code.size() && code[i + 1] == '/')) {
            while (i < code.size() && code[i] != '\n')
                advance();
            continue;
        }
        const std::size_t start = i, token_line = line, token_column = column;
        if (std::isalpha(c) || c == '_') {
            do {
                advance();
            } while (i < code.size() &&
                     (std::isalnum(static_cast<unsigned char>(code[i])) || code[i] == '_'));
        } else if (std::isdigit(c) || (c == '.' && i + 1 < code.size() &&
                                       std::isdigit(static_cast<unsigned char>(code[i + 1])))) {
            while (i < code.size() && std::isdigit(static_cast<unsigned char>(code[i])))
                advance();
            if (i < code.size() && code[i] == '.') {
                advance();
                while (i < code.size() && std::isdigit(static_cast<unsigned char>(code[i])))
                    advance();
            }
            if (i < code.size() && (code[i] == 'e' || code[i] == 'E')) {
                advance();
                if (i < code.size() && (code[i] == '+' || code[i] == '-'))
                    advance();
                const auto exponent_start = i;
                while (i < code.size() && std::isdigit(static_cast<unsigned char>(code[i])))
                    advance();
                if (exponent_start == i)
                    throw FrontendError("Malformed decimal exponent.");
            }
        } else {
            const std::string pair = code.substr(i, 2);
            if (pair == ":=" || pair == "<=" || pair == ">=" || pair == "||") {
                advance();
                advance();
            } else if (std::string("{}()[],+-*/%^&=<>:").find(static_cast<char>(c)) !=
                       std::string::npos)
                advance();
            else
                throw FrontendError("Unsupported character at line " + std::to_string(line) +
                                    ", column " + std::to_string(column) + ".");
        }
        tokens.push_back({code.substr(start, i - start), token_line, token_column});
    }
    tokens.push_back({"", line, column});
    return tokens;
}

bool identifier(const std::string &text) {
    return !text.empty() && (std::isalpha(static_cast<unsigned char>(text[0])) || text[0] == '_');
}

int precedence(const std::string &op) {
    if (op == "||")
        return 10;
    if (op == "&")
        return 20;
    if (op == "<" || op == "<=" || op == ">" || op == ">=" || op == "=")
        return 30;
    if (op == "+" || op == "-")
        return 50;
    if (op == ":")
        return 60;
    if (op == "*" || op == "/" || op == "%")
        return 70;
    if (op == "^")
        return 80;
    return -1;
}

bool contains_annotation(const ExprPtr &expr) {
    if (expr->kind == Kind::Binary && expr->text == ":")
        return true;
    for (const auto &arg : expr->args)
        if (contains_annotation(arg))
            return true;
    return false;
}

/** The upstream grammar permits categorical annotations only in complete rvalues. */
ExprPtr finalize_rvalue(const ExprPtr &expr) {
    if (expr->kind == Kind::Binary && expr->text == "+") {
        std::vector<ExprPtr> terms;
        flatten_sum(expr, terms);
        const auto annotated = std::count_if(terms.begin(), terms.end(), [](const ExprPtr &item) {
            return item->kind == Kind::Binary && item->text == ":";
        });
        if (annotated) {
            if (static_cast<std::size_t>(annotated) != terms.size())
                throw FrontendError("Each categorical outcome needs a probability annotation.");
            auto result = std::make_shared<Expr>(Expr{Kind::Categorical, {}, {}, {}});
            mpq_class sum = 0;
            for (const auto &item : terms) {
                if (contains_annotation(item->args[0]))
                    throw FrontendError("Nested probability annotation.");
                result->outcomes.emplace_back(item->args[0], item->args[1]);
                sum += rational_value(item->args[1]);
            }
            if (sum != 1)
                throw FrontendError("Categorical probabilities must sum to one.");
            return result;
        }
    }
    if (contains_annotation(expr))
        throw FrontendError("Illegal position of a probability annotation.");
    return expr;
}

class Parser {
  public:
    explicit Parser(const std::string &code) : tokens_(tokenize(code)) {}

    Program parse(const std::string &source) {
        Program input;
        input.source = source;
        std::vector<std::pair<std::string, ExprPtr>> initializers;
        while (peek() == "nat" || peek() == "const") {
            const auto type = consume();
            const auto name = name_token();
            if (!declared_.insert(name).second)
                fail("Repeated declaration: " + name);
            if (type == "nat") {
                if (peek() == "[")
                    fail("Only unbounded natural variables are supported");
                variables_.insert(name);
                input.variables.push_back(name);
                expect(":=");
                auto value = parse_expression();
                if (value->kind == Kind::Natural)
                    ++input.literal_assignments_initialization;
                initializers.emplace_back(name, std::move(value));
            } else {
                expect(":=");
                pending_constants_.emplace(name, parse_expression());
            }
        }
        if (input.variables.empty())
            fail("At least one natural program variable is required");
        // Resolve acyclic constant declarations, including forward references.
        for (const auto &[name, unused] : pending_constants_) {
            (void)unused;
            resolve_constant(name);
        }
        for (const auto &[name, value] : initializers)
            input.initializers.push_back(
                {Instruction::Kind::Assignment, name,
                 normalize_distribution(substitute(finalize_rvalue(value))), {}, {}});
        literal_assignments_ = &input.literal_assignments_body;
        while (!peek().empty()) {
            if (accept("while")) {
                expect("(");
                auto guard = normalize_guard(substitute(parse_expression()));
                expect(")");
                input.statements.emplace_back(Loop{std::move(guard), block()});
            } else
                input.statements.emplace_back(instruction());
        }
        return input;
    }

  private:
    std::vector<Token> tokens_;
    std::size_t position_ = 0;
    size_t *literal_assignments_ = nullptr;
    std::set<std::string> declared_, variables_;
    std::map<std::string, ExprPtr> constants_;
    std::map<std::string, ExprPtr> pending_constants_;
    std::set<std::string> resolving_;

    const std::string &peek(std::size_t offset = 0) const {
        return tokens_[std::min(position_ + offset, tokens_.size() - 1)].text;
    }
    std::string consume() {
        return tokens_[position_++].text;
    }
    bool accept(const std::string &token) {
        if (peek() != token)
            return false;
        consume();
        return true;
    }
    [[noreturn]] void fail(const std::string &message) const {
        const auto &token = tokens_[std::min(position_, tokens_.size() - 1)];
        throw FrontendError(message + " at line " + std::to_string(token.line) + ", column " +
                            std::to_string(token.column) + ".");
    }
    void expect(const std::string &token) {
        if (!accept(token))
            fail("Expected '" + token + "', received '" + peek() + "'");
    }
    std::string name_token() {
        if (!identifier(peek()) || peek() == "true" || peek() == "false")
            fail("Expected a program identifier");
        return consume();
    }

    ExprPtr resolve_constant(const std::string &name) {
        if (const auto found = constants_.find(name); found != constants_.end())
            return found->second;
        const auto definition = pending_constants_.find(name);
        if (definition == pending_constants_.end())
            fail("A constant definition refers to a nonconstant identifier: " + name);
        if (!resolving_.insert(name).second)
            fail("Cyclic constant declaration: " + name);
        auto result = resolve_constant_expression(definition->second);
        resolving_.erase(name);
        constants_.emplace(name, result);
        return result;
    }

    ExprPtr resolve_constant_expression(const ExprPtr &expr) {
        if (expr->kind == Kind::Variable)
            return resolve_constant(expr->text);
        auto result = std::make_shared<Expr>(Expr{expr->kind, expr->text, {}, {}});
        for (const auto &arg : expr->args)
            result->args.push_back(resolve_constant_expression(arg));
        for (const auto &[value, probability] : expr->outcomes)
            result->outcomes.emplace_back(resolve_constant_expression(value),
                                          resolve_constant_expression(probability));
        return result;
    }

    ExprPtr parse_expression(int minimum = 0) {
        ExprPtr left;
        if (accept("(")) {
            left = parse_expression();
            expect(")");
        } else if (accept("not")) {
            left = unary("not", parse_expression(90));
        } else if (accept("-")) {
            // probably represents unary minus by a real -1 scalar times its operand.
            left = binary("*", rational(mpq_class(-1)), parse_expression(40));
        } else if (accept("true"))
            left = boolean(true);
        else if (accept("false"))
            left = boolean(false);
        else if (!peek().empty() &&
                 (std::isdigit(static_cast<unsigned char>(peek()[0])) || peek()[0] == '.')) {
            const auto text = consume();
            if (text.find_first_of(".eE") != std::string::npos)
                left = rational(decimal_value(text));
            else
                left = natural(mpz_class(text, 10).get_str());
        } else if (identifier(peek())) {
            const auto name = consume();
            left = accept("(") ? call(name) : variable(name);
        } else
            fail("Expected a supported expression");
        for (;;) {
            const auto op = peek();
            const int level = precedence(op);
            if (level < minimum)
                break;
            consume();
            auto right = parse_expression(level + (op == "^" ? 0 : 1));
            if (op == "/" && left->kind == Kind::Natural && right->kind == Kind::Natural) {
                const mpz_class denominator(right->text, 10);
                if (denominator == 0)
                    fail("Division by zero in a rational literal");
                mpq_class value(mpz_class(left->text, 10), denominator);
                value.canonicalize();
                left = rational(value);
            } else {
                if (op == ":" && right->kind != Kind::Rational)
                    fail("A categorical annotation requires a rational or decimal literal");
                left = binary(op == "||" ? "or" : op == "&" ? "and" : op, left, right);
            }
        }
        return left;
    }

    ExprPtr call(const std::string &name) {
        const auto specification = parameters.find(name);
        if (specification == parameters.end())
            fail("Unsupported distribution: " + name);
        const auto &names = specification->second;
        std::vector<ExprPtr> arguments(names.size());
        std::size_t positional = 0;
        bool named = false;
        if (!accept(")")) {
            do {
                std::size_t slot;
                if (identifier(peek()) && peek(1) == ":=") {
                    named = true;
                    const auto argument_name = consume();
                    consume();
                    const auto found = std::find(names.begin(), names.end(), argument_name);
                    if (found == names.end())
                        fail("Unknown argument '" + argument_name + "' for " + name);
                    slot = static_cast<std::size_t>(found - names.begin());
                } else {
                    if (named)
                        fail("A positional argument cannot follow a named argument");
                    slot = positional++;
                }
                if (slot >= arguments.size())
                    fail("Too many arguments for " + name);
                if (arguments[slot])
                    fail("Repeated argument for " + name);
                arguments[slot] = finalize_rvalue(parse_expression());
            } while (accept(","));
            expect(")");
        }
        for (const auto &arg : arguments)
            if (!arg)
                fail("Missing arguments for " + name);
        return expression(Kind::Call, name, std::move(arguments));
    }

    ExprPtr substitute(const ExprPtr &expr) const {
        if (expr->kind == Kind::Variable) {
            const auto found = constants_.find(expr->text);
            if (found != constants_.end())
                return found->second;
            if (!variables_.contains(expr->text))
                fail("Undeclared variable: " + expr->text);
            return expr;
        }
        auto result = std::make_shared<Expr>(Expr{expr->kind, expr->text, {}, {}});
        for (const auto &arg : expr->args)
            result->args.push_back(substitute(arg));
        for (const auto &[value, probability] : expr->outcomes)
            result->outcomes.emplace_back(substitute(value), substitute(probability));
        return result;
    }

    std::vector<Instruction> block() {
        expect("{");
        std::vector<Instruction> result;
        while (peek() != "}") {
            if (peek().empty())
                fail("Unterminated instruction block");
            result.push_back(instruction());
        }
        expect("}");
        return result;
    }

    Instruction instruction() {
        if (accept("skip"))
            return {};
        if (accept("if")) {
            expect("(");
            const auto guard = normalize_guard(substitute(parse_expression()));
            expect(")");
            auto positive = block();
            accept("else");
            auto negative = block();
            return {Instruction::Kind::If, {}, guard, std::move(positive), std::move(negative)};
        }
        if (peek() == "{") {
            auto left = block();
            expect("[");
            const mpq_class p = rational_value(substitute(parse_expression()));
            expect("]");
            if (p < 0 || p > 1)
                fail("Choice probabilities must belong to [0, 1]");
            auto right = block();
            return {Instruction::Kind::Choice, {}, rational(p), std::move(left), std::move(right)};
        }
        if (identifier(peek()) && peek(1) == ":=") {
            const auto target = consume();
            consume();
            if (!variables_.contains(target))
                fail("Assignment target is not a natural variable: " + target);
            const auto original = parse_expression();
            if (original->kind == Expr::Kind::Natural && literal_assignments_)
                ++*literal_assignments_;
            const auto expr = substitute(finalize_rvalue(original));
            return {
                Instruction::Kind::Assignment, target, normalize_assignment(target, expr), {}, {}};
        }
        fail("Unsupported loop-free instruction: " + peek());
    }
};
} // namespace

std::string natural_constant(const ExprPtr &expr) {
    return natural_value(expr).get_str();
}
std::string rational_constant(const ExprPtr &expr) {
    return rational_value(expr).get_str();
}

unsigned long natural_ulong(const ExprPtr &expr) {
    const auto value = natural_value(expr);
    if (!mpz_fits_ulong_p(value.get_mpz_t()))
        throw CapacityError("A natural constant exceeds the native degree range.");
    return value.get_ui();
}

const std::vector<ExprPtr> &call_arguments(const ExprPtr &expr) {
    if (expr->kind != Kind::Call)
        throw FrontendError("Expected a distribution call.");
    const auto found = parameters.find(expr->text);
    if (found == parameters.end() || found->second.size() != expr->args.size())
        throw FrontendError("Unsupported distribution or invalid argument count.");
    return expr->args;
}

ExprPtr negate(const ExprPtr &expr) {
    if (expr->kind == Kind::Boolean)
        return boolean(expr->text != "true");
    if (expr->kind == Kind::Unary && expr->text == "not")
        return expr->args[0];
    return unary("not", expr);
}

ExprPtr normalize_guard(const ExprPtr &expr) {
    if (expr->kind == Kind::Boolean)
        return expr;
    if (expr->kind == Kind::Unary && expr->text == "not")
        return negate(normalize_guard(expr->args[0]));
    if (expr->kind == Kind::Binary && (expr->text == "and" || expr->text == "or"))
        return binary(expr->text, normalize_guard(expr->args[0]), normalize_guard(expr->args[1]));
    if (expr->kind != Kind::Binary ||
        (expr->text != "<" && expr->text != "<=" && expr->text != ">" && expr->text != ">=" &&
         expr->text != "="))
        throw FrontendError("Unsupported bounded guard.");
    auto left = expr->args[0], right = expr->args[1];
    std::string op = expr->text;
    if (right->kind == Kind::Variable && left->kind != Kind::Variable) {
        std::swap(left, right);
        if (op == "<")
            op = ">";
        else if (op == "<=")
            op = ">=";
        else if (op == ">")
            op = "<";
        else if (op == ">=")
            op = "<=";
    }
    if (left->kind == Kind::Variable) {
        const mpz_class bound = natural_value(right);
        const auto atom = binary("<", left, natural(bound.get_str()));
        const auto successor = binary("<", left, natural(mpz_class(bound + 1).get_str()));
        if (op == "<")
            return atom;
        if (op == "<=")
            return successor;
        if (op == ">")
            return negate(successor);
        if (op == ">=")
            return negate(atom);
        return binary("and", negate(atom), successor);
    }
    const mpz_class a = natural_value(left), b = natural_value(right);
    return boolean(op == "<"    ? a < b
                   : op == "<=" ? a <= b
                   : op == ">"  ? a > b
                   : op == ">=" ? a >= b
                                : a == b);
}

Program parse_program(const std::string &code, const std::string &source) {
    try {
        return Parser(code).parse(source);
    } catch (const FrontendError &) {
        throw;
    } catch (const std::exception &error) {
        throw FrontendError(std::string("Cannot parse program: ") + error.what());
    }
}

Program parse_file(const std::string &path) {
    std::ifstream input(path);
    if (!input)
        throw FrontendError("Cannot read program file: " + path);
    std::ostringstream contents;
    contents << input.rdbuf();
    return parse_program(contents.str(), path);
}

std::vector<ProgramBlock> split_program(const Program &program) {
    std::vector<ProgramBlock> result;
    for (const auto &statement : program.statements) {
        if (const auto *loop = std::get_if<Loop>(&statement))
            result.push_back({loop->guard, loop->body});
        else {
            if (result.empty() || result.back().is_loop())
                result.push_back({});
            result.back().body.push_back(std::get<Instruction>(statement));
        }
    }
    return result;
}

} // namespace redip::frontend
