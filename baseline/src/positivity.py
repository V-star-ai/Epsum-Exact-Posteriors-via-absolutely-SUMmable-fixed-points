"""Prodigy positivity checks with a standalone Epsum adapter.

Source blocks are unchanged excerpts from Prodigy-main. Imports are consolidated;
the distribution and process adapters below supply standalone dependencies.
Prodigy is distributed under the Apache License 2.0; see ../third_party/Prodigy-LICENSE.txt.
"""

from abc import ABC, abstractmethod
from contextlib import redirect_stdout
from enum import Enum
import io
import json
import logging
from pathlib import Path
import signal
import sys
import tempfile
import time
from typing import Collection, Iterator, List, Optional

# Runtime dependencies are kept in their original wheel archives.
for _wheel in sorted((Path(__file__).resolve().parents[1] / "third_party" / "python").glob("*.whl")):
    sys.path.insert(0, str(_wheel))

import sympy


# Original source: Prodigy-main/prodigy/analysis/exceptions.py:21-22
# SHA-256 of the source block: 1ad0f0984cdfc1ad8687bb7eae6478d2fedca54c54fe5a74d9aa4ebfea629cfb
class HeuristicsError(Exception):
    """ Representing errors occuring in positivity heuristics."""


# Original source: Prodigy-main/prodigy/analysis/exceptions.py:13-14
# SHA-256 of the source block: 1d71bca5c1be8cc42933cc1bac888f304d62a8e09cb5b3b4f4f521b6cd1c382a
class VerificationError(Exception):
    pass


# Original source: Prodigy-main/prodigy/util/logger.py:6-14
# SHA-256 of the source block: 1639382fcef19e37a92e948251abc617b72deaffe9d01eecd5c1179db558873e
def log_setup(name: str, level, file: str = 'test.log') -> logging.Logger:
    logger = logging.getLogger(name)
    logger.setLevel(level)
    fhandler = logging.FileHandler(filename=file, mode='a')
    fhandler.setFormatter(
        logging.Formatter(
            '%(asctime)s - %(name)s - %(levelname)s - %(message)s'))
    logger.addHandler(fhandler)
    return logger


# The original logger writes to an anonymous file, released with the worker.
_log_file = tempfile.TemporaryFile()
log_setup.__defaults__ = (f"/proc/self/fd/{_log_file.fileno()}",)
logger = log_setup("CoefficientDistribution", logging.DEBUG)


# Standalone dependency interface used by the copied heuristics.
class CommonDistributionsFactory:
    @staticmethod
    def from_expr(expression, *variables):
        return _CoefficientDistribution(expression, *variables)


# Original source: Prodigy-main/prodigy/analysis/evtinvariants/heuristics/positivity/positivity.py:5-31
# SHA-256 of the source block: 5e27b6c729470c9f8759ce4d7e09b17d5c36e8fc10d5858eb10875ce9cc9311d
class PositivityHeuristic(ABC):

    def __init__(self, sub_heuristic: Optional['PositivityHeuristic'] = None):
        self.sub_heuristic = sub_heuristic

    def is_positive(self, f: str) -> Optional[bool]:
        """
        Checks heuristically whether a function _f_ has a non-negative power series
        expansion.

        ..returns:
            - None: We do not know
            - True: It has a non-negative power series expansion
            - False: There exists at least one negative coefficient in the power series expansion
        """
        if self.sub_heuristic:
            result = self.sub_heuristic.is_positive(f)
            if result is False or result is True:
                return result
        return self._is_positive(f)

    @abstractmethod
    def _is_positive(self, f: str) -> Optional[bool]:
        ...

    def __str__(self) -> str:
        return self.__class__.__name__


