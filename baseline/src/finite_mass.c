#define _POSIX_C_SOURCE 200809L
#include "finite_mass.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <z3_algebraic.h>

typedef struct {
    Z3_context context;
    Z3_ast zero, one;
    double deadline;
    const char *error;
} Check;

/* Dense univariate coefficients; null entries denote zero. Each nonnull entry
 * owns one Z3 reference. A zero polynomial has length zero. */
typedef struct {
    size_t length;
    Z3_ast *coefficients;
} Polynomial;

static int active(Check *check) {
    struct timespec now;
    if (check->error)
        return 0;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        check->error = "The monotonic clock is unavailable.";
        return 0;
    }
    if ((double)now.tv_sec + (double)now.tv_nsec / 1e9 >= check->deadline) {
        check->error = "The finite-mass check reached its deadline.";
        return 0;
    }
    return 1;
}

static int z3_ok(Check *check) {
    if (Z3_get_error_code(check->context) == Z3_OK)
        return 1;
    check->error = "Z3 exact algebraic arithmetic was inconclusive.";
    return 0;
}

static Z3_ast retain(Check *check, Z3_ast value) {
    if (!z3_ok(check) || !value) {
        if (!check->error)
            check->error = "Z3 returned no exact algebraic value.";
        return NULL;
    }
    Z3_inc_ref(check->context, value);
    return value;
}

static void release(Check *check, Z3_ast value) {
    if (value)
        Z3_dec_ref(check->context, value);
}

static Z3_ast coefficient_value(Check *check, Z3_ast value) {
    return value ? value : check->zero;
}

typedef Z3_ast (*BinaryOperation)(Z3_context, Z3_ast, Z3_ast);

static Z3_ast calculate(Check *check, BinaryOperation operation, Z3_ast left, Z3_ast right) {
    if (!active(check))
        return NULL;
    Z3_ast value = retain(check, operation(check->context, coefficient_value(check, left),
                                           coefficient_value(check, right)));
    if (!value)
        return NULL;
    const int is_zero = Z3_algebraic_is_zero(check->context, value);
    if (!z3_ok(check) || is_zero) {
        release(check, value);
        return NULL;
    }
    return value;
}

static void polynomial_clear(Check *check, Polynomial *polynomial) {
    for (size_t i = 0; i < polynomial->length; ++i)
        release(check, polynomial->coefficients[i]);
    free(polynomial->coefficients);
    polynomial->coefficients = NULL;
    polynomial->length = 0;
}

static Polynomial polynomial_new(Check *check, size_t length) {
    Polynomial polynomial = {0, NULL};
    if (!active(check) || !length)
        return polynomial;
    if (length > SIZE_MAX / sizeof(Z3_ast)) {
        check->error = "The diagonal polynomial exceeds addressable capacity.";
        return polynomial;
    }
    polynomial.coefficients = calloc(length, sizeof(Z3_ast));
    if (!polynomial.coefficients) {
        check->error = "Insufficient memory for the diagonal polynomial.";
        return polynomial;
    }
    polynomial.length = length;
    return polynomial;
}

static void polynomial_trim(Polynomial *polynomial) {
    while (polynomial->length && !polynomial->coefficients[polynomial->length - 1])
        --polynomial->length;
}

static Polynomial polynomial_copy(Check *check, const Polynomial *source) {
    Polynomial copy = polynomial_new(check, source->length);
    for (size_t i = 0; i < copy.length; ++i)
        if (source->coefficients[i])
            copy.coefficients[i] = retain(check, source->coefficients[i]);
    return copy;
}

static int term_degree(Check *check, const FiniteMassTerm *term, size_t variables, size_t *degree) {
    *degree = 0;
    if (!term->coefficient || (variables && !term->exponents)) {
        check->error = "A finite-mass polynomial term is incomplete.";
        return 0;
    }
    const int exact = Z3_algebraic_is_value(check->context, term->coefficient);
    if (!z3_ok(check) || !exact) {
        if (!check->error)
            check->error = "A coefficient is not an exact real algebraic value.";
        return 0;
    }
    for (size_t i = 0; i < variables; ++i) {
        if (term->exponents[i] > SIZE_MAX - 1 - *degree) {
            check->error = "A diagonal exponent exceeds addressable capacity.";
            return 0;
        }
        *degree += term->exponents[i];
    }
    return 1;
}

static Polynomial diagonal(Check *check, const FiniteMassTerm *terms, size_t count,
                           size_t variables) {
    Polynomial polynomial = {0, NULL};
    if (count && !terms) {
        check->error = "A finite-mass polynomial is missing its terms.";
        return polynomial;
    }
    size_t length = 0;
    for (size_t i = 0; i < count; ++i) {
        size_t degree;
        if (!active(check) || !term_degree(check, &terms[i], variables, &degree))
            return polynomial;
        if (degree >= length)
            length = degree + 1;
    }
    polynomial = polynomial_new(check, length);
    for (size_t i = 0; i < count && !check->error; ++i) {
        size_t degree;
        if (!term_degree(check, &terms[i], variables, &degree))
            break;
        Z3_ast sum = calculate(check, Z3_algebraic_add, polynomial.coefficients[degree],
                               terms[i].coefficient);
        release(check, polynomial.coefficients[degree]);
        polynomial.coefficients[degree] = sum;
    }
    polynomial_trim(&polynomial);
    return polynomial;
}

