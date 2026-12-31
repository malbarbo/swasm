#!/usr/bin/env python3
# Changed by the authors of swasm from runtest.py of the project wac,
# https://github.com/kanaka/wac, Copyright (C) Joel Martin.
# SPDX-License-Identifier: MPL-2.0

import argparse
import array
import atexit
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import traceback
from select import select
from subprocess import PIPE, STDOUT, Popen
from typing import IO

# to save the register module with self-define name
temp_file_repo = []

# to save the mapping of module files by name
temp_module_table = {}

# Every temporary file this run makes lives here.  A module a (register "name")
# names is copied under that very name -- it is how the runtime finds it on the
# --module-path -- so two test files registering the same name would write over
# each other in a directory they shared, and the suite runs its files at the
# same time.
run_temp_dir = ""


def log(data, end="\n"):
    print(data, end=end)
    sys.stdout.flush()


def create_tmp_file(prefix: str, suffix: str) -> str:
    return tempfile.NamedTemporaryFile(
        prefix=prefix, suffix=suffix, dir=run_temp_dir, delete=False
    ).name


# TODO: do we need to support '\n' too
sep = "\r\n"


class CaseFailure(Exception):
    """The runtime, or a form of the case, is not what the harness expects"""


def sanitizer_exit_status() -> int | None:
    """The status that a sanitizer ends a program with, when the caller sets
    one with exitcode= in ASAN_OPTIONS or UBSAN_OPTIONS"""
    for name in ("ASAN_OPTIONS", "UBSAN_OPTIONS"):
        m = re.search(r"\bexitcode=(\d+)", os.environ.get(name, ""))
        if m:
            return int(m.group(1))
    return None


SANITIZER_STATUS = sanitizer_exit_status()

# What went wrong in the runtimes that ended, which the answers that the case
# compares do not show: a crash, or an error of a sanitizer, such as a leak
runtime_failures = []

# The runners not cleaned up yet
live_runners = set()


class Runner:
    def __init__(self, args, no_pty, exit_timeout):
        self.no_pty = no_pty
        self.exit_timeout = exit_timeout
        # whether it closed its output
        self.ended = False
        self.args = args

        # Cleanup child process on exit
        atexit.register(self.cleanup)
        live_runners.add(self)

        self.process = None
        env = os.environ
        env["TERM"] = "dumb"
        env["INPUTRC"] = "/dev/null"
        env["PERL_RL"] = "false"
        if no_pty:
            self.process = Popen(
                args, bufsize=0, stdin=PIPE, stdout=PIPE, stderr=STDOUT, env=env
            )
            # with PIPE both are there
            assert self.process.stdin and self.process.stdout
            self.stdin: IO[bytes] = self.process.stdin
            self.stdout: IO[bytes] = self.process.stdout
        else:
            import fcntl

            # Pseudo-TTY and terminal manipulation
            import pty
            import termios

            # Use tty to setup an interactive environment
            master, slave = pty.openpty()

            # Set terminal size large so that readline will not send
            # ANSI/VT escape codes when the lines are long.
            buf = array.array("h", [100, 200, 0, 0])
            fcntl.ioctl(master, termios.TIOCSWINSZ, buf, True)

            self.process = Popen(
                args,
                bufsize=0,
                stdin=slave,
                stdout=slave,
                stderr=STDOUT,
                start_new_session=True,
                env=env,
            )
            # Now close slave so that we will get an exception from
            # read when the child exits early
            # http://stackoverflow.com/questions/11165521
            os.close(slave)
            self.stdin = os.fdopen(master, "r+b", 0)
            self.stdout = self.stdin

        self.buf = ""

    def _read_stdout(self, size=1) -> tuple[bool, bytes | None]:
        [outs, _, _] = select([self.stdout], [], [], 1)
        if self.stdout not in outs:
            return False, None
        try:
            data = self.stdout.read(size)
        except ValueError:
            return True, None
        except OSError:
            return True, None
        return True, data

    def read_to_prompt(self, prompts, timeout):
        wait_until = time.time() + timeout
        while time.time() < wait_until:
            has_value, read_byte = self._read_stdout()
            if not has_value:
                continue
            if not read_byte:
                # EOF on macOS ends up here.
                self.ended = True
                log("the runtime ended its output")
                return None
            read_byte = read_byte.decode("utf-8")

            if self.no_pty:
                self.buf += read_byte.replace("\n", "\r\n")
            else:
                self.buf += read_byte
            self.buf = self.buf.replace("\r\r", "\r")

            # filter the prompts
            for prompt in prompts:
                pattern = re.compile(prompt)
                match = pattern.search(self.buf)
                if match:
                    end = match.end()
                    buf = self.buf[0 : end - len(prompt)]
                    self.buf = self.buf[end:]
                    return buf

        log("left read_to_prompt() because of timeout")
        return None

    def writeline(self, str):
        self.stdin.write(bytes(str + "\n", "utf-8"))

    def _read_to_end(self, timeout):
        """Read what is left until the process closes its output, as one that
        prints more than the buffer of the terminal holds would never exit"""
        wait_until = time.time() + timeout
        rest = bytearray()
        while time.time() < wait_until:
            has_value, data = self._read_stdout(65536)
            if not has_value:
                continue
            if not data:
                break
            rest += data
        self.buf += rest.decode("utf-8", "replace")

    def _check_exit(self, status, killed):
        if killed:
            problem = f"did not exit in {self.exit_timeout} s"
        elif status < 0:
            problem = f"ended by signal {-status}"
        elif status == SANITIZER_STATUS:
            problem = "ended with an error of a sanitizer"
        else:
            return
        problem = "'{}' {}".format(" ".join(self.args), problem)
        runtime_failures.append(problem)
        log(f"{problem}:\n{self.buf}")

    def cleanup(self):
        atexit.unregister(self.cleanup)
        live_runners.discard(self)

        if self.process:
            try:
                self.writeline("__exit__")
            except OSError:
                pass
            wait_until = time.time() + self.exit_timeout
            self._read_to_end(self.exit_timeout)
            # A build with coverage writes its data as it exits, so a kill
            # before the end loses what the case ran
            killed = False
            try:
                self.process.wait(timeout=max(1, wait_until - time.time()))
            except subprocess.TimeoutExpired:
                log(f"the runtime did not exit in {self.exit_timeout} s, killed")
                self.process.kill()
                self.process.wait()
                killed = True
            self._check_exit(self.process.returncode, killed)
            self.process = None
            self.stdin.close()
            if self.stdin != self.stdout:
                self.stdout.close()


def assert_prompt(runner, prompts, timeout, is_need_execute_result):
    # Wait for the initial prompt
    header = runner.read_to_prompt(prompts, timeout=timeout)
    if not header and is_need_execute_result:
        log(
            " ---------- will terminate cause the case needs result while there is none inside of buf. ----------"
        )
        raise CaseFailure("get nothing from Runner")
    if header is not None:
        if header:
            log(f"Started with:\n{header}")
    else:
        log(f"Did not one of following prompt(s): {prompts!r}")
        log(f"    Got      : {runner.buf!r}")
        raise CaseFailure("Did not one of following prompt(s)")


### WebAssembly specific

parser = argparse.ArgumentParser(
    description="Run a test file against a WebAssembly interpreter"
)
parser.add_argument(
    "--wast2wasm",
    type=str,
    default=os.environ.get("WAST2WASM", "wast2wasm"),
    help="Path to wast2wasm program",
)
parser.add_argument(
    "--wabt",
    action="store_true",
    help="--wast2wasm is wabt's wat2wasm even with --gc, whose suite is "
    "otherwise read with the reference interpreter",
)
parser.add_argument(
    "--interpreter",
    type=str,
    default=os.environ.get("RUNNER", "runner"),
    help="Path to WebAssembly interpreter",
)

parser.add_argument(
    "--no_cleanup", action="store_true", help="Keep temporary *.wasm files"
)

parser.add_argument(
    "--start-timeout", default=30, type=int, help="default timeout for initial prompt"
)
parser.add_argument(
    "--start-fail-timeout",
    type=int,
    help="default timeout for initial prompt (when expected to fail): the "
    "one of --start-timeout",
)
parser.add_argument(
    "--test-timeout",
    default=20,
    type=int,
    help="default timeout for each individual test action",
)
parser.add_argument(
    "--exit-timeout",
    default=10,
    type=int,
    help="how long a runtime may take to exit after its last command",
)
parser.add_argument(
    "--no-pty", action="store_true", help="Use direct pipes instead of pseudo-tty"
)

parser.add_argument(
    "test_file", type=pathlib.Path, help="a WebAssembly *.wast test file"
)

parser.add_argument("--simd", default=False, action="store_true", help="Enable SIMD")

parser.add_argument(
    "--eh", default=False, action="store_true", help="Enable Exception Handling"
)

