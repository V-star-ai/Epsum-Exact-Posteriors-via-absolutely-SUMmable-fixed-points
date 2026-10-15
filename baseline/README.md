# Occupation-measure baseline

This directory contains the baseline used to compare Epsum's certification with
the occupation-measure approach of:

Darion Haase, Kevin Batz, Adrian Gallus, Benjamin Lucien Kaminski,
Joost-Pieter Katoen, Lutz Klinkenberg, and Tobias Winkler.
**Generating Functions Meet Occupation Measures: Invariant Synthesis for
Probabilistic Loops.** ESOP 2026.
[Extended version](https://arxiv.org/abs/2601.13991).

The baseline combines Epsum's synthesis implementation with Prodigy's
positivity-checking components and a finite-mass checker implemented in this
project.

## File structure

| Path | Purpose |
| --- | --- |
| `bin/esop-infer` | Baseline executable. |
| `src/synthesis/` | Copies of Epsum's synthesis code and its algebra, frontend, and semantics dependencies. |
| `src/positivity.py` | Prodigy positivity source blocks and the standalone Python adapter. |
| `src/finite_mass.c`, `src/finite_mass.h` | Exact finite-mass certification. |
| `src/baseline.cpp`, `src/baseline.hpp` | Inference pipeline and command-line entry point. |
| `src/runtime.cpp`, `src/runtime.hpp` | Deadline enforcement and timing. |
| `third_party/` | Prodigy license and bundled Python dependency wheels. |
| `CMakeLists.txt` | Build configuration. |

## Identical synthesis

The synthesis implementation is **identical to Epsum's**. The 12 source files in
`src/synthesis/` are byte-for-byte copies of the corresponding files in `../src/`.
They include template construction, constraint processing, candidate solving,
symbolic semantics, and the supporting frontend and algebra code. The test
`../tests/baseline/test_synthesis_source.py` checks both the file inventory and
the contents.

Both tools use the same benchmark programs and template bounds. Keeping synthesis
fixed allows the comparison to focus on the different certification procedures.
Both time synthesis through construction and reduction of the native candidate.
Candidate rendering, Python initialization, conversion, and both baseline checks
count as certification. Different certification decisions can cause the tools to
perform different numbers of synthesis attempts.

## Positivity from Prodigy

`src/positivity.py` contains every class in Prodigy's dedicated
`prodigy/analysis/evtinvariants/heuristics/positivity/` subsystem, including
its checking algorithms, composition utilities, and factory. Each copied block
has its original source path, line range, and SHA-256 hash. The checker definitions
are copied verbatim; imports are consolidated in the standalone module.

The source is [Prodigy](https://github.com/LKlinke/Prodigy), commit
[`1946f3cba90addf777799d09425c9b40e76b039e`](https://github.com/LKlinke/Prodigy/tree/1946f3cba90addf777799d09425c9b40e76b039e).
Prodigy's Apache-2.0 license is included in
`third_party/Prodigy-LICENSE.txt`.

### Copied source inventory

In this table, `positivity/` is relative to
`prodigy/analysis/evtinvariants/heuristics/`. Line ranges refer to the upstream
files at the commit above and include the complete class or function body.

| Source path, definition, and lines | Positivity-checking role |
| --- | --- |
| `positivity/positivity.py`, `PositivityHeuristic`, 5–31 | Three-valued interface (`True`, `False`, unknown) and preliminary sub-checks. |
| `positivity/polynomial_positivity.py`, `FinitePolynomialPositivity`, 11–24 | Checks all coefficients of a finite polynomial. |
| `positivity/rational_function.py`, `SingleRationalFunction`, 13–46 | Structural sufficient condition on numerator and denominator coefficient signs. |
| `positivity/rational_function.py`, `RationalFunctionDenomSign`, 49–116 | Recursive sum handling and denominator-sign checks for supported rational expressions. |
| `positivity/individual_sum_terms.py`, `SumPositivity`, 11–31 | Certifies a sum when the supplied term checker certifies every summand. |
| `positivity/iterate_terms.py`, `IterateTermsHeuristic`, 9–39 | Enumerates a finite coefficient prefix to find negative coefficients; certifies only if finite enumeration finishes. |
| `positivity/dominat_root_rejection.py`, `DominantRootHeuristic`, 12–58 | Rejects some univariate rational series using the dominant roots of the associated recurrence. |
| `positivity/logical.py`, `OrHeuristic`, 8–20 | Returns the first decisive result of its component checks. |
| `positivity/logical.py`, `AndHeuristic`, 23–36 | Conjunction utility; the upstream implementation maps an unknown component result to `False`. |
| `positivity/logical.py`, `NotHeuristic`, 39–49 | Negates a definite component decision. |
| `positivity/heuristics_factory.py`, `PositivityHeuristics`, 12–25 | Constructs the available checks and composition utilities. |
| `prodigy/analysis/exceptions.py`, `VerificationError`, 13–14; `HeuristicsError`, 21–22 | Exceptions used by the copied checkers. |
| `prodigy/util/logger.py`, `log_setup`, 6–14 | Logging support used by the copied checkers. |
| `prodigy/distribution/generating_function.py`, `_term_generator`, 25–31; `GeneratingFunction._mult_term_generator`, 247–280 | Finite-polynomial and graded-lexicographic coefficient enumeration used by the prefix check. |

The synthesis strategies in
`prodigy/analysis/evtinvariants/heuristics/strategies.py` select and compose these
same checks. They introduce no additional positivity criterion. The constraints
in `prodigy/analysis/solver/smtz3_solver.py:44–56` restrict templates during
synthesis; they are not a separate candidate checker. This baseline retains
Epsum's unchanged synthesis rather than importing Prodigy's synthesizer.

### Standalone dispatch

The adapter supplies exact coefficient conversion, coefficient iteration, and
JSON communication without importing Prodigy's program parser or synthesis
engine. Adapter code is separate from the attributed source blocks. The coefficient
adapter uses the copied polynomial and monomial generators, orders variables by
name, and computes coefficients exactly by differentiation at the origin.

Before checking, the adapter reduces the candidate and requires a rational FPS
with exact real algebraic coefficients and a denominator nonzero at the origin.
The zero series is accepted directly. For other candidates it runs, in order:

1. `FinitePolynomialPositivity`, when the candidate is a polynomial.
2. `SingleRationalFunction` on the reduced rational expression.
3. `SumPositivity(SingleRationalFunction)` on a partial-fraction form for a
   univariate expression, or on `ratsimp()` for a multivariate expression.
4. `RationalFunctionDenomSign` on `ratsimp()`, with domain checks on recursive
   summands.
5. `IterateTermsHeuristic` with Prodigy's default bound of 10 coefficients.
6. `DominantRootHeuristic`, for univariate or constant expressions.

Every applicable check is attempted, including after an earlier check succeeds.
Each check, including its local expression preparation, has a five-second
wall-clock budget; the inference call also retains its global timeout.
Unsupported inputs, exceptions, and individual check timeouts contribute an
unknown result. At least one affirmative result and no negative result are
required for acceptance. A negative prefix coefficient or dominant-root
rejection cannot certify nonnegativity; ten nonnegative coefficients of an
infinite series cannot certify it either.

The factory constructs the selected checks. The logical combinators are copied
utilities, not additional mathematical tests: in particular, `NotHeuristic`
negates a decision and is not invoked as an independent nonnegativity proof.
Original diagnostics are captured outside the JSON channel, and temporary
logging leaves no files in the repository. Per-check names, outcomes, and times
are included in the normal inference statistics. The configuration label is
`Prodigy_positivity_portfolio_then_finite_mass`.


## Finite mass

Prodigy's
[`evt_invariant_synthesis`](https://github.com/LKlinke/Prodigy/blob/1946f3cba90addf777799d09425c9b40e76b039e/prodigy/analysis/evtinvariants/invariant_synthesis.py)
path accepts candidates after positivity checking without invoking a finite-mass
check. This baseline therefore implements that certification stage in
`src/finite_mass.c` and `src/finite_mass.h`.

After positivity succeeds, the checker substitutes a common variable for all
generating variables, cancels common polynomial factors exactly, and checks the
reduced denominator for real roots in `(0, 1]`. It uses exact real-algebraic
arithmetic through Z3. The candidate passes only when finite mass is established.

See the [root README](../README.md) for setup, smoke tests, and the comparison
script. The baseline uses the bundled SymPy and mpmath wheels directly; no
separate Python package installation is required.
