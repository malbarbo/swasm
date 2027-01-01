#!/usr/bin/env python3
"""The tests: of the spec harness, of the crate, unit, and the spec suites.

With no option, those that end in less than a minute, for each change: the crate
with glibc, the unit tests but for SLOW_UNIT_TESTS, and QUICK_SPEC_RUNS. --slow runs
all the tests, and the analyzer of analyze.py. --coverage builds the quick ones with
coverage, and fails when they run less than the minimum of the lines of c/, or of
src/. --sanitize builds those of the C, but for the slow spec cases, with ASan and
UBSan.
Builds and logs stay in build/check*, so that a second run builds less.
"""

import argparse
import concurrent.futures
import json
import os
import re
import subprocess
import sys
import time
from collections.abc import Mapping
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
UNIT = ROOT / "tests/unit"
SPEC = ROOT / "tests/spec"

# The minimum line coverage, in percent; it only goes up
MINIMUM_COVERAGE = 80

# It touches each page of 8 GB
SLOW_UNIT_TESTS = "memory_8GB"

# The spec runs for each change: the two nearest to what the crate has, and the one of
# SIMD, without which the quick tests run less than MINIMUM_COVERAGE of c/
QUICK_SPEC_RUNS = ["classic-gc-try-table", "fast-gc-try-table", "fast-simd"]

# What a command that ran tests prints last
COUNT = re.compile(
    r"^(?:\d+% )?(tests passed, \d+ tests failed.*|\d+ tests passed, 0 tests failed.*)$",
    re.MULTILINE,
)
# What cargo prints for each binary of tests
CARGO_COUNT = re.compile(
    r"^test result: \w+\. (\d+) passed; (\d+) failed", re.MULTILINE
)


def count_of(log: str) -> str:
    """The count of tests in the log, or nothing."""
    if of_cargo := CARGO_COUNT.findall(log):
        passed, failed = (sum(map(int, column)) for column in zip(*of_cargo))
        return f"{passed} tests passed, {failed} tests failed"
    of_others = COUNT.findall(log)
    return of_others[-1] if of_others else ""


@dataclass(frozen=True)
class Step:
    name: str
    commands: list[list[str]]
    environment: Mapping[str, str] = field(default_factory=dict)
    # whether it has to print a count of tests
    counts: bool = True

    def passes(self, logs: Path) -> bool:
        path = logs / f"{self.name}.log"
        start = time.monotonic()
        passed = True
        with path.open("w") as log:
            for command in self.commands:
                status = subprocess.run(
                    command,
                    cwd=ROOT,
                    env={**os.environ, **self.environment},
                    stdout=log,
                    stderr=subprocess.STDOUT,
                    check=False,
                ).returncode
                if status != 0:
                    passed = False
                    break
        summary = count_of(path.read_text(errors="replace"))
        if passed and self.counts and not summary:
            passed, summary = False, "no count of tests in the log"
        seconds = round(time.monotonic() - start)
        label = "ok" if passed else "FAILED"
        where = "" if passed else f", see {path}"
        print(f"{label:6} {self.name} ({seconds} s) {summary}{where}", flush=True)
        return passed


def unit(name: str, out: Path, jobs: int, options: list[str], quick: bool) -> Step:
    build = str(out / name)
    ctest = ["ctest", "--test-dir", build, "-j", str(jobs), "--timeout", "120"]
    if quick:
        ctest += ["-E", SLOW_UNIT_TESTS]
    return Step(
        name,
        [
            ["cmake", "-S", str(UNIT), "-B", build, *options],
            ["cmake", "--build", build, "-j", str(jobs)],
            [*ctest, "--output-on-failure", "--no-tests=error"],
        ],
    )


def unit_musl(out: Path, jobs: int) -> Step:
    """The suites of the threads built with musl, the C library of static
    releases: its answer about the stack of the main thread is another one."""
    build = str(out / "unit-musl")
    compilers = Path(os.environ["MUSL_CC_DIR"])
    configure = ["cmake", "-S", str(UNIT), "-B", build]
    configure.append(f"-DCMAKE_C_COMPILER={compilers / 'cc'}")
    configure.append(f"-DCMAKE_CXX_COMPILER={compilers / 'c++'}")
    targets = ["posix-thread-base-test", "posix-thread-hwbc-test"]
    ctest = ["ctest", "--test-dir", build, "-R", "^posix-thread-"]
    return Step(
        "unit-musl",
        [
            configure,
            ["cmake", "--build", build, "-j", str(jobs), "--target", *targets],
            [*ctest, "--output-on-failure", "--no-tests=error"],
        ],
    )