parser.add_argument(
    "--multi-module", default=False, action="store_true", help="Enable Multi-thread"
)

parser.add_argument(
    "--multi-thread", default=False, action="store_true", help="Enable Multi-thread"
)

parser.add_argument("--gc", default=False, action="store_true", help="Test with GC")

parser.add_argument(
    "--extended-const",
    action="store_true",
    help="Enable extended const expression feature",
)

parser.add_argument(
    "--memory64", default=False, action="store_true", help="Test with Memory64"
)

parser.add_argument(
    "--multi-memory",
    default=False,
    action="store_true",
    help="Test with multi-memory(with multi-module auto enabled)",
)

parser.add_argument(
    "--verbose", default=False, action="store_true", help="show more logs"
)

# regex patterns of tests to skip
C_SKIP_TESTS = ()
PY_SKIP_TESTS = (
    # conversions.wast
    "18446742974197923840.0",
    "18446744073709549568.0",
    "9223372036854775808",
    "reinterpret_f.*nan",
    # endianness
    ".const 0x1.fff",
)


def read_forms(string):
    forms = []
    form = ""
    depth = 0
    line = 0
    pos = 0
    while pos < len(string):
        # Keep track of line number
        if string[pos] == "\n":
            line += 1

        # A comment at the top level is a form of its own, or nothing if it
        # is a block one; inside a form it is copied as it stands, so a quote
        # or a parenthesis in it is not read
        if string[pos : pos + 2] in (";;", "(;"):
            if string[pos] == ";":
                end = string.find("\n", pos)
                if end == -1:
                    end = len(string)
            else:
                # a block comment ends at the ";)" of its own "(;"
                end, nesting = pos + 2, 1
                while nesting > 0:
                    if end >= len(string):
                        raise CaseFailure(
                            f"mismatch multiline comment on line {line}: "
                            f"'{string[pos : pos + 80]}'"
                        )
                    if string[end : end + 2] == "(;":
                        nesting += 1
                        end += 2
                    elif string[end : end + 2] == ";)":
                        nesting -= 1
                        end += 2
                    else:
                        end += 1
            text = string[pos:end]
            line += text.count("\n")
            if depth > 0:
                form += text
            elif string[pos] == ";":
                forms.append(text)
            pos = end
            continue

        # Ignore whitespace between top-level forms
        if depth == 0 and string[pos] in (" ", "\n", "\t"):
            pos += 1
            continue

        # A string inside a form is copied whole: a quoted module may hold
        # unbalanced parentheses
        if depth > 0 and string[pos] == '"':
            end = pos + 1
            while end < len(string) and string[end] != '"':
                end += 2 if string[end] == "\\" else 1
            if end >= len(string):
                raise CaseFailure(
                    f"unterminated string on line {line}: '{string[pos : pos + 80]}'"
                )
            line += string.count("\n", pos, end)
            form += string[pos : end + 1]
            pos = end + 1
            continue

        # Read a top-level form
        if string[pos] == "(":
            depth += 1
        if string[pos] == ")":
            depth -= 1
        if depth == 0 and not form:
            raise CaseFailure(f"garbage on line {line}: '{string[pos : pos + 80]}'")
        form += string[pos]
        if depth == 0 and form:
            forms.append(form)
            form = ""
        pos += 1
    # a form still open here would be lost, and with it the rest of the file
    if form:
        raise CaseFailure(f"unclosed form at the end: '{form[:80]}'")
    return forms


def get_module_exp_from_assert(string):
    depth = 0
    pos = 0
    module = ""
    start_record = False
    result = []
    while pos < len(string):
        # record from the " (module "
        if string[pos : pos + 7] == "(module":
            start_record = True
        if start_record:
            if string[pos] == "(":
                depth += 1
            if string[pos] == ")":
                depth -= 1
            module += string[pos]
            # if we get all (module ) .
            if depth == 0 and module:
                result.append(module)
                start_record = False
        # get expected exception
        if string[pos] == '"':
            end = string.find('"', pos + 1)
            if end != -1:
                end_rel = string.find('"', end + 1)
                if end_rel == -1:
                    result.append(string[pos + 1 : end])
        pos += 1
    return result


def string_to_unsigned(number_in_string, lane_type):
    if not lane_type in ["i8x16", "i16x8", "i32x4", "i64x2"]:
        raise CaseFailure(
            f"invalid value {number_in_string} and type {type} and lane_type {lane_type}"
        )

    number = (
        int(number_in_string, 16) if "0x" in number_in_string else int(number_in_string)
    )

    if "i8x16" == lane_type:
        if number < 0:
            packed = struct.pack("b", number)
            number = struct.unpack("B", packed)[0]
    elif "i16x8" == lane_type:
        if number < 0:
            packed = struct.pack("h", number)
            number = struct.unpack("H", packed)[0]
    elif "i32x4" == lane_type:
        if number < 0:
            packed = struct.pack("i", number)
            number = struct.unpack("I", packed)[0]
    else:  # "i64x2" == lane_type:
        if number < 0:
            packed = struct.pack("q", number)
            number = struct.unpack("Q", packed)[0]

    return number


# how a v128 is cut into lanes, and which of those lanes are floating point
LANE_INFO = {
    "i8x16": (16, "B"),
    "i16x8": (8, "H"),
    "i32x4": (4, "I"),
    "i64x2": (2, "Q"),
    "f32x4": (4, "I"),
    "f64x2": (2, "Q"),
}
FLOAT_LANE_TYPE = {"f32x4": "f32", "f64x2": "f64"}


def cast_v128_to_i64x2(numbers, type, lane_type):
    """The two 64 bit words a v128 constant is made of, and the lanes it was
    written as.  Lanes are kept one by one, as the bits they stand for, rather
    than as the pair of words: a NaN lane written with a payload keeps it, and
    a lane the assertion spells `nan:canonical` keeps the question it is
    asking."""
    numbers = [n.replace("_", "") for n in numbers]

    if lane_type not in LANE_INFO:
        raise CaseFailure(
            f"invalid value {numbers} and type {type} and lane_type {lane_type}"
        )

    count, lane_fmt = LANE_INFO[lane_type]
    assert count == len(numbers), f"{numbers} should like {lane_type}"

    if lane_type in FLOAT_LANE_TYPE:
        float_type = FLOAT_LANE_TYPE[lane_type]
        lanes = [float_lane_bits(n, float_type) for n in numbers]
        lane_text = [
            n if is_nan_text(n) else f"{bits:#x}" for n, bits in zip(numbers, lanes)
        ]
    else:
        lanes = [string_to_unsigned(n, lane_type) for n in numbers]
        lane_text = [f"{bits:#x}" for bits in lanes]

    packed = struct.pack(f"{count}{lane_fmt}", *lanes)
    unpacked = struct.unpack("Q Q", packed)
    return unpacked, "[{}]:{}:v128".format(" ".join(lane_text), lane_type)


# the payload of the one NaN the spec calls canonical: the quiet bit, and
# nothing else
CANONICAL_NAN_PAYLOAD = {"f32": 0x400000, "f64": 0x8000000000000}


def is_nan_text(v):
    """A NaN as either side spells it: `nan`, `-nan`, `nan:canonical`,
    `nan:arithmetic`, `nan:0x200000`."""
    return v.lstrip("+-").startswith("nan")


def nan_payload(text):
    """The payload the runtime printed beside a NaN, and whether it was
    negative; (None, _) when it printed only that the value was a NaN."""
    m = re.match(r"^([+-]?)nan:(0x[0-9a-fA-F]+|[0-9]+)$", text)
    if not m:
        return None, text.startswith("-")
    return int(m.group(2), 0), m.group(1) == "-"


def nan_comparison(out_val, expected_val, type):
    """`nan:canonical` is the NaN whose payload is nothing but the quiet bit,
    and `nan:arithmetic` is any NaN with that bit set -- which is all an
    arithmetic instruction promises.  Neither says anything about the sign.  A
    payload written out, on the other hand, is a constant like any other and
    has to be matched exactly, sign included."""
    quiet_bit = CANONICAL_NAN_PAYLOAD[type]
    kind = expected_val.split(":", 1)[1] if ":" in expected_val else None
    if kind is None:
        # a bare `nan` asks for nothing beyond being one
        return True

    payload, negative = nan_payload(out_val)
    if payload is None:
        # the runtime said only that it was a NaN, so there is nothing here to
        # tell a canonical one from the rest
        return False
    if kind == "canonical":
        return payload == quiet_bit
    if kind == "arithmetic":
        return payload & quiet_bit != 0

    expected_payload, expected_negative = nan_payload(expected_val)
    return payload == expected_payload and negative == expected_negative


