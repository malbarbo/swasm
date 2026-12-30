#!/usr/bin/env python3
"""Runs the spec suites, and the cases of this directory, on the runner.

    run.py                      every run of the default check
    run.py classic-gc fast-gc   these runs
    run.py classic-gc -c i31    one case of a run
    run.py --list               the names of the runs

Each run is an interpreter and a set of features, with a build of the runner
of its own. The suites are fetched once, at the commits below. Everything goes
to build/spec: the logs of a run are in logs/<run>, a file for each case.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import os
import shutil
import signal
import subprocess
import sys
from collections.abc import Sequence
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
GITHUB = "https://github.com/WebAssembly"

# seconds a case may take, and then to remove its files
CASE_TIMEOUT = 300
END_TIMEOUT = 30

# Each starts wat2wasm and the runner for hundreds of modules
SLOW_CASES = {
    "const",
    "utf8-custom-section-id",
    "utf8-import-field",
    "utf8-import-module",
}


@dataclass(frozen=True)
class Files:
    """Files of another commit that replace those of the suite."""

    repository: str
    commit: str
    paths: tuple[str, ...]


@dataclass(frozen=True)
class Suite:
    repository: str
    commit: str
    patches: tuple[str, ...]
    files: tuple[Files, ...] = ()


def core(*names: str) -> tuple[str, ...]:
    return tuple(f"test/core/{name}.wast" for name in names)


# A proposal that forked the core suite before bulk memory landed still asserts
# the older rules in these files
BULK_MEMORY_COMMIT = "044d0d2e77bdcbe891f7e0b9dd2ac01d56435f0b"

SUITES = {
    "spec": Suite(
        "spec", "f3a0e06235d2d84bb0f3b5014da4370613886965", ("ignore_cases.patch",)
    ),
    "gc": Suite(
        "gc",
        "756060f5816c7e2159f4817fbdee76cf52f9c923",
        ("gc_ignore_cases.patch", "gc_array_fill_cases.patch"),
    ),
    "exception-handling": Suite(
        "exception-handling",
        "51c721661b671bb7dc4b3a3acb9e079b49778d36",
        ("exception_handling.patch",),
    ),
    "multi-memory": Suite(
        "multi-memory",
        "fbc99efd7a788db300aec3dd62a14577ec404f1b",
        ("multi_memory_ignore_cases.patch",),
        (Files("spec", BULK_MEMORY_COMMIT, core("elem")),),
    ),
    "threads": Suite(
        "threads",
        "09f2831349bf409187abb6f7868482a8079f2264",
        (
            "thread_proposal_ignore_cases.patch",
            "thread_proposal_fix_atomic_case.patch",
            "thread_proposal_remove_memory64_flag_case.patch",
        ),
        (Files("spec", BULK_MEMORY_COMMIT, core("elem", "data")),),
    ),
    "extended-const": Suite(
        "extended-const",
        "8d4f6aa2b00a8e7c0174410028625c6a176db8a1",
        ("extended_const.patch",),
    ),
    "memory64": Suite(
        "memory64",
        "48e69f394869c55b7bbe14ac963c09f4605490b6",
        ("memory64_ignore_cases.patch",),
        (
            Files("spec", BULK_MEMORY_COMMIT, core("elem", "data")),
            Files(
                "memory64",
                "940398cd4823522a9b36bec4984be4b153dedb81",
                core(
                    "call_indirect",
                    "table",
                    "table_copy",
                    "table_copy_mixed",
                    "table_fill",
                    "table_get",
                    "table_grow",
                    "table_init",
                    "table_set",
                    "table_size",
                ),
            ),
        ),
    ),
}


@dataclass(frozen=True)
class Run:
    interpreter: str
    suite: str = "spec"
    gc: bool = False
    legacy_eh: bool = False
    try_table: bool = False
    multi_module: bool = False
    simd: bool = False

    @property
    def name(self) -> str:
        parts = [self.interpreter]
        if self.suite != "spec":
            parts.append(self.suite)
        # The suite of multi-memory imports memories from other modules
        if self.multi_module and self.suite != "multi-memory":
            parts.append("multi-module")
        if self.simd:
            parts.append("simd")
        if self.try_table:
            parts.append("try-table")
        return "-".join(parts)

    def patches(self) -> tuple[str, ...]:
        patches = SUITES[self.suite].patches
        if self.multi_module and self.suite == "spec":
            patches += ("multi_module_ignore_cases.patch",)
        # Exception handling makes import kind 4 a tag, which the suites assert
        # that no import has
        if self.try_table:
            patches += ("try_table_import_kind.patch",)
        return patches

    def features(self) -> dict[str, int]:
        """What the build of the runner gets, as SWASM_BUILD_<name>."""
        exceptions = self.legacy_eh or self.try_table
        return {
            "FAST_INTERP": int(self.interpreter == "fast"),
            "SPEC_TEST": 1,
            "SHRUNK_MEMORY": 0,
            "LIBC_WASI": 0,
            "GC": int(self.gc),
            "EXCE_HANDLING": int(exceptions),
            "TAIL_CALL": int(self.gc or exceptions),
            "MULTI_MODULE": int(self.multi_module),
            "MULTI_MEMORY": int(self.suite == "multi-memory"),
            "LIB_PTHREAD": int(self.suite == "threads"),
            "EXTENDED_CONST_EXPR": int(self.suite == "extended-const"),
            "MEMORY64": int(self.suite == "memory64"),
            "SIMD": int(self.simd),
        }

    def options(self) -> list[str]:
        """What runtest.py gets."""
        return [
            option
            for option, on in (
                ("--multi-module", self.multi_module),
                ("--multi-thread", self.suite == "threads"),
                ("--simd", self.simd),
                ("--gc", self.gc),
                (
                    "--extended-const",
                    self.suite == "extended-const" or self.interpreter == "crate",
                ),
                ("--memory64", self.suite == "memory64"),
                ("--multi-memory", self.suite == "multi-memory"),
            )
            if on
        ]

    def directories(self, core: Path) -> list[Path]:
        """Where the cases are: of the suite, and then of this directory."""
        directories = [core, HERE / "core"]
        if self.simd:
            directories.append(core / "simd")
        if self.gc:
            directories += [core / "gc", HERE / "gc"]
            if self.simd:
                directories.append(HERE / "gc/simd")
        if self.suite == "multi-memory":
            directories.append(core / "multi-memory")
        if self.try_table:
            tests = HERE / "try-table"
            directories.append(tests)
            if self.gc:
                directories.append(tests / "gc")
        return directories


def runs_of(interpreter: str) -> list[Run]:
    return [
        Run(interpreter),
        Run(interpreter, "gc", gc=True),
        Run(interpreter, "multi-memory", multi_module=True),
        Run(interpreter, "gc", gc=True, try_table=True),
        Run(interpreter, "gc", gc=True, multi_module=True),
        Run(interpreter, "multi-memory", multi_module=True, try_table=True),
        Run(interpreter, multi_module=True, try_table=True),
        Run(interpreter, "threads"),
    ]


# The fast interpreter refuses the legacy exceptions at load, and only it has
# SIMD
DEFAULT_RUNS = [
    *runs_of("classic"),
    Run("classic", "exception-handling", legacy_eh=True),
    *runs_of("fast"),
    Run("fast", simd=True),
]
# The library that the crate links, in the features that it has
CRATE_RUN = Run("crate", "gc", gc=True, try_table=True)
OTHER_RUNS = [
    Run("classic", "extended-const"),
    Run("fast", "extended-const"),
    Run("classic", "memory64"),
]
RUNS = {run.name: run for run in [*DEFAULT_RUNS, CRATE_RUN, *OTHER_RUNS]}


def execute(command: Sequence[str | Path], cwd: Path, log: Path) -> None:
    with log.open("a") as output:
        print("$", *command, file=output, flush=True)
        status = subprocess.run(
            command, check=False, cwd=cwd, stdout=output, stderr=output
        )
    if status.returncode != 0:
        raise SystemExit(f"{command[0]} failed, see {log}")


def fetch(name: str, patches: tuple[str, ...], out: Path) -> Path:
    """The suite with the patches; one that is there already is not fetched."""
    suite = SUITES[name]
    key = hashlib.sha256(repr((suite, patches)).encode())
    for patch in patches:
        key.update((HERE / patch).read_bytes())
    directory = out / "suites" / f"{name}-{key.hexdigest()[:12]}"
    done = directory / ".done"
    if done.exists():
        return directory
    if directory.exists():
        shutil.rmtree(directory)
    directory.mkdir(parents=True)
    log = directory.with_suffix(".log")

    def git(*arguments: str | Path) -> None:
        execute(["git", *arguments], directory, log)

    git("init", "--quiet")
    url = f"{GITHUB}/{suite.repository}"
    git("fetch", "--quiet", "--depth", "1", url, suite.commit)
    git("checkout", "--quiet", "FETCH_HEAD")
    for files in suite.files:
        url = f"{GITHUB}/{files.repository}"
        git("fetch", "--quiet", "--depth", "1", url, files.commit)
        git("checkout", "FETCH_HEAD", "--", *files.paths)
    for patch in patches:
        git("apply", "--ignore-whitespace", HERE / patch)
    if name == "gc":
        # wat2wasm does not read the text of the GC proposal
        execute(["make"], directory / "interpreter", log)
    done.touch()
    return directory


def crate_library(log: Path) -> str:
    command = [sys.executable, ROOT / "tests/crate_library.py", "--spec-test"]
    with log.open("a") as output:
        library = subprocess.run(
            command, check=False, stdout=subprocess.PIPE, stderr=output, text=True
        )
    if library.returncode != 0:
        raise SystemExit(f"the library of the crate failed, see {log}")
    return library.stdout.strip()


def build(run: Run, options: Sequence[str], out: Path) -> Path:
    directory = out / "runners" / run.name
    log = out / "logs" / f"{run.name}.build.log"
    log.unlink(missing_ok=True)
    features = [f"-DSWASM_BUILD_{name}={on}" for name, on in run.features().items()]
    if run.interpreter == "crate":
        features = [f"-DSWASM_LIBRARY={crate_library(log)}"]
    source = ROOT / "tests/runner"
    configure = ["cmake", "-S", source, "-B", directory, *features, *options]
    execute(configure, ROOT, log)
    execute(["cmake", "--build", directory, "-j", "4"], ROOT, log)
    return directory / "runner"


@dataclass(frozen=True)
class Case:
    path: Path
    command: list[str]
    log: Path

    def passes(self) -> bool:
        self.log.parent.mkdir(parents=True, exist_ok=True)
        with self.log.open("w") as log:
            process = subprocess.Popen(
                self.command, stdout=log, stderr=log, start_new_session=True
            )
            try:
                return process.wait(CASE_TIMEOUT) == 0
            except subprocess.TimeoutExpired:
                print(f"it did not end in {CASE_TIMEOUT} s", file=log, flush=True)
                # runtest.py removes its files when it is interrupted
                process.send_signal(signal.SIGINT)
                try:
                    process.wait(END_TIMEOUT)
                except subprocess.TimeoutExpired:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.wait()
                return False


def command_of(run: Run, path: Path, runner: Path, suite: Path) -> list[str]:
    # The reference interpreter of the GC suite does not read tags, so wabt
    # assembles the try_table cases in every run. It doesn't read typed
    # references: a case writes the modules that have them in binary.
    try_table = HERE / "try-table" in path.parents
    command = [sys.executable, str(HERE / "runtest.py"), "--interpreter", str(runner)]
    if run.gc and not try_table:
        command += ["--wast2wasm", str(suite / "interpreter/wasm")]
    else:
        command += ["--wast2wasm", "wat2wasm"]
        if run.gc:
            command.append("--wabt")
    command += run.options()
    if run.legacy_eh or try_table:
        command.append("--eh")
    return [*command, str(path)]


def cases_of(
    run: Run, runner: Path, suite: Path, logs: Path, left_out: set[str]
) -> list[Case]:
    # They have no assertion that the harness reads
    left_out = left_out | {"comments", "inline-module", "names"}
    if not run.multi_module:
        left_out |= {"imports", "linking", "simd_linking"}
        left_out |= {"linked_tail_calls", "linked_types"}
    elif run.gc:
        # They need the instance that another module changed, and the runner makes
        # a new one. The patches of the other suites take out only these parts.
        left_out |= {"imports", "linking"}
    cases = []
    for directory in run.directories(suite / "test/core"):
        for path in sorted(directory.glob("*.wast")):
            if path.stem in left_out:
                continue
            root = HERE if path.is_relative_to(HERE) else suite / "test"
            origin = "swasm" if root == HERE else "spec"
            log = logs / origin / path.relative_to(root).with_suffix(".log")
            cases.append(Case(path, command_of(run, path, runner, suite), log))
    return cases


@dataclass
class Result:
    passed: int = 0
    failed: list[Case] = field(default_factory=list)


def execute_cases(cases: dict[str, list[Case]], jobs: int) -> dict[str, Result]:
    """The result of each run. The cases of all of them share the processors."""
    results = {name: Result() for name in cases}
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        futures = {
            pool.submit(case.passes): (name, case)
            for name, of_run in cases.items()
            for case in of_run
        }
        for future in concurrent.futures.as_completed(futures):
            name, case = futures[future]
            if future.result():
                results[name].passed += 1
            else:
                results[name].failed.append(case)
    return results


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("runs", nargs="*", metavar="run")
    parser.add_argument("--list", action="store_true", help="print the runs")
    parser.add_argument("-c", "--case", action="append", help="only the cases named so")
    parser.add_argument("--slow", action="store_true", help="the slow cases too")
    parser.add_argument("--out", type=Path, default=ROOT / "build/spec")
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 1)
    parser.add_argument("--sanitize", action="store_true", help="with ASan and UBSan")
    parser.add_argument("--coverage", action="store_true", help="build with coverage")
    parser.add_argument(
        "--test-gc", type=int, metavar="N", help="collect at each N-th allocation"
    )
    args = parser.parse_args()
    if args.list:
        for name in RUNS:
            print(name)
        return 0
    unknown = set(args.runs) - set(RUNS)
    if unknown:
        parser.error(f"unknown runs: {', '.join(sorted(unknown))}")
    changed = args.sanitize or args.coverage or args.test_gc is not None
    runs = [RUNS[name] for name in args.runs]
    if not runs:
        runs = DEFAULT_RUNS if changed else [*DEFAULT_RUNS, CRATE_RUN]
    if changed and CRATE_RUN in runs:
        parser.error(f"{CRATE_RUN.name} runs the library as it ships")
    if args.test_gc is not None and not all(run.gc for run in runs):
        parser.error("--test-gc needs runs with the GC")

    options = []
    if args.sanitize:
        options.append("-DSWASM_BUILD_SANITIZER=asan,ubsan")
        # runtest.py fails a case whose runner ends with this status
        for name in ("ASAN_OPTIONS", "UBSAN_OPTIONS"):
            before = os.environ.get(name)
            os.environ[name] = f"{before}:exitcode=77" if before else "exitcode=77"
    if args.coverage:
        options.append("-DCOLLECT_CODE_COVERAGE=1")
    if args.test_gc is not None:
        options += ["-DSWASM_TEST_GC=1", f"-DSWASM_TEST_GC_INTERVAL={args.test_gc}"]

    out: Path = args.out.resolve()
    (out / "logs").mkdir(parents=True, exist_ok=True)
    left_out = set() if args.slow or args.case else SLOW_CASES
    cases: dict[str, list[Case]] = {}
    with concurrent.futures.ThreadPoolExecutor(max(1, args.jobs // 4)) as pool:
        wanted = {(run.suite, run.patches()) for run in runs}
        suites = {key: pool.submit(fetch, *key, out) for key in wanted}
        runners = {run: pool.submit(build, run, options, out) for run in runs}
        for run in runs:
            suite = suites[run.suite, run.patches()].result()
            runner = runners[run].result()
            logs = out / "logs" / run.name
            of_run = cases_of(run, runner, suite, logs, left_out)
            if args.case:
                of_run = [case for case in of_run if case.path.stem in args.case]
            if not of_run:
                parser.error(f"{run.name} has no such case")
            cases[run.name] = of_run

    failed = 0
    for name, result in execute_cases(cases, args.jobs).items():
        label = "FAILED" if result.failed else "ok"
        count = len(result.failed)
        print(f"{label:6} {name}: {result.passed} passed, {count} failed")
        for case in result.failed:
            print(f"       {case.log}")
        failed += count
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
