#!/usr/bin/env python3
"""Verify that macro-off production compilation emits zero defined symbols."""

import subprocess
import sys


def main() -> int:
    objects = [item for arg in sys.argv[1:] for item in arg.split(";") if item]
    if not objects:
        raise AssertionError("Expected at least one compiled macro-off object file")
    for obj in objects:
        out = subprocess.run(
            ["nm", "-C", "--defined-only", obj],
            check=True,
            capture_output=True,
            text=True,
        ).stdout
        if out.strip():
            raise AssertionError(f"Macro-off object {obj} leaked symbols:\n{out}")
    print(f"Verified 0 defined symbols across {len(objects)} macro-off object(s)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