# what a floating point number is made of, for reading a NaN out of a lane
FLOAT_MASKS = {
    "f32": (0x80000000, 0x7F800000, 0x007FFFFF),
    "f64": (0x8000000000000000, 0x7FF0000000000000, 0x000FFFFFFFFFFFFF),
}


def float_lane_bits(text, float_type):
    """The bits a float lane of a v128 constant stands for.  A NaN is built
    from its parts rather than parsed as a number, because the payload is
    exactly what a NaN assertion is about and float() throws it away."""
    text = re.sub(r"nan\((ind|snan)\)", "nan", text)
    sign_mask, exp_mask, sig_mask = FLOAT_MASKS[float_type]
    if is_nan_text(text):
        payload, negative = nan_payload(text)
        if payload is None:
            # `nan`, `nan:canonical`, `nan:arithmetic`: the quiet one stands
            # for all of them, and only the exact spellings are compared by
            # these bits anyway
            payload = CANONICAL_NAN_PAYLOAD[float_type]
        return (sign_mask if negative else 0) | exp_mask | (payload & sig_mask)
    value = float.fromhex(text) if "0x" in text else float(text)
    pack_fmt, bits_fmt = ("f", "I") if float_type == "f32" else ("d", "Q")
    return struct.unpack(bits_fmt, struct.pack(pack_fmt, value))[0]


def float_lane_nan_text(bits, float_type):
    """How a lane the runtime printed would be spelled if it is a NaN, so that
    the rule that judges a scalar NaN judges a lane too; None if it is not
    one."""
    sign_mask, exp_mask, sig_mask = FLOAT_MASKS[float_type]
    if (bits & exp_mask) != exp_mask or (bits & sig_mask) == 0:
        return None
    return "{}nan:{:#x}".format("-" if bits & sign_mask else "", bits & sig_mask)


def parse_simple_const_w_type(number, type):
    number = number.replace("_", "")
    number = re.sub(r"nan\((ind|snan)\)", "nan", number)
    if type in ["i32", "i64"]:
        number = int(number, 16) if "0x" in number else int(number)
        return (
            number,
            f"0x{number:x}:{type}" if number >= 0 else f"-0x{0 - number:x}:{type}",
        )
    elif type in ["f32", "f64"]:
        if is_nan_text(number):
            # `nan`, `nan:canonical`, `nan:arithmetic`, `nan:0x200000`: which
            # NaN it is has to survive, since that is the whole of what the
            # assertion is checking
            return float("nan"), f"{number}:{type}"
        else:
            number = float.fromhex(number) if "0x" in number else float(number)
            return number, f"{number:.7g}:{type}"
    elif type == "ref.null":
        # swasm names a null after the top of the hierarchy the declared type
        # belongs to, so the heap type the assertion writes is mapped to the
        # same three names: everything that is not a function or an external
        # reference -- any, none, eq, i31, struct, array, a concrete $type --
        # is under `any`.
        if number in ["func", "nofunc"]:
            return "func", "func:ref.null"
        elif number in ["extern", "noextern"]:
            return "extern", "extern:ref.null"
        else:
            return "any", "any:ref.null"
    elif type == "ref.extern":
        number = int(number, 16) if "0x" in number else int(number)
        return number, f"0x{number:x}:ref.extern"
    elif type == "ref.host":
        number = int(number, 16) if "0x" in number else int(number)
        return number, f"0x{number:x}:ref.host"
    else:
        raise CaseFailure(f"invalid value {number} and type {type}")


def parse_assertion_value(val):
    """
    Parse something like:
    "ref.null extern" in (assert_return (invoke "get-externref" (i32.const 0)) (ref.null extern))
    "ref.extern 1" in (assert_return (invoke "get-externref" (i32.const 1)) (ref.extern 1))
    "i32.const 0" in (assert_return (invoke "is_null-funcref" (i32.const 1)) (i32.const 0))

    in summary:
    type.const (sub-type) (val1 val2 val3 val4) ...
    type.const val
    ref.extern val
    ref.null ref_type
    ref.array
    ref.struct
    ref.func
    ref.i31
    """
    if not val:
        return None, ""

    splitted = re.split(r"\s+", val)
    splitted = [s for s in splitted if s]
    type = splitted[0].split(".")[0]
    lane_type = splitted[1] if len(splitted) > 2 else ""
    numbers = splitted[2:] if len(splitted) > 2 else splitted[1:]

    if type in ["i32", "i64", "f32", "f64"]:
        return parse_simple_const_w_type(numbers[0], type)
    elif type == "ref":
        if len(splitted) == 1:
            # a kind with nothing beside it: ref.array, ref.struct, ref.func,
            # ref.i31, ref.eq, ref.any, ref.extern
            return splitted[0], splitted[0]
        # need to distinguish between "ref.null" and "ref.extern"
        return parse_simple_const_w_type(numbers[0], splitted[0])
    else:
        return cast_v128_to_i64x2(numbers, type, lane_type)


def int2uint32(i):
    return i & 0xFFFFFFFF


def int2int32(i):
    val = i & 0xFFFFFFFF
    if val & 0x80000000:
        return val - 0x100000000
    else:
        return val


def int2uint64(i):
    return i & 0xFFFFFFFFFFFFFFFF


def int2int64(i):
    val = i & 0xFFFFFFFFFFFFFFFF
    if val & 0x8000000000000000:
        return val - 0x10000000000000000
    else:
        return val


def num_repr(i):
    if isinstance(i, int):
        return re.sub("L$", "", hex(i))
    else:
        return f"{i:.16g}"


def hexpad16(i):
    return f"0x{i:04x}"


def hexpad24(i):
    return f"0x{i:06x}"


def hexpad32(i):
    return f"0x{i:08x}"


def hexpad64(i):
    return f"0x{i:016x}"


def invoke(r, args, cmd):
    r.writeline(cmd)

    out = r.read_to_prompt(
        ["\r\nwebassembly> ", "\nwebassembly> "], timeout=args.test_timeout
    )
    if out is None:
        if r.ended:
            reason = f"ended before it answered '{cmd.strip()}'"
        else:
            reason = f"did not answer '{cmd.strip()}' in {args.test_timeout} s"
        raise CaseFailure(f"Failed:\n  the runtime {reason}\n  got: '{r.buf}'")
    return out


def vector_value_comparison(out, expected):
    """
    out likes "<word word>:v128"
    expected likes "[lane lane ...]:lane_type:v128"

    Lane by lane, and bit for bit.  What this used to do with a NaN was ask
    whether each lane of the answer was a NaN wherever a lane of the
    assertion was one -- so `nan:canonical`, `nan:arithmetic` and a payload
    written out all meant the same thing, and, worse, one NaN lane anywhere
    let every other lane through unread.
    """
    # a lane may hold a colon of its own -- `nan:canonical` does -- so the
    # type and the lane type are taken off the end
    out_val, out_type = out.rsplit(":", 1)
    expected_val, lane_type, expected_type = expected.rsplit(":", 2)

    assert "v128" == out_type, "out_type should be v128"
    assert "v128" == expected_type, "expected_type should be v128"

    count, lane_fmt = LANE_INFO[lane_type]

    words = out_val[1:-1].split(" ")
    out_lanes = struct.unpack(
        f"{count}{lane_fmt}",
        struct.pack("QQ", int(words[0], 16), int(words[1], 16)),
    )
    expected_lanes = expected_val[1:-1].split(" ")
    assert count == len(expected_lanes), f"{expected_lanes} should hold {count} lanes"

    if lane_type not in FLOAT_LANE_TYPE:
        return all(
            out_lane == int(expected_lane, 16)
            for out_lane, expected_lane in zip(out_lanes, expected_lanes)
        )

    float_type = FLOAT_LANE_TYPE[lane_type]
    for out_lane, expected_lane in zip(out_lanes, expected_lanes):
        if is_nan_text(expected_lane):
            out_lane_text = float_lane_nan_text(out_lane, float_type)
            if out_lane_text is None:
                return False
            if not nan_comparison(out_lane_text, expected_lane, float_type):
                return False
        elif out_lane != int(expected_lane, 16):
            return False

    return True


