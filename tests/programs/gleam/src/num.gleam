// Copyright (C) 2019 Intel Corporation.  All rights reserved.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

import gleam/float
import gleam/int
import gleam/io

fn mandel(x, y, cx, cy, n) -> Int {
  case n < 200 && x *. x +. y *. y <. 4.0 {
    True -> mandel(x *. x -. y *. y +. cx, 2.0 *. x *. y +. cy, cx, cy, n + 1)
    False -> n
  }
}

fn grid(i, t) {
  case i < 160_000 {
    False -> t
    True -> {
      let cx = int.to_float(i % 400) /. 160.0 -. 2.0
      let cy = int.to_float(i / 400) /. 160.0 -. 1.25
      grid(i + 1, t + mandel(0.0, 0.0, cx, cy, 0))
    }
  }
}

fn collatz(n, c) -> Int {
  case n {
    1 -> c
    _ if n % 2 == 0 -> collatz(n / 2, c + 1)
    _ -> collatz(3 * n + 1, c + 1)
  }
}

fn longest(i, m) {
  case i {
    0 -> m
    _ -> longest(i - 1, int.max(m, collatz(i, 0)))
  }
}

pub fn main() {
  io.println(int.to_string(grid(0, 0)))
  io.println(int.to_string(longest(100_000, 0)))
  io.println(float.to_string(0.5))
}