# Original source: Prodigy-main/prodigy/analysis/evtinvariants/heuristics/positivity/polynomial_positivity.py:11-24
# SHA-256 of the source block: da423b4896d14f3a1ad420ed62925c540213a6b2e68f806f8adf93b0526e7fb3
class FinitePolynomialPositivity(PositivityHeuristic):
    logger = log_setup("FinitePolynomialPositivity", logging.DEBUG)

    def __init__(self, sub_heuristic: Optional[PositivityHeuristic] = None):
        super().__init__(sub_heuristic)

    def _is_positive(self, f: str) -> Optional[bool]:
        s_f: sympy.Expr = sympy.S(f)
        if s_f.is_polynomial():
            self.logger.debug("Determine positivity of polynomial %s", s_f)
            if s_f.is_constant():
                return s_f.is_positive
            return all(coefficient >= 0 for coefficient in s_f.as_poly().coeffs())
        raise HeuristicsError(f"Given function {f} is not a polynomial.")


# Original source: Prodigy-main/prodigy/analysis/evtinvariants/heuristics/positivity/rational_function.py:13-46
# SHA-256 of the source block: 8a794025a94a2b5296a0d3a52cca53ced823e425a72c40dd60d883e716443f0a
class SingleRationalFunction(PositivityHeuristic):
    logger = log_setup("SingleRationalFunction", logging.DEBUG)

    def __init__(self, sub_heuristic: Optional[PositivityHeuristic] = None):
        super().__init__(sub_heuristic)
        self._poly_heuristic = FinitePolynomialPositivity(sub_heuristic)

    def _num_denom_check(self, numerator: sympy.Expr, denominator: sympy.Expr) -> Optional[bool]:
        s_denom_cterm, s_denom_rest = denominator.as_coeff_Add()
        numerator_positivity = self._poly_heuristic.is_positive(str(numerator))
        if numerator_positivity is False:
            return None
        if s_denom_cterm <= 0:
            return None
        if any(coefficient > 0 for coefficient in s_denom_rest.as_poly().coeffs()):
            return None
        return True

    def _is_positive(self, f: str) -> Optional[bool]:
        s_f: sympy.Expr = sympy.S(f)
        if not s_f.is_rational_function():
            raise HeuristicsError(f"The given function is not rational {f=}")
        if s_f.is_polynomial():
            self.logger.debug("Forward to poly heuristic")
            return self._poly_heuristic.is_positive(str(s_f))
        if isinstance(s_f, sympy.Add):
            raise HeuristicsError(f"The given function is a sum of rational functions {f=}.")

        self.logger.debug("try do decide positivity for %s", f)
        s_numerator, s_denominator = s_f.as_numer_denom()
        res1 = self._num_denom_check(s_numerator, s_denominator)
        res2 = self._num_denom_check(-s_numerator, -s_denominator)
        self.logger.debug("result: %s", res1 or res2)
        return res1 or res2


