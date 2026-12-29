// Copyright (C) 2019 Intel Corporation.  All rights reserved.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

import gleam/int
import gleam/io
import gleam/list
import gleam/order
import gleam/string

type Person {
  Person(name: String, age: Int)
}

fn people(i, s, l) {
  case i {
    0 -> #(l, s)
    _ -> {
      let s = { s * 137 + 1021 } % 1_048_573
      people(i - 1, s, [
        Person("p" <> int.to_string(s / 7 % 9999), s / 5 % 90),
        ..l
      ])
    }
  }
}

fn rounds(i, s, h) {
  case i {
    0 -> h
    _ -> {
      let #(l, s) = people(20_000, s, [])
      let l =
        list.sort(l, fn(a, b) {
          string.compare(a.name, b.name)
          |> order.lazy_break_tie(fn() { int.compare(a.age, b.age) })
        })
      let ages = l |> list.filter(fn(p) { p.age > 30 }) |> list.map(fn(p) { p.age })
      let assert Ok(p) = list.drop(l, 777) |> list.first
      rounds(i - 1, s, h + p.age + list.length(ages) + int.sum(ages))
    }
  }
}

pub fn main() {
  io.println(int.to_string(rounds(3, 2, 0)))
}
