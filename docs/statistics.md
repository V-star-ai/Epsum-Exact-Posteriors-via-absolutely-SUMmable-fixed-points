# Inference statistics

Each `infer(program_file, InferenceOptions)` call returns one result with
`schema_version: 2`, `status`, `certificate`, `posterior` and `statistics`. It runs
the complete program under one global deadline (60 seconds by default). The
specified degree pair is reused for every loop. The call does not print, repeat
a benchmark or create batch result files. Candidate rejection and retry remain
internal to that call.
Independent calls have independent histories and certification caches.

Collection uses existing phase clocks, polynomial metadata and solver boundaries.
It does not dump constraints or emit an event per arithmetic operation. Exact
candidate expressions are rendered once and reused for successful output.

```bash
bin/redip-infer tests/programs/reset_walk.pgcl \
    --numerator 1,1 --denominator 1,1 --timeout 60 --log run.jsonl
```

The optional log contains one JSON object per line, with `event`,
`elapsed_seconds` and `data`. Worker boundary events also carry cumulative phase
`timing` with `synthesis_seconds` and `certification_seconds`. Its final `result`
event contains the same result object returned by the API and written to stdout
by the CLI. Existing log files are replaced; parent directories must exist. A log cannot overwrite the input
program, including equivalent symlink or hard-link paths. Open, write, flush and
close failures are reported explicitly.

## Program and block records

All fields below are inside `statistics` unless stated otherwise.

| Field | Meaning |
| --- | --- |
| `template` | Program path, declared variable order, fixed degree vectors, and `block_count`, `loop_count`, `loop_free_count`. |
| `template.lightweight` | Requested certification mode: `true` enables shortcuts (default); `false` uses direct QF_NRA. |
| `template.literal_assignments` | Original natural-literal RHS assignments in declarations (`initialization`) and the program body (`body`), counted before normalization and lowering. |
| `input` | Exact initial `distribution` specified by the independent declarations and its construction `synthesis_seconds`. |
| `blocks` | Ordered block records, with zero-based `index`, `kind` (`loop` or `loop_free`) and `statement_count`. The count describes normalized top-level statements in the loop body or loop-free block; consecutive loop-free statements form one block. |
| `blocks[].status` | `pending`, `running`, or the completed/interrupted outcome. A block that has not started remains `pending`. |
| `blocks[].input` | Exact incoming distribution, present once the block starts. |
| `blocks[].posterior` | Reduced output distribution on success, otherwise null. It becomes the next block's input. |
| `blocks[].certificate` | Accepted loop fixed point, or null for a loop-free or unsuccessful block. |
| `blocks[].synthesis_seconds`, `blocks[].certification_seconds` | Phase time spent in the block, including accrued work if interrupted. Loop-free work before a later loop counts as synthesis; the suffix after the final certification remains certification. Programs without loops use synthesis only. |

A declarations-only program has no blocks and returns its initial distribution.
On interruption, completed block records remain available; the active block
receives the interruption status and accumulated phase times. Later blocks stay
pending with zero durations. The top-level `posterior` is the final program output
on success, and `certificate` is the last loop's accepted fixed point, or null if
the program contains no loop. Non-success outcomes have null top-level expressions.

## Search and candidate records

All fields below are inside `statistics` unless stated otherwise.