def simple_value_comparison(out, expected):
    """
    compare out of simple types which may like val:i32, val:f64 and so on
    """
    if expected == "2.360523e+13:f32" and out == "2.360522e+13:f32":
        # one case in float_literals.wast, due to float precision of python
        return True

    if expected == "1.797693e+308:f64" and out == "inf:f64":
        # one case in float_misc.wast:
        # (assert_return (invoke "f64.add" (f64.const 0x1.fffffffffffffp+1023)
        #                                  (f64.const 0x1.fffffffffffffp+969))
        #                                  (f64.const 0x1.fffffffffffffp+1023))
        # the add result in x86_32 is inf
        return True

    # the value may hold a colon of its own -- `nan:canonical` does -- so the
    # type is taken off the end rather than found from the front
    out_val, out_type = out.rsplit(":", 1)
    expected_val, expected_type = expected.rsplit(":", 1)

    if out_type != expected_type:
        return False

    if is_nan_text(out_val) or is_nan_text(expected_val):
        return (
            is_nan_text(out_val)
            and is_nan_text(expected_val)
            and nan_comparison(out_val, expected_val, expected_type)
        )

    out_val, _ = parse_simple_const_w_type(out_val, out_type)
    expected_val, _ = parse_simple_const_w_type(expected_val, expected_type)

    if out_val == expected_val:
        return True

    if "i32" == expected_type:
        out_val_binary = (
            struct.pack("I", out_val) if out_val > 0 else struct.pack("i", out_val)
        )
        expected_val_binary = (
            struct.pack("I", expected_val)
            if expected_val > 0
            else struct.pack("i", expected_val)
        )
    elif "i64" == expected_type:
        out_val_binary = (
            struct.pack("Q", out_val) if out_val > 0 else struct.pack("q", out_val)
        )
        expected_val_binary = (
            struct.pack("Q", expected_val)
            if expected_val > 0
            else struct.pack("q", expected_val)
        )
    elif "f32" == expected_type:
        out_val_binary = struct.pack("f", out_val)
        expected_val_binary = struct.pack("f", expected_val)
    elif "f64" == expected_type:
        out_val_binary = struct.pack("d", out_val)
        expected_val_binary = struct.pack("d", expected_val)
    elif "ref.extern" == expected_type or "ref.host" == expected_type:
        out_val_binary = out_val
        expected_val_binary = expected_val
    else:
        assert 0, f"unknown 'expected_type' {expected_type}"

    if out_val_binary == expected_val_binary:
        return True

    if expected_type in ["f32", "f64"]:
        # compare with a lower precision
        out_str = f"{out_val:.7g}"
        expected_str = f"{expected_val:.7g}"
        if out_str == expected_str:
            return True

    return False


# What a reference kind stands for: an assertion that asks for an eqref is
# answered by any of the kinds under it, and one that asks for an anyref by any
# of those.
REF_KINDS_UNDER = {
    "ref.any": {"ref.any", "ref.eq", "ref.i31", "ref.struct", "ref.array", "ref.host"},
    "ref.eq": {"ref.eq", "ref.i31", "ref.struct", "ref.array"},
}


def is_bare_ref(v):
    return v.startswith("ref.")


def is_null_ref(v):
    return v == "ref.null" or v.endswith(":ref.null")


def split_ref(v):
    """A printed reference is a kind on its own, a value and its kind, or -- for
    a null -- the hierarchy it belongs to and `ref.null`."""
    return v.split(":", 1) if ":" in v else ("", v)


def ref_value_comparison(out, expected):
    """Compare a reference where at least one side says only what kind it is.
    Two nulls agree when they name the same hierarchy, and a kind agrees with
    the one asked for or with any kind under it."""
    if is_null_ref(out) or is_null_ref(expected):
        if not (is_null_ref(out) and is_null_ref(expected)):
            return False
        out_head, _ = split_ref(out)
        expected_head, _ = split_ref(expected)
        # a null with no hierarchy beside it does not disagree with one that
        # has one
        return not out_head or not expected_head or out_head == expected_head

    _, out_kind = split_ref(out)
    _, expected_kind = split_ref(expected)
    return out_kind in REF_KINDS_UNDER.get(expected_kind, {expected_kind})


def value_comparison(out, expected):
    if out == expected:
        return True

    if not expected:
        return False

    if (
        is_bare_ref(out)
        or is_bare_ref(expected)
        or is_null_ref(out)
        or is_null_ref(expected)
    ):
        return ref_value_comparison(out, expected)

    assert ":" in out, f"out should be in a form likes numbers:type, but {out}"
    assert ":" in expected, (
        f"expected should be in a form likes numbers:type, but {expected}"
    )

    if "v128" in out:
        return vector_value_comparison(out, expected)
    else:
        return simple_value_comparison(out, expected)


def is_result_match_expected(out, expected):
    # compare value instead of comparing strings of values
    return value_comparison(out, expected)


# the modes whose answer is a message rather than a value
MESSAGE_MODES = ("trap", "exhaustion", "wasmexception")


def answer_of(out, cmd):
    """What the repl printed in reply, told apart from what the module printed
    itself while running.  The repl closes its answer with a newline, and that
    newline is where the prompt we read up to begins, so what is left is
    `<whatever the module printed><the answer>` -- and everything the module
    printed ended in a newline of its own.  The answer is therefore the last
    line, empty for a call that returns nothing.  Under a pty the line we wrote
    is echoed back first and is no part of the reply.

    This used to be spelled as "if the output holds a space or a newline, drop
    its first line", which without a pty threw away every answer that held a
    space -- every trap message, that is, leaving an empty string that the
    comparison below then found inside anything at all.  Then it was the last
    non-empty line, which read `in specttest.print_i32(13)` as the answer of a
    call whose answer was nothing."""
    lines = out.replace("\r\n", "\n").replace("\r", "\n").split("\n")
    if lines and lines[0] == cmd:
        lines.pop(0)
    return lines[-1] if lines else ""


def message_comparison(out, expected):
    """The runtime is free to say more than the assertion asks for, but it has
    to say at least that much.  Saying nothing at all is not a trap, however
    easily the assertion's text contains the empty string.

    The one thing the assertion may say that the runtime need not is which
    element the trap happened at: bulk.wast asks for "uninitialized element 2"
    where the other 1764 occurrences in the suite ask for "uninitialized
    element", because only the reference interpreter names the index."""
    o = re.sub("^Exception: ", "", out)
    e = re.sub("^Exception: ", "", expected)
    if not o:
        return False
    return e in o or re.sub(r" \d+$", "", e) in o


def test_assert(r, opts, mode, cmd, expected):
    log(f"Testing({mode}) {cmd} = {expected}")
    out = answer_of(invoke(r, opts, cmd), cmd)

    if mode in MESSAGE_MODES:
        if mode == "exhaustion":
            # swasm names it after what overflowed rather than after what ran
            # out, so the assertion's own "call stack exhausted" is not what is
            # looked for
            expected = "Exception: stack overflow"
        if message_comparison(out, expected):
            return True
        raise CaseFailure(
            f"Failed:\n Message incorrect:\n expected: '{expected}'\n  got: '{out}'"
        )

    ## 0x9:i32,-0x1:i32 -> ['0x9:i32', '-0x1:i32']
    expected_list = re.split(r",", expected)
    out_list = re.split(r",", out)
    if len(expected_list) != len(out_list):
        raise CaseFailure(
            f"Failed:\n Results count incorrect:\n expected: '{expected}'\n  got: '{out}'"
        )
    for i in range(len(expected_list)):
        if not is_result_match_expected(out_list[i], expected_list[i]):
            raise CaseFailure(
                f"Failed:\n Result {i} incorrect:\n expected: '{expected_list[i]}'\n"
                f"  got: '{out_list[i]}'"
            )

    return True


def restart_repl_with_module(r, opts, module_name):
    """Point the repl at the module an assertion named with $name, the way
    (assert_return (invoke $ABC "f")) asks it to."""
    module = temp_module_table[module_name].split(".wasm")[0]
    r = run_wasm_with_repl(module + ".wasm", opts, r)
    # Wait for the initial prompt
    try:
        assert_prompt(r, ["webassembly> "], opts.start_timeout, False)
    except CaseFailure as exc:
        raise CaseFailure(f"Failed:\n  expected: '{exc!r}'\n  got: '{r.buf}'")
    return r


def name_for_runner(text):
    """The name of a .wast string literal, as a command of the runner has it: each
    byte that is not a visible character of ASCII, and the backslash, is a backslash
    and two hexadecimal digits."""
    return "".join(
        chr(byte) if 0x21 <= byte <= 0x7E and byte != 0x5C else f"\\{byte:02x}"
        for byte in unescape_wast_string(text)
    )


