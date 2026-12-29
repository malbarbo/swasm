#!/usr/bin/env python3
"""Build the C as the crate does, with build.rs, and print the path of the library.

The runner links to it in some of the runs of tests/spec/run.py and
tests/programs/accept.py, so that what ships is tested."""

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--spec-test", action="store_true", help="with what the spec suites import"
    )
    args = parser.parse_args()
    environment = dict(os.environ)
    target = ROOT / "build/crate"
    if args.spec_test:
        environment["SWASM_SPEC_TEST"] = "1"
        # Of its own, or each change of the variable would build the C again
        target = ROOT / "build/crate-spec-test"
    command = ["cargo", "build", "--locked", "--message-format=json"]
    build = subprocess.run(
        [*command, "--target-dir", target],
        cwd=ROOT,
        env=environment,
        stdout=subprocess.PIPE,
        check=False,
    )
    if build.returncode != 0:
        return build.returncode
    for line in build.stdout.splitlines():
        message = json.loads(line)
        if message["reason"] == "build-script-executed":
            library = Path(message["out_dir"]) / "libswasm.a"
            if library.exists():
                print(library)
                return 0
    print("cargo made no libswasm.a", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
