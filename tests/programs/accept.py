#!/usr/bin/env python3
#
# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
"""Run the test programs of jwonder, spython and sgleam. See README.md."""

import argparse
import concurrent.futures
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys

from run import HERE, PROJECTS, fake_deno, spython_command

ROOT = HERE.parents[1]
JWONDER_E2E = pathlib.Path(
    os.environ.get("JWONDER_E2E", PROJECTS / "jwonder/target/e2e")
)
SPYTHON_PROBES = pathlib.Path(
    os.environ.get("SPYTHON_PROBES", PROJECTS / "spython/compiler/tests/probes")
)
SGLEAM_REPO = pathlib.Path(os.environ.get("SGLEAM_REPO", PROJECTS / "sgleam"))
SGLEAM_BRANCH = os.environ.get("SGLEAM_BRANCH", "main")

WASMTIME = ["wasmtime", "run", "-C", "collector=drc", "-O", "opt-level=0", "-W"]
WASMTIME += ["gc,function-references,tail-call,exceptions,max-wasm-stack=8388608"]

RUNNER_OPTIONS = {
    # the locale that jwonder's tests give to V8
    # the GC heap grows on demand, up to 1 GB
    "jwonder": ["--stack-size=67108864"]
    + ["--env=LC_ALL=C.UTF-8", "--env=LANG=C.UTF-8"],
    "spython": ["--stack-size=67108864"],
    "sgleam": ["--stack-size=16777216"],
}

# "crate" is the fast one in the library that the crate links
INTERPRETERS = ["classic", "fast", "crate"]

TIMEOUT = "timeout"

# the snapshots of sgleam's cli/build.rs that run a program: the name, the command,
# and the files
SGLEAM_TESTS = [
    ("run_file", ["run", "-d", "none"], "inputs/*.gleam"),
    ("run_tests", ["test", "-d", "none", "--no-coverage"], "inputs/check*.gleam"),
    ("run_images", ["run", "-d", "none"], "images/*.gleam"),
]

# what the host of sgleam prints when a stack overflow ends the program
SGLEAM_OVERFLOW = re.compile(r"Stack overflow\n(  at .*\n)*(  \.\.\.\n)?\Z")

# what wasmtime prints when a trap ends the program, and its exit code, the one
# of a process that SIGABRT ended
WASMTIME_TRAP = re.compile(
    r"Error: failed to run main module .*wasm trap: ([^\n]*)\n+\Z", re.DOTALL
)
WASMTIME_TRAP_STATUS = 134


def execute(command, **options):
    """The exit code, stdout and stderr of a command."""
    try:
        run = subprocess.run(
            command,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            timeout=300,
            check=False,
            **options,
        )
    except subprocess.TimeoutExpired:
        return TIMEOUT, "", ""
    # latin-1 keeps every byte
    return run.returncode, run.stdout.decode("latin-1"), run.stderr.decode("latin-1")


def case(name, module, args, status, stdout, stderr=None):
    return {
        "name": name,
        "module": module,
        "args": args,
        "status": status,
        "stdout": stdout,
        "stderr": stderr,
    }


def jwonder_args(run, stdout):
    """The command line of a run that jwonder's tests/e2e.rs names .argsN."""
    program, with_args, number = run.partition(".args")
    if not with_args:
        return [program]
    if program == "Exit":
        # the program exits with the length of its argument
        return [program, "x" * int(number)] if number != "0" else [program]
    if program == "Arguments":
        # the two runs take their numbers in any order, and the program first
        # prints how many arguments it has
        args = ["one", "", "dois", "três", "日本", "🎉", "a b"]
        return [program] if stdout.startswith("0") else [program, *args]
    sys.exit(f"jwonder: the arguments of {run} are not known")


def build_jwonder(out, _pool):
    """jwonder's own tests leave the module and what V8 printed."""
    shutil.copy(JWONDER_E2E / "All.wasm", out)
    cases = []
    for path in sorted((JWONDER_E2E / "sweep/All").glob("*.status")):
        name = path.stem
        status = int(path.read_text().split()[0])
        stdout = path.with_suffix(".out").read_bytes().decode("latin-1")
        cases.append(case(name, "All.wasm", jwonder_args(name, stdout), status, stdout))
    return cases, 0


def collect(jobs):
    cases = [job.result() for job in jobs]
    return [c for c in cases if c], cases.count(None)


def as_runner(status, stdout, stderr):
    """A run of wasmtime, with a trap reported as the runner does."""
    trap = WASMTIME_TRAP.search(stderr)
    if status == WASMTIME_TRAP_STATUS and trap:
        return 1, stdout, f"{stderr[: trap.start()]}Exception: {trap[1]}\n"
    return status, stdout, stderr