def test_assert_return(r, opts, form):
    """
    m. to search a pattern like (assert_return (invoke function_name ... ) ...)
    n. to search a pattern like (assert_return (invoke $module_name function_name ... ) ...)
    """
    # (assert_return (get "g") (v)) and (assert_return (get $M "g") (v)) read
    # an exported global rather than call a function, so they go to the repl
    # directive that reads one.  The name is sent as it stands: the directive
    # takes the rest of the line, spaces and all.
    g = re.search(
        r'^\(assert_return\s*\(get\s+(?:\$(\S+)\s+)?"((?:[^"]|\\\")*)"\s*\)\s*(\(.*\))?\s*\)\s*$',
        form,
        re.DOTALL,
    )
    if g:
        if g.group(1):
            r = restart_repl_with_module(r, opts, g.group(1))
        expected = parse_assertion_value(g.group(3)[1:-1])[1] if g.group(3) else ""
        test_assert(
            r, opts, "return", f"__get_global__ {name_for_runner(g.group(2))}", expected
        )
        return

    # params, return
    m = re.search(
        r'^\(assert_return\s*\(invoke\s+"((?:[^"]|\\\")*)"\s+(\(.*\))\s*\)\s*(\(.*\))\s*\)\s*$',
        form,
        re.DOTALL,
    )
    # judge if assert_return cmd includes the module name
    n = re.search(
        r'^\(assert_return\s*\(invoke\s+\$((?:[^\s])*)\s+"((?:[^"]|\\\")*)"\s+(\(.*\))\s*\)\s*(\(.*\))\s*\)\s*$',
        form,
        re.DOTALL,
    )

    # print("assert_return with {}".format(form))

    if not m:
        # no params, return
        m = re.search(
            r'^\(assert_return\s*\(invoke\s+"((?:[^"]|\\\")*)"\s*\)\s+()(\(.*\))\s*\)\s*$',
            form,
            re.DOTALL,
        )
    if not m:
        # params, no return
        m = re.search(
            r'^\(assert_return\s*\(invoke\s+"([^"]*)"\s+(\(.*\))()\s*\)\s*\)\s*$',
            form,
            re.DOTALL,
        )
    if not m:
        # no params, no return
        m = re.search(
            r'^\(assert_return\s*\(invoke\s+"([^"]*)"\s*()()\)\s*\)\s*$',
            form,
            re.DOTALL,
        )
    if not m:
        # params, return
        if not n:
            # no params, return
            n = re.search(
                r'^\(assert_return\s*\(invoke\s+\$((?:[^\s])*)\s+"((?:[^"]|\\\")*)"\s*\)\s+()(\(.*\))\s*\)\s*$',
                form,
                re.DOTALL,
            )
        if not n:
            # params, no return
            n = re.search(
                r'^\(assert_return\s*\(invoke\s+\$((?:[^\s])*)\s+"([^"]*)"\s+(\(.*\))()\s*\)\s*\)\s*$',
                form,
                re.DOTALL,
            )
        if not n:
            # no params, no return
            n = re.search(
                r'^\(assert_return\s*\(invoke\s+\$((?:[^\s])*)\s+"([^"]*)"*()()\)\s*\)\s*$',
                form,
                re.DOTALL,
            )
    if not m and not n:
        raise CaseFailure(f"unparsed assert_return: '{form}'")
    if m and not n:
        func = name_for_runner(m.group(1))

        if m.group(2) == "":
            args = []
        else:
            # args = [re.split(r' +', v)[1].replace('_', "") for v in re.split(r"\)\s*\(", m.group(2)[1:-1])]
            # split arguments with ')spaces(', remove leading and tailing ) and (
            args_type_and_value = re.split(r"\)\s*\(", m.group(2)[1:-1])
            args_type_and_value = [s.replace("_", "") for s in args_type_and_value]
            # args are in two forms:
            # f32.const -0x1.000001fffffffffffp-50
            # v128.const i32x4 0 0 0 0
            args = []
            for arg in args_type_and_value:
                # remove leading and tailing spaces, it might confuse following assertions
                arg = arg.strip()
                splitted = re.split(r"\s+", arg)
                splitted = [s for s in splitted if s]

                if splitted[0] in ["i32.const", "i64.const"]:
                    assert 2 == len(splitted), f"{splitted} should have two parts"
                    # in wast 01234 means 1234
                    # in c 0123 means 83 in oct
                    number, _ = parse_simple_const_w_type(splitted[1], splitted[0][:3])
                    args.append(str(number))
                elif splitted[0] in ["f32.const", "f64.const"]:
                    # let strtof or strtod handle original arguments
                    assert 2 == len(splitted), f"{splitted} should have two parts"
                    args.append(splitted[1])
                elif "v128.const" == splitted[0]:
                    assert len(splitted) > 2, (
                        f"{splitted} should have more than two parts"
                    )
                    numbers, _ = cast_v128_to_i64x2(splitted[2:], "v128", splitted[1])

                    assert len(numbers) == 2, "has to reform arguments into i64x2"
                    args.append(f"{numbers[0]:#x}\\{numbers[1]:#x}")
                elif "ref.null" == splitted[0]:
                    args.append("null")
                elif "ref.extern" == splitted[0] or "ref.host" == splitted[0]:
                    number, _ = parse_simple_const_w_type(splitted[1], splitted[0])
                    args.append(str(number))
                else:
                    assert 0, "an unkonwn parameter type"

        if m.group(3) == "":
            returns = []
        else:
            returns = re.split(r"\)\s*\(", m.group(3)[1:-1])
        # processed numbers in strings
        expected = ",".join([parse_assertion_value(v)[1] for v in returns])

        test_assert(r, opts, "return", "{} {}".format(func, " ".join(args)), expected)
    elif not m and n:
        r = restart_repl_with_module(r, opts, n.group(1))
        func = name_for_runner(n.group(2))

        if n.group(3) == "":
            args = []
        else:
            # convert (ref.null extern/func) into (ref.null null)
            n1 = n.group(3).replace("(ref.null extern)", "(ref.null null)")
            n1 = n1.replace("ref.null func)", "(ref.null null)")
            args = [re.split(r" +", v)[1] for v in re.split(r"\)\s*\(", n1[1:-1])]

        _, expected = parse_assertion_value(n.group(4)[1:-1])
        test_assert(r, opts, "return", "{} {}".format(func, " ".join(args)), expected)


def test_assert_trap(r, opts, form):
    # params
    m = re.search(
        r'^\(assert_trap\s*\(invoke\s+"([^"]*)"\s+(\(.*\))\s*\)\s*"([^"]+)"\s*\)\s*$',
        form,
    )
    # judge if assert_return cmd includes the module name
    n = re.search(
        r'^\(assert_trap\s*\(invoke\s+\$((?:[^\s])*)\s+"([^"]*)"\s+(\(.*\))\s*\)\s*"([^"]+)"\s*\)\s*$',
        form,
        re.DOTALL,
    )
    if not m:
        # no params
        m = re.search(
            r'^\(assert_trap\s*\(invoke\s+"([^"]*)"\s*()\)\s*"([^"]+)"\s*\)\s*$', form
        )
    if not m and not n:
        # no params
        n = re.search(
            r'^\(assert_trap\s*\(invoke\s+\$((?:[^\s])*)\s+"([^"]*)"\s*()\)\s*"([^"]+)"\s*\)\s*$',
            form,
            re.DOTALL,
        )
    if not m and not n:
        raise CaseFailure(f"unparsed assert_trap: '{form}'")

    if m and not n:
        func = name_for_runner(m.group(1))
        if m.group(2) == "":
            args = []
        else:
            # convert (ref.null extern/func) into (ref.null null)
            m1 = m.group(2).replace("(ref.null extern)", "(ref.null null)")
            m1 = m1.replace("ref.null func)", "(ref.null null)")
            args = [re.split(r" +", v)[1] for v in re.split(r"\)\s*\(", m1[1:-1])]

        expected = f"Exception: {m.group(3)}"
        test_assert(r, opts, "trap", "{} {}".format(func, " ".join(args)), expected)

    elif not m and n:
        r = restart_repl_with_module(r, opts, n.group(1))

        func = name_for_runner(n.group(2))
        if n.group(3) == "":
            args = []
        else:
            args = [
                re.split(r" +", v)[1] for v in re.split(r"\)\s*\(", n.group(3)[1:-1])
            ]
        expected = f"Exception: {n.group(4)}"
        test_assert(r, opts, "trap", "{} {}".format(func, " ".join(args)), expected)


def test_assert_exhaustion(r, opts, form):
    # params
    m = re.search(
        r'^\(assert_exhaustion\s*\(invoke\s+"([^"]*)"\s+(\(.*\))\s*\)\s*"([^"]+)"\s*\)\s*$',
        form,
    )
    if not m:
        # no params
        m = re.search(
            r'^\(assert_exhaustion\s*\(invoke\s+"([^"]*)"\s*()\)\s*"([^"]+)"\s*\)\s*$',
            form,
        )
    if not m:
        raise CaseFailure(f"unparsed assert_exhaustion: '{form}'")
    func = name_for_runner(m.group(1))
    if m.group(2) == "":
        args = []
    else:
        args = [re.split(r" +", v)[1] for v in re.split(r"\)\s*\(", m.group(2)[1:-1])]
    expected = f"Exception: {m.group(3)}\n"
    test_assert(r, opts, "exhaustion", "{} {}".format(func, " ".join(args)), expected)


