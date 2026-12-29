#!/usr/bin/env python3
#
# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
"""Build and measure the WasmGC workloads. See README.md."""

import argparse
import os
import pathlib
import re
import shlex
import shutil
import statistics
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from itertools import repeat
from queue import SimpleQueue
from typing import NamedTuple

HERE = pathlib.Path(__file__).resolve().parent
PROJECTS = pathlib.Path.home() / "projetos"
JWONDER = os.environ.get("JWONDER", PROJECTS / "jwonder/target/release/jwonder")
GLEAM = os.environ.get("GLEAM", "gleam")
GLEAM_STDLIB = os.environ.get("GLEAM_STDLIB", PROJECTS / "gleam-stdlib")
SPYTHON = os.environ.get("SPYTHON", PROJECTS / "spython/target/debug/spython")

# The wasm stack of the runner, which stack_start.c tells apart by its size
STACK_SIZE = 64 << 20
PAGE_SIZE = 4096

# What each workload prints. `none` is the startup of a Java program.
EXPECTED = {
    "java.none": "0",
    "java.parse": "-15030350000",
    "java.words": "-8326311681432681438",
    "java.sort": "2423",
    "java.num": "1533856",
    "java.digest": "4638",
    "gleam.parse": "-1676783333",
    "gleam.words": "48227 693134",
    "gleam.sort": "2387146",
    "gleam.num": "8618437 350 0.5",
    "gleam.queens": "724 2178309",
    "python.parse": "155031",
    "python.words": "48227 693134",
    "python.sort": "2387146",
    "python.num": "833250000.0 78498",
    "python.queens": "352 2178309",
}


def build_java(out):
    classes = out / "classes"
    subprocess.run(["javac", "-d", classes, HERE / "java/W.java"], check=True)
    subprocess.run(
        [JWONDER, classes, "--main", "W", "-o", out / "java.wasm"], check=True
    )


def build_gleam(out):
    project = out / "gleam"
    shutil.rmtree(project, ignore_errors=True)
    shutil.copytree(HERE / "gleam", project)
    (project / "gleam.toml").write_text(
        'name = "workloads"\nversion = "1.0.0"\n\n[dependencies]\n'
        f'gleam_stdlib = {{ path = "{GLEAM_STDLIB}" }}\n\n'
        '[webassembly]\nint = "i64"\n'
    )
    subprocess.run([GLEAM, "build", "--target", "webassembly"], cwd=project, check=True)
    for wasm in (project / "build/dev/webassembly/workloads").glob("*.wasm"):
        shutil.copy(wasm, out / f"gleam.{wasm.name}")


def fake_deno(out):
    """A directory for the PATH, with a deno that copies the module.

    spython runs the module in the deno on the PATH and keeps no copy: the
    module is the argument after the runner, before those of the program."""
    tools = out / "tools"
    tools.mkdir(exist_ok=True)
    fake = tools / "deno"
    fake.write_text(
        "#!/bin/sh\n"
        "while [ $# -gt 0 ]; do\n"
        '  case $1 in */wasi.ts) exec cp "$2" "$KEEP" ;; esac\n'
        "  shift\n"
        "done\n"
        "echo 'the fake deno found no wasi.ts in its arguments' >&2\n"
        "exit 1\n"
    )
    fake.chmod(0o755)
    return tools


def spython_command(tools, source, wasm):
    """The command that compiles source to wasm, and its environment."""
    env = dict(os.environ, PATH=f"{tools}:{os.environ['PATH']}", KEEP=str(wasm))
    return [SPYTHON, "--backend=wasmgc", source], env


def build_python(out):
    tools = fake_deno(out)
    for source in sorted((HERE / "python").glob("*.py")):
        wasm = out / f"python.{source.stem}.wasm"
        command, env = spython_command(tools, source, wasm)
        subprocess.run(command, env=env, check=True)


class Run(NamedTuple):
    """What one run took, in user mode."""

    instructions: float
    cycles: float
    milliseconds: float


def build_stack_start(out: pathlib.Path) -> None:
    """Build the library that moves the start of the wasm stack."""
    command = ["gcc", "-O2", "-Wall", "-Werror", "-shared", "-fPIC"]
    command += ["-o", str(out / "stack_start.so"), str(HERE / "stack_start.c")]
    subprocess.run(command, check=True)


