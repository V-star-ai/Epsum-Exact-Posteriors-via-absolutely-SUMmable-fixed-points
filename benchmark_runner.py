#!/usr/bin/env python3
"""Run each benchmark three times per tool and save its total-time median run."""

import csv
from datetime import datetime, timezone
import io
import json
import math
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import time

PROJECT = Path(__file__).resolve().parent
TIMEOUT = 60
REPETITIONS = 3
TOOLS = {"Epsum": PROJECT / "bin/redip-infer",
         "baseline": PROJECT / "baseline/bin/esop-infer"}
HEADERS = [
    ["Source", "Program", "Epsum", "", "", "baseline", "", ""],
    ["", "", "Total (s)", "Synthesis (s)", "Certification (s)",
     "Total (s)", "Synthesis (s)", "Certification (s)"],
]


def project_path(value):
    path = Path(value).expanduser()
    return (path if path.is_absolute() else PROJECT / path).resolve()


def load_benchmarks(bounds_path):
    """Validate the complete suite before creating result files."""
    entries = json.loads(bounds_path.read_text(encoding="utf-8-sig"))
    if not isinstance(entries, list) or not entries:
        raise ValueError("The bounds file must contain a nonempty JSON array.")
    actual = {path.resolve() for path in (PROJECT / "benchmarks").rglob("*.txt")}
    expected, identities, filenames = set(), set(), set()
    for entry in entries:
        if not isinstance(entry, dict):
            raise ValueError("Each bounds entry must be an object.")
        source, name = entry.get("source"), entry.get("name")
        if not all(isinstance(value, str) and re.fullmatch(r"[A-Za-z0-9_-]+", value)
                   for value in (source, name)):
            raise ValueError("Benchmark sources and names must be safe filename components.")
        identity = source + "/" + name
        expected_path = (PROJECT / "benchmarks" / source / (name + ".txt")).resolve()
        path = project_path(entry["path"])
        if path != expected_path or path not in actual:
            raise ValueError("Invalid or missing benchmark path for " + identity)
        filename = source + "-" + name + ".json"
        if identity in identities or path in expected or filename in filenames:
            raise ValueError("Duplicate benchmark or output filename: " + identity)
        identities.add(identity)
        expected.add(path)
        filenames.add(filename)
        body = re.sub(r"/\*.*?\*/|//[^\n]*", "", path.read_text(encoding="utf-8"),
                      flags=re.DOTALL)
        declared = re.findall(r"\bnat\s+([A-Za-z_][A-Za-z_0-9]*)\s*:=", body)
        variables = entry.get("variables")
        if variables != declared or len(set(declared)) != len(declared):
            raise ValueError("Variable order does not match declarations: " + identity)
        for key in ("numerator_degrees", "denominator_degrees"):
            values = entry.get(key)
            if (not isinstance(values, list) or len(values) != len(declared)
                    or not all(type(value) is int and value >= 0 for value in values)):
                raise ValueError("Invalid " + key + " for " + identity)
    if expected != actual:
        missing = sorted(str(path.relative_to(PROJECT)) for path in actual - expected)
        raise ValueError("Benchmarks without exactly one template entry: " + ", ".join(missing))
    return sorted(entries, key=lambda entry: (entry["source"], entry["name"]))


def atomic_write(path, text, encoding="utf-8"):
    """Replace a checkpoint atomically; a completed file is never half written."""
    descriptor, temporary = tempfile.mkstemp(prefix="." + path.name + ".", dir=path.parent)
    try:
        with os.fdopen(descriptor, "w", encoding=encoding, newline="") as stream:
            stream.write(text)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)


def session_members(session_id):
    """Find workers even after their supervisor exits or changes process groups."""
    found = set()
    for directory in Path("/proc").iterdir():
        if not directory.name.isdigit():
            continue
        try:
            # /proc may expose outer PIDs inside a container. Translate using
            # NSpid, then ask the kernel for the session in our PID namespace.
            status = (directory / "status").read_text()
            namespace_pids = next((line.split()[1:] for line in status.splitlines()
                                   if line.startswith("NSpid:")), [directory.name])
            pid = int(namespace_pids[-1])
            if os.getsid(pid) == session_id:
                found.add(pid)
        except (OSError, ValueError, IndexError):
            pass  # A process can exit between directory enumeration and reading.
    return found


def stop_process_tree(process):
    """Clean the dedicated child session, including baseline's worker group."""
    for _ in range(3):
        members = session_members(process.pid)
        if not members:
            break
        for pid in members:
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
    if process.poll() is None:
        process.kill()
    process.wait()


def run_once(tool, entry):
    command = [str(TOOLS[tool]), str(project_path(entry["path"])),
               "--numerator", ",".join(map(str, entry["numerator_degrees"])),
               "--denominator", ",".join(map(str, entry["denominator_degrees"])),
               "--timeout", str(TIMEOUT)]
    started = time.perf_counter()
    process = subprocess.Popen(command, cwd=PROJECT, stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, text=True, encoding="utf-8",
                               start_new_session=True)
    try:
        # Allow native timeout reporting to finish; a broken invocation stops the run.
        stdout, stderr = process.communicate(timeout=TIMEOUT + 2)
        elapsed = time.perf_counter() - started
    finally:
        stop_process_tree(process)
    try:
        result = json.loads(stdout)
        status = result["status"]
        if (result["schema_version"] != 2
                or status not in ("success", "notfound", "unknown", "timeout")
                or process.returncode != (0 if status == "success" else 1)):
            raise ValueError("invalid API result")
    except (ValueError, KeyError, TypeError) as error:
        raise RuntimeError(tool + "/" + entry["name"] + ": invalid API result. "
                           + stderr.strip()) from error
    # Runtime faults are experiment errors, not failed certification attempts.
    termination = result["statistics"]["termination"]
    if termination.get("reason") == "runtime_error":
        raise RuntimeError(tool + "/" + entry["name"] + ": "
                           + termination.get("detail", "Inference runtime error."))
    return elapsed, result