# added to support WASM_ENABLE_EXCE_HANDLING
def test_assert_wasmexception(r, opts, form):
    # params

    # ^
    #     \(assert_exception\s+
    #         \(invoke\s+"([^"]+)"\s+
    #            (\(.*\))\s*
    #            ()
    #         \)\s*
    #     \)\s*
    # $
    m = re.search(
        r'^\(assert_exception\s*\(invoke\s+"([^"]+)"\s+(\(.*\))\s*\)\s*\)\s*$', form
    )
    if not m:
        # no params

        # ^
        #       \(assert_exception\s+
        #           \(invoke\s+"([^"]+)"\s*
        #               ()
        #           \)\s*
        #       \)\s*
        # $
        m = re.search(
            r'^\(assert_exception\s*\(invoke\s+"([^"]+)"\s*()\)\s*\)\s*$', form
        )
    if not m:
        raise CaseFailure(f"unparsed assert_exception: '{form}'")
    func = name_for_runner(m.group(1))
    if m.group(2) == "":  # arguments
        args = []
    else:
        args = [re.split(r" +", v)[1] for v in re.split(r"\)\s*\(", m.group(2)[1:-1])]

    expected = "Exception: uncaught wasm exception"
    test_assert(
        r, opts, "wasmexception", "{} {}".format(func, " ".join(args)), expected
    )


def do_invoke(r, opts, form):
    # params
    m = re.search(r'^\(invoke\s+"([^"]+)"\s+(\(.*\))\s*\)\s*$', form)
    if not m:
        # no params
        m = re.search(r'^\(invoke\s+"([^"]+)"\s*()\)\s*$', form)
    if not m:
        raise CaseFailure(f"unparsed invoke: '{form}'")
    func = name_for_runner(m.group(1))

    if m.group(2) == "":
        args = []
    else:
        args = [re.split(r" +", v)[1] for v in re.split(r"\)\s*\(", m.group(2)[1:-1])]

    log("Invoking {}({})".format(func, ", ".join([str(a) for a in args])))

    cmd = "{} {}".format(func, " ".join(args))
    answer = answer_of(invoke(r, opts, cmd), cmd)
    if answer.startswith("Exception: "):
        raise CaseFailure(f"Failed:\n  '{cmd.strip()}' raised '{answer}'")


def skip_test(form, skip_list):
    for s in skip_list:
        if re.search(s, form):
            return True
    return False


def wast2wasm_command(opts, wast_tempfile, wasm_tempfile, permissive=False):
    """The assembler this suite is read with.  Every suite but GC uses wabt's
    wat2wasm; GC uses the reference interpreter, which is the only one of the
    two that reads the proposal.

    `permissive` is for the (module quote) path below, where the only question
    is whether the text can be turned into bytes at all: the wider the
    assembler reads there, the more of those assertions reach the runtime
    instead of stopping short of it.  The reference interpreter is already
    asked for an unchecked assembly and needs nothing further."""
    # default arguments
    if opts.gc and not opts.wabt:
        cmd = [opts.wast2wasm, "-u", "-d", wast_tempfile, "-o", wasm_tempfile]
    elif permissive:
        cmd = [
            opts.wast2wasm,
            "--no-check",
            "--enable-all",
            wast_tempfile,
            "-o",
            wasm_tempfile,
        ]
    elif opts.eh:
        cmd = [
            opts.wast2wasm,
            "--enable-threads",
            "--no-check",
            "--enable-exceptions",
            "--enable-tail-call",
            wast_tempfile,
            "-o",
            wasm_tempfile,
        ]
        # the try_table cases that use several memories
        if opts.multi_memory:
            cmd.insert(1, "--enable-multi-memory")
    elif opts.memory64:
        cmd = [
            opts.wast2wasm,
            "--enable-memory64",
            "--enable-multi-memory",
            "--no-check",
            wast_tempfile,
            "-o",
            wasm_tempfile,
        ]
    elif opts.multi_memory:
        cmd = [
            opts.wast2wasm,
            "--enable-multi-memory",
            "--no-check",
            wast_tempfile,
            "-o",
            wasm_tempfile,
        ]
    elif opts.extended_const:
        # `--enable-multi-memory` for the same reason as below: without it the
        # assembler drops the explicit memory index of a data segment when it
        # writes the module back out, and the cases about that index are then
        # about a different module than the one they spell
        cmd = [
            opts.wast2wasm,
            "--enable-extended-const",
            "--enable-multi-memory",
            "--no-check",
            wast_tempfile,
            "-o",
            wasm_tempfile,
        ]
    else:
        # `--enable-multi-memory` for a case in memory.wast but doesn't require runtime support
        cmd = [
            opts.wast2wasm,
            "--enable-multi-memory",
            "--enable-threads",
            "--no-check",
            wast_tempfile,
            "-o",
            wasm_tempfile,
        ]

    # remove reference-type and bulk-memory enabling options since a WABT
    # commit 30c1e983d30b33a8004b39fd60cbd64477a7956c
    # Enable reference types by default (#1729)
    return cmd


def wast_binary_module_bytes(form):
    """The bytes of a `(module $name? binary "..." ...)` form, or None for any
    other form.  The strings are read past the comments between them, which
    may hold quotes of their own."""
    m = re.match(r"^\(module\s+(?:\$\S+\s+)?binary\b(.*)\)\s*$", form, re.DOTALL)
    if not m:
        return None
    tokens = re.finditer(
        WAST_STRING.pattern + r"|;;[^\n]*|\(;.*?;\)", m.group(1), re.DOTALL
    )
    return b"".join(
        unescape_wast_string(t.group(1)) for t in tokens if t.group(0).startswith('"')
    )


def compile_wast_to_wasm(form, wast_tempfile, wasm_tempfile, opts):
    log(f"Writing WAST module to '{wast_tempfile}'")
    with open(wast_tempfile, "w") as file:
        file.write(form)
    log(f"Compiling WASM to '{wasm_tempfile}'")

    cmd = wast2wasm_command(opts, wast_tempfile, wasm_tempfile)
    log("Running: {}".format(" ".join(cmd)))
    try:
        subprocess.check_call(cmd)
    except (OSError, subprocess.CalledProcessError) as e:
        # A binary module needs no assembler, and none may read it: wabt
        # reads no GC type, and the reference interpreter of the GC suite no
        # tag.  The assembler is still tried first, since the reference
        # interpreter writes again a module it reads, and the suite was
        # written against that.
        binary = wast_binary_module_bytes(form)
        if binary is None:
            print(e)
            return False
        log(
            "The assembler refused a binary module: writing its bytes to "
            f"'{wasm_tempfile}'"
        )
        with open(wasm_tempfile, "wb") as file:
            file.write(binary)

    return True


def run_wasm_with_repl(wasm_tempfile, opts, r):
    log(f"Starting interpreter for module '{wasm_tempfile}'")

    cmd = [opts.interpreter, "--heap-size=0", "--repl"]
    if opts.multi_module:
        cmd.append("--module-path=" + run_temp_dir)
    if opts.gc:
        # A tail call may grow the stack of the interpreter
        # cf. https://github.com/bytecodealliance/wasm-micro-runtime/issues/2231
        cmd.append("--stack-size=10485760")  # 10MB (!)
    else:
        cmd.append("--stack-size=131072")  # 128KB
    if opts.verbose:
        cmd.append("-v=5")
    cmd.append(wasm_tempfile)

    log("Running: {}".format(" ".join(cmd)))
    if r != None:
        r.cleanup()
    return Runner(cmd, no_pty=opts.no_pty, exit_timeout=opts.exit_timeout)


def create_tmpfiles(file_name, temp_file_repo):
    tempfiles = [
        create_tmp_file(file_name, ".wast"),
        create_tmp_file(file_name, ".wasm"),
    ]

    # add these temp file to temporal repo, where (register ...) looks for the last module
    temp_file_repo.extend(tempfiles)
    return tempfiles