/* Exact long division over the field of real algebraic numbers. */
static void polynomial_divide(Check *check, const Polynomial *dividend, const Polynomial *divisor,
                              Polynomial *quotient, Polynomial *remainder) {
    *quotient = (Polynomial){0, NULL};
    *remainder = polynomial_copy(check, dividend);
    if (!divisor->length) {
        check->error = "An exact polynomial division has a zero divisor.";
        return;
    }
    if (dividend->length < divisor->length || check->error)
        return;
    *quotient = polynomial_new(check, dividend->length - divisor->length + 1);
    while (remainder->length >= divisor->length && active(check)) {
        const size_t shift = remainder->length - divisor->length;
        Z3_ast factor =
            calculate(check, Z3_algebraic_div, remainder->coefficients[remainder->length - 1],
                      divisor->coefficients[divisor->length - 1]);
        quotient->coefficients[shift] = factor;
        for (size_t i = 0; i < divisor->length && !check->error; ++i) {
            Z3_ast product = calculate(check, Z3_algebraic_mul, factor, divisor->coefficients[i]);
            Z3_ast difference =
                calculate(check, Z3_algebraic_sub, remainder->coefficients[i + shift], product);
            release(check, product);
            release(check, remainder->coefficients[i + shift]);
            remainder->coefficients[i + shift] = difference;
        }
        polynomial_trim(remainder);
    }
    polynomial_trim(quotient);
}

static Polynomial polynomial_gcd(Check *check, const Polynomial *left, const Polynomial *right) {
    Polynomial a = polynomial_copy(check, left);
    Polynomial b = polynomial_copy(check, right);
    while (b.length && active(check)) {
        Polynomial quotient, remainder;
        polynomial_divide(check, &a, &b, &quotient, &remainder);
        polynomial_clear(check, &quotient);
        polynomial_clear(check, &a);
        a = b;
        b = remainder;
    }
    polynomial_clear(check, &b);
    return a;
}

static void cancel_common_factor(Check *check, Polynomial *polynomial, const Polynomial *factor) {
    Polynomial quotient, remainder;
    polynomial_divide(check, polynomial, factor, &quotient, &remainder);
    if (remainder.length && !check->error)
        check->error = "Exact diagonal fraction reduction failed.";
    polynomial_clear(check, &remainder);
    polynomial_clear(check, polynomial);
    *polynomial = quotient;
}

static Z3_ast at_one(Check *check, const Polynomial *polynomial) {
    Z3_ast sum = NULL;
    for (size_t i = 0; i < polynomial->length && active(check); ++i) {
        Z3_ast next = calculate(check, Z3_algebraic_add, sum, polynomial->coefficients[i]);
        release(check, sum);
        sum = next;
    }
    return sum;
}

/* Z3's root converter accepts rational polynomial coefficients. Algebraic
 * coefficients are supplied as exact parameter values, leaving t as the last
 * bound variable, as required by Z3_algebraic_roots. */
static Z3_ast_vector isolate_roots(Check *check, const Polynomial *polynomial) {
    size_t nonzero = 0;
    int algebraic = 0;
    for (size_t i = 0; i < polynomial->length; ++i) {
        if (polynomial->coefficients[i]) {
            ++nonzero;
            algebraic |= Z3_is_algebraic_number(check->context, polynomial->coefficients[i]);
        }
    }
    if (!z3_ok(check))
        return NULL;
    if (nonzero >= UINT_MAX) {
        check->error = "Too many diagonal coefficients for Z3 root isolation.";
        return NULL;
    }
    const unsigned parameters = algebraic ? (unsigned)nonzero : 0;
    Z3_ast *values = parameters ? calloc(parameters, sizeof(Z3_ast)) : NULL;
    if (parameters && !values) {
        check->error = "Insufficient memory for algebraic root parameters.";
        return NULL;
    }
    Z3_sort real_sort = Z3_mk_real_sort(check->context);
    Z3_ast variable = retain(check, Z3_mk_bound(check->context, parameters, real_sort));
    Z3_ast expression = retain(check, check->zero);
    unsigned index = 0;
    for (size_t i = polynomial->length; i > 0 && active(check); --i) {
        const Z3_ast multiplication[] = {expression, variable};
        Z3_ast product = retain(check, Z3_mk_mul(check->context, 2, multiplication));
        release(check, expression);
        expression = product;
        if (!expression || !polynomial->coefficients[i - 1])
            continue;
        Z3_ast coefficient;
        if (algebraic) {
            values[index] = polynomial->coefficients[i - 1];
            coefficient = retain(check, Z3_mk_bound(check->context, index++, real_sort));
        } else {
            coefficient = retain(check, polynomial->coefficients[i - 1]);
        }
        if (!coefficient)
            break;
        const Z3_ast addition[] = {expression, coefficient};
        Z3_ast sum = retain(check, Z3_mk_add(check->context, 2, addition));
        release(check, coefficient);
        release(check, expression);
        expression = sum;
    }
    Z3_ast_vector roots = NULL;
    if (active(check)) {
        roots = Z3_algebraic_roots(check->context, expression, parameters, values);
        if (!z3_ok(check) || !roots) {
            roots = NULL;
            if (!check->error)
                check->error = "Z3 exact real-root isolation was inconclusive.";
        } else {
            Z3_ast_vector_inc_ref(check->context, roots);
        }
    }
    release(check, expression);
    release(check, variable);
    free(values);
    return roots;
}