def build_spython(out, pool):
    """The reference is wasmtime."""
    tools = fake_deno(out)

    def build(source):
        wasm = out / f"{source.stem}.wasm"
        command, env = spython_command(tools, source, wasm)
        execute(command, env=env)
        if not wasm.exists():
            return None
        reference = as_runner(*execute([*WASMTIME, wasm], cwd=out))
        return case(source.stem, wasm.name, [], *reference)

    sources = sorted(SPYTHON_PROBES.glob("*.py"))
    return collect([pool.submit(build, source) for source in sources])


def read_snapshot(path):
    """What is after the header of a snapshot, as execute gives the output."""
    return path.read_bytes().decode("latin-1").split("\n---\n", 1)[1]


def is_snapshot(snapshot, expected, status, stdout, stderr):
    """If sgleam did what the snapshot says, which has no line ends at its end."""
    expected = expected.rstrip("\n")
    if snapshot == "run_images":
        return status == 0 and expected == stdout.rstrip("\n")
    start = f"STDOUT\n{stdout}"
    end = f"STDERR\n{stderr}"
    if status != 0:
        end += f"EXIT CODE\n{status}\n"
    end = end.rstrip("\n")
    if snapshot == "run_tests":
        # the coverage comes after what the program prints
        return expected.startswith(start) and expected[len(start) :].endswith(end)
    return expected == start + end


def build_sgleam(out, pool):
    """The reference is the snapshots of sgleam, which runs the module in a swasm of
    its own."""
    repo = out / "repo"
    repo.mkdir()
    archive = subprocess.run(
        ["git", "-C", SGLEAM_REPO, "archive", SGLEAM_BRANCH],
        stdout=subprocess.PIPE,
        check=True,
    )
    # -m: cargo would take a file older than the last build as unchanged
    subprocess.run(["tar", "xm", "-C", repo], input=archive.stdout, check=True)
    patch = HERE / "sgleam_keep_wasm.patch"
    subprocess.run(["patch", "-p1", "-d", repo, "-i", patch], check=True)
    # outside of out, which each build empties
    target = out.parent / "sgleam-target"
    subprocess.run(
        ["cargo", "build", "--release", "-j4", "--target-dir", target],
        cwd=repo,
        # the release profile of sgleam has LTO, which is slow to link
        env=dict(
            os.environ,
            CARGO_PROFILE_RELEASE_LTO="off",
            CARGO_PROFILE_RELEASE_CODEGEN_UNITS="16",
        ),
        check=True,
    )

    tests = repo / "cli/tests"

    def build(snapshot, command, source):
        name = f"{snapshot}.{source.stem}"
        wasm = out / f"{name}.wasm"
        status, stdout, stderr = execute(
            [target / "release/sgleam", *command, source.name],
            cwd=source.parent,
            # the clock that the snapshots are made with
            env=dict(os.environ, KEEP_WASM=str(wasm), SGLEAM_STEPPED_CLOCK="1"),
        )
        if not wasm.exists():
            return None
        path = tests / f"snapshots/integration__{snapshot}@{source.name}.snap"
        if not is_snapshot(snapshot, read_snapshot(path), status, stdout, stderr):
            sys.exit(f"sgleam: {name} does not print its snapshot")
        # sgleam's stderr has the warnings of the compiler
        result = case(name, wasm.name, [], status, stdout)
        report = SGLEAM_OVERFLOW.search(stdout)
        if status == 1 and report:
            # the runner writes its own
            result["stdout"] = stdout[: report.start()]
            result["stderr"] = "Exception: wasm operand stack overflow\n"
        return result

    return collect(
        [
            pool.submit(build, snapshot, command, source)
            for snapshot, command, sources in SGLEAM_TESTS
            for source in sorted(tests.glob(sources))
        ]
    )


BUILDERS = {"jwonder": build_jwonder, "spython": build_spython, "sgleam": build_sgleam}


def cases_directory(out, project):
    # build empties it, so it doesn't have the name of a repository
    return out / f"{project}-cases"


def build(out, projects, pool):
    for project in projects:
        directory = cases_directory(out, project)
        shutil.rmtree(directory, ignore_errors=True)
        directory.mkdir(parents=True)
        cases, refused = BUILDERS[project](directory, pool)
        if not cases:
            sys.exit(f"{project}: no program compiled")
        for c in cases:
            if c["status"] == TIMEOUT:
                sys.exit(f"{project}: the reference of {c['name']} timed out")
        (directory / "cases.json").write_text(json.dumps(cases, indent=1))
        print(f"{project}: {len(cases)} programs, {refused} not compiled", flush=True)


