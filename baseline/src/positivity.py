"""Prodigy's structural positivity heuristic.

The source blocks below are unchanged excerpts from Prodigy-main.
Imports are consolidated to make the selected heuristic self-contained.
Prodigy is distributed under the Apache License 2.0; see ../third_party/Prodigy-LICENSE.txt.
"""

from abc import ABC, abstractmethod
import json
import logging
from pathlib import Path
import sys
import tempfile
import time
from typing import Optional

# Runtime dependencies are kept in their original wheel archives.
for _wheel in sorted((Path(__file__).resolve().parents[1] / "third_party" / "python").glob("*.whl")):
    sys.path.insert(0, str(_wheel))

import sympy


# Original source: Prodigy-main/prodigy/analysis/exceptions.py:21-22
# SHA-256 of the source block: 1ad0f0984cdfc1ad8687bb7eae6478d2fedca54c54fe5a74d9aa4ebfea629cfb
class HeuristicsError(Exception):
    """ Representing errors occuring in positivity heuristics."""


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


# Logging configuration for the standalone adapter. The original logger writes
# to an anonymous file, which is released even if the worker is terminated.
_log_file = tempfile.TemporaryFile()
log_setup.__defaults__ = (f"/proc/self/fd/{_log_file.fileno()}",)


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
    """Complete format conversion before the certification timer starts."""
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


def _main():
    heuristic = SingleRationalFunction()
    print(json.dumps({"ready": True, "sympy_version": sympy.__version__}), flush=True)
    for line in sys.stdin:
        try:
            expression = _prepare(json.loads(line))
        except Exception as error:
            print(json.dumps({"prepared": False, "decision": "unknown",
                              "raw_result": "exception", "reason": f"{type(error).__name__}: {error}",
                              "seconds": 0.0}), flush=True)
            continue
        # The native caller charges this preparation to synthesis and starts
        # certification only after receiving this acknowledgement.
        print(json.dumps({"prepared": True}), flush=True)
        command = sys.stdin.readline()
        if not command:
            break
        if json.loads(command) != {"check": True}:
            raise ValueError("Expected a positivity check command.")
        print(json.dumps(_check(expression, heuristic)), flush=True)


if __name__ == "__main__":
    _main()
