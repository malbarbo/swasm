#!/usr/bin/env python3
"""Runs the fuzzers, in the shell .#fuzz. It fails if there is a finding.

    run.py fast classic         the loader of each interpreter, a minute for each
    run.py run --seconds 3600   what the interpreters do, for an hour
    run.py run --case FILE      one module, or one input of a finding

fast and classic load modules. An input is a byte that says which allocation
fails, 0 for none, and a module. run compares what the two interpreters do with
modules of wasm-smith, and some of them, with all those that it kept, with what
they do in wasmtime. An input is the choices that make a module, so it makes
another one after a change of the generator. run-gc is the same, with a collection
at each allocation.
Everything goes to build/fuzz. In the directory of each fuzzer, the inputs that
reached something new in corpus, and what each run found in findings.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time
from collections import Counter
from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path
from typing import BinaryIO

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT))

from tests.spec import run as spec

OUT = ROOT / "build/fuzz"
REFERENCE = ROOT / "tests/fuzz/reference"
# The fuzzers, each with its FUZZ_PROGRAM of CMakeLists.txt
PROGRAMS = {
    "fast": "loader-fast",
    "classic": "loader-classic",
    "run": "run",
    "run-gc": "run-gc",
}
# Those whose inputs make modules to run
RUNNERS = ("run", "run-gc")
MAGIC = b"\0asm"

# The suites of what c/crate.txt turns on, and of the legacy exceptions
SUITES = ("spec", "gc", "exception-handling", "extended-const")
SMITH_MODULES = 1500
SMITH_CONFIG = """{
  "exceptions-enabled": true, "extended-const-enabled": true, "gc-enabled": true,
  "reference-types-enabled": true, "tail-call-enabled": true,
  "custom-page-sizes-enabled": false, "memory64-enabled": false,
  "relaxed-simd-enabled": false, "simd-enabled": false,
  "threads-enabled": false, "wide-arithmetic-enabled": false,
  "max-imports": 0, "max-memories": 1, "min-funcs": 2
}
"""

# The inputs of the runners, whose modules have about 20 functions
CHOICES = 1000
CHOICES_SIZE = 3000

# Seconds for one input, and megabytes for the process of the fuzzer, which grows
# with the corpus
INPUT_SECONDS = 10
PROCESS_MEGABYTES = 4096
# Seconds to make each finding small
SMALL_SECONDS = 10

NO_SETTINGS: Mapping[str, str] = {}
# What the inputs of a fuzzer run with, but for the long run
SETTINGS = {fuzzer: {"FUZZ_ASKS_WASMTIME": "1"} for fuzzer in RUNNERS}
SANITIZERS = {
    "ASAN_OPTIONS": "allocator_may_return_null=1:detect_stack_use_after_return=1",
    "UBSAN_OPTIONS": "print_stacktrace=1",
}
KIND = re.compile(
    r"^(?:finding: (?P<finding>.*)"
    r"|\S*: runtime error: (?P<undefined>.*)"
    r"|(?P<assertion>ASSERTION FAILED: .*?),? at file.*"
    r"|SUMMARY: (?P<summary>\w+: (?:\d+ byte\(s\) leaked|\S+)).*)$",
    re.MULTILINE,
)
FRAME = re.compile(
    r"^ +#\d+ 0x\w+ in (\w+) (?:\S*/swasm/)?\S*?(\bc/[\w/.]+:\d+)", re.MULTILINE
)
# They are in the stack of any use of the memory
OF_THE_MEMORY = re.compile(
    r"^(wasm_runtime_(malloc|realloc|free)\w*|loader_malloc|memory_realloc"
    r"|bh_memcpy_s|bh_memmove_s|bh_assert_internal|runtime_malloc)$"
)


@dataclass(frozen=True)
class Finding:
    """What an input does. Two inputs with the same one have one cause."""

    kind: str
    place: str


def build(fuzzer: str, jobs: int) -> Path:
    directory = OUT / fuzzer / "build"
    directory.mkdir(parents=True, exist_ok=True)
    log = directory / "build.log"
    log.unlink(missing_ok=True)
    compiler = os.environ.get("FUZZ_CC")
    if not compiler:
        raise SystemExit("no FUZZ_CC: run it in the shell .#fuzz")
    target = OUT / "reference"
    reference = ["cargo", "build", "--locked", "--release", "--target-dir"]
    reference += [str(target), "--manifest-path", str(REFERENCE / "Cargo.toml")]
    spec.execute(reference, ROOT, log)
    configure = ["cmake", "-S", str(ROOT / "tests/fuzz"), "-B", str(directory)]
    configure += [f"-DFUZZ_REFERENCE={target / 'release/libreference.a'}"]
    configure += [f"-DCMAKE_C_COMPILER={compiler}"]
    configure += [f"-DFUZZ_PROGRAM={PROGRAMS[fuzzer]}"]
    spec.execute(configure, ROOT, log)
    spec.execute(["cmake", "--build", str(directory), "-j", str(jobs)], ROOT, log)
    return directory / "fuzz"


def modules_of_text(path: Path, directory: Path) -> str | None:
    """Writes the modules of a .wast in the directory. Returns its error."""
    directory.mkdir(parents=True)
    command = ["wasm-tools", "json-from-wast", "--wasm-dir", str(directory)]
    command += ["-o", str(directory / "commands.json"), str(path)]
    done = subprocess.run(command, capture_output=True, text=True, check=False)
    return None if done.returncode == 0 else f"{path}: {done.stderr.strip()}"


def functions_of_many_locals() -> str:
    """Modules with a function that takes most cells of the fast interpreter, whose
    offsets have 16 bits, so that it lacks them for something else."""
    modules = []
    for count in range(16370, 16383):
        modules.append(f"""(module
          (func (export "f") (param $x i64) (param $c i32) (result i64)
            (local $y i64) (local{" i64" * count})
            (local.get $x) (local.get $y) (local.get $x)
            (local.set $x (i64.const 1))
            (local.set $y (i64.add (local.get $x) (i64.const 2)))
            (if (result i64 i64) (local.get $c)
              (then (local.get $x) (local.tee $x (local.get $y)))
              (else (i64.const 3) (local.get $x)))
            (i64.add) (i64.add) (i64.add) (i64.add)))""")
    return "\n".join(modules)


def module_of_smith(number: int, directory: Path) -> str | None:
    """Writes a module of wasm-tools smith in the directory. Returns its error."""
    command = ["wasm-tools", "smith", "-c", str(directory / "smith.json")]
    command += ["-o", str(directory / f"{number}.wasm")]
    done = subprocess.run(
        command,
        input=random.Random(number).randbytes(3000),
        capture_output=True,
        check=False,
    )
    return None if done.returncode == 0 else f"smith {number}: {done.stderr.decode()}"


def make_choices() -> Path:
    """The inputs to start from of run and run-gc."""
    seeds = OUT / "choices"
    seeds.mkdir(parents=True, exist_ok=True)
    for number in range(CHOICES):
        data = random.Random(number).randbytes(CHOICES_SIZE)
        (seeds / str(number)).write_bytes(data)
    return seeds


def make_seeds(jobs: int) -> Path:
    """The inputs to start from of the loader. Those that are there are kept."""
    seeds = OUT / "seeds"
    if (OUT / "seeds.done").exists():
        return seeds
    work = OUT / "seeds.work"
    for directory in (seeds, work):
        if directory.exists():
            shutil.rmtree(directory)
        directory.mkdir(parents=True)
    texts = sorted((ROOT / "tests/spec").rglob("*.wast"))
    for name in SUITES:
        suite = spec.fetch(name, spec.SUITES[name].patches, ROOT / "build/spec")
        texts += sorted((suite / "test/core").rglob("*.wast"))
    texts.append(ROOT / "tests/fuzz/seeds.wast")
    texts.append(work / "many_locals.wast")
    texts[-1].write_text(functions_of_many_locals())
    (work / "smith.json").write_text(SMITH_CONFIG)
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        futures = [
            pool.submit(modules_of_text, path, work / f"text-{number}")
            for number, path in enumerate(texts)
        ]
        futures += [
            pool.submit(module_of_smith, number, work)
            for number in range(SMITH_MODULES)
        ]
        errors = [error for future in futures if (error := future.result())]
    (OUT / "seeds.errors").write_text("\n".join(errors))
    paths = [*work.rglob("*.wasm"), *(ROOT / "tests/unit").rglob("*.wasm")]
    modules = sorted({path.read_bytes() for path in paths})
    chance = random.Random(0)
    for number, module in enumerate(modules):
        (seeds / f"{number}-0").write_bytes(b"\0" + module)
        # libFuzzer seldom changes one given byte
        failing = chance.randrange(1, 256)
        (seeds / f"{number}-{failing}").write_bytes(bytes([failing]) + module)
    shutil.rmtree(work)
    (OUT / "seeds.done").touch()
    print(
        f"{len(modules)} modules to start from, "
        f"{len(errors)} texts not read, see {OUT / 'seeds.errors'}"
    )
    return seeds


def finding_of(log: str) -> Finding | None:
    """The finding that the log of one input tells of."""
    kind = KIND.search(log)
    if not kind:
        return None
    what = next(filter(None, kind.groups()))
    # An address or a value makes no other finding
    what = re.sub(r"0x[0-9a-f]+|\d+", "N", what)
    frames = FRAME.findall(log, kind.start() if kind["summary"] is None else 0)
    places = [
        f"{function} {place}"
        for function, place in frames
        if not OF_THE_MEMORY.match(function)
    ]
    return Finding(what, places[0] if places else "no place in c/")


def run_program(
    program: Path,
    arguments: list[str],
    output: BinaryIO,
    settings: Mapping[str, str] = NO_SETTINGS,
    cwd: Path = ROOT,
) -> int:
    """Runs it with the limits of each input. Returns its status. The settings are
    the variables that fuzz_run.c reads."""
    limits = [f"-timeout={INPUT_SECONDS}", f"-rss_limit_mb={PROCESS_MEGABYTES}"]
    return subprocess.run(
        [str(program), *limits, *arguments],
        env={**os.environ, **SANITIZERS, **settings},
        stdout=output,
        stderr=output,
        cwd=cwd,
        check=False,
    ).returncode


def run_input(
    program: Path, path: Path, settings: Mapping[str, str] = NO_SETTINGS
) -> tuple[Finding | None, str]:
    """What an input does in a process of its own, and its log."""
    with tempfile.TemporaryFile() as output:
        status = run_program(program, [str(path)], output, settings)
        output.seek(0)
        log = output.read().decode(errors="replace")
    if status == 0:
        return None, log
    return finding_of(log) or Finding("an unknown failure", ""), log


def make_small(
    program: Path,
    path: Path,
    finding: Finding,
    directory: Path,
    settings: Mapping[str, str],
) -> Path:
    """A smaller input with the same finding, or the same input."""
    small = directory / "small"
    arguments = ["-minimize_crash=1", f"-max_total_time={SMALL_SECONDS}"]
    arguments += [f"-exact_artifact_path={small}", str(path)]
    with (directory / "small.log").open("wb") as output:
        run_program(program, arguments, output, settings)
    # It keeps any failure, which can be another finding
    if small.exists() and run_input(program, small, settings)[0] == finding:
        return small
    return path


def write_finding(
    fuzzer: str, program: Path, finding: Finding, inputs: list[Path], directory: Path
) -> None:
    directory.mkdir(parents=True)
    smallest = min(inputs, key=lambda path: path.stat().st_size)
    settings = SETTINGS.get(fuzzer, NO_SETTINGS)
    small = make_small(program, smallest, finding, directory, settings)
    data = small.read_bytes()
    (directory / "input").write_bytes(data)
    # wasm-tools reads this one
    module = directory / "module.wasm"
    if fuzzer not in RUNNERS:
        module.write_bytes(data[1:])
    settings = {**settings, "FUZZ_MODULE_PATH": str(module)}
    (directory / "log").write_text(run_input(program, directory / "input", settings)[1])


def corpus_of(fuzzer: str) -> Path:
    """Where the inputs that reached something new are kept."""
    if fuzzer not in RUNNERS:
        return OUT / fuzzer / "corpus"
    # With another generator the same choices make another module
    generator = hashlib.sha256()
    for name in ("Cargo.lock", "src/generate.rs"):
        generator.update((REFERENCE / name).read_bytes())
    return OUT / fuzzer / f"corpus-{generator.hexdigest()[:8]}"


def run_kept(
    fuzzer: str, program: Path, corpus: Path, jobs: int, directory: Path
) -> list[Path]:
    """Compares the modules that were kept with wasmtime. Returns the inputs that
    fail. It also says what they do, to see if they are of use, and how many each
    allowed difference took out."""
    paths = sorted(corpus.iterdir())
    settings = {**SETTINGS[fuzzer], "FUZZ_PRINTS_COUNTS": "1"}

    def run_part(number: int) -> tuple[list[Path], str]:
        part = paths[number::jobs]
        failed = []
        logs = ""
        while part:
            path = directory / f"kept-{number}.log"
            with path.open("wb") as output:
                status = run_program(program, list(map(str, part)), output, settings)
            log = path.read_text(errors="replace")
            logs += log
            if status == 0:
                break
            # The process ends at the first one that fails
            started = re.findall(r"^Running: (.*)", log, re.MULTILINE)
            if not started:
                raise SystemExit(f"the fuzzer did not run, see {path}")
            failed.append(Path(started[-1]))
            part = part[part.index(failed[-1]) + 1 :]
        return failed, logs

    totals: Counter[str] = Counter()
    failed = []
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        for part_failed, logs in pool.map(run_part, range(jobs)):
            failed += part_failed
            for line in re.findall(r"^counts: (.*)", logs, re.MULTILINE):
                for number, what in re.findall(r"(\d+) ([^,]+)", line):
                    totals[what] += int(number)
    counts = ", ".join(f"{number} {what}" for what, number in totals.items())
    print(f"{fuzzer}: kept and run in wasmtime: {counts}", flush=True)
    return failed


def fuzz(fuzzer: str, seconds: int, jobs: int) -> int:
    """Returns how many different findings there are."""
    program = build(fuzzer, jobs)
    seeds = make_choices() if fuzzer in RUNNERS else make_seeds(jobs)
    corpus = corpus_of(fuzzer)
    corpus.mkdir(exist_ok=True)
    findings = OUT / fuzzer / "findings" / time.strftime("%Y%m%d-%H%M%S")
    inputs = findings / "inputs"
    inputs.mkdir(parents=True)
    # libFuzzer cuts the longer ones
    longest = max(path.stat().st_size for path in seeds.iterdir())
    arguments = [f"-fork={jobs}", f"-max_total_time={seconds}"]
    arguments += ["-ignore_crashes=1", "-ignore_ooms=1", "-ignore_timeouts=1"]
    arguments += [f"-max_len={longest}", f"-artifact_prefix={inputs}/"]
    if fuzzer in RUNNERS:
        # Short inputs make empty functions, and libFuzzer would begin with them
        arguments += ["-len_control=0"]
    log = findings / "fuzz.log"
    with log.open("wb") as output:
        run_program(
            program, [*arguments, str(corpus), str(seeds)], output, cwd=findings
        )
    progress = re.findall(
        r"^#\d+: cov: .*", log.read_text(errors="replace"), re.MULTILINE
    )
    if not progress:
        raise SystemExit(f"the fuzzer did not run, see {log}")
    print(f"{fuzzer}: {progress[-1]}", flush=True)

    groups: dict[Finding, list[Path]] = {}
    paths = sorted(inputs.iterdir())
    settings = SETTINGS.get(fuzzer, NO_SETTINGS)
    if fuzzer in RUNNERS:
        paths += run_kept(fuzzer, program, corpus, jobs, findings)
    alone = 0
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        for path, (finding, _) in zip(
            paths, pool.map(lambda path: run_input(program, path, settings), paths)
        ):
            if finding:
                groups.setdefault(finding, []).append(path)
            else:
                alone += 1
        written = [
            pool.submit(write_finding, fuzzer, program, *group, findings / str(number))
            for number, group in enumerate(groups.items(), 1)
        ]
        for future in written:
            future.result()
    if alone:
        print(f"{fuzzer}: {alone} inputs that fail only after others, in {inputs}")
    for number, (finding, of_it) in enumerate(groups.items(), 1):
        print(f"{number:4} {finding.kind} | {finding.place} ({len(of_it)} inputs)")
    print(f"{fuzzer}: {len(groups)} findings, in {findings}", flush=True)
    return len(groups) + alone


def run_case(fuzzer: str, case: Path, jobs: int) -> bool:
    """Runs a module, or an input. Returns whether there is no finding."""
    program = build(fuzzer, jobs)
    data = case.read_bytes()
    settings = dict(SETTINGS.get(fuzzer, NO_SETTINGS))
    if data.startswith(MAGIC):
        if fuzzer in RUNNERS:
            settings["FUZZ_TAKES_MODULES"] = "1"
        else:
            data = b"\0" + data
    path = OUT / fuzzer / "case"
    path.write_bytes(data)
    finding, log = run_input(program, path, settings)
    print(log if finding else f"{fuzzer}: no finding")
    return finding is None


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("fuzzers", nargs="+", choices=PROGRAMS)
    parser.add_argument("--seconds", type=int, default=60, help="of each fuzzer")
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 1)
    parser.add_argument("--case", type=Path, help="run only this file")
    args = parser.parse_args()

    if args.case:
        passed = [run_case(name, args.case, args.jobs) for name in args.fuzzers]
        return 0 if all(passed) else 1
    found = [fuzz(name, args.seconds, args.jobs) for name in args.fuzzers]
    return 1 if any(found) else 0


if __name__ == "__main__":
    sys.exit(main())
