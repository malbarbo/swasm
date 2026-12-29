// Copyright (C) 2019 Intel Corporation.  All rights reserved.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

import gleam/dict
import gleam/int
import gleam/io
import gleam/list
import gleam/option.{None, Some}
import gleam/string

fn next(s) {
  { s * 137 + 1021 } % 1_048_573
}

fn letter(n) {
  case n {
    0 -> "a"
    1 -> "b"
    2 -> "c"
    3 -> "d"
    4 -> "e"
    5 -> "f"
    6 -> "g"
    7 -> "h"
    8 -> "i"
    9 -> "j"
    10 -> "k"
    11 -> "l"
    12 -> "m"
    13 -> "n"
    14 -> "o"
    15 -> "p"
    16 -> "q"
    17 -> "r"
    18 -> "s"
    19 -> "t"
    20 -> "u"
    21 -> "v"
    22 -> "w"
    23 -> "x"
    24 -> "y"
    _ -> "z"
  }
}

fn word(n, s, w) {
  case n {
    0 -> #(w, s)
    _ -> {
      let s = next(s)
      word(n - 1, s, w <> letter(s / 7 % 26))
    }
  }
}

fn count(i, s, d) {
  case i {
    0 -> d
    _ -> {
      let s = next(s)
      let #(w, s) = word(2 + s / 7 % 3, s, "")
      count(i - 1, s, dict.upsert(d, w, fn(o) {
        case o {
          Some(n) -> n + 1
          None -> 1
        }
      }))
    }
  }
}

pub fn main() {
  let d = count(100_000, 1, dict.new())
  let h =
    dict.to_list(d)
    |> list.sort(fn(a, b) { string.compare(a.0, b.0) })
    |> list.fold(0, fn(h, p) {
      { h * 31 + string.length(p.0) + p.1 } % 1_000_003
    })
  io.println(int.to_string(dict.size(d)) <> " " <> int.to_string(h))
}
