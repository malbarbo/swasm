# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception


def main() -> None:
    n = 100
    a = [[float(i + j) for j in range(n)] for i in range(n)]
    b = [[float(i - j) for j in range(n)] for i in range(n)]
    t = 0.0
    for i in range(n):
        for j in range(n):
            s = 0.0
            for k in range(n):
                s += a[i][k] * b[k][j]
            t += s
    print(t)
    size = 1000000
    sieve = [True] * size
    c = 0
    for i in range(2, size):
        if sieve[i]:
            c += 1
            j = i + i
            while j < size:
                sieve[j] = False
                j += i
    print(c)


main()