# Where swasm's loader words a refusal differently from the assertion.  It
# refuses every module below, and refuses each of them for something true
# about it; what differs is which true thing it names.  There are only three
# reasons it names another one, and every entry here is one of the three:
#
#   * swasm splits the whole section list before it reads inside any section,
#     so a length that overruns its section makes the *next* byte a section
#     id, and that is the first thing wrong that swasm sees;
#   * swasm reads a tag byte -- a limits flag, a functype tag -- as the byte it
#     is, where the reference reads it as a LEB no wider than the values it
#     may hold, and so has an over-long encoding to complain about first; and
#   * swasm looks ahead where the reference does not, and names the specific
#     thing it found instead of the end of input it never reached.
KNOWN_REFUSAL_WORDINGS = {
    # a function body whose last byte is not 0x0b: the loader checks for the
    # END before it validates the body, so it names the missing END rather
    # than the section end it would otherwise have run into.  An unmatched
    # END inside the body is reported by the validator for what it is
    "unexpected end of section or function": (
        "section size mismatch",
        "unexpected end opcodes from unbalanced control flow structures",
    ),
    # a br_table whose targets run past the end of the function: swasm reads on
    # and reports the first byte that is not a type rather than the end it
    # never found
    "unexpected end": ("unknown type",),
    # a limits flag of 0x02, which is a byte swasm knows: it carries the shared
    # bit, and swasm says what is wrong with sharing this particular thing.
    # The reference reads the flag as a LEB one bit wide, so 0x02 is simply
    # too large for it.  Which of the four it says depends on what the build
    # allows to be shared
    "integer too large": (
        "tables cannot be shared",
        "invalid limits flags",
        "unexpected end",
        "shared memory must have maximum",
    ),
    "invalid section id": ("unexpected end of section or function", "unexpected end"),
    # a global whose initializer is not terminated: the section ends first,
    # and swasm says so
    "illegal opcode": ("unexpected end of section or function",),
    # an over-long LEB.  "invalid section id" is the eager section split:
    # the over-long index overruns its section and the byte after it is read
    # as the next section's id.  "invalid limits flags" and "invalid type
    # flag" are the byte-for-a-LEB reading: 0x81 0x00 is a limits flag swasm
    # does not know rather than a one written in two bytes
    "integer representation too long": (
        "invalid section id",
        "invalid limits flags",
        "invalid type flag",
    ),
}

# The threads proposal's suite is pinned to a 2023 revision of the spec
# repository (`run.py`), from before it settled on "length out of
# bounds" for a section whose declared size runs past the end of the module.
# Its custom.wast asks for both names, one case each, so no wording satisfies
# it whole: the loader says what the current spec says, and this covers the
# two cases in that suite that predate it.  Read only when the suite under
# test is that one.
LEGACY_THREADS_SUITE_WORDINGS = {
    "unexpected end": ("length out of bounds",),
    "unexpected end of section or function": ("length out of bounds",),
}

# The memory64 suite widened a number of LEBs to the ten bytes a u64 takes --
# a memory limit, a memarg offset -- without widening the section or the
# function body they sit in, so those cases carry two errors at once: a number
# the assertion is about, and a declared size that does not match the bytes
# after it.  The reference interpreter reads the number first because it reads
# straight through the declared sizes and only checks them at the end of a
# section.  swasm checks them first: the section list is split by the declared
# sizes before anything in it is read, and a function body has to end in END
# before it is validated.  Both refuse the module; this is which of its two
# faults gets named.  Read only when the suite under test is that one.
MEMORY64_SUITE_WORDINGS = {
    "integer too large": ("invalid section id", "section size mismatch"),
    "integer representation too long": (
        "section size mismatch",
        "length out of bounds",
    ),
}

# The gc suite has an `i32.add` as an item of funcref, which it asserts not to be
# constant.  With the extended constant expressions it is, and what is left to
# refuse is its type.  Read only when the build has both.
GC_WITH_EXTENDED_CONST_WORDINGS = {
    "constant expression required": ("type mismatch: expect funcref but got other",),
}


def refusal_matches(opts, expected, out):
    """Did the runtime refuse the module for what the assertion asked about?"""
    if expected in out:
        return True
    allowed = KNOWN_REFUSAL_WORDINGS.get(expected, ())
    if opts.multi_thread:
        allowed += LEGACY_THREADS_SUITE_WORDINGS.get(expected, ())
    if opts.memory64:
        allowed += MEMORY64_SUITE_WORDINGS.get(expected, ())
    if opts.gc and opts.extended_const:
        allowed += GC_WITH_EXTENDED_CONST_WORDINGS.get(expected, ())
    for alt in allowed:
        if alt in out:
            # say so: an assertion that passes only through the table above
            # is not the same evidence as one that passes on the wording
            # itself, and there is no other way to tell which entries are
            # still earning their place
            log(
                "Refusal allowed under a known wording difference: "
                f"'{alt}' for '{expected}'"
            )
            return True
    return False


def assert_load_refused(r, opts, expected, unlinkable=False):
    """A module an assertion says cannot be loaded has to fail to load, and to
    say why.  Reaching the prompt means it loaded.

    An import function swasm cannot link is the one thing it does not refuse a
    module for: outside multi-module builds it warns, stubs the import and
    fails at the call instead, which is what lets the rest of a file that
    imports from a registered module run at all.  So for an assert_unlinkable
    the warning stands for the refusal -- the assertion still fails if nothing
    at all was wrong with the imports."""
    header = r.read_to_prompt(["webassembly> "], timeout=opts.start_fail_timeout)
    if header is not None:
        if unlinkable and "failed to link import" in header:
            log("Import could not be linked, pass:")
            log(f"  Expected: {expected}")
            log(f"  Got: {header}")
            return
        raise CaseFailure(
            f"Failed:\n  the module loaded\n  expected: '{expected}'\n  got: '{header}'"
        )
    if not refusal_matches(opts, expected, r.buf):
        raise CaseFailure(f"Failed:\n  expected: '{expected}'\n  got: '{r.buf}'")
    log("Out exception includes expected one, pass:")
    log(f"  Expected: {expected}")
    log(f"  Got: {r.buf}")


WAST_STRING = re.compile(r'"((?:[^"\\]|\\.)*)"', re.DOTALL)


def unescape_wast_string(s):
    r"""The bytes a .wast string literal stands for.  `\XX` is two hex digits
    and `\u{...}` a code point written out in UTF-8; the rest are the C escapes
    they look like.  The result is bytes and not text on purpose: several of
    the utf8-invalid-encoding cases spell out sequences that are not UTF-8."""
    out = bytearray()
    i = 0
    while i < len(s):
        if s[i] != "\\":
            out += s[i].encode("utf8", "surrogateescape")
            i += 1
        elif s[i + 1] in "ntr\\\"'":
            out += {
                "n": b"\n",
                "t": b"\t",
                "r": b"\r",
                "\\": b"\\",
                '"': b'"',
                "'": b"'",
            }[s[i + 1]]
            i += 2
        elif s[i + 1] == "u":
            end = s.index("}", i)
            out += chr(int(s[i + 3 : end], 16)).encode("utf8", "surrogatepass")
            i = end + 1
        else:
            out.append(int(s[i + 1 : i + 3], 16))
            i += 3
    return bytes(out)


def test_assert_malformed_quote(form, wast_tempfile, wasm_tempfile, opts, r):
    """A module the assertion writes out in the text format.  swasm
    reads no text, so most of these cannot be put to one at all: of the 592 in
    the core suite, 591 are errors in the notation -- an unknown operator, a
    label that does not match, a literal out of range, a name that is not
    UTF-8 -- and stop at the assembler, which is where the reference
    implementation would report them too.  Skipping those is the honest
    answer, and this says so once per case.

    The one that is left, `i32.load offset=4294967296`, assembles into bytes
    holding an offset too large for the u32 the format gives it, and those
    bytes have to be refused.  That is the rule this draws: whatever the
    assembler can turn into a module, the runtime has to answer for.  The
    wording is not compared, because the assertion states its reason in terms
    of the text ("i32 constant") and the runtime is reading bytes ("integer
    too large").  A case that moved from one side of this line to the other
    would change which of the two branches below runs, and nothing else."""
    m = re.match(
        r'^\(assert_malformed\s*\(module quote(.*)\)\s*"([^"]*)"\s*\)$', form, re.DOTALL
    )
    if not m:
        raise CaseFailure(f"unparsed assert_malformed: '{form}'")

    text = b"".join(
        unescape_wast_string(piece) for piece in WAST_STRING.findall(m.group(1))
    )
    expected = m.group(2)
    with open(wast_tempfile, "wb") as f:
        f.write(text)

    cmd = wast2wasm_command(opts, wast_tempfile, wasm_tempfile, permissive=True)
    with open(os.devnull, "w") as quiet:
        assembled = subprocess.call(cmd, stdout=quiet, stderr=quiet) == 0
    if not assembled:
        log(
            "Skipping (module quote): the text does not assemble, and no "
            "runtime here reads text"
        )
        log(f"  Expected: {expected}")
        return r

    log(
        "Testing(malformed quote): the text assembles, so the bytes it "
        "assembles to have to be refused"
    )
    r = run_wasm_with_repl(wasm_tempfile, opts, r)
    header = r.read_to_prompt(["webassembly> "], timeout=opts.start_fail_timeout)
    if header is not None:
        raise CaseFailure(
            f"Failed:\n  the module loaded\n  expected: '{expected}'\n  got: '{header}'"
        )
    log("The module was refused, pass:")
    log(f"  Expected: {expected}")
    log(f"  Got: {r.buf}")
    return r


