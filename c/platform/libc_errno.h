/*
 * Copyright (C) 2023 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#ifndef WASI_ERRNO_H
#define WASI_ERRNO_H

#include "platform/platform_wasi_types.h"

// Converts an errno error code to a WASI error code.
__wasi_errno_t
convert_errno(int error);

// Says in words an error of the opening of a directory of the host. NULL for an
// error that it is not known to give.
const char *
wasi_errno_text(__wasi_errno_t error);

#endif /* end of WASI_ERRNO_H */