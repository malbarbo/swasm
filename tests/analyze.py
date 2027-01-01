#!/usr/bin/env python3
"""The analyzer of GCC over the C, which fails on a warning that is not known.

It sees one file at a time, so each one is compiled after HELPERS, whose functions
it then follows: a list that is not set in one file and freed in another is found.
The two interpreters are left out: the analyzer takes the first `goto *` to reach any
instruction, with no frame yet, and gives tens of false warnings.
"""

import argparse
import concurrent.futures
import json
import os
import re
import shlex
import subprocess
import sys
from collections.abc import Iterator
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RUNNER = ROOT / "tests/runner"

# Together they compile each file of c/ that the runner has
BUILDS = {
    "threads": {"FAST_INTERP": 1, "LIB_PTHREAD": 1, "SHARED_MEMORY": 1},
    "gc": {"FAST_INTERP": 0, "GC": 1, "EXCE_HANDLING": 1, "TAIL_CALL": 1},
}
HELPERS = ["bh_assert.c", "bh_common.c", "bh_hashmap.c", "bh_list.c", "bh_vector.c"]
LEFT_OUT = {"c/interp/wasm_interp_classic.c", "c/interp/wasm_interp_fast.c"}


@dataclass(frozen=True, order=True)
class Warning:
    file: str
    function: str
    kind: str


# The false warnings, each with why it is false. One that is gone fails the run too.
KNOWN = {
    Warning(
        "c/gc/gc_common.c", "traverse_gc_rootset", "analyzer-deref-before-check"
    ): "the check ends the loop, whose variable is the argument",
    Warning(
        "c/gc/gc_type.c", "wasm_refheaptype_equal", "analyzer-null-dereference"
    ): "a parameter of a type of two bytes has the map of it",
    Warning(
        "c/gc/gc_type.h", "wasm_is_refheaptype_typeidx", "analyzer-null-dereference"
    ): "a parameter of a type of two bytes has the map of it",
    Warning(
        "c/gc/gc_type.h", "wasm_type_is_array_type", "analyzer-null-dereference"
    ): "only a module that is no bytecode has no type, and there is none",
    Warning(
        "c/interp/wasm_loader.c", "check_block_stack", "analyzer-null-dereference"
    ): "a block with a result of a type of two bytes has the map of it",
    Warning(
        "c/interp/wasm_loader.c", "check_stack_pop", "analyzer-null-dereference"
    ): "a value of a type of two bytes is pushed with the map of it",
    Warning(
        "c/interp/wasm_loader.c", "check_stack_top_types", "analyzer-null-dereference"
    ): "the caller gives a map for each type of two bytes",
    Warning(
        "c/interp/wasm_loader.c",
        "wasm_loader_prepare_bytecode",
        "analyzer-use-of-uninitialized-value",
    ): "the part of a BlockType with no reference type is copied, and not read",
}

FUNCTION = re.compile(r"In function '(\w+)'")
WARNING = re.compile(r"^(\S+?):\d+:\d+: (warning|error): (.*?)(?: \[-W([\w-]+)\])?$")


def warnings_of(output: str) -> Iterator[tuple[Warning, str]]:
    """Each warning in what GCC says, and its line."""
    function = ""
    for line in output.splitlines():
        if match := FUNCTION.search(line):
            function = match[1]
        if match := WARNING.match(line):
            path = Path(match[1])
            file = (
                str(path.relative_to(ROOT)) if path.is_relative_to(ROOT) else match[1]
            )
            yield Warning(file, function, match[4] or match[2]), line


def commands_of(build: str, out: Path) -> Iterator[tuple[list[str], str]]:
    """The command that analyzes each file of the build, and its directory."""
    directory = out / build
    options = [f"-DSWASM_BUILD_{name}={value}" for name, value in BUILDS[build].items()]
    configure = ["cmake", "-S", str(RUNNER), "-B", str(directory), *options]
    subprocess.run(
        [*configure, "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    for entry in json.loads((directory / "compile_commands.json").read_text()):
        path = Path(entry["file"])
        if not path.is_relative_to(ROOT / "c") or path.suffix != ".c":
            continue
        name = str(path.relative_to(ROOT))
        if name in LEFT_OUT or path.name in HELPERS:
            continue
        # one file that has the helpers and then this one
        joined = directory / (name.replace("/", "_") + ".joined.c")
        files = [ROOT / "c/util" / helper for helper in HELPERS] + [path]
        joined.write_text("".join(f'#include "{file}"\n' for file in files))
        command = shlex.split(entry["command"])
        command[command.index(entry["file"])] = str(joined)
        command[command.index("-o") + 1] = os.devnull
        # what an assertion says is true is no path to follow
        command += ["-O2", "-fanalyzer", "-DBH_DEBUG=1", "-I", str(path.parent)]
        yield command, entry["directory"]


def analyze(job: tuple[list[str], str]) -> str:
    command, directory = job
    environment = {**os.environ, "LC_ALL": "C"}
    result = subprocess.run(
        command,
        check=False,
        cwd=directory,
        env=environment,
        capture_output=True,
        text=True,
    )
    if result.returncode != 0:
        raise SystemExit(f"{shlex.join(command)}\n{result.stderr}")
    return result.stderr


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("--out", type=Path, default=ROOT / "build/analyze")
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 1)
    args = parser.parse_args()

    jobs = [job for build in BUILDS for job in commands_of(build, args.out.resolve())]
    found: dict[Warning, str] = {}
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for output in pool.map(analyze, jobs):
            new = [pair for pair in warnings_of(output) if pair[0] not in KNOWN]
            if any(warning not in found for warning, _ in new):
                # the path that the analyzer followed
                print(output)
            found.update(warnings_of(output))
    unknown = sorted(found.keys() - KNOWN.keys())
    gone = sorted(KNOWN.keys() - found.keys())
    for warning in unknown:
        print(f"not known: {warning}\n    {found[warning]}")
    for warning in gone:
        print(f"known, but no longer given: {warning}")
    print(
        f"{len(jobs)} files analyzed, {len(found)} warnings, {len(unknown)} not known"
    )
    return 1 if unknown or gone else 0


if __name__ == "__main__":
    sys.exit(main())
