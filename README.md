# Epsum: Exact Posteriors via absolutely SUMmable fixed points

Epsum computes exact posterior distributions for probabilistic programs using
rational fixed-point synthesis and certification on the closed unit polydisc.
This repository contains the implementation, a certification baseline following
the occupation-measure approach of [Haase et al.](https://arxiv.org/abs/2601.13991),
and the scripts used to collect the paper's experimental data.

## Contents

- [1. File structure](#1-file-structure)
  - [Benchmark names used in the paper](#benchmark-names-used-in-the-paper)
- [2. Setup](#2-setup)
  - [Linux](#linux)
  - [Windows](#windows)
  - [macOS](#macos)
  - [Rebuilding from source](#rebuilding-from-source)
- [3. Smoke test](#3-smoke-test)
- [4. Reproducing the paper's experimental data](#4-reproducing-the-papers-experimental-data)
  - [Epsum versus baseline: Table 3 and Figure 8](#epsum-versus-baseline-table-3-and-figure-8)
  - [Lightweight certification ablation: Figure 9](#lightweight-certification-ablation-figure-9)

## 1. File structure

```mermaid
flowchart TD
    root["Project root"] --> src["src/"]
    root --> baseline["baseline/"]
    root --> benchmarks["benchmarks/"]
    root --> results["results/"]
    root --> dependencies["third_party/"]
    results --> tables["tables/"]
    results --> statistics["statistics/"]
    results --> ablations["ablations/"]
    statistics --> epsumStats["Epsum/"]
    statistics --> baselineStats["baseline/"]
    tables --> comparisonCsv["261013-040142-198262_benchmark_results.csv"]
    ablations --> ablationCsv["261013-042039-539813_lightweight_ablation.csv"]
    epsumStats --> epsumRun["261013-040142-198262/ (50 JSON files)"]
    baselineStats --> baselineRun["261013-040142-198262/ (50 JSON files)"]
```

| Path | Contents |
| --- | --- |
| `src/` | C++20 frontend, exact algebra, symbolic semantics, synthesis, certification, and runtime supervision. |
| `bin/redip-infer` | Epsum executable. |
| `baseline/` | Baseline source, Python positivity checker, and `bin/esop-infer`. See its [README](baseline/README.md) for the comparison and source attribution. |
| `benchmarks/` | 50 programs collected from `diabolo`, `polar`, `prodigy`, `psi`, and `ours`. |
| `template_bounds.txt` | JSON array specifying each program's variables and numerator/denominator degree bounds. |
| `benchmark_runner.py` | Epsum versus baseline experiment. |
| `run_lightweight_ablation.py` | Lightweight certification ablation. |
| `results/` | Generated CSV tables and selected-run statistics. |
| `tests/` | Mathematical regression inputs, native tests, and baseline source-fidelity checks. |
| `docs/statistics.md` | Epsum statistics schema and timing definitions. |
| `third_party/` | Native dependencies and upstream license notices; `lib` links to `third_party/native/lib`. |
| **[results/tables/261013-040142-198262_benchmark_results.csv](results/tables/261013-040142-198262_benchmark_results.csv)** | **Data for the tables and figures in the paper's experimental section.** |
| **[results/ablations/261013-042039-539813_lightweight_ablation.csv](results/ablations/261013-042039-539813_lightweight_ablation.csv)** | **Data for the lightweight analysis in the paper's experimental section.** |
| **[results/statistics/Epsum/261013-040142-198262/](results/statistics/Epsum/261013-040142-198262/)** and **[results/statistics/baseline/261013-040142-198262/](results/statistics/baseline/261013-040142-198262/)** | **Detailed run statistics for the experiments in the paper.** |

### Benchmark names used in the paper

To save space in the evaluation table, some benchmark names are abbreviated
in the paper. The following table maps each abbreviated name used in the paper
to the corresponding benchmark file in this repository. Benchmark names not
listed below agree with the repository filenames after removing the
`benchmarks/` prefix and the `.txt` extension.

| Name in the paper | File in this repository |
| --- | --- |
| `diabolo/cav_ex7` | [benchmarks/diabolo/cav_example7.txt](benchmarks/diabolo/cav_example7.txt) |
| `diabolo/cav_ex7_prob` | [benchmarks/diabolo/cav_example7_prob.txt](benchmarks/diabolo/cav_example7_prob.txt) |
| `diabolo/coupon5` | [benchmarks/diabolo/coupon_collector5.txt](benchmarks/diabolo/coupon_collector5.txt) |
| `diabolo/coupon5_prob` | [benchmarks/diabolo/coupon_collector5_prob.txt](benchmarks/diabolo/coupon_collector5_prob.txt) |
| `diabolo/geo_pro` | [benchmarks/diabolo/geo_prodigy.txt](benchmarks/diabolo/geo_prodigy.txt) |
| `diabolo/geo_pro_prob` | [benchmarks/diabolo/geo_prodigy_prob.txt](benchmarks/diabolo/geo_prodigy_prob.txt) |
| `diabolo/israeli3` | [benchmarks/diabolo/israeli_jalfon3.txt](benchmarks/diabolo/israeli_jalfon3.txt) |
| `diabolo/israeli3_prob` | [benchmarks/diabolo/israeli_jalfon3_prob.txt](benchmarks/diabolo/israeli_jalfon3_prob.txt) |
| `diabolo/israeli4` | [benchmarks/diabolo/israeli_jalfon4.txt](benchmarks/diabolo/israeli_jalfon4.txt) |
| `diabolo/israeli4_prob` | [benchmarks/diabolo/israeli_jalfon4_prob.txt](benchmarks/diabolo/israeli_jalfon4_prob.txt) |
| `polar/else_transform` | [benchmarks/polar/else_transformation.txt](benchmarks/polar/else_transformation.txt) |
| `prodigy/brp_param` | [benchmarks/prodigy/brp_parameter.txt](benchmarks/prodigy/brp_parameter.txt) |
| `prodigy/geo_param` | [benchmarks/prodigy/geo_parameter.txt](benchmarks/prodigy/geo_parameter.txt) |
| `prodigy/nonterm` | [benchmarks/prodigy/nontermination.txt](benchmarks/prodigy/nontermination.txt) |
| `prodigy/skip_geom` | [benchmarks/prodigy/skip_geom_dist.txt](benchmarks/prodigy/skip_geom_dist.txt) |

## 2. Setup

The implementation requires Linux process supervision. The included executables
and native libraries target **Linux x86-64 with glibc 2.38 or later**; Ubuntu 24.04
x86-64 is a suitable host. Python 3.9 or later runs the experiment scripts and the
baseline positivity checker. SymPy and mpmath are bundled with the baseline, so
no `pip` installation is needed. Preserve symbolic links when extracting or
checking out the repository. Run the commands below from the project root.

### Linux

On Ubuntu 24.04 x86-64:

```bash
sudo apt update
sudo apt install --no-install-recommends python3 libstdc++6
```

The included binaries can then run directly. The native dependency versions and
sources are listed in [third_party/README.md](third_party/README.md).

### Windows

Use [WSL 2](https://learn.microsoft.com/en-us/windows/wsl/install) on an x86-64
Windows machine. In an administrator PowerShell terminal:

```powershell
wsl --install -d Ubuntu-24.04
```

Restart if requested, open Ubuntu, and extract or clone the repository inside
its Linux filesystem. Follow the Linux setup above and run all subsequent
commands in the Ubuntu terminal.

### macOS

Use [Docker Desktop](https://docs.docker.com/desktop/setup/install/mac-install/)
to run the Linux binaries. From the project root in a macOS terminal:

```bash
docker run --rm -it --platform linux/amd64 \
    -v "$PWD:/work" -w /work ubuntu:24.04 bash
```

Inside the container:

```bash
apt-get update
apt-get install -y --no-install-recommends python3 libstdc++6
```

Run the smoke test and experiment commands inside this shell. The project is
mounted from the host, so generated results remain in its `results/` directory.
On Apple Silicon, this route emulates x86-64; use native x86-64 Linux when
comparing experimental running times.

### Rebuilding from source

Rebuilding is optional when using the included binaries. In the Linux environment,
install a C++20 compiler and CMake 3.20 or later. On Ubuntu:

```bash
sudo apt install --no-install-recommends build-essential cmake
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
cmake --install build --prefix "$PWD"
cmake -S baseline -B build-baseline -DCMAKE_BUILD_TYPE=Release
cmake --build build-baseline -j4
cmake --install build-baseline --prefix "$PWD/baseline"
```

Inside the Docker root shell, omit `sudo`. The install steps place the rebuilt
executables at the paths used by the experiment scripts. Both builds use the
bundled native dependencies by default.

## 3. Smoke test

Run a small loop with Epsum in both certification modes and with the baseline:

```bash
bin/redip-infer tests/programs/geometric_counter.pgcl \
    --numerator 1,0 --denominator 0,1 --timeout 60
bin/redip-infer tests/programs/geometric_counter.pgcl \
    --numerator 1,0 --denominator 0,1 --timeout 60 --lightweight false
baseline/bin/esop-infer tests/programs/geometric_counter.pgcl \
    --numerator 1,0 --denominator 0,1 --timeout 60
```

Each command should exit with code 0 and print JSON with `"status": "success"`
and a `posterior` algebraically equal to `1 / (2 - X1)`. The smoke test creates
no result files. If you rebuilt from source, run the regression suites as well:

```bash
ctest --test-dir build --output-on-failure
ctest --test-dir build-baseline --output-on-failure
```

## 4. Reproducing the paper's experimental data

Both scripts read the complete benchmark suite and its fixed template bounds.
Each individual inference call has a **60-second global timeout**. Runs are
sequential, and each script displays one progress bar covering **300 calls**.
All times are in seconds. Run the experiments separately on an otherwise idle
machine; measured times depend on the machine and execution environment.
Runtime errors stop the experiment and are reported on stderr.

### Epsum versus baseline: Table 3 and Figure 8

```bash
python3 benchmark_runner.py
```

For each benchmark, the script runs Epsum three times, then the baseline three
times. For each tool, it selects the run with the **median API-reported total
time**. All reported phase times and statistics come from that same run.
One timestamp, captured at startup, identifies these outputs:

| Output | Contents |
| --- | --- |
| `results/tables/<timestamp>_benchmark_results.csv` | Two header rows and eight columns: source, program, then total, synthesis, and certification time for each tool. |
| `results/statistics/Epsum/<timestamp>/<source>-<program>.json` | Selected Epsum API result and the three API-reported total run times. |
| `results/statistics/baseline/<timestamp>/<source>-<program>.json` | Corresponding baseline result and run times. |

Both APIs time inference internally with a monotonic clock, from the start of
the inference worker to the completed algorithmic result. Executable startup,
supervisor result transport, final JSON serialization and file writes are
excluded. The API's `total_seconds` is the sum of `synthesis_seconds` and
`certification_seconds`, accumulated across all candidates and sequential loops.
In both tools, synthesis ends when the reduced native candidate is ready,
before candidate rendering or certification preparation. Certification includes
the final exit restriction, any loop-free suffix after the last certification,
and output construction. Loop-free work before later loops counts as synthesis;
programs without loops use synthesis only. Baseline certification also includes
Python initialization, candidate conversion, positivity, and finite-mass checking.

The scripts use these API values without timing the process externally. CSV
times have six decimal places; when all three time cells are numeric, the total
is the sum of the displayed phase times. `TO` marks the phase active at timeout;
a synthesis timeout gives certification `-`. If no candidate was synthesized, synthesis is
`fail` and certification is `-`. If candidates were synthesized but certification
failed, synthesis retains its measured time. Epsum certification uses `fail`;
the baseline uses `positivity fail` and/or `finite mass fail`, joined by a comma
when both occurred. These labels include inconclusive checks; the JSON preserves
the native decisions. Successful runs retain numeric times.

### Lightweight certification ablation: Figure 9

```bash
python3 run_lightweight_ablation.py
```

For each benchmark, the script runs Epsum three times with lightweight checks
**enabled**, then three times with them **disabled**. The disabled mode sends
the reduced denominator directly to the QF_NRA backend. Each mode selects the
run with the **median cumulative certification time**, considering all three
runs using the API's unrounded `certification_seconds`, and records that run's
time or outcome.

The only output file is
`results/ablations/<timestamp>_lightweight_ablation.csv`, with four columns:
`Source`, `Program`, `lightweight_open`, and `QF_NRA`. A successful run contributes
its certification time; certification timeout gives `TO`, unsuccessful
certification gives `fail`, and synthesis failure or timeout gives `-`.
Candidate exhaustion following rejected certification attempts gives `fail`.

These scripts collect the data for the indicated table and figures; they do not
render the figures. Each invocation creates new timestamped outputs and leaves
earlier runs intact.