# Original source: Prodigy-main/prodigy/analysis/evtinvariants/heuristics/positivity/rational_function.py:49-116
# SHA-256 of the source block: 94662e3d71c73f9f20061b0da18a5a6751a72561bd58ca5413cc67f799d179ad
class RationalFunctionDenomSign(PositivityHeuristic):
    logger = log_setup("RationalFunctionDenomSign", logging.DEBUG)

    def __init__(self, dist_fact: CommonDistributionsFactory, sub_heuristic: Optional[PositivityHeuristic] = None):
        super().__init__(sub_heuristic)
        self.dist_fact = dist_fact

    def _is_positive(self, f: sympy.Expr) -> Optional[bool]:
        """
        Checks heuristically whether a univariate rational function _f_ has a non-negative power series
        expansion.

        ..returns:
            - None: We do not know
            - True: It has a non-negative power series expansion
            - False: There exists at least one negative coefficient in the power series expansion
        """
        self.logger.debug("check non-negativity for %s", f)

        # TODO  f might be a sum of rational functions (partial fraction decomposition).
        if isinstance(f, sympy.Add):
            self.logger.debug("Try to solve positivity by looking at sum terms individually.")
            for sub_f in f.args:
                res = self.is_positive(sub_f.apart())
                if res is not True:
                    self.logger.debug("Sum decomposition did not work. Try together()")
                    return self.is_positive(f.together())
            return True

        # Getting f as numerator/denominator and check whether it is indeed a rational function.
        numerator, denominator = f.as_numer_denom()

        # Check whether f is univariate (others not supported currently)
        if len(denominator.free_symbols) > 1:
            self.logger.info("Multivariate functions like %s are currently not supported", f)
            return None

        self.logger.debug("\nnumerator (non-poly) %s\ndenominator (non-poly) %s", numerator, denominator)
        if not (numerator.is_polynomial() and denominator.is_polynomial()):
            self.logger.info("%s is not a rational function.", f)
            return None

        # convert numerator and denominator into polynomial objects
        # as_poly() fails converting constant polynomials without specified variables
        # so we give it a _DUMMY_ variable.
        maybe_numerator = numerator.as_poly(*numerator.free_symbols)
        numerator = maybe_numerator if maybe_numerator else numerator.as_poly(sympy.S("DUMMY"))
        maybe_denominator = denominator.as_poly(*denominator.free_symbols)
        denominator = maybe_denominator if maybe_denominator else denominator.as_poly(sympy.S("DUMMY"))
        self.logger.debug("\nnumerator %s\ndenominator %s", numerator, denominator)

        # Check the coefficients of the denominator
        d_coeffs = denominator.all_coeffs()
        n_coeffs = numerator.all_coeffs()

        # Check the constant coefficient and factor a minus sign if necessary
        if d_coeffs[-1] < 0:
            self.logger.debug("Try factoring a minus sign in %s", f)
            d_coeffs = [-x for x in d_coeffs]
            n_coeffs = [-x for x in n_coeffs]
        if all(map(lambda x: x <= 0, d_coeffs[:-1])):  # are all other coefficients non-positive?
            if all(map(lambda x: x >= 0, n_coeffs)):  # are all nominator coefficients non-negative?
                self.logger.info("Invariant validates as non-negative FPS.")
                return True

        # We don't know otherwise
        self.logger.info("Heuristic failed, we dont know!")
        return None


# Original source: Prodigy-main/prodigy/analysis/evtinvariants/heuristics/positivity/individual_sum_terms.py:11-31
# SHA-256 of the source block: 8763ff0c3f52d46b2388bad2607d45f5335bcc4e7b0398c24c68b837eae2f080
class SumPositivity(PositivityHeuristic):
    logger = log_setup("SumPositivity", logging.DEBUG)

    def __init__(self, term_heuristic: PositivityHeuristic, sub_heuristic: Optional[PositivityHeuristic] = None):
        if term_heuristic is None:
            raise HeuristicsError("The SumPositivity heuristic needs a term heuristic.")
        super().__init__(sub_heuristic)
        self._term_heuristic = term_heuristic

    def _is_positive(self, f: str) -> Optional[bool]:
        s_f = sympy.S(f)
        if isinstance(s_f, sympy.Add):
            for term in s_f.args:
                self.logger.debug("checking positivity for %s", term)
                result = self._term_heuristic.is_positive(str(term))
                if result is False or result is None:
                    self.logger.debug("Could not determinine positivity")
                    return None
            self.logger.debug("Positive %s", f)
            return True
        return self._term_heuristic.is_positive(f)


