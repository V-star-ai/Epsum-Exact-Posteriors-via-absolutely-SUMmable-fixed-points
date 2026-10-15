#!/usr/bin/env python3
"""Compare cumulative certification time with and without lightweight checks."""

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

PROJECT = Path(__file__).resolve().parent
EXECUTABLE = PROJECT / "bin/redip-infer"
TIMEOUT = 60
REPETITIONS = 3
HEADERS = ["Source", "Program", "lightweight_open", "QF_NRA"]


def project_path(value):
    path = Path(value).expanduser()
    return (path if path.is_absolute() else PROJECT / path).resolve()


def load_benchmarks():
    """Check that each program has exactly one matching fixed-template entry."""
    entries = json.loads((PROJECT / "template_bounds.txt").read_text(encoding="utf-8-sig"))
    if not isinstance(entries, list) or not entries:
        raise ValueError("The bounds file must contain a nonempty JSON array.")
    actual = {path.resolve() for path in (PROJECT / "benchmarks").rglob("*.txt")}
    expected = set()
    for entry in entries:
        if not isinstance(entry, dict):
            raise ValueError("Each bounds entry must be an object.")
        source, name = entry.get("source"), entry.get("name")
        if not all(isinstance(value, str) and re.fullmatch(r"[A-Za-z0-9_-]+", value)
                   for value in (source, name)):
            raise ValueError("Invalid benchmark source or name.")
        identity = source + "/" + name
        path = project_path(entry["path"])
        if (path != (PROJECT / "benchmarks" / source / (name + ".txt")).resolve()
                or path not in actual or path in expected):
            raise ValueError("Invalid, missing or duplicate benchmark: " + identity)
        expected.add(path)
        body = re.sub(r"/\*.*?\*/|//[^\n]*", "", path.read_text(encoding="utf-8"),
                      flags=re.DOTALL)
        declared = re.findall(r"\bnat\s+([A-Za-z_][A-Za-z_0-9]*)\s*:=", body)
        if entry.get("variables") != declared or len(set(declared)) != len(declared):
            raise ValueError("Variable order does not match declarations: " + identity)
        for key in ("numerator_degrees", "denominator_degrees"):
            values = entry.get(key)
            if (not isinstance(values, list) or len(values) != len(declared)
                    or not all(type(value) is int and value >= 0 for value in values)):
                raise ValueError("Invalid " + key + " for " + identity)
    if expected != actual:
        raise ValueError("Every benchmark must have exactly one template entry.")
    return sorted(entries, key=lambda entry: (entry["source"], entry["name"]))


