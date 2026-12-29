#!/usr/bin/env python3
"""Fuzzes the loader, in the shell .#fuzz. It fails if there is a finding.

    run.py                      both interpreters, a minute for each
    run.py fast --seconds 3600  one of them, for an hour
    run.py fast --case FILE     one module, or one input of a finding

An input is a byte that says which allocation fails, 0 for none, and a module.
Everything goes to build/fuzz: the modules to start from are in seeds, those
that reached something new in corpus, and what each run found in findings.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import os
import random
import re
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT))

from tests.spec import run as spec

OUT = ROOT / "build/fuzz"
INTERPRETERS = ("classic", "fast")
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

# Seconds for one input, and megabytes for the process of the fuzzer, which grows
# with the corpus
INPUT_SECONDS = 10
PROCESS_MEGABYTES = 4096
# Seconds to make each finding small
SMALL_SECONDS = 10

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


def execute(command: list[str], log: Path) -> None:
    with log.open("a") as output:
        print("$", *command, file=output, flush=True)
        status = subprocess.run(command, stdout=output, stderr=output, check=False)
    if status.returncode != 0:
        raise SystemExit(f"{command[0]} failed, see {log}")


def build(interpreter: str, jobs: int) -> Path:
    directory = OUT / interpreter / "build"
    directory.mkdir(parents=True, exist_ok=True)
    log = directory / "build.log"
    log.unlink(missing_ok=True)
    classic = "ON" if interpreter == "classic" else "OFF"
    compiler = os.environ.get("FUZZ_CC")
    if not compiler:
        raise SystemExit("no FUZZ_CC: run it in the shell .#fuzz")
    target = OUT / "reference"
    manifest = str(ROOT / "tests/fuzz/reference/Cargo.toml")
    reference = ["cargo", "build", "--locked", "--release", "--target-dir"]
    execute([*reference, str(target), "--manifest-path", manifest], log)
    configure = ["cmake", "-S", str(ROOT / "tests/fuzz"), "-B", str(directory)]
    configure += [f"-DFUZZ_REFERENCE={target / 'release/libreference.a'}"]
    configure += [f"-DCMAKE_C_COMPILER={compiler}", f"-DFUZZ_CLASSIC={classic}"]
    execute(configure, log)
    execute(["cmake", "--build", str(directory), "-j", str(jobs)], log)
    return directory / "fuzz_loader"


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


def make_seeds(jobs: int) -> Path:
    """The inputs to start from. Those that are there already are kept."""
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


def run_input(fuzzer: Path, path: Path) -> tuple[Finding | None, str]:
    """What an input does in a process of its own, and its log."""
    command = [str(fuzzer), f"-timeout={INPUT_SECONDS}"]
    command += [f"-rss_limit_mb={PROCESS_MEGABYTES}", str(path)]
    done = subprocess.run(
        command,
        env={**os.environ, **SANITIZERS},
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        check=False,
    )
    log = done.stdout.decode(errors="replace")
    if done.returncode == 0:
        return None, log
    return finding_of(log) or Finding("an unknown failure", ""), log


def make_small(fuzzer: Path, path: Path, finding: Finding, directory: Path) -> Path:
    """A smaller input with the same finding, or the same input."""
    small = directory / "small"
    command = [str(fuzzer), "-minimize_crash=1", f"-timeout={INPUT_SECONDS}"]
    command += [f"-max_total_time={SMALL_SECONDS}", f"-exact_artifact_path={small}"]
    subprocess.run(
        [*command, str(path)],
        env={**os.environ, **SANITIZERS},
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    # It keeps any failure, which can be another finding
    if small.exists() and run_input(fuzzer, small)[0] == finding:
        return small
    return path


def write_finding(
    fuzzer: Path, finding: Finding, inputs: list[Path], directory: Path
) -> None:
    directory.mkdir(parents=True)
    smallest = min(inputs, key=lambda path: path.stat().st_size)
    data = make_small(fuzzer, smallest, finding, directory).read_bytes()
    (directory / "input").write_bytes(data)
    # wasm-tools reads this one
    (directory / "module.wasm").write_bytes(data[1:])
    (directory / "log").write_text(run_input(fuzzer, directory / "input")[1])


def fuzz(interpreter: str, seconds: int, jobs: int, seeds: Path) -> int:
    """Returns how many different findings there are."""
    fuzzer = build(interpreter, jobs)
    out = OUT / interpreter
    corpus = out / "corpus"
    corpus.mkdir(exist_ok=True)
    findings = out / "findings" / time.strftime("%Y%m%d-%H%M%S")
    inputs = findings / "inputs"
    inputs.mkdir(parents=True)
    # libFuzzer cuts the longer ones
    longest = max(path.stat().st_size for path in seeds.iterdir())
    command = [str(fuzzer), f"-fork={jobs}", f"-max_total_time={seconds}"]
    command += ["-ignore_crashes=1", "-ignore_ooms=1", "-ignore_timeouts=1"]
    command += [f"-timeout={INPUT_SECONDS}", f"-rss_limit_mb={PROCESS_MEGABYTES}"]
    command += [f"-max_len={longest}", f"-artifact_prefix={inputs}/"]
    log = findings / "fuzz.log"
    with log.open("wb") as output:
        subprocess.run(
            [*command, str(corpus), str(seeds)],
            env={**os.environ, **SANITIZERS},
            stdout=output,
            stderr=output,
            cwd=findings,
            check=False,
        )
    progress = re.findall(
        r"^#\d+: cov: .*", log.read_text(errors="replace"), re.MULTILINE
    )
    if not progress:
        raise SystemExit(f"the fuzzer did not run, see {log}")
    print(f"{interpreter}: {progress[-1]}", flush=True)

    groups: dict[Finding, list[Path]] = {}
    paths = sorted(inputs.iterdir())
    alone = 0
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        for path, (finding, _) in zip(
            paths, pool.map(lambda path: run_input(fuzzer, path), paths)
        ):
            if finding:
                groups.setdefault(finding, []).append(path)
            else:
                alone += 1
        written = [
            pool.submit(write_finding, fuzzer, *group, findings / str(number))
            for number, group in enumerate(groups.items(), 1)
        ]
        for future in written:
            future.result()
    if alone:
        print(f"{interpreter}: {alone} inputs that fail only after others, in {inputs}")
    for number, (finding, of_it) in enumerate(groups.items(), 1):
        print(f"{number:4} {finding.kind} | {finding.place} ({len(of_it)} inputs)")
    print(f"{interpreter}: {len(groups)} findings, in {findings}", flush=True)
    return len(groups) + alone


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("interpreters", nargs="*", choices=[*INTERPRETERS, []])
    parser.add_argument("--seconds", type=int, default=60, help="of each interpreter")
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 1)
    parser.add_argument("--case", type=Path, help="run only this file")
    args = parser.parse_args()
    interpreters = args.interpreters or INTERPRETERS

    if args.case:
        data = args.case.read_bytes()
        passed = True
        for interpreter in interpreters:
            fuzzer = build(interpreter, args.jobs)
            path = OUT / interpreter / "case"
            path.write_bytes(b"\0" + data if data.startswith(MAGIC) else data)
            finding, log = run_input(fuzzer, path)
            print(log if finding else f"{interpreter}: no finding")
            passed &= finding is None
        return 0 if passed else 1

    seeds = make_seeds(args.jobs)
    found = [fuzz(name, args.seconds, args.jobs, seeds) for name in interpreters]
    return 1 if any(found) else 0


if __name__ == "__main__":
    sys.exit(main())
