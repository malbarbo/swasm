# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

from dataclasses import dataclass


@dataclass
class Person:
    name: str
    age: int


def less(a: Person, b: Person) -> bool:
    if a.name != b.name:
        return a.name < b.name
    return a.age < b.age


def merge_sort(p: list[Person]) -> list[Person]:
    if len(p) < 2:
        return p
    m = len(p) // 2
    a = merge_sort(p[:m])
    b = merge_sort(p[m:])
    r: list[Person] = []
    i = 0
    j = 0
    while i < len(a) and j < len(b):
        if less(b[j], a[i]):
            r.append(b[j])
            j += 1
        else:
            r.append(a[i])
            i += 1
    while i < len(a):
        r.append(a[i])
        i += 1
    while j < len(b):
        r.append(b[j])
        j += 1
    return r


def main() -> None:
    seed = 2
    h = 0
    for _ in range(3):
        people: list[Person] = []
        for _ in range(20000):
            seed = (seed * 137 + 1021) % 1048573
            people.append(Person("p" + str(seed // 7 % 9999), seed // 5 % 90))
        s = merge_sort(people)
        ages = [p.age for p in s if p.age > 30]
        h += s[777].age + len(ages) + sum(ages)
    print(h)


main()
