#!/usr/bin/env python3
#
# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
"""Tests of the harness itself: a case that fails is never a pass.

They need no runner and no wat2wasm: a script stands for the runtime, and the
cases write their modules in binary.
"""

import os
import pathlib
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

import run

HERE = pathlib.Path(__file__).resolve().parent

# The function that a case calls says what the runtime does, and so does the
# text of a module that it refuses
RUNTIME = f"""#!{sys.executable}
import os, pathlib, sys, time
module = pathlib.Path(sys.argv[-1])
directory = module.parent
if b"late" in module.read_bytes():
    time.sleep(3)
    sys.exit("refused late")
last = ""
while True:
    print("webassembly> ", end="", flush=True)
    command = sys.stdin.readline().strip()
    if command in ("", "__exit__"):
        if last == "stay":
            time.sleep(8)
        if last == "flood":
            print("x" * 200000)
        if last == "slow":
            pathlib.Path(os.environ["CALLED"]).touch()
        break
    last = command
    if command == "end":
        break
    if command == "mute":
        sys.stdin.readline()
        break
    if command == "throw":
        print("Exception: unreachable", flush=True)
        continue
    if command == "slow":
        time.sleep(4)
    if command == "hang":
        pathlib.Path(os.environ["CALLED"]).touch()
        sys.stdin.readline()
        break
    if command.startswith("named"):
        command = "right" if command == r"named\\00\\20\\5c\\c3\\a9" else "wrong"
    if command.startswith("lock"):
        # nothing in the directory can be removed
        directory.chmod(0o500)
    print("0x2:i32" if command.endswith("wrong") else "0x1:i32", flush=True)
"""


MODULE = '(module binary "\\00asm" "\\01\\00\\00\\00")\n'


def case(function: str) -> str:
    return MODULE + f'(assert_return (invoke "{function}") (i32.const 1))\n'