def test_assert_with_exception(
    form, wast_tempfile, wasm_tempfile, opts, r, kind="trap"
):
    details_inside_ast = get_module_exp_from_assert(form)
    log(f"module is ....'{details_inside_ast[0]}'")
    log(f"exception is ....'{details_inside_ast[1]}'")
    # parse the module
    module = details_inside_ast[0]
    expected = details_inside_ast[1]

    if not compile_wast_to_wasm(module, wast_tempfile, wasm_tempfile, opts):
        raise CaseFailure("compile wast to wasm failed")

    r = run_wasm_with_repl(wasm_tempfile, opts, r)

    assert_load_refused(r, opts, expected, kind == "unlinkable")


def recently_added_wasm(temp_file_repo):
    for f in reversed(temp_file_repo):
        if not f:
            continue

        assert os.path.exists(f), f"temp file {f} should exist"

        if os.path.getsize(f) == 0:
            continue

        if f.endswith(".wasm"):
            return f


if __name__ == "__main__":
    opts = parser.parse_args(sys.argv[1:])
    # print('Input param :',opts)

    if opts.start_fail_timeout is None:
        opts.start_fail_timeout = opts.start_timeout

    if opts.interpreter.endswith(".py"):
        SKIP_TESTS = PY_SKIP_TESTS
    else:
        SKIP_TESTS = C_SKIP_TESTS

    case_file = opts.test_file
    assert case_file.exists(), f"Test file {case_file} doesn't exist"

    tmpfile_stem = case_file.stem + "_"

    run_temp_dir = tempfile.mkdtemp(prefix="swasm-spec-test-")

    # only a run that reaches the end of the case passes: an interruption is
    # not an Exception
    ret_code = 101
    try:
        log("\n################################################")
        log(f"### Testing {case_file}")
        log("################################################")
        forms = read_forms(case_file.read_text())
        r = None

        for form in forms:
            # log("\n### Current Case is " + form + "\n")

            wast_tempfile, wasm_tempfile = create_tmpfiles(tmpfile_stem, temp_file_repo)

            if ";;" == form[0:2]:
                log(form)
            elif skip_test(form, SKIP_TESTS):
                log(f"Skipping test: {form[0:60]}")
            elif re.match(r"^\(assert_trap\s*\(module", form):
                test_assert_with_exception(form, wast_tempfile, wasm_tempfile, opts, r)
            elif re.match(r"^\(assert_exhaustion\b.*", form):
                test_assert_exhaustion(r, opts, form)
            elif re.match(r"^\(assert_exception\b.*", form):
                test_assert_wasmexception(r, opts, form)
            elif re.match(r"^\(assert_unlinkable\b.*", form):
                test_assert_with_exception(
                    form, wast_tempfile, wasm_tempfile, opts, r, "unlinkable"
                )
            elif re.match(r"^\(assert_malformed\b.*", form):
                # remove comments in wast
                form, n = re.subn(";;.*\n", "", form)
                m = re.match(
                    r"^\(assert_malformed\s*\(module binary\s*(\".*\").*\)\s*\"(.*)\"\s*\)$",
                    form,
                    re.DOTALL,
                )

                if m:
                    # workaround: spec test changes error message to "malformed" while the runtime still uses "invalid"
                    error_msg = m.group(2).replace("malformed", "invalid")
                    log("Testing(malformed)")
                    with open(wasm_tempfile, "wb") as f:
                        s = m.group(1)
                        while s:
                            res = re.match(r"[^\"]*\"([^\"]*)\"(.*)", s, re.DOTALL)
                            if not res:
                                raise CaseFailure(f"unparsed string: '{s}'")
                            context = (
                                res.group(1)
                                .replace("\\", "\\x")
                                .encode("latin1")
                                .decode("unicode-escape")
                                .encode("latin1")
                            )
                            f.write(context)
                            s = res.group(2)

                    r = run_wasm_with_repl(wasm_tempfile, opts, r)
                    assert_load_refused(r, opts, error_msg)

                elif re.match(r"^\(assert_malformed\s*\(module quote", form):
                    r = test_assert_malformed_quote(
                        form, wast_tempfile, wasm_tempfile, opts, r
                    )
                else:
                    raise CaseFailure(f"unparsed assert_malformed: '{form}'")
            elif re.match(r"^\(assert_return[_a-z]*_nan\b.*", form):
                # the wasm 1.0 spelling, which no file in the suite still uses;
                # a NaN is asked for with (f32.const nan:canonical) now
                raise CaseFailure(f"unparsed assert_return_*_nan: '{form}'")
            elif re.match(r".*\(invoke\s+\$\b.*", form):
                # invoke a particular named module's function
                if form.startswith("(assert_return"):
                    test_assert_return(r, opts, form)
                elif form.startswith("(assert_trap"):
                    test_assert_trap(r, opts, form)
                else:
                    # run on another module than the one it names, or not at
                    # all, it would pass without a word
                    raise CaseFailure(f"unparsed form with a named module: '{form}'")
            elif re.match(r"^\(module\b.*", form):
                # if the module includes the particular name startswith $
                m = re.search(r"^\(module\s+\$.\S+", form)
                if m:
                    # get module name
                    module_name = re.split(r"\$", m.group(0).strip())[1]
                    if module_name:
                        # create temporal files
                        temp_files = create_tmpfiles(module_name, temp_file_repo)
                        if not compile_wast_to_wasm(
                            form, temp_files[0], temp_files[1], opts
                        ):
                            raise CaseFailure("compile wast to wasm failed")

                        temp_module_table[module_name] = temp_files[1]
                        r = run_wasm_with_repl(temp_files[1], opts, r)
                else:
                    if not compile_wast_to_wasm(
                        form, wast_tempfile, wasm_tempfile, opts
                    ):
                        raise CaseFailure("compile wast to wasm failed")

                    r = run_wasm_with_repl(wasm_tempfile, opts, r)

                assert r, "a module with an empty name"
                # Wait for the initial prompt
                try:
                    assert_prompt(r, ["webassembly> "], opts.start_timeout, False)
                except CaseFailure as exc:
                    raise CaseFailure(
                        f"Failed:\n  expected: '{exc!r}'\n  got: '{r.buf}'"
                    )

            elif re.match(r"^\(assert_return\b.*", form):
                assert r, "the runtime should be not null"
                test_assert_return(r, opts, form)
            elif re.match(r"^\(assert_trap\b.*", form):
                test_assert_trap(r, opts, form)
            elif re.match(r"^\(invoke\b.*", form):
                assert r, "the runtime should be not null"
                do_invoke(r, opts, form)
            elif re.match(r"^\(assert_invalid\b.*", form):
                # loading invalid module will raise an error directly, so shell prompt won't show here
                test_assert_with_exception(
                    form, wast_tempfile, wasm_tempfile, opts, r, "invalid"
                )
            elif re.match(r"^\(register\b.*", form):
                # get module's new name from the register cmd
                quoted = re.search(r"\"(.*?)\"", form)
                name_new = quoted.group(1) if quoted else ""
                if not name_new:
                    # there is no name defined in register cmd
                    raise CaseFailure(f"Not following register cmd pattern {form}")

                # assumption
                # - There exists a module in the form of (module $name).
                # - The nearest module in the form of (module), without $name, is the candidate for registration.
                recently_wasm = recently_added_wasm(temp_file_repo)
                if not name_new in temp_module_table:
                    print(temp_file_repo)
                    print(
                        f"Module {name_new} is not found in temp_module_table. use the nearest module {recently_wasm}"
                    )

                for_registration = temp_module_table.get(name_new, recently_wasm)
                assert os.path.exists(for_registration), (
                    f"module {for_registration} is not found"
                )

                new_module = os.path.join(run_temp_dir, name_new + ".wasm")
                # for_registration(tmpfile) --copy-> name_new.wasm
                shutil.copyfile(for_registration, new_module)

                # add new_module copied from the old into temp_file_repo[]
                temp_file_repo.append(new_module)
            else:
                raise CaseFailure(f"unrecognized form '{form[0:40]}...'")
    except Exception as e:  # noqa: BLE001 - whatever ends a case fails it
        traceback.print_exc()
        print(f"THE FINAL EXCEPTION IS {e}")
        ret_code = 101
    else:
        ret_code = 0
    finally:
        # most runtimes that refuse a module are only ended here
        for runner in list(live_runners):
            runner.cleanup()
        if runtime_failures:
            print("THE RUNTIME FAILED OUT OF ITS ANSWERS:")
            for failure in runtime_failures:
                print("  " + failure)
            ret_code = 103

        if opts.no_cleanup:
            log(f"Leaving {run_temp_dir}")
        else:
            log(f"Removing {run_temp_dir}")
            try:
                shutil.rmtree(run_temp_dir)
            except OSError as e:
                print(f"Failed to remove tempfiles: {e}")
                if ret_code == 0:
                    ret_code = 104

        log(f"### End testing {case_file} with {ret_code}")
        sys.exit(ret_code)
