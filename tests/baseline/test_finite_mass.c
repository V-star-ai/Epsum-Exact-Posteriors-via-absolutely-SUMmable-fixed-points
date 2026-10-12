#include "finite_mass.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <z3_algebraic.h>

/* Some cases exercise diagonal pole detection on signed fractions in
 * isolation. The finite-mass interpretation requires nonnegativity first. */
typedef struct {
    size_t count;
    FiniteMassTerm terms[16];
    unsigned long exponents[16][2];
} Polynomial;

static unsigned checks;

static void require(int condition, const char *message) {
    ++checks;
    if (!condition) {
        fprintf(stderr, "%s\n", message);
        exit(1);
    }
}

static void error_handler(Z3_context context, Z3_error_code error) {
    (void)context;
    (void)error;
}

static Z3_ast retain(Z3_context context, Z3_ast value) {
    require(value && Z3_get_error_code(context) == Z3_OK, "Invalid test scalar.");
    Z3_inc_ref(context, value);
    return value;
}

static Z3_ast number(Z3_context context, const char *text) {
    return retain(context, Z3_mk_numeral(context, text, Z3_mk_real_sort(context)));
}

static void append_value(Z3_context context, Polynomial *polynomial, Z3_ast value, unsigned long x,
                         unsigned long y) {
    require(polynomial->count < 16, "Test polynomial capacity exceeded.");
    const size_t i = polynomial->count++;
    polynomial->exponents[i][0] = x;
    polynomial->exponents[i][1] = y;
    polynomial->terms[i].exponents = polynomial->exponents[i];
    polynomial->terms[i].coefficient = retain(context, value);
}

static void append(Z3_context context, Polynomial *polynomial, const char *value, unsigned long x,
                   unsigned long y) {
    Z3_ast coefficient = number(context, value);
    append_value(context, polynomial, coefficient, x, y);
    Z3_dec_ref(context, coefficient);
}

static void clear(Z3_context context, Polynomial *polynomial) {
    for (size_t i = 0; i < polynomial->count; ++i)
        Z3_dec_ref(context, polynomial->terms[i].coefficient);
    polynomial->count = 0;
}

static FiniteMassResult inspect(Z3_context context, const Polynomial *p, const Polynomial *q,
                                FiniteMassDecision expected, const char *expected_mass) {
    FiniteMassResult result =
        finite_mass_check(context, 2, p->terms, p->count, q->terms, q->count, INFINITY);
    require(result.decision == expected, result.reason);
    require((result.mass != NULL) == (expected == FINITE_MASS_FINITE),
            "Mass must be present exactly when finite mass is established.");
    if (expected_mass) {
        Z3_ast mass = number(context, expected_mass);
        require(Z3_algebraic_eq(context, result.mass, mass), "Incorrect exact mass.");
        Z3_dec_ref(context, mass);
    }
    return result;
}