def table_cells(tool, elapsed, result):
    stats = result["statistics"]
    timing = stats["timing"]
    synthesis = timing["synthesis_seconds"]
    certification = timing["polydisc_seconds" if tool == "Epsum" else "certification_seconds"]
    if any(type(value) not in (int, float) or not math.isfinite(value) or value < 0
           for value in (elapsed, synthesis, certification)):
        raise ValueError("Invalid timing value.")
    cells = [f"{elapsed:.6f}", f"{synthesis:.6f}" if synthesis > 0 else "-",
             f"{certification:.6f}" if certification > 0 else "-"]
    status = result["status"]
    if status == "success":
        return cells
    stage = result.get("failure_stage") or stats["termination"]["phase"]
    # Candidates cover the entire observation, including all sequential loops.
    candidates = stats["candidates"]
    if tool == "Epsum" and status != "timeout" and any(
            c.get("certification", {}).get("decision") in ("has_zero", "unknown")
            for c in candidates):
        stage = "polydisc"
    certification_stages = (("polydisc",) if tool == "Epsum"
                            else ("positivity", "finite_mass", "setup"))
    if stage not in ("synthesis",) + certification_stages:
        raise ValueError("Cannot identify the unsuccessful stage: " + str(stage))
    # Timeout labels follow the final active phase, regardless of earlier work.
    if status == "timeout":
        return ["TO", "TO", "-"] if stage == "synthesis" else [
            "TO", f"{synthesis:.6f}", "TO"]
    if not candidates:
        return [cells[0], "fail", "-"]
    cells[1] = f"{synthesis:.6f}"
    if tool == "Epsum":
        if stage == "polydisc":
            cells[2] = "fail"
    else:
        # Collect every failed check once; pending and unentered checks do not count.
        failed = {check for check in ("positivity", "finite_mass")
                  if any(c.get(check, {}).get("decision") == "unknown" for c in candidates)}
        if stage in certification_stages:
            failed.add("positivity" if stage == "setup" else stage)
        if failed:
            cells[2] = ", ".join(label for check, label in (
                ("positivity", "positivity fail"), ("finite_mass", "finite mass fail"))
                if check in failed)
    return cells


def write_table(path, rows):
    stream = io.StringIO(newline="")
    writer = csv.writer(stream)
    writer.writerows(HEADERS)
    writer.writerows(rows)
    atomic_write(path, stream.getvalue(), "utf-8-sig")


def progress(done, total):
    width = 40
    filled = width * done // total
    sys.stdout.write("\r[" + "#" * filled + "-" * (width - filled)
                     + f"] {done}/{total}")
    sys.stdout.flush()
    if done == total:
        sys.stdout.write("\n")
        sys.stdout.flush()


def main():
    timestamp = datetime.now(timezone.utc).strftime("%y%m%d-%H%M%S-%f")
    entries = load_benchmarks(PROJECT / "template_bounds.txt")
    for executable in TOOLS.values():
        if not executable.is_file() or not os.access(executable, os.X_OK):
            raise ValueError("Missing executable: " + str(executable))
    results = PROJECT / "results"
    directories = {tool: results / "statistics" / tool / timestamp for tool in TOOLS}
    for directory in directories.values():
        directory.mkdir(parents=True, exist_ok=False)
    table = results / "tables" / (timestamp + "_benchmark_results.csv")
    table.parent.mkdir(parents=True, exist_ok=True)
    rows = [[e["source"], e["name"] + ".txt"] + [""] * 6 for e in entries]
    write_table(table, rows)
    done, total = 0, len(entries) * len(TOOLS) * REPETITIONS
    progress(done, total)
    for row, entry in zip(rows, entries):
        for tool_index, tool in enumerate(TOOLS):
            runs = []
            for _ in range(REPETITIONS):
                runs.append(run_once(tool, entry))
                done += 1
                progress(done, total)
            # Select one complete observation, never separate phase medians.
            elapsed, result = sorted(runs, key=lambda run: run[0])[REPETITIONS // 2]
            cells = table_cells(tool, elapsed, result)
            document = dict(result)
            document["total_seconds"] = elapsed
            document["run_total_seconds"] = [run[0] for run in runs]
            path = directories[tool] / (entry["source"] + "-" + entry["name"] + ".json")
            atomic_write(path, json.dumps(document, indent=2, allow_nan=False) + "\n")
            offset = 2 + tool_index * 3
            row[offset:offset + 3] = cells
            write_table(table, rows)


def interrupt(signum, frame):
    raise KeyboardInterrupt


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, interrupt)
    try:
        if len(sys.argv) != 1:
            raise ValueError("Run benchmark_runner.py without arguments.")
        main()
    except KeyboardInterrupt:
        sys.stderr.write("\nInterrupted.\n")
        sys.exit(130)
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.TimeoutExpired) as error:
        sys.stderr.write("\nbenchmark_runner: " + str(error) + "\n")
        sys.exit(1)