class HarnessTest(unittest.TestCase):
    def setUp(self) -> None:
        self.root = pathlib.Path(tempfile.mkdtemp(prefix="swasm-harness-test-"))
        self.addCleanup(self.remove_root)
        self.suite = self.root / "suite"
        self.core = self.suite / "test/core"
        self.core.mkdir(parents=True)
        self.runtime = self.executable(self.root / "bin/runner", RUNTIME)
        # the harness writes the bytes of a binary module that it refuses
        self.wat2wasm = self.executable(
            self.root / "wabt/wat2wasm", "#!/bin/sh\nexit 1\n"
        )
        self.executable(self.suite / "interpreter/wasm", "#!/bin/sh\nexit 1\n")
        self.temporary = self.root / "tmp"
        self.temporary.mkdir()
        self.called = self.root / "called"
        environment = {
            "TMPDIR": str(self.temporary),
            "CALLED": str(self.called),
            "PATH": f"{self.wat2wasm.parent}:{os.environ['PATH']}",
        }
        patch = mock.patch.dict(os.environ, environment)
        patch.start()
        self.addCleanup(patch.stop)

    def remove_root(self) -> None:
        for directory in self.left():
            directory.chmod(0o700)
        shutil.rmtree(self.root)

    def executable(self, path: pathlib.Path, text: str) -> pathlib.Path:
        path.parent.mkdir(parents=True)
        path.write_text(text)
        path.chmod(0o755)
        return path

    def left(self) -> list[pathlib.Path]:
        return list(self.temporary.iterdir())

    def runtest(self, function: str, *options: str) -> subprocess.Popen[str]:
        return self.runtest_of(case(function), *options)

    def wait_called(self) -> None:
        """Wait for the runtime to get to its call, at most 30 s"""
        limit = time.monotonic() + 30
        while not self.called.exists() and time.monotonic() < limit:
            time.sleep(0.01)

    def runtest_of(self, text: str, *options: str) -> subprocess.Popen[str]:
        path = self.root / "one.wast"
        path.write_text(text)
        return self.start(
            "--wast2wasm",
            str(self.wat2wasm),
            "--interpreter",
            str(self.runtime),
            *options,
            str(path),
        )

    def start(self, *arguments: str) -> subprocess.Popen[str]:
        return subprocess.Popen(
            [sys.executable, str(HERE / "runtest.py"), *arguments],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )

    def execute(self, of: run.Run, jobs: int = 4) -> tuple[int, dict[str, str]]:
        """How many cases of the suite pass, and the logs of those that fail."""
        cases = [
            case
            for case in run.cases_of(
                of, self.runtime, self.suite, self.root / "logs", set()
            )
            if case.path.is_relative_to(self.core)
        ]
        result = run.execute_cases({of.name: cases}, jobs)[of.name]
        failed = {
            str(case.path.relative_to(self.core)): case.log.read_text()
            for case in result.failed
        }
        return result.passed, failed

    def end(self, process: subprocess.Popen[str]) -> tuple[int, str]:
        output, _ = process.communicate(timeout=60)
        return process.returncode, output

    def test_pass(self) -> None:
        status, output = self.end(self.runtest("right"))
        self.assertEqual(status, 0, output)
        self.assertEqual(self.left(), [])

    def test_failure(self) -> None:
        status, output = self.end(self.runtest("wrong"))
        self.assertIn("Result 0 incorrect", output)
        self.assertNotEqual(status, 0, output)
        self.assertEqual(self.left(), [])

    def test_pass_whose_files_stay(self) -> None:
        status, output = self.end(self.runtest("lock"))
        self.assertIn("Failed to remove", output)
        self.assertEqual(status, 104, output)

    def test_failure_whose_files_stay(self) -> None:
        status, output = self.end(self.runtest("lock_wrong"))
        self.assertIn("Result 0 incorrect", output)
        self.assertIn("Failed to remove", output)
        self.assertNotIn(status, (0, 104), output)

    def test_interrupted(self) -> None:
        process = self.runtest("hang")
        self.wait_called()
        process.send_signal(signal.SIGINT)
        status, output = self.end(process)
        self.assertTrue(self.called.exists(), output)
        self.assertNotEqual(status, 0, output)
        self.assertEqual(self.left(), [])

    def test_no_cleanup(self) -> None:
        status, output = self.end(self.runtest("right", "--no_cleanup"))
        self.assertEqual(status, 0, output)
        self.assertEqual(len(self.left()), 1, output)
        self.assertTrue(list(self.left()[0].glob("one_*.wasm")), output)

    def test_wrong_option_leaves_nothing(self) -> None:
        status, output = self.end(self.start("--no-such-option"))
        self.assertNotEqual(status, 0, output)
        self.assertEqual(self.left(), [])

    def test_multi_module_in_parallel_leaves_nothing(self) -> None:
        for name in ("one", "two"):
            (self.core / f"{name}.wast").write_text(case("right"))
        result = self.execute(run.Run("classic", multi_module=True))
        self.assertEqual(result, (2, {}))
        self.assertEqual(self.left(), [])

    def test_cases_of_one_name_in_parallel(self) -> None:
        (self.core / "gc").mkdir()
        (self.core / "one.wast").write_text(case("wrong"))
        (self.core / "gc" / "one.wast").write_text(case("right"))
        passed, failed = self.execute(run.Run("classic", "gc", gc=True))
        self.assertEqual(passed, 1)
        self.assertEqual(list(failed), ["one.wast"])
        self.assertIn("Result 0 incorrect", failed["one.wast"])

    def test_invoke_alone(self) -> None:
        status, output = self.end(self.runtest_of(MODULE + '(invoke "right")'))
        self.assertEqual(status, 0, output)

    def test_invoke_alone_that_throws(self) -> None:
        status, output = self.end(self.runtest_of(MODULE + '(invoke "throw")'))
        self.assertIn("'throw' raised 'Exception: unreachable'", output)
        self.assertIn(status, (101, 102), output)

    def test_name_with_any_character(self) -> None:
        for name in (r"named\00 \\é", r"named\u{0}\20\5c\c3\a9"):
            with self.subTest(name=name):
                status, output = self.end(self.runtest(name))
                self.assertEqual(status, 0, output)

    def test_no_answer(self) -> None:
        for form in ('(invoke "%s")', '(assert_return (invoke "%s"))'):
            for function, reason in (
                ("end", "the runtime ended before it answered 'end'"),
                ("mute", "the runtime did not answer 'mute' in 1 s"),
            ):
                with self.subTest(form=form, function=function):
                    text = MODULE + form % function
                    status, output = self.end(
                        self.runtest_of(text, "--test-timeout", "1")
                    )
                    self.assertIn(reason, output)
                    self.assertIn(status, (101, 102), output)

    def test_named_form_that_is_not_read(self) -> None:
        for form in (
            '(invoke $M "right")',
            '(assert_exhaustion (invoke $M "right") "call stack exhausted")',
            '(assert_exception (invoke $M "right"))',
            '(assert_other (invoke $M "right"))',
        ):
            with self.subTest(form=form):
                status, output = self.end(self.runtest_of(MODULE + form))
                self.assertIn("unparsed", output)
                self.assertIn(status, (101, 102), output)

    def test_runtime_that_does_not_exit(self) -> None:
        status, output = self.end(self.runtest("stay", "--exit-timeout", "1"))
        self.assertIn("did not exit in 1 s", output)
        self.assertEqual(status, 103, output)

    def test_output_after_the_answer(self) -> None:
        for option in ((), ("--no-pty",)):
            with self.subTest(option=option):
                status, output = self.end(self.runtest("flood", *option))
                self.assertNotIn("did not exit", output)
                self.assertEqual(status, 0, output)

    def test_module_refused_late(self) -> None:
        status, output = self.end(
            self.runtest_of('(assert_malformed (module binary "late") "refused late")')
        )
        self.assertEqual(status, 0, output)

    def test_case_past_its_time_in_parallel(self) -> None:
        for name, function in (("a", "right"), ("b", "wrong"), ("c", "slow")):
            (self.core / f"{name}.wast").write_text(case(function))
        with mock.patch.object(run, "CASE_TIMEOUT", 2):
            passed, failed = self.execute(run.Run("classic"), jobs=1)
        self.assertEqual(passed, 1)
        self.assertEqual(sorted(failed), ["b.wast", "c.wast"])
        self.assertIn("Result 0 incorrect", failed["b.wast"])
        self.assertIn("it did not end in 2 s", failed["c.wast"])
        self.assertTrue(self.called.exists())
        self.assertEqual(self.left(), [])


def main() -> int:
    # A shell gives a command in the background a SIGINT that is ignored, which
    # the programs started here would take on
    signal.signal(signal.SIGINT, signal.default_int_handler)
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(HarnessTest)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    failed = len(result.failures) + len(result.errors)
    # check.py reads this line
    print(f"{result.testsRun - failed} tests passed, {failed} tests failed")
    return 0 if result.wasSuccessful() and result.testsRun else 1


if __name__ == "__main__":
    sys.exit(main())
