#!/usr/bin/env python3
"""Run two native test binaries and require matching successful results."""

import argparse
import subprocess
import sys


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--reference", required=True)
    parser.add_argument("--candidate", required=True)
    args = parser.parse_args()

    reference = subprocess.run([args.reference], check=False)
    candidate = subprocess.run([args.candidate], check=False)
    if reference.returncode != candidate.returncode:
        print(
            f"exit-code mismatch: reference={reference.returncode}, "
            f"candidate={candidate.returncode}",
            file=sys.stderr,
        )
        return 1
    if candidate.returncode != 0:
        print(
            f"both implementations failed with exit code "
            f"{candidate.returncode}",
            file=sys.stderr,
        )
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