def build_runner(out, interpreter, test_gc):
    stress = test_gc is not None
    directory = out / (f"{interpreter}-test-gc-{test_gc}" if stress else interpreter)
    # the native library of wasm_try takes these symbols from the runner
    link = "-rdynamic -Wl,--undefined=wasm_runtime_call_func_ref"
    options = ["GC=1", "EXCE_HANDLING=1", "MULTI_MEMORY=1", "TAIL_CALL=1"]
    options += ["SIMD=0", f"FAST_INTERP={int(interpreter == 'fast')}"]
    options = [f"SWASM_BUILD_{option}" for option in options]
    if interpreter == "crate":
        command = [sys.executable, ROOT / "tests/crate_library.py"]
        status, stdout, stderr = execute(command)
        if status != 0:
            sys.exit(f"the build of the crate failed\n{stderr}")
        options = [f"SWASM_LIBRARY={stdout.strip()}"]
    configure = ["cmake", "-S", ROOT / "tests/runner", "-B", directory]
    configure += ["-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_EXE_LINKER_FLAGS={link}"]
    configure += [f"-D{option}" for option in options]
    if stress:
        configure += ["-DSWASM_TEST_GC=1", f"-DSWASM_TEST_GC_INTERVAL={test_gc}"]
    for command in configure, ["cmake", "--build", directory, "-j4"]:
        status, stdout, stderr = execute(command)
        if status != 0:
            sys.exit(f"{interpreter}: the build of the runner failed\n{stdout}{stderr}")
    return directory / "runner"


def build_wasm_try(out):
    library = out / "libwasm_try.so"
    command = ["cc", "-shared", "-fPIC", "-O2", f"-I{ROOT / 'c/include'}"]
    subprocess.run([*command, HERE / "wasm_try.c", "-o", library], check=True)
    return library


def difference(expected, status, stdout, stderr):
    """None if the run did what the reference did."""
    if status != expected["status"]:
        # the runner reports a module that it refuses on stdout, and a trap on stderr
        last = " ".join(text.strip().rpartition("\n")[2] for text in (stdout, stderr))
        return f"exit {status}, not {expected['status']}: {last[:200]}"
    if stdout != expected["stdout"]:
        return "stdout differs"
    if expected["stderr"] is not None and stderr != expected["stderr"]:
        return "stderr differs"
    return None


def run(out, projects, interpreters, options, test_gc, pool):
    library = build_wasm_try(out)
    failed = False
    for interpreter in interpreters:
        runner = build_runner(out, interpreter, test_gc)
        for project in projects:
            if interpreter == "crate" and project == "jwonder":
                print("crate jwonder: not run, the crate has no multi-memory")
                continue
            directory = cases_directory(out, project)
            command = [runner, *RUNNER_OPTIONS[project], *options]
            if project == "sgleam":
                command += [f"--native-lib={library}"]
            cases = json.loads((directory / "cases.json").read_text())

            def run_case(c, command=command, directory=directory):
                # only wasm_try.c reads the variable, and the runner gives none of its
                # environment to the program
                env = dict(os.environ, SGLEAM_CALLS=f"{c['module']}.calls")
                return execute(
                    [*command, c["module"], *c["args"]], cwd=directory, env=env
                )

            results = pool.map(run_case, cases)
            passed = 0
            for expected, result in zip(cases, results):
                problem = difference(expected, *result)
                passed += problem is None
                if problem:
                    print(f"  {expected['name']}: {problem}", flush=True)
            print(f"{interpreter} {project}: {passed}/{len(cases)}", flush=True)
            failed |= passed < len(cases)
    sys.exit(failed)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=["build", "run"])
    parser.add_argument("out", type=pathlib.Path)
    parser.add_argument("projects", nargs="*", metavar="|".join(BUILDERS))
    parser.add_argument("-j", "--jobs", type=int, default=3)
    parser.add_argument("--interpreter", choices=INTERPRETERS, action="append")
    parser.add_argument(
        "--option", action="append", default=[], help="one more option of the runner"
    )
    parser.add_argument(
        "--test-gc",
        type=int,
        metavar="N",
        help="build the runner with SWASM_TEST_GC, collecting on every N-th allocation",
    )
    args = parser.parse_args()
    if args.test_gc is not None and args.test_gc < 1:
        parser.error("--test-gc needs N >= 1")
    unknown = set(args.projects) - set(BUILDERS)
    if unknown:
        parser.error(f"unknown project: {', '.join(sorted(unknown))}")
    out = args.out.resolve()
    projects = args.projects or list(BUILDERS)
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        if args.command == "build":
            build(out, projects, pool)
        else:
            interpreters = args.interpreter or INTERPRETERS
            if args.test_gc is not None or args.option:
                if args.interpreter and "crate" in args.interpreter:
                    parser.error("crate runs the library as it ships")
                interpreters = [i for i in interpreters if i != "crate"]
            run(out, projects, interpreters, args.option, args.test_gc, pool)


if __name__ == "__main__":
    main()
