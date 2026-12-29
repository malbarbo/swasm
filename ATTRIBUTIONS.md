# Attributions

swasm has code of other projects. The header of each file says who has its
copyright, and a file that was changed says so there. These files have no place
for that note, and were changed too:

- `tests/spec/gc_ignore_cases.patch`
- `tests/spec/memory64_ignore_cases.patch`
- `tests/spec/thread_proposal_ignore_cases.patch`
- `tests/unit/README.md`
- `tests/unit/gc/wasm-apps/nested_struct_field_any.wasm`

| What | Where | Licence |
| --- | --- | --- |
| [WAMR](https://github.com/bytecodealliance/wasm-micro-runtime), commit `198b8691` | `c/`, `cmake/`, `tests/` | Apache-2.0 with the LLVM exception: `LICENSE` |
| [wasm-c-api](https://github.com/WebAssembly/wasm-c-api) | `c/include/wasm_c_api.h` | Apache-2.0: `LICENSE` |
| [Wasmtime](https://github.com/bytecodealliance/wasmtime), its WASI in C | `c/wasi/src/`, `c/wasi/include/` | Apache-2.0 with the LLVM exception: `LICENSE` |
| cloudabi-utils, of Nuxi, from which that WASI comes | `c/wasi/src/` | BSD-2-Clause: `c/wasi/src/LICENSE` |
| CloudABI, of Nuxi, from which its header comes | `c/wasi/include/` | CC0-1.0: `c/wasi/include/LICENSE` |
| [wac](https://github.com/kanaka/wac), Copyright (C) Joel Martin | `tests/spec/runtest.py` | MPL-2.0: `tests/spec/LICENSE` |

The approach of the fast interpreter of WAMR, to compute the place of each
operand before the program runs, was inspired by
[wasm3](https://github.com/wasm3/wasm3).

## The notice for a program that contains swasm

`runtest.py` is only in the tests, so a binary has nothing of it. The licence of
`c/wasi/src/` asks for this text in the documentation of a binary, or in what
comes with it:

    All code is distributed under the following license:

      Copyright (c) 2015 Nuxi, https://nuxi.nl/

      Redistribution and use in source and binary forms, with or without
      modification, are permitted provided that the following conditions
      are met:
      1. Redistributions of source code must retain the above copyright
         notice, this list of conditions and the following disclaimer.
      2. Redistributions in binary form must reproduce the above copyright
         notice, this list of conditions and the following disclaimer in the
         documentation and/or other materials provided with the distribution.

      THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
      ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
      IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
      ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
      FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
      DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
      OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
      HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
      LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
      OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
      SUCH DAMAGE.