# Original source: Prodigy-main/prodigy/analysis/evtinvariants/heuristics/positivity/iterate_terms.py:9-39
# SHA-256 of the source block: 64a42399215a13999fe086b1794aa53cfee0a7262c9395e3d8e44ea8201b5e89
class IterateTermsHeuristic(PositivityHeuristic):
    """
        This heuristic generates the first _iterations_ terms (default: 10) and checks whether there is
        a negative coefficient, hence witnessing negativity of the formal power series. For the term generation,
        the heuristics it relies on the distribution functionality to generate terms.

        ..returns:
            - False: The given distribution is not non-negative (i.e., there is at least one negative coefficient)
            - None: The first _iterations_ may coefficients were >= 0.
    """

    # pylint: disable-msg=keyword-arg-before-vararg
    def __init__(self,
                 dist_fact: CommonDistributionsFactory,
                 iterations: int = 10,
                 sub_heuristic: Optional[PositivityHeuristic] = None,
                 *variables: str):
        super().__init__(sub_heuristic)
        self._factory = dist_fact
        self._max_iters = iterations
        self._vars = variables
    # pylint: enable-msg=keyword-arg-before-vararg

    def _is_positive(self, f: str) -> Optional[bool]:
        dist = self._factory.from_expr(f, *self._vars)
        for i, (prob, _) in enumerate(dist):
            if i >= self._max_iters:
                return None
            if sympy.S(prob) < 0:
                return False
        return True


# Original source: Prodigy-main/prodigy/analysis/evtinvariants/heuristics/positivity/dominat_root_rejection.py:12-58
# SHA-256 of the source block: 39554d12a734159e07b3a9dbed5bd165610fd6e1db58729944b8143fd8c87045
class DominantRootHeuristic(PositivityHeuristic):
    """
    This heuristic tries to falsify positivity for univariate rational functions by using results about dominant
    roots in the characteristic polynomial of the linear recurrence sequence related to it.
    More details can be found in https://arxiv.org/pdf/1309.1550.pdf in particular Proposition 2.
    """

    logger = log_setup("DominantRootHeuristic", logging.DEBUG)

    def _is_positive(self, f: str) -> Optional[bool]:
        s_f = sympy.S(f)
        if len(s_f.free_symbols) > 1:
            raise VerificationError(f"Currently only univariate rational functions are supported. Given {f}")
        if not s_f.is_rational_function():
            raise VerificationError(f"The heuristic does not work on non-rational funtions. Given {f}")

        self.logger.debug("Put rational function into canoncial form.")
        s_f = s_f.cancel()
        if s_f.is_polynomial():
            # It was not a proper rational function but a polynomial instead.
            return FinitePolynomialPositivity().is_positive(str(s_f))
        self.logger.debug("Cancelled fraction: %s", s_f)
        s_num, s_denom = s_f.as_numer_denom()
        print(f"Remainder: {sympy.prem(s_num, s_denom)}")
        s_denom_as_poly = sympy.Poly(s_denom.as_poly().all_coeffs()[::-1], *s_f.free_symbols)
        self.logger.debug("Characteristic Polynomial of LRS: %s", s_denom_as_poly)

        real_roots = s_denom_as_poly.real_roots()
        if len(real_roots) == 0:
            # No dominant real root -> thus there definetly is a negative sign somewhere.
            self.logger.debug("No real roots found. Not positive!")
            return False
        else:
            # We have at least one real root.
            self.logger.debug("Real roots of polynomial: %s", real_roots)
            all_roots = s_denom_as_poly.all_roots()
            self.logger.debug("All roots of polynomial: %s", all_roots)
            max_all_roots = max(sympy.Abs(root) for root in all_roots)
            max_real_roots = max(sympy.Abs(root) for root in real_roots)
            if max_real_roots >= max_all_roots:
                # real roots are dominant.
                self.logger.debug("We have at least one real dominant root. -> Result UNKNOWN")
                return None
            else:
                # No real dominant root. The LRS has infinitely many negative coefficients.
                self.logger.debug("No real dominant root. -> Not positive!")
                return False


