# Occupation-measure baseline

This directory contains the baseline used to compare Epsum's certification with
the occupation-measure approach of:

Darion Haase, Kevin Batz, Adrian Gallus, Benjamin Lucien Kaminski,
Joost-Pieter Katoen, Lutz Klinkenberg, and Tobias Winkler.
**Generating Functions Meet Occupation Measures: Invariant Synthesis for
Probabilistic Loops.** ESOP 2026.
[Extended version](https://arxiv.org/abs/2601.13991).

The baseline combines Epsum's synthesis implementation with Prodigy's structural
positivity heuristic and a finite-mass checker implemented in this project.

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

`src/positivity.py` preserves the `SingleRationalFunction` heuristic and its
required classes and functions from [Prodigy](https://github.com/LKlinke/Prodigy).
Each extracted block has a comment identifying its original source path, line
range, and SHA-256 hash. The standalone adapter consolidates imports and adds
exact coefficient conversion and JSON communication outside those source blocks.
The extracted heuristic code is unchanged.

The source blocks match Prodigy commit
[`1946f3cba90addf777799d09425c9b40e76b039e`](https://github.com/LKlinke/Prodigy/tree/1946f3cba90addf777799d09425c9b40e76b039e).
Their fidelity is checked by
`../tests/baseline/test_positivity_source.py`. Prodigy's Apache-2.0 license is
included in `third_party/Prodigy-LICENSE.txt`.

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