| Field | Meaning |
| --- | --- |
| `searches` | One search record per reached loop, using the complete rectangular template at the requested degrees, including candidate retries. |
| `searches[].block`, `candidates[].block` | Index of the loop block that owns the search or candidate. |
| `searches[].template_parameters` | Constructed parameter count, split into numerator and denominator counts. Absent if construction did not finish. |
| `searches[].constraints.raw` | Parameter, coefficient-equation and nonzero-condition counts before exact preprocessing, with the total number of polynomial terms. Nonzero conditions include assignment-domain obligations. |
| `searches[].constraints.preprocessed` | Surviving free parameters, equations, nonzero conditions and separate equation/nonzero term counts. |
| `searches[].setup_seconds` | Synthesis phase time preparing this template, transformations, constraints and candidate source. |
| `searches[].candidate_source` | `exact_reconstruction` or `nlsat`, determined by the actual solver construction route. Absent if that boundary was not reached. |
| `searches[].candidate_requests` | `started` and `completed` requests to the candidate source, including a final UNSAT/UNKNOWN request with no candidate. Exact instantiation/reduction must finish for a SAT request to count as completed. |
| `searches[].smt_checks` | `started` and `completed` actual Z3 checks; exact reconstruction contributes zero. Completion means the solver check returned, including UNSAT or UNKNOWN, before model extraction. |
| `searches[].completed` | Whether the final search boundary was recorded. An interrupted search retains shared request/check counters and has `status: interrupted`. |
| `candidates` | All completed reduced candidates in generation order, including rejected and interrupted candidates. |
| `candidates[].candidate_request` | One-based request index in the candidate's search; it is not an SMT-check count. |
| `candidates[].candidate_source` | The source that produced the candidate. |
| `candidates[].certificate` | The complete exact reduced candidate I. |
| `candidates[].generation_seconds` | That request and exact instantiation/reduction; excludes shared setup, prior requests, expression rendering and boundary logging. |
| `candidates[].certification` | Decision, decisive method, total call time, method counters, denominator metadata and stage records. |
| `termination` | Completion/interruption reason, phase and stage, and the active certification method when available. |
| `timeout_seconds`, `resident_memory_limit_mib` | Requested limits; zero memory limit disables RSS monitoring. |
| `sampled_peak_rss_mib` | Largest existing watchdog RSS sample of the worker; null if monitoring was disabled or no sample was obtained. Sampling can miss a transient peak. It is separate from the configured limit. |

Search and candidate indices are zero-based. Unavailable setup/complexity fields
are absent, not fabricated zeros. Term counts sum terms separately across
polynomials; they do not count a union of monomials. Saturation flags identify
machine-size overflow. Raw nonzero conditions exclude tautologies already
removed during symbolic execution; surviving nonzero conditions are not a count
of every original assignment-domain obligation.

The supervisor recovers active request/check counters from shared atomics after
the worker stops. Thus a killed check can have `started > completed` even when
no candidate was returned. Exact reconstruction does not create a fictitious
SMT call. Construction may stop before any source/request information exists.

## Certification records

Epsum decisions are `zero_free`, `has_zero` or `unknown`. A pending candidate becomes
`interrupted` if its certification cannot finish. For Epsum, only `has_zero`
justifies blocking a candidate. A successful loop block's `certificate` matches its
accepted candidate; the block's `posterior` is the exact exit restriction.

When `template.lightweight` is `false`, each certification call records only an
`nra_direct` stage. The original reduced denominator is queried without shortcut
checks or cache access; `.after` remains null because compression is skipped.

`certification.denominator.before` and `.after` describe the reduced input and
its support-compressed polynomial. Metadata includes `coefficient_domain`
(`rational` or `real_algebraic`), `terms`, ring `variables`, `active_variables`
and `degrees`. The last two are null if an earlier basic result or interruption
avoided the existing support scan; `.after` is null when compression was not
reached. Metadata does not trigger a second symbolic traversal.

`certification.method_counts` contains per-call increments keyed by method.
Each entry reports `attempts`, `completed`, `zero_free` and `has_zero`; all-zero
entries are omitted. These are not lifetime totals of the reused certifier.
An exact-cache lookup/hit is attributed to `exact_cache`, without claiming a
new Schur or NRA attempt. An incomplete method may have more attempts than
completed checks; completed inconclusive checks contribute neither decision
count. Counts for elementary subordinate checks describe invocations, not the
number of individual sampled points.

Each stage records `method`, nullable `decisive_method`, `decision`, `completed`,
`seconds`, `scope` and `parent_scope`. The fused `elementary_screen` interval
covers coefficient dominance, exact-point and real-sign checks; its deciding
check is recorded separately. It is not repeated under several method names.
An inconclusive stage has no decisive method. Factorization is an aggregate
route: all distinct factors must be accepted, while one factor rejection is
sufficient to reject the parent. Its stage has a null decisive method; child
stages carry the leaf conclusions.