def crate(jobs: int, quick: bool) -> Step:
    """The checks and the tests of the crate, with glibc, and with musl if not quick."""
    cargo = ["cargo", "--locked"]
    musl = [*cargo, "test", "--target", "x86_64-unknown-linux-musl"]
    return Step(
        "crate",
        [
            ["cargo", "fmt", "--check"],
            [*cargo, "clippy", "--all-targets", "--", "-D", "warnings"],
            [*cargo, "test"],
            *([] if quick else [musl]),
        ],
        {"CARGO_BUILD_JOBS": str(jobs)},
    )


def reference(out: Path, jobs: int) -> Step:
    """The checks and the tests of the crate of the fuzzers."""
    manifest = ["--manifest-path", str(ROOT / "tests/fuzz/reference/Cargo.toml")]
    options = ["--locked", *manifest, "--target-dir", str(out / "reference")]
    return Step(
        "reference",
        [
            ["cargo", "fmt", "--check", *manifest],
            ["cargo", "clippy", "--all-targets", *options, "--", "-D", "warnings"],
            ["cargo", "test", *options],
        ],
        {"CARGO_BUILD_JOBS": str(jobs)},
    )


def analyzer(out: Path, jobs: int) -> Step:
    """The analyzer of GCC over the C, which is no test."""
    command = [sys.executable, str(ROOT / "tests/analyze.py"), "-j", str(jobs)]
    return Step("analyze", [[*command, "--out", str(out / "analyze")]], counts=False)


def says_coverage(percent: float, what: str) -> bool:
    passed = percent >= MINIMUM_COVERAGE
    label = "ok" if passed else "FAILED"
    print(
        f"{label:6} {percent:.1f}% of the lines of {what}, "
        f"the minimum is {MINIMUM_COVERAGE}%"
    )
    return passed


def output_of(command: list[str], environment: Mapping[str, str]) -> str:
    return subprocess.run(
        command,
        cwd=ROOT,
        env={**os.environ, **environment},
        stdout=subprocess.PIPE,
        text=True,
        check=True,
    ).stdout


def crate_coverage(out: Path, jobs: int) -> bool:
    """The coverage of src/, by the tests of the crate but for the doctests, whose
    binaries cargo does not name."""
    profiles = out / "crate-profiles"
    profiles.mkdir(exist_ok=True)
    for profile in profiles.iterdir():
        profile.unlink()
    environment = {
        "CARGO_BUILD_JOBS": str(jobs),
        "CARGO_TARGET_DIR": str(out / "crate"),
        "LLVM_PROFILE_FILE": str(profiles / "%p-%m.profraw"),
        "RUSTFLAGS": "-C instrument-coverage",
    }
    test = ["cargo", "test", "--locked", "--all-targets"]
    if not Step("crate", [test], environment).passes(out / "logs"):
        return False
    messages = output_of([*test, "--no-run", "--message-format=json"], environment)
    objects = []
    for message in map(json.loads, messages.splitlines()):
        if message.get("executable") and message["profile"]["test"]:
            objects += ["-object", message["executable"]]
    sysroot = Path(output_of(["rustc", "--print", "sysroot"], {}).strip())
    host = output_of(["rustc", "--print", "host-tuple"], {}).strip()
    tools = sysroot / "lib/rustlib" / host / "bin"
    data = str(out / "crate.profdata")
    raw = map(str, profiles.iterdir())
    output_of([str(tools / "llvm-profdata"), "merge", "-o", data, *raw], {})
    show = [str(tools / "llvm-cov"), "export", "-summary-only"]
    summary = output_of(
        [*show, f"-instr-profile={data}", *objects, "-sources", str(ROOT / "src")], {}
    )
    totals = json.loads(summary)["data"][0]["totals"]
    return says_coverage(totals["lines"]["percent"], "src/")


