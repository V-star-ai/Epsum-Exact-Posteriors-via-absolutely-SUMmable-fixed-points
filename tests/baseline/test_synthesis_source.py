"""The baseline uses exactly the Epsum front end and synthesis implementation."""

from pathlib import Path
import sys


def main():
    project = Path(__file__).resolve().parents[2]
    original = project / "src"
    copied = project / "baseline" / "src" / "synthesis"
    paths = set()
    for folder in ("algebra", "frontend", "semantics", "synthesis"):
        paths.update(path.relative_to(original) for path in (original / folder).rglob("*")
                     if path.is_file())
    paths.add(Path("driver/options.hpp"))
    actual = {path.relative_to(copied) for path in copied.rglob("*") if path.is_file()}
    if actual != paths:
        raise AssertionError(f"Copied source inventory differs: {actual ^ paths}")
    for path in sorted(paths):
        if (original / path).read_bytes() != (copied / path).read_bytes():
            raise AssertionError(f"Synthesis source differs: {path}")
    print(f"{len(paths)} synthesis files match Epsum byte for byte")


if __name__ == "__main__":
    try:
        main()
    except (AssertionError, OSError) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
