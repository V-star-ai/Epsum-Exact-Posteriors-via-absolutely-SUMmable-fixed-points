#ifndef BASELINE_FINITE_MASS_H
#define BASELINE_FINITE_MASS_H

#include <stddef.h>
#include <z3.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Z3_ast coefficient;
    const unsigned long *exponents;
} FiniteMassTerm;

typedef enum { FINITE_MASS_UNKNOWN = 0, FINITE_MASS_FINITE = 1 } FiniteMassDecision;

typedef struct {
    FiniteMassDecision decision;
    const char *reason;
    size_t numerator_degree;
    size_t denominator_degree;
    unsigned real_roots;
    Z3_ast mass;
    Z3_ast pole;
} FiniteMassResult;

/* Requires a coefficientwise nonnegative rational FPS with exact real algebraic
 * coefficients. Inputs are borrowed from context. Each exponent vector has
 * variables entries. The caller must install a nonthrowing Z3 error handler.
 * deadline is an absolute CLOCK_MONOTONIC time, or positive infinity.
 * The result owns one reference to each nonnull mass/pole AST; clear it before
 * destroying context. Any failure, including an infinite mass, returns unknown.
 */
FiniteMassResult finite_mass_check(Z3_context context, size_t variables,
                                   const FiniteMassTerm *numerator, size_t numerator_count,
                                   const FiniteMassTerm *denominator, size_t denominator_count,
                                   double deadline);

void finite_mass_result_clear(Z3_context context, FiniteMassResult *result);

#ifdef __cplusplus
}
#endif
#endif