Scope zero is the input denominator; positive scopes identify factor
subproblems. Stage durations are **inclusive**. Factorization contains child
checks, so adding stage durations double-counts work. Use
`certification.seconds` for the candidate check and `timing.certification_seconds`
for the invocation's complete certification phase. Aggregate route counts and
leaf decision counts also describe different levels; their sum is not a number
of accepted candidates.

## Timing and interruption

Both APIs return internally measured monotonic seconds in `statistics.timing`.
The measured interval begins immediately before the inference worker starts
the algorithm, including parsing and initial-input construction. It ends when
the algorithmic result is ready, after expression construction and local cleanup.
Executable startup, supervisor result transport, final JSON serialization and
file writes are outside this interval. The global timeout starts at API
supervisor entry and also covers worker setup.

| `timing` field | Meaning |
| --- | --- |
| `total_seconds` | Complete measured inference interval; exactly `synthesis_seconds + certification_seconds`. |
| `synthesis_seconds` | Initial parsing and input construction, loop-free work before later loops, template and constraint construction, candidate solving and reduction, and preparation for subsequent searches. Programs without loops use synthesis only. |
| `certification_seconds` | Certification after native candidate reduction, including rendering, reporting, final exit/output construction and any loop-free suffix after the last certification. Baseline Python initialization, input conversion, positivity and finite-mass checking belong to this phase. |
| `statistics_seconds` | Instrumented rendering, metadata construction/transport and supervisor processing. Parent and worker activities may overlap. |
| `logging_seconds` | Optional parent-side serialization, writing and flushing of completed boundary log records; zero without a log. |

The two phases form a continuous partition. Timing starts in synthesis, changes
to certification once a native candidate has been reduced, before rendering or
checker preparation, and changes back for another candidate search or preparation
for a later loop. This boundary is the same in both tools. Rejection blocking
belongs to synthesis.
After the last certification, remaining exit/output construction, any loop-free
suffix and cleanup stay in certification. Programs without loops remain in
synthesis throughout.

The baseline's `runtime_setup_seconds`, `positivity_seconds` and
`finite_mass_seconds` are diagnostics within certification. Their sum need not
equal `certification_seconds`, which also includes conversion, reporting and
other work between the shared phase boundaries.

Worker reporting and event construction are charged to the active phase.
`statistics_seconds` and `logging_seconds` are separate diagnostics, not a third
phase or amounts to add to the total. They can overlap the phase interval or
parent-side work; subtracting them does not recover a measurement with collection
disabled. The final result's serialization/write/close is excluded so that the
returned object and final JSONL result remain identical.

Phase totals retain interrupted work up to worker termination. Candidate
request times plus template setup do not exhaust synthesis: parsing, blocking and other
included work also consume time. Across benchmark repetitions, the runner
selects one actual observation by median API-reported `total_seconds` and
retains that observation's phase times. Missing measurements or unsuccessful
observations must not become successful zeros.

The supervisor independently retains completed boundary events. An interrupted
certification has `stages_complete: false`, an active method when available and
elapsed time when certification began. Partial internal stages and counters
are not reconstructed as completed proofs. An unfinished final event can be
absent; earlier complete records remain available. The optional log flushes at
boundaries without per-event `fsync` or a claim of power-loss durability.

The root-level `benchmark_runner.py` records three calls per tool and program,
selects the observation with median API-reported total time, and writes its
unchanged API result plus `run_total_seconds`, the three API-reported totals.
The CSV uses that same observation. Times are shown to six decimal places. When
all three time cells are numeric, the displayed total sums the two rounded phase
times; otherwise a numeric total is the rounded API total. Selection always uses
unrounded API values. Times cover the entire selected run. Failure labels use
the unsuccessful block and its candidate history; rejected candidates in earlier
successful blocks do not determine the final failure. Timeout labels follow the
final active phase. Baseline certification combines positivity and finite mass,
joining both failure labels when both occurred in the unsuccessful block.

`run_lightweight_ablation.py` similarly selects one of three calls by its
API-reported cumulative `certification_seconds`, then records that call's time
or outcome. Neither script supplies an external elapsed-time measurement.
See the project README for the output paths and table labels.
