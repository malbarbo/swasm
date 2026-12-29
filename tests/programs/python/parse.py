# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

from dataclasses import dataclass


@dataclass
class Num:
    v: int


@dataclass
class Var:
    n: str


@dataclass
class Bin:
    op: str
    a: "Num | Var | Bin"
    b: "Num | Var | Bin"


class Parser:
    s: str
    i: int

    def __init__(self, s: str) -> None:
        self.s = s
        self.i = 0

    def peek(self) -> str:
        while self.i < len(self.s) and self.s[self.i] == " ":
            self.i += 1
        if self.i < len(self.s):
            return self.s[self.i]
        return ""

    def expr(self) -> Num | Var | Bin:
        a = self.term()
        c = self.peek()
        while c == "+" or c == "-":
            self.i += 1
            a = Bin(c, a, self.term())
            c = self.peek()
        return a

    def term(self) -> Num | Var | Bin:
        a = self.factor()
        c = self.peek()
        while c == "*" or c == "/":
            self.i += 1
            a = Bin(c, a, self.factor())
            c = self.peek()
        return a

    def factor(self) -> Num | Var | Bin:
        c = self.peek()
        if c == "(":
            self.i += 1
            e = self.expr()
            self.peek()
            self.i += 1
            return e
        b = self.i
        if "0" <= c <= "9":
            while self.i < len(self.s) and "0" <= self.s[self.i] <= "9":
                self.i += 1
            return Num(int(self.s[b : self.i]))
        while self.i < len(self.s) and "a" <= self.s[self.i] <= "z":
            self.i += 1
        return Var(self.s[b : self.i])


def ev(e: Num | Var | Bin, env: dict[str, int]) -> int:
    if isinstance(e, Num):
        return e.v
    if isinstance(e, Var):
        if e.n in env:
            return env[e.n]
        return 0
    x = ev(e.a, env)
    y = ev(e.b, env)
    if e.op == "+":
        return x + y
    if e.op == "-":
        return x - y
    if e.op == "*":
        return x * y
    if y == 0:
        return 0
    return x // y


def main() -> None:
    r = 0
    env: dict[str, int] = {"x": 3, "yy": 7}
    for k in range(20000):
        e = Parser("(x + " + str(k) + ") * (yy - 12) / 3 + foo*(2+x*x) - 99").expr()
        for j in range(5):
            env["x"] = j
            r = (r + ev(e, env)) % 1000003
    print(r)


main()