def stop_process_tree(process):
    """Epsum's forked workers inherit the dedicated process group."""
    try:
        os.killpg(process.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    process.wait()


def certification_seconds(result):
    """Use the entire call's phase total, including every candidate and loop."""
    timing = result["statistics"]["timing"]
    total, synthesis, certification = (
        timing[key] for key in ("total_seconds", "synthesis_seconds", "certification_seconds"))
    if any(type(value) not in (int, float) or not math.isfinite(value) or value < 0
           for value in (total, synthesis, certification)):
        raise ValueError("Invalid timing value.")
    if not math.isclose(total, synthesis + certification, rel_tol=1e-12, abs_tol=1e-9):
        raise ValueError("API phase times do not add up to total time.")
    return certification


def run_once(entry, lightweight):
    command = [str(EXECUTABLE), str(project_path(entry["path"])),
               "--numerator", ",".join(map(str, entry["numerator_degrees"])),
               "--denominator", ",".join(map(str, entry["denominator_degrees"])),
               "--timeout", str(TIMEOUT), "--lightweight", "true" if lightweight else "false"]
    process = subprocess.Popen(command, cwd=PROJECT, stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, text=True, encoding="utf-8",
                               start_new_session=True)
    try:
        # Native computation is limited to 60 seconds; allow time to return its result.
        stdout, stderr = process.communicate(timeout=TIMEOUT + 2)
    finally:
        stop_process_tree(process)
    try:
        result = json.loads(stdout)
        status = result["status"]
        if (result["schema_version"] != 2
                or status not in ("success", "notfound", "unknown", "timeout")
                or process.returncode != (0 if status == "success" else 1)
                or result["statistics"]["template"]["lightweight"] is not lightweight):
            raise ValueError("invalid API result")
        certification_seconds(result)
    except (ValueError, KeyError, TypeError) as error:
        raise RuntimeError(entry["path"] + ": invalid API result. " + stderr.strip()) from error
    termination = result["statistics"]["termination"]
    if termination.get("reason") == "runtime_error":
        raise RuntimeError(entry["path"] + ": "
                           + termination.get("detail", "Inference runtime error."))
    return result


def failed_block_candidates(stats):
    """Exclude completed earlier blocks and unentered later blocks from labels."""
    failed = next((block for block in reversed(stats["blocks"])
                   if block["status"] not in ("success", "pending")), None)
    if failed is None:
        return []
    return [candidate for candidate in stats["candidates"]
            if candidate["block"] == failed["index"]]


def certification_cell(result):
    seconds = certification_seconds(result)
    if result["status"] == "success":
        return f"{seconds:.6f}"
    stats = result["statistics"]
    phase = stats["termination"]["phase"]
    if result["status"] == "timeout":
        if phase == "synthesis":
            return "-"
        if phase == "certification":
            return "TO"
        raise ValueError("Cannot identify the timeout phase: " + str(phase))
    candidates = failed_block_candidates(stats)
    if not candidates:
        return "-"
    # Rejected candidates still count when the final synthesis request is unsatisfiable.
    # Completed certification can also return unknown from an administrative phase.
    if phase == "certification" or any(
            c.get("certification", {}).get("decision") in ("has_zero", "unknown")
            for c in candidates):
        return "fail"
    if phase == "synthesis":
        return "-"
    raise ValueError("Cannot identify the unsuccessful phase: " + str(phase))


def write_table(path, rows):
    stream = io.StringIO(newline="")
    writer = csv.writer(stream)
    writer.writerow(HEADERS)
    writer.writerows(rows)
    descriptor, temporary = tempfile.mkstemp(prefix="." + path.name + ".", dir=path.parent)
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8-sig", newline="") as output:
            output.write(stream.getvalue())
            output.flush()
            os.fsync(output.fileno())
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)


def progress(done, total):
    width = 40
    filled = width * done // total
    sys.stdout.write("\r[" + "#" * filled + "-" * (width - filled) + f"] {done}/{total}")
    sys.stdout.flush()
    if done == total:
        sys.stdout.write("\n")
        sys.stdout.flush()


def main():
    timestamp = datetime.now(timezone.utc).strftime("%y%m%d-%H%M%S-%f")
    entries = load_benchmarks()
    if not EXECUTABLE.is_file() or not os.access(EXECUTABLE, os.X_OK):
        raise ValueError("Missing executable: " + str(EXECUTABLE))
    directory = PROJECT / "results" / "ablations"
    directory.mkdir(parents=True, exist_ok=True)
    table = directory / (timestamp + "_lightweight_ablation.csv")
    rows = [[entry["source"], entry["name"] + ".txt", "", ""] for entry in entries]
    write_table(table, rows)
    done, total = 0, len(entries) * 2 * REPETITIONS
    progress(done, total)
    for row, entry in zip(rows, entries):
        for column, lightweight in ((2, True), (3, False)):
            runs = []
            for _ in range(REPETITIONS):
                runs.append(run_once(entry, lightweight))
                done += 1
                progress(done, total)
            # Keep all three observations. Select by unrounded certification time,
            # then apply that same observation's status; ties retain run order.
            selected = sorted(runs, key=certification_seconds)[REPETITIONS // 2]
            row[column] = certification_cell(selected)
            write_table(table, rows)


def interrupt(signum, frame):
    raise KeyboardInterrupt


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, interrupt)
    try:
        if len(sys.argv) != 1:
            raise ValueError("Run run_lightweight_ablation.py without arguments.")
        main()
    except KeyboardInterrupt:
        sys.stderr.write("\nInterrupted.\n")
        sys.exit(130)
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.TimeoutExpired) as error:
        sys.stderr.write("\nrun_lightweight_ablation: " + str(error) + "\n")
        sys.exit(1)