FiniteMassResult finite_mass_check(Z3_context context, size_t variables,
                                   const FiniteMassTerm *numerator, size_t numerator_count,
                                   const FiniteMassTerm *denominator, size_t denominator_count,
                                   double deadline) {
    FiniteMassResult result = {FINITE_MASS_UNKNOWN, "Finite mass is unknown.", 0, 0, 0, NULL, NULL};
    if (!context || isnan(deadline)) {
        result.reason = "The finite-mass context or deadline is invalid.";
        return result;
    }
    Check check = {context, NULL, NULL, deadline, NULL};
    Polynomial p = {0, NULL}, q = {0, NULL}, gcd = {0, NULL};
    Z3_ast_vector roots = NULL;
    if (!active(&check))
        goto done;
    Z3_sort real_sort = Z3_mk_real_sort(context);
    check.zero = retain(&check, Z3_mk_int(context, 0, real_sort));
    check.one = retain(&check, Z3_mk_int(context, 1, real_sort));
    if (check.error)
        goto done;
    p = diagonal(&check, numerator, numerator_count, variables);
    q = diagonal(&check, denominator, denominator_count, variables);
    if (!active(&check))
        goto done;
    if (!q.length) {
        result.reason = "The diagonal denominator is identically zero.";
        goto done;
    }
    /* Reduction is performed after Xi=t: previously distinct multivariate
     * factors can acquire common roots on the diagonal. */
    gcd = polynomial_gcd(&check, &p, &q);
    if (!active(&check))
        goto done;
    cancel_common_factor(&check, &p, &gcd);
    cancel_common_factor(&check, &q, &gcd);
    if (!active(&check))
        goto done;
    result.numerator_degree = p.length ? p.length - 1 : 0;
    result.denominator_degree = q.length - 1;
    if (!q.coefficients[0]) {
        result.reason = "The reduced diagonal is not regular at the origin.";
        goto done;
    }
    if (q.length > 1) {
        roots = isolate_roots(&check, &q);
        if (!roots || !active(&check))
            goto done;
        result.real_roots = Z3_ast_vector_size(context, roots);
        for (unsigned i = 0; i < result.real_roots && active(&check); ++i) {
            Z3_ast root = Z3_ast_vector_get(context, roots, i);
            const int positive = Z3_algebraic_gt(context, root, check.zero);
            if (!z3_ok(&check))
                break;
            const int at_most_one = Z3_algebraic_le(context, root, check.one);
            if (!z3_ok(&check))
                break;
            if (positive && at_most_one) {
                result.pole = retain(&check, root);
                result.reason = "The reduced diagonal has a pole in (0,1]; mass is infinite.";
                goto done;
            }
        }
    }
    if (active(&check)) {
        Z3_ast p_at_one = at_one(&check, &p);
        Z3_ast q_at_one = at_one(&check, &q);
        if (!check.error && !q_at_one)
            check.error = "The reduced diagonal vanishes at one.";
        if (!check.error) {
            result.mass = calculate(&check, Z3_algebraic_div, p_at_one, q_at_one);
            if (!check.error && !result.mass)
                result.mass = retain(&check, check.zero);
        }
        release(&check, p_at_one);
        release(&check, q_at_one);
        if (active(&check)) {
            result.decision = FINITE_MASS_FINITE;
            result.reason = "The reduced diagonal has no pole in (0,1]; mass is finite.";
        }
    }
done:
    if (check.error) {
        result.decision = FINITE_MASS_UNKNOWN;
        result.reason = check.error;
        release(&check, result.mass);
        result.mass = NULL;
    }
    if (roots)
        Z3_ast_vector_dec_ref(context, roots);
    polynomial_clear(&check, &p);
    polynomial_clear(&check, &q);
    polynomial_clear(&check, &gcd);
    release(&check, check.zero);
    release(&check, check.one);
    return result;
}

void finite_mass_result_clear(Z3_context context, FiniteMassResult *result) {
    if (result->mass)
        Z3_dec_ref(context, result->mass);
    if (result->pole)
        Z3_dec_ref(context, result->pole);
    result->mass = result->pole = NULL;
}
