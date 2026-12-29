# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception


def main() -> None:
    seed = 1
    counts: dict[str, int] = {}
    for _ in range(100000):
        w = ""
        seed = (seed * 137 + 1021) % 1048573
        for _ in range(2 + seed // 7 % 3):
            seed = (seed * 137 + 1021) % 1048573
            w += chr(97 + seed // 7 % 26)
        if w in counts:
            counts[w] += 1
        else:
            counts[w] = 1
    h = 0
    for w in sorted(counts):
        h = (h * 31 + len(w) + counts[w]) % 1000003
    print(len(counts), h)


main()
