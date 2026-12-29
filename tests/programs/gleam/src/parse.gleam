// Copyright (C) 2019 Intel Corporation.  All rights reserved.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

import gleam/dict.{type Dict}
import gleam/int
import gleam/io
import gleam/result
import gleam/string

type Expr {
  Num(Int)
  Var(String)
  Bin(String, Expr, Expr)
}

fn skip(s: List(String)) -> List(String) {
  case s {
    [" ", ..r] -> skip(r)
    _ -> s
  }
}

fn expr(s) -> #(Expr, List(String)) {
  let #(a, s) = term(s)
  expr_loop(a, skip(s))
}

fn expr_loop(a, s) {
  case s {
    ["+" as o, ..r] | ["-" as o, ..r] -> {
      let #(b, r) = term(r)
      expr_loop(Bin(o, a, b), skip(r))
    }
    _ -> #(a, s)
  }
}

fn term(s) -> #(Expr, List(String)) {
  let #(a, s) = factor(skip(s))
  term_loop(a, skip(s))
}

fn term_loop(a, s) {
  case s {
    ["*" as o, ..r] | ["/" as o, ..r] -> {
      let #(b, r) = factor(skip(r))
      term_loop(Bin(o, a, b), skip(r))
    }
    _ -> #(a, s)
  }
}

fn factor(s) -> #(Expr, List(String)) {
  case s {
    ["(", ..r] -> {
      let #(a, r) = expr(r)
      case skip(r) {
        [_, ..r] -> #(a, r)
        [] -> #(a, [])
      }
    }
    _ -> {
      let #(w, r) = word(s, "")
      case int.parse(w) {
        Ok(n) -> #(Num(n), r)
        Error(_) -> #(Var(w), r)
      }
    }
  }
}

fn word(s, acc) {
  case s {
    [" ", ..] | ["+", ..] | ["-", ..] | ["*", ..] | ["/", ..] | [")", ..] | [] ->
      #(acc, s)
    [c, ..r] -> word(r, acc <> c)
  }
}

fn ev(e: Expr, env: Dict(String, Int)) -> Int {
  case e {
    Num(v) -> v
    Var(n) -> dict.get(env, n) |> result.unwrap(0)
    Bin(o, a, b) -> {
      let x = ev(a, env)
      let y = ev(b, env)
      case o {
        "+" -> x + y
        "-" -> x - y
        "*" -> x * y
        _ -> x / y
      }
    }
  }
}

fn evals(j, e, env, r) {
  case j {
    5 -> r
    _ -> evals(j + 1, e, env, r + ev(e, dict.insert(env, "x", j)))
  }
}

fn loop(k, env, r) {
  case k {
    20_000 -> r
    _ -> {
      let s = "(x + " <> int.to_string(k) <> ") * (yy - 12) / 3 + foo*(2+x*x) - 99"
      let #(e, _) = expr(string.to_graphemes(s))
      loop(k + 1, env, evals(0, e, env, r))
    }
  }
}

pub fn main() {
  let env = dict.from_list([#("x", 3), #("yy", 7)])
  io.println(int.to_string(loop(0, env, 0)))
}
