// Copyright (C) 2019 Intel Corporation.  All rights reserved.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

import gleam/int
import gleam/io

fn safe(q, c, d) {
  case q {
    [] -> True
    [x, ..r] -> x != c && x - c != d && c - x != d && safe(r, c, d + 1)
  }
}

fn place(q, r, n, c, t) {
  case r == n, c == n {
    True, _ -> t + 1
    _, True -> t
    _, _ ->
      case safe(q, c, 1) {
        True -> place(q, r, n, c + 1, place([c, ..q], r + 1, n, 0, t))
        False -> place(q, r, n, c + 1, t)
      }
  }
}

fn fib(n) {
  case n < 2 {
    True -> n
    False -> fib(n - 1) + fib(n - 2)
  }
}

pub fn main() {
  io.println(int.to_string(place([], 0, 10, 0, 0)) <> " " <> int.to_string(fib(32)))
}
