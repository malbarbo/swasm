# qemu: `pwritev` and `preadv` with no buffer accept a negative offset

**Kind:** another result than that of Linux.
**Component:** `qemu-user`, the system calls `pwritev` and `preadv`.
**Version:** 10.2.4, for AArch64. No other was tried.
**Reported:** no.
**Found:** by `tests/api/files.rs`, in the shell `.#aarch64`.

## Reproduce

In the shell `.#aarch64`:

```sh
$CC_aarch64_unknown_linux_musl -static empty_vector.c -o empty_vector
$CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_RUNNER empty_vector
```

The program calls the two with a list of no buffer and the offset -1.

| | result |
|---|---|
| `qemu-aarch64` 10.2.4 | 0, with no error |
| Linux on x86-64 | -1, with `EINVAL` |

## What this repository does

The test `a_call_with_no_buffer_checks_its_other_arguments` fails under qemu. It passes on
the machine of the CI, which is AArch64.