# Original source: Prodigy-main/prodigy/analysis/evtinvariants/heuristics/positivity/logical.py:8-20
# SHA-256 of the source block: 9ae2898160e8b3501642c53d516786c3dfd5ead5225793b659b4ab66a7bc8e11
class OrHeuristic(PositivityHeuristic):

    def __init__(self, sub_heuristic: Optional[PositivityHeuristic] = None, *heuristics: PositivityHeuristic):
        super().__init__(sub_heuristic)
        self._heuristics: List[PositivityHeuristic] = list(heuristics)

    def _is_positive(self, f: str) -> Optional[bool]:
        result = None
        for heuristic in self._heuristics:
            result = heuristic.is_positive(f)
            if result is True or result is False:
                return result
        return result


# Original source: Prodigy-main/prodigy/analysis/evtinvariants/heuristics/positivity/logical.py:23-36
# SHA-256 of the source block: dd5640c5bd9b5dffea30dbb165bbc33b79c2e72742f7e8d290c3390e0b446848
class AndHeuristic(PositivityHeuristic):

    def __init__(self, sub_heuristic: Optional[PositivityHeuristic] = None,
                 *heuristics: Collection[PositivityHeuristic]):
        super().__init__(sub_heuristic)
        self._heuristics: List[PositivityHeuristic] = list(*heuristics)

    def _is_positive(self, f: str) -> Optional[bool]:
        result = None
        for heuristic in self._heuristics:
            result = heuristic.is_positive(f)
            if result is False or result is None:
                return False
        return result


# Original source: Prodigy-main/prodigy/analysis/evtinvariants/heuristics/positivity/logical.py:39-49
# SHA-256 of the source block: b87a5692bb48156dadf596559354e89e9dd487c424cdefa5431424bfd3793dbe
class NotHeuristic(PositivityHeuristic):

    def __init__(self, heuristic: PositivityHeuristic, sub_heuristic: Optional[PositivityHeuristic] = None):
        super().__init__(sub_heuristic)
        self._heuristic = heuristic

    def _is_positive(self, f: str) -> Optional[bool]:
        result = self._heuristic.is_positive(f)
        if result is None:
            return None
        return not result


# Original source: Prodigy-main/prodigy/analysis/evtinvariants/heuristics/positivity/heuristics_factory.py:12-25
# SHA-256 of the source block: 87c358b907e2cdeeb5a1623193e5295909f4beb0f526b79044641c87aca4eaeb
class PositivityHeuristics(Enum):
    INDIVIDUAL_SUM = SumPositivity
    ITERATE_TERMS = IterateTermsHeuristic
    OR = OrHeuristic
    AND = AndHeuristic
    NOT = NotHeuristic
    POLYNOMIAL = FinitePolynomialPositivity
    TRUE_RAT_FUNC = SingleRationalFunction
    MIXED_RAT_FUNC = RationalFunctionDenomSign
    DEFAULT = RationalFunctionDenomSign

    @staticmethod
    def create(heuristic_type: 'PositivityHeuristics', *args, **kwargs) -> PositivityHeuristic:
        return heuristic_type.value(*args, **kwargs)


# Original source: Prodigy-main/prodigy/distribution/generating_function.py:25-31
# SHA-256 of the source block: e0bb9b969243158e1b24a8ba04266810588a9063dc6f4989d263c5679b256088
def _term_generator(function: sympy.Poly):
    assert isinstance(function,
                      sympy.Poly), "Terms can only be generated for finite GF"
    poly = function
    while poly.as_expr() != 0:
        yield poly.EC(), poly.EM().as_expr()
        poly -= poly.EC() * poly.EM().as_expr()


