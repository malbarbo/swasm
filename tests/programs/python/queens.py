# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception


def safe(q: list[int], c: int) -> bool:
    r = len(q)
    for i in range(r):
        d = q[i] - c
        if d == 0 or d == r - i or d == i - r:
            return False
    return True


def place(q: list[int], n: int) -> int:
    if len(q) == n:
        return 1
    t = 0
    for c in range(n):
        if safe(q, c):
            q.append(c)
            t += place(q, n)
            q.pop()
    return t


def fib(n: int) -> int:
    if n < 2:
        return n
    return fib(n - 1) + fib(n - 2)


print(place([], 9), fib(32))
