# Regression programs

These small programs are mathematical regression inputs. The experimental suite
is maintained separately under `benchmarks/`.
Generating variables below follow program declaration order. Each degree tuple
lists the numerator bounds followed by the denominator bounds.
`loop_free.pgcl` needs no degree bounds: its posterior is
`x*y**3/(2-x)` and it produces no loop certificate.

| Program | Sufficient degree bounds | Exact certificate I | Exact posterior |
| --- | --- | --- | --- |
| `biased_walk.pgcl` | `((1,), (1,))` | `2*(x + 1)/(2 - x)` | `1` |
| `geometric_counter.pgcl` | `((1, 0), (0, 1))` | `(2*x + 1)/(2 - c)` | `1/(2 - c)` |
| `faulty_decrement.pgcl` | `((1,), (1,))` | `(x + 2)/(2 - x)` | `1` |
| `reset_walk.pgcl` | `((1, 1), (1, 1))` | `(6*x + 4*y - 2*x*y)/((2 - x)*(3 - y))` | `2*y/(3 - y)` |
| `deterministic_reset.pgcl` | `((3,), (0,))` | `x**3 + 1` | `1` |
| `empty_guard.pgcl` | `((0,), (0,))` | `1` | `1` |
| `nonterminating.pgcl` | Any finite bounds | No finite-total-variation fixed point | Not certified |
| `algebraic_walk.pgcl` | `((1,), (1,))` | `(1 + 2*b*x)/(1 - b*x)`, `b=(sqrt(3)-1)/2` | `1` |

The geometric distribution counts failures before the first success, hence has
support starting at zero. The faulty decrement's initial distribution is
`1/(2 - x)`. For the geometric counter, the state with counter value `n` is
visited before termination with probability `2**(-n)` and is the exit state with
probability `2**(-n-1)`. These independent descriptions determine the displayed
generating functions. The biased walk has downward probability `2/3` and upward
probability `1/3`; the expected number of loop iterations from `x = 1` is three.
The algebraic walk decreases by two with probability `2/3` and increases by one
otherwise. Saturation maps both states one and two to zero in a downward step.
Its certificate contains an irrational real algebraic coefficient; this tests
exact model extraction, number-field reduction, and certification end to end.

## Attribution

`biased_walk.pgcl`, `geometric_counter.pgcl`, and `faulty_decrement.pgcl` are
adapted from the paths identified in their opening comments in the
Prodigy source collection. Prodigy lists Lutz Klinkenberg and Philipp Schroeer as
authors and distributes its source under the Apache License, Version 2.0. The
license is reproduced in `PRODIGY-LICENSE`. Each modified program identifies its
changes.

`reset_walk.pgcl` is an instrumented biased random-walk regression example.
The remaining programs are direct regression examples created for this implementation.