# Standalone distribution adapter. The copied coefficient generators retain
# Prodigy's polynomial and graded-lexicographic enumeration. Regular rational
# functions admit exact coefficient extraction by derivatives at the origin.
class _CoefficientDistribution:
    def __init__(self, expression, *variables):
        self._function = sympy.cancel(sympy.S(expression))
        symbols = self._function.free_symbols | {sympy.Symbol(str(v)) for v in variables}
        self._variables = tuple(sorted(symbols, key=str))
        _require_regular_rational(self._function)

    def __iter__(self):
        if self._function.is_polynomial(*self._variables):
            if not self._variables:
                if self._function != 0:
                    yield str(self._function), {}
                return
            terms = _term_generator(sympy.Poly(self._function, *self._variables))
        else:
            terms = self._mult_term_generator()
        for coefficient, monomial in terms:
            yield str(coefficient), monomial

    def _probability_of_state(self, state):
        coefficient = self._function
        for variable in self._variables:
            degree = int(state.get(str(variable), 0))
            coefficient = sympy.diff(coefficient, variable, degree)
            coefficient = coefficient.subs(variable, 0) / sympy.factorial(degree)
        return sympy.cancel(coefficient)

    # Original source: Prodigy-main/prodigy/distribution/generating_function.py:247-280
    # SHA-256 of the source block: 7c8a5daa849ac502be4aa1db0e96e0452fafbcaca589147a8aa6fc1ce66d12f6
    def _mult_term_generator(self):
        """
            Generates terms of multivariate generating function in `grlex` order.
        """
        i = 1
        while True:
            # The easiest method is to create all monomials of until total degree `i` and sort them.
            logger.debug("Generating and sorting of new monomials")
            new_monomials = sorted(
                sympy.polys.monomials.itermonomials(self._variables, i),
                key=sympy.polys.orderings.monomial_key("grlex",
                                                       list(self._variables)))
            # instead of repeating all the monomials for higher total degrees, just cut-off the already created ones.
            if i > 1:
                new_monomials = new_monomials[
                                sympy.polys.monomials.
                                monomial_count(len(self._variables), i - 1):]
            logger.debug("Monomial_generation done")

            # after we have the list of new monomials, create (probability, state) pais and yielding them.
            for monomial in new_monomials:
                state = {}
                if monomial == 1:
                    for var in self._variables:
                        state[var.name] = 0
                else:
                    state = {
                        str(var): val
                        for var, val in
                        monomial.as_expr().as_powers_dict().items()
                    }
                yield self._probability_of_state(state), monomial.as_expr()
            logger.debug("\t>Terms generated until total degree of %d", i)
            i += 1


# Epsum interoperability adapter: exact coefficient conversion and JSON transport.
def _epsum_root(coefficients, index):
    """Convert an exact Epsum algebraic coefficient to the same SymPy root."""
    if not isinstance(coefficients, (list, tuple)) or not coefficients:
        raise ValueError("RootOf requires a nonempty coefficient list.")
    coefficients = [sympy.Rational(coefficient) for coefficient in coefficients]
    root_index = sympy.sympify(index)
    if root_index.is_Integer is not True or root_index < 1:
        raise ValueError("RootOf requires a positive integer real-root index.")
    variable = sympy.Symbol("_root_variable")
    polynomial = sympy.Poly.from_list(list(reversed(coefficients)), variable)
    # CRootOf orders real roots increasingly before complex roots. Epsum uses
    # the same increasing real-root order with indices starting at one.
    root = sympy.CRootOf(polynomial, int(root_index) - 1)
    if root.is_real is not True:
        raise ValueError("RootOf index does not select a real root.")
    return root



def _prepare(request):
    """Convert the candidate before invoking the positivity kernel."""
    if not isinstance(request, dict) or not isinstance(request.get("expression"), str):
        raise ValueError("Expected a JSON object with an expression string.")
    expression = sympy.sympify(request["expression"], locals={"RootOf": _epsum_root})
    return sympy.cancel(expression)



def _check(expression, heuristic):
    start = time.perf_counter()
    try:
        result = heuristic.is_positive(expression)
        if result is True:
            response = {
                "decision": "accepted",
                "raw_result": "true",
                "reason": "Prodigy SingleRationalFunction certified nonnegativity.",
            }
        elif result is False:
            response = {
                "decision": "unknown",
                "raw_result": "false",
                "reason": "Prodigy returned False; nonnegativity was not certified.",
            }
        elif result is None:
            response = {
                "decision": "unknown",
                "raw_result": "none",
                "reason": "Prodigy could not establish nonnegativity.",
            }
        else:
            raise TypeError("Prodigy returned an unsupported decision value.")
    except Exception as error:
        response = {
            "decision": "unknown",
            "raw_result": "exception",
            "reason": f"{type(error).__name__}: {error}",
        }
    response["seconds"] = time.perf_counter() - start
    return response