def delete_notes_of_no_source(out: Path) -> None:
    """Delete the .gcno of each deleted file of c/, which an older build left: gcovr
    fails when it does not find the source."""
    for notes in out.rglob("*.gcno"):
        # CMake puts the object of a file outside the directory of the target in
        # <target>.dir/<the absolute path of the file>.o
        _, _, path = str(notes.relative_to(out)).rpartition(".dir/")
        source = Path("/", path.removesuffix(".gcno"))
        if source.is_relative_to(ROOT / "c") and not source.exists():
            notes.unlink()


def coverage(out: Path, jobs: int) -> bool:
    delete_notes_of_no_source(out)
    report = out / "report"
    report.mkdir(exist_ok=True)
    summary = report / "summary.json"
    command = [sys.executable, "-m", "gcovr", "--root", str(ROOT), "--filter", "c/"]
    command += ["-j", str(jobs), "--html-details", str(report / "index.html")]
    command += ["--json-summary", str(summary)]
    # Each build compiles the same files, and a function of a header is at one
    # line in some and at another in others
    command += ["--merge-mode-functions", "separate"]
    # GCC writes a negative count at times (its bug 68080)
    command += ["--gcov-ignore-parse-errors", "negative_hits.warn"]
    # the runners of the other spec runs, which an older build left, did not run
    builds = [out / "unit-classic", out / "unit-fast"]
    builds += [out / "spec/runners" / name for name in QUICK_SPEC_RUNS]
    step = Step("report", [[*command, *map(str, builds)]], counts=False)
    if not step.passes(out / "logs"):
        return False
    percent = json.loads(summary.read_text())["line_percent"]
    passed = says_coverage(percent, "c/")
    print(f"       {report / 'index.html'}")
    return passed


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    kind = parser.add_mutually_exclusive_group()
    kind.add_argument("--coverage", action="store_true")
    kind.add_argument("--sanitize", action="store_true")
    parser.add_argument("--slow", action="store_true", help="all the tests")
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 1)
    args = parser.parse_args()

    if args.coverage and args.slow:
        parser.error("--coverage is of the quick tests")
    quick = not args.slow and not args.sanitize

    options, name = [], "check"
    spec_options = list(QUICK_SPEC_RUNS) if quick else []
    if args.coverage:
        options, name = ["-DCOLLECT_CODE_COVERAGE=1"], "check-coverage"
        spec_options.append("--coverage")
    if args.sanitize:
        options, name = ["-DSWASM_BUILD_SANITIZER=asan;ubsan"], "check-sanitize"
        spec_options.append("--sanitize")
    if args.slow:
        spec_options.append("--slow")
    out = ROOT / "build" / name
    logs = out / "logs"
    logs.mkdir(parents=True, exist_ok=True)
    # the counts of an earlier run would add to the ones of this one
    for counts in out.rglob("*.gcda"):
        counts.unlink()

    def spec(jobs: int) -> bool:
        command = [sys.executable, str(SPEC / "run.py"), "-j", str(jobs)]
        command += ["--out", str(out / "spec"), *spec_options]
        return subprocess.run(command, check=False).returncode == 0

    at_once = 2 if args.sanitize else 3
    jobs = max(1, args.jobs // at_once)
    fast = [*options, "-DSWASM_BUILD_FAST_INTERP=1"]
    steps = [
        Step("harness", [[sys.executable, str(SPEC / "test_harness.py")]]),
        unit("unit-classic", out, jobs, options, quick),
        unit("unit-fast", out, jobs, fast, quick),
    ]
    if not args.coverage and not args.sanitize:
        steps.append(crate(jobs, quick))
    # ASan has no musl
    if args.slow and not args.sanitize:
        steps += [reference(out, jobs), unit_musl(out, jobs), analyzer(out, jobs)]
    # The harness uses one processor, and the quick spec runs are few, so both share
    # the time of the others
    with concurrent.futures.ThreadPoolExecutor(at_once + (2 if quick else 1)) as pool:
        results = [pool.submit(step.passes, logs) for step in steps]
        if args.coverage:
            results.append(pool.submit(crate_coverage, out, jobs))
        if quick:
            results.append(pool.submit(spec, jobs))
        passed = all(result.result() for result in results)
    if not quick:
        passed &= spec(args.jobs)
    if args.coverage:
        passed &= coverage(out, args.jobs)
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
