/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#ifndef _BH_PLATFORM_H
#define _BH_PLATFORM_H

#include "platform/platform_common.h"
#include "platform/platform_api_vmcore.h"
#include "platform/platform_api_extension.h"
#include "util/bh_assert.h"
#include "util/bh_common.h"
#include "util/bh_hashmap.h"
#include "util/bh_list.h"
#include "util/bh_log.h"
#include "util/bh_queue.h"
#include "util/bh_vector.h"

/**
 * WA_MALLOC/WA_FREE need to be redefined for both
 * runtime native and WASM app respectively.
 *
 * Some source files are shared for building native and WASM,
 * and this the mem allocator API for these files.
 *
 * Here we define it for the native world
 */
#ifndef WA_MALLOC
#define WA_MALLOC wasm_runtime_malloc
#endif

#ifndef WA_FREE
#define WA_FREE wasm_runtime_free
#endif

#endif /* #ifndef _BH_PLATFORM_H */