# Each independent check, including its expression conversion, has a wall-clock
# budget. A failed, unsupported, or unfinished check contributes no certificate.
_CHECK_SECONDS = 5.0
_PREFIX_TERMS = 10


class _CheckTimeout(BaseException):
    pass


def _deadline_expired(_signal, _frame):
    raise _CheckTimeout("The positivity check exceeded its wall-clock budget.")


def _require_regular_rational(expression):
    """Require an exact real rational FPS before invoking upstream checkers."""
    if expression.has(sympy.nan, sympy.zoo, sympy.oo, -sympy.oo):
        raise ValueError("The candidate contains a non-finite coefficient.")
    variables = tuple(sorted(expression.free_symbols, key=str))
    if expression.is_rational_function(*variables) is not True:
        raise ValueError("The candidate is not a rational function.")
    numerator, denominator = expression.as_numer_denom()
    origin = {variable: 0 for variable in variables}
    constant = denominator.subs(origin)
    if constant.is_zero is not False:
        raise ValueError("The reduced denominator must be nonzero at the origin.")
    for polynomial in (numerator, denominator):
        coefficients = sympy.Poly(polynomial, *variables).coeffs() if variables else [polynomial]
        for coefficient in coefficients:
            if coefficient.is_real is not True or coefficient.is_algebraic is not True:
                raise ValueError("Coefficients must be exact real algebraic numbers.")
            if not any(value is True for value in
                       (coefficient.is_zero, coefficient.is_positive, coefficient.is_negative)):
                raise ValueError("An exact coefficient sign could not be determined.")


class _RegularDenominatorSign(RationalFunctionDenomSign):
    """Validate every recursive summand without altering the upstream class."""
    def is_positive(self, expression):
        expression = sympy.S(expression)
        _require_regular_rational(expression)
        return super().is_positive(expression)


def _run_check(name, operation):
    start = time.perf_counter()
    previous_handler = signal.signal(signal.SIGALRM, _deadline_expired)
    previous_timer = signal.setitimer(signal.ITIMER_REAL, _CHECK_SECONDS)
    try:
        # DominantRootHeuristic prints a diagnostic; stdout is the JSON channel.
        with redirect_stdout(io.StringIO()):
            result = operation()
        if result is not True and result is not False and result is not None:
            raise TypeError("Prodigy returned an unsupported decision value.")
        record = {"name": name, "raw_result": {True: "true", False: "false", None: "none"}[result]}
    except _CheckTimeout as error:
        record = {"name": name, "raw_result": "timeout", "reason": str(error)}
    except Exception as error:
        record = {"name": name, "raw_result": "exception", "reason": f"{type(error).__name__}: {error}"}
    finally:
        signal.setitimer(signal.ITIMER_REAL, 0)
        signal.signal(signal.SIGALRM, previous_handler)
        if previous_timer[0] > 0:
            elapsed = time.perf_counter() - start
            signal.setitimer(signal.ITIMER_REAL, max(0.000001, previous_timer[0] - elapsed), previous_timer[1])
    record["seconds"] = time.perf_counter() - start
    return record


def _sum_form(expression):
    """Expose polynomial and partial-fraction summands before their checks."""
    if len(expression.free_symbols) == 1:
        return sympy.apart(expression)
    return sympy.ratsimp(expression)