def measure_once(job: tuple[str, int], out: pathlib.Path, name: str) -> Run:
    """Run a workload in a runner, with its stack moved by some bytes."""
    runner, start = job
    lang, workload = name.split(".")
    # a hybrid CPU counts each kind of core apart, and perf scales each count
    # to the whole run, so only the unscaled ones add up
    command = ["perf", "stat", "--no-scale", "-x,"]
    command += ["-e", "instructions:u,cycles:u,task-clock:u"]
    # env puts the library in the runner and not in perf
    command += ["env", f"STACK_START={start}", f"LD_PRELOAD={out / 'stack_start.so'}"]
    # a runner may come with its options, as "runner --gc-heap-size=n"
    command += [*shlex.split(runner), f"--stack-size={STACK_SIZE}"]
    if lang == "java":
        command += [str(out / "java.wasm"), workload]
    else:
        command += [str(out / f"{name}.wasm")]
    run = subprocess.run(
        command,
        check=False,
        capture_output=True,
        text=True,
        env=dict(os.environ, LC_ALL="C"),
    )
    if run.returncode != 0:
        sys.exit(f"{runner} {name}: exit {run.returncode}\n{run.stdout}{run.stderr}")
    if not re.search(r"^stack_start: moved [1-9]", run.stderr, re.MULTILINE):
        sys.exit(f"{runner} {name}: stack_start.so moved no stack\n{run.stderr}")
    output = " ".join(run.stdout.split())
    if output != EXPECTED[name]:
        sys.exit(f"{runner} {name}: printed {output}, not {EXPECTED[name]}")
    instructions = cycles = clock = 0.0
    for line in run.stderr.splitlines():
        fields = line.split(",")
        # A hybrid CPU has a counter for each kind of core, and the one of
        # the cores that did not run the program is "<not counted>".
        if len(fields) > 2 and fields[0][:1].isdigit():
            if "instructions" in fields[2]:
                instructions += float(fields[0])
            elif "cycles" in fields[2]:
                cycles += float(fields[0])
            elif "task-clock" in fields[2]:
                clock = float(fields[0])
    return Run(instructions, cycles, clock)


def pinned_pool(cpus: list[int] | None) -> ThreadPoolExecutor:
    """A pool that does one run at a time on each CPU, or one if cpus is None."""
    if cpus is None:
        return ThreadPoolExecutor(1)
    free: SimpleQueue[int] = SimpleQueue()
    for cpu in cpus:
        free.put(cpu)
    # 0 is the thread that calls, and a process inherits the CPUs of the
    # thread that starts it
    return ThreadPoolExecutor(
        len(cpus), initializer=lambda: os.sched_setaffinity(0, {free.get()})
    )


def measure(
    out: pathlib.Path,
    builds: list[str],
    runs: int,
    starts: int,
    only: str,
    cpus: list[int] | None,
) -> None:
    build_stack_start(out)
    places = range(0, PAGE_SIZE, PAGE_SIZE // starts)
    columns = "{:>9}{:>7}{:>10}{:>8}{:>6}"
    heads = columns.format("G instr", "ms", "M cycles", "worst", "at")
    print(f"{'':14}" + "".join(f"{f'build {i}':>40}" for i in range(len(builds))))
    print(f"{'':14}" + heads * len(builds))
    with pinned_pool(cpus) as pool:
        for name in EXPECTED:
            if only not in name:
                continue
            # the builds take turns, so that what else the machine does
            # falls on all of them
            jobs = [
                (runner, at) for _ in range(runs) for at in places for runner in builds
            ]
            results = list(pool.map(measure_once, jobs, repeat(out), repeat(name)))
            row = f"{name:14}"
            for i in range(len(builds)):
                of_build = results[i :: len(builds)]
                # a point is the least of the runs at one start
                points = [
                    min(run.cycles for run in of_build[k::starts])
                    for k in range(starts)
                ]
                median = statistics.median(points)
                worst = max(points)
                row += columns.format(
                    f"{min(run.instructions for run in of_build) / 1e9:.3f}",
                    f"{min(run.milliseconds for run in of_build):.0f}",
                    f"{median / 1e6:.1f}",
                    f"{100 * (worst / median - 1):+.1f}%",
                    places[points.index(worst)],
                )
            print(row, flush=True)


def cpu_list(text: str) -> list[int]:
    """The CPUs of a list such as 0-3,8, as taskset takes it."""
    cpus = set()
    for part in text.split(","):
        first, _, last = part.partition("-")
        cpus.update(range(int(first), int(last or first) + 1))
    if not cpus or not cpus <= os.sched_getaffinity(0):
        raise argparse.ArgumentTypeError(f"{text} names a CPU that is not there")
    return sorted(cpus)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    build = commands.add_parser("build", help="compile the workloads")
    build.add_argument("out", type=pathlib.Path)
    build.add_argument("langs", nargs="*", metavar="java|gleam|python")
    run = commands.add_parser("measure", help="run them in each runner")
    run.add_argument("out", type=pathlib.Path)
    run.add_argument("runner", nargs="+", help="a runner, and its options")
    run.add_argument("--runs", type=int, default=3)
    run.add_argument(
        "--starts",
        type=int,
        # malloc gives a multiple of 16, so no start is closer to another
        choices=[1 << bit for bit in range(9)],
        default=1,
        help="how many places of a page the wasm stack starts at",
    )
    run.add_argument("--only", default="", help="a part of the names to run")
    run.add_argument(
        "--cpus",
        type=cpu_list,
        help="the CPUs to use, as 0-3,8, with one run at a time on each",
    )
    args = parser.parse_args()
    out = args.out.resolve()
    if args.command == "measure":
        measure(out, args.runner, args.runs, args.starts, args.only, args.cpus)
        return
    out.mkdir(parents=True, exist_ok=True)
    builders = {"java": build_java, "gleam": build_gleam, "python": build_python}
    for lang in args.langs or builders:
        builders[lang](out)


if __name__ == "__main__":
    main()