int main(void) {
    Z3_config config = Z3_mk_config();
    Z3_context context = Z3_mk_context_rc(config);
    Z3_del_config(config);
    Z3_set_error_handler(context, error_handler);
    Polynomial p = {0}, q = {0};
    FiniteMassResult result;

    /* Interior, endpoint, exterior, negative, and nonreal denominator roots. */
    const struct {
        const char *constant, *linear, *quadratic;
        FiniteMassDecision decision;
        const char *mass;
    } cases[] = {{"1", "-2", NULL, FINITE_MASS_UNKNOWN, NULL},
                 {"1", "-1", NULL, FINITE_MASS_UNKNOWN, NULL},
                 {"2", "-1", NULL, FINITE_MASS_FINITE, "1"},
                 {"1", "1", NULL, FINITE_MASS_FINITE, "1/2"},
                 {"1", NULL, "1", FINITE_MASS_FINITE, "1/2"},
                 {"2", NULL, "-1", FINITE_MASS_FINITE, "1"},
                 {"1", NULL, "-2", FINITE_MASS_UNKNOWN, NULL},
                 {"1", "-2", "1", FINITE_MASS_UNKNOWN, NULL},
                 {"1", "-4", "4", FINITE_MASS_UNKNOWN, NULL},
                 {"10000000000000000000000000000000001/10000000000000000000000000000000000", "-1",
                  NULL, FINITE_MASS_FINITE, "10000000000000000000000000000000000"},
                 {"1", "-10000000000000000000000000000000001/10000000000000000000000000000000000",
                  NULL, FINITE_MASS_UNKNOWN, NULL}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        append(context, &p, "1", 0, 0);
        append(context, &q, cases[i].constant, 0, 0);
        if (cases[i].linear)
            append(context, &q, cases[i].linear, 1, 0);
        if (cases[i].quadratic)
            append(context, &q, cases[i].quadratic, 2, 0);
        result = inspect(context, &p, &q, cases[i].decision, cases[i].mass);
        require((result.pole != NULL) == (cases[i].decision == FINITE_MASS_UNKNOWN),
                "A pole witness is missing or spurious.");
        finite_mass_result_clear(context, &result);
        clear(context, &p);
        clear(context, &q);
    }

    append(context, &q, "1", 0, 0);
    result = inspect(context, &p, &q, FINITE_MASS_FINITE, "0");
    finite_mass_result_clear(context, &result);
    append(context, &p, "1", 0, 0);
    append(context, &p, "1", 1, 0);
    append(context, &p, "1", 0, 1);
    result = inspect(context, &p, &q, FINITE_MASS_FINITE, "3");
    finite_mass_result_clear(context, &result);
    clear(context, &p);
    clear(context, &q);

    /* Factors distinct before diagonal substitution cancel at t=1. */
    append(context, &p, "1", 0, 0);
    append(context, &p, "-1", 1, 0);
    append(context, &q, "1", 0, 0);
    append(context, &q, "-1", 0, 1);
    result = inspect(context, &p, &q, FINITE_MASS_FINITE, "1");
    require(result.denominator_degree == 0, "Diagonal common factor was not canceled.");
    finite_mass_result_clear(context, &result);
    clear(context, &p);
    clear(context, &q);

    /* A removable interior zero must not hide the remaining boundary pole. */
    append(context, &p, "1", 0, 0);
    append(context, &p, "-2", 1, 0);
    append(context, &q, "1", 0, 0);
    append(context, &q, "-3", 0, 1);
    append(context, &q, "2", 0, 2);
    result = inspect(context, &p, &q, FINITE_MASS_UNKNOWN, NULL);
    require(result.denominator_degree == 1, "Incorrect reduced denominator degree.");
    finite_mass_result_clear(context, &result);
    clear(context, &p);
    clear(context, &q);

    append(context, &p, "1", 0, 0);
    append(context, &p, "-1", 2, 0);
    append(context, &q, "2", 0, 0);
    append(context, &q, "-3", 0, 1);
    append(context, &q, "1", 0, 2);
    result = inspect(context, &p, &q, FINITE_MASS_FINITE, "2");
    finite_mass_result_clear(context, &result);
    clear(context, &p);
    clear(context, &q);

    append(context, &p, "1", 0, 0);
    append(context, &q, "1", 1, 0);
    result = inspect(context, &p, &q, FINITE_MASS_UNKNOWN, NULL);
    require(strstr(result.reason, "origin") != NULL, "Missing origin-regularity reason.");
    finite_mass_result_clear(context, &result);
    append(context, &q, "-1", 0, 1);
    result = inspect(context, &p, &q, FINITE_MASS_UNKNOWN, NULL);
    require(strstr(result.reason, "identically zero") != NULL, "Missing zero diagonal reason.");
    finite_mass_result_clear(context, &result);
    clear(context, &p);
    clear(context, &q);

    /* Exact algebraic coefficients must use the parameterized root API. */
    Z3_ast two = number(context, "2");
    Z3_ast one = number(context, "1");
    Z3_ast zero = number(context, "0");
    Z3_ast sqrt2 = retain(context, Z3_algebraic_root(context, two, 2));
    Z3_ast negative_sqrt2 = retain(context, Z3_algebraic_sub(context, zero, sqrt2));
    append(context, &p, "1", 0, 0);
    append(context, &q, "1", 0, 0);
    append_value(context, &q, negative_sqrt2, 1, 0);
    result = inspect(context, &p, &q, FINITE_MASS_UNKNOWN, NULL);
    finite_mass_result_clear(context, &result);
    clear(context, &p);
    clear(context, &q);

    Z3_ast sqrt2_minus_one = retain(context, Z3_algebraic_sub(context, sqrt2, one));
    append_value(context, &p, sqrt2_minus_one, 0, 0);
    append_value(context, &q, sqrt2, 0, 0);
    append(context, &q, "-1", 1, 0);
    result = inspect(context, &p, &q, FINITE_MASS_FINITE, "1");
    finite_mass_result_clear(context, &result);
    clear(context, &p);
    clear(context, &q);

    Z3_ast twice_sqrt2 = retain(context, Z3_algebraic_mul(context, two, sqrt2));
    Z3_ast negative_sum = retain(context, Z3_algebraic_sub(context, negative_sqrt2, two));
    append_value(context, &p, sqrt2, 0, 0);
    append(context, &p, "-1", 1, 0);
    append_value(context, &q, twice_sqrt2, 0, 0);
    append_value(context, &q, negative_sum, 0, 1);
    append(context, &q, "1", 0, 2);
    result = inspect(context, &p, &q, FINITE_MASS_FINITE, "1");
    require(result.denominator_degree == 1, "Algebraic diagonal factor cancellation failed.");
    finite_mass_result_clear(context, &result);
    clear(context, &p);
    clear(context, &q);

    append(context, &p, "1", 0, 0);
    append(context, &q, "1", 0, 0);
    result = finite_mass_check(context, 2, p.terms, p.count, q.terms, q.count, -INFINITY);
    require(result.decision == FINITE_MASS_UNKNOWN && strstr(result.reason, "deadline"),
            "An expired deadline must return unknown.");
    finite_mass_result_clear(context, &result);
    clear(context, &p);
    clear(context, &q);

    Z3_dec_ref(context, negative_sum);
    Z3_dec_ref(context, twice_sqrt2);
    Z3_dec_ref(context, sqrt2_minus_one);
    Z3_dec_ref(context, negative_sqrt2);
    Z3_dec_ref(context, sqrt2);
    Z3_dec_ref(context, zero);
    Z3_dec_ref(context, one);
    Z3_dec_ref(context, two);
    Z3_del_context(context);
    printf("%u finite-mass checks passed\n", checks);
    return 0;
}