def _portfolio_check(expression):
    start = time.perf_counter()
    checks = []
    domain = _run_check("regular_rational_fps", lambda: (_require_regular_rational(expression), True)[1])
    if domain["raw_result"] != "true":
        return {"decision": "unknown", "raw_result": domain["raw_result"],
                "reason": domain.get("reason", "The candidate is not a regular rational FPS."),
                "seconds": time.perf_counter() - start, "checks": [domain],
                "check_budget_seconds": _CHECK_SECONDS, "prefix_terms": _PREFIX_TERMS}
    if expression == 0:
        return {"decision": "accepted", "raw_result": "true",
                "reason": "The zero FPS has no negative coefficients.",
                "seconds": time.perf_counter() - start, "checks": [domain],
                "check_budget_seconds": _CHECK_SECONDS, "prefix_terms": _PREFIX_TERMS}

    create = PositivityHeuristics.create
    factory = CommonDistributionsFactory
    if expression.is_polynomial():
        checks.append(_run_check("FinitePolynomialPositivity", lambda:
            create(PositivityHeuristics.POLYNOMIAL).is_positive(expression)))
    checks.append(_run_check("SingleRationalFunction", lambda:
        create(PositivityHeuristics.TRUE_RAT_FUNC).is_positive(expression)))
    checks.append(_run_check("SumPositivity", lambda:
        create(PositivityHeuristics.INDIVIDUAL_SUM,
               create(PositivityHeuristics.TRUE_RAT_FUNC)).is_positive(_sum_form(expression))))
    checks.append(_run_check("RationalFunctionDenomSign", lambda:
        _RegularDenominatorSign(factory).is_positive(sympy.ratsimp(expression))))
    checks.append(_run_check("IterateTermsHeuristic", lambda:
        create(PositivityHeuristics.ITERATE_TERMS, factory, _PREFIX_TERMS).is_positive(expression)))
    if len(expression.free_symbols) <= 1:
        checks.append(_run_check("DominantRootHeuristic", lambda:
            DominantRootHeuristic().is_positive(expression)))

    # Every applicable mathematical check runs, even if another has certified
    # the candidate. Logical combinators are preserved as upstream utilities;
    # in particular, NotHeuristic is not a nonnegativity proof rule.
    positive = [check["name"] for check in checks if check["raw_result"] == "true"]
    negative = [check["name"] for check in checks if check["raw_result"] == "false"]
    if negative:
        reason = "Prodigy reported nonpositivity: " + ", ".join(negative) + "."
        if positive:
            reason = "Conflicting heuristic decisions; nonnegativity was not certified."
        decision, raw_result = "unknown", "false"
    elif positive:
        decision, raw_result = "accepted", "true"
        reason = "Prodigy certified nonnegativity: " + ", ".join(positive) + "."
    else:
        decision, raw_result = "unknown", "none"
        reason = "Prodigy's positivity checks could not establish nonnegativity."
    return {"decision": decision, "raw_result": raw_result, "reason": reason,
            "seconds": time.perf_counter() - start, "checks": checks,
            "check_budget_seconds": _CHECK_SECONDS, "prefix_terms": _PREFIX_TERMS}


def _main():
    print(json.dumps({"ready": True, "sympy_version": sympy.__version__,
                      "check_budget_seconds": _CHECK_SECONDS, "prefix_terms": _PREFIX_TERMS}), flush=True)
    for line in sys.stdin:
        try:
            expression = _prepare(json.loads(line))
        except Exception as error:
            print(json.dumps({"prepared": False, "decision": "unknown",
                              "raw_result": "exception", "reason": f"{type(error).__name__}: {error}",
                              "seconds": 0.0}), flush=True)
            continue
        # Preparation belongs to certification; the acknowledgement separates
        # format conversion from the positivity kernel's own timing.
        print(json.dumps({"prepared": True}), flush=True)
        command = sys.stdin.readline()
        if not command:
            break
        if json.loads(command) != {"check": True}:
            raise ValueError("Expected a positivity check command.")
        print(json.dumps(_portfolio_check(expression)), flush=True)


if __name__ == "__main__":
    _main()
