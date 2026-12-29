/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#ifndef _STRING_OBJECT_H_
#define _STRING_OBJECT_H_

#include "interp/wasm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum EncodingFlag {
    UTF8,
    WTF8,
    WTF16,
    LOSSY_UTF8,
} EncodingFlag;

typedef enum StringViewType {
    STRING_VIEW_WTF8,
    STRING_VIEW_WTF16,
    STRING_VIEW_ITER,
} StringViewType;

typedef enum ErrorCode {
    Insufficient_Space = -3,
    Encode_Fail = -2,
    Isolated_Surrogate = -1,
} ErrorCode;

/******************* gc finalizer *****************/
void
wasm_string_destroy(WASMString str_obj);

/******************* opcode functions *****************/

/* string.const */
WASMString
wasm_string_new_const(const char *content, uint32 length);

/* string.new_xx8/new_wtf16 */
/* string.new_xx8_array */
/* string.new_wtf16_array */
WASMString
wasm_string_new_with_encoding(void *addr, uint32 count, EncodingFlag flag);

/* string.measure: the code units, bytes or WTF-16 code units of 2 bytes,
   that wasm_string_encode writes of the whole string with the flag; the
   interpreters check the room for that many before they encode. With WTF8
   it is also the length that a WTF-8 view counts its positions in, measured
   at each encode, slice and advance of one: it should be cheap. */
int32
wasm_string_measure(WASMString str_obj, EncodingFlag flag);

/* stringview_wtf16.length */
int32
wasm_string_wtf16_get_length(WASMString str_obj);

/* string.encode_xx8 */
/* string.encode_wtf16 */
/* stringview_wtf8.encode_xx */
/* stringview_wtf16.encode */
/* string.encode_xx8_array */
/* string.encode_wtf16_array */
/* Write no more than count code units from pos to addr: the interpreters
   check that count of them fits there, and no more */
int32
wasm_string_encode(WASMString str_obj, uint32 pos, uint32 count, void *addr,
                   uint32 *next_pos, EncodingFlag flag);

/* string.concat */
WASMString
wasm_string_concat(WASMString str_obj1, WASMString str_obj2);

/* string.eq */
int32
wasm_string_eq(WASMString str_obj1, WASMString str_obj2);

/* string.is_usv_sequence */
int32
wasm_string_is_usv_sequence(WASMString str_obj);

/* string.as_wtf8 */
/* string.as_wtf16 */
/* string.as_iter */
/* A view lives on its own: the string's object may be collected, and the
   string destroyed, as soon as this returns, before the view has its
   object. A view that shares the string's data keeps it alive itself, as
   it must anyway for a view that outlives the string. */
WASMString
wasm_string_create_view(WASMString str_obj, StringViewType type);

/* stringview_wtf8.advance */
/* stringview_iter.advance */
/* The position count bytes after pos in a WTF-8 view, with target_pos NULL,
   or count code points after it in an iterator, with target_pos the code
   points it advanced; no further than the end. The interpreters (not yet
   AOT) clamp pos to the WTF-8 measure of a WTF-8 view; the implementation
   moves it to a code point boundary and stops on one, as the proposal
   says. That of an iterator is 0 or one that this function or
   wasm_string_rewind gave. */
int32
wasm_string_advance(WASMString str_obj, uint32 pos, uint32 count,
                    uint32 *target_pos);

/* stringview_wtf8.slice */
/* stringview_wtf16.slice */
/* stringview_iter.slice */
/* The interpreters (not yet AOT) clamp start and end to the view, the WTF-8
   measure or the WTF-16 length, with start no later than end; a WTF-8 view
   moves them to code point boundaries, as the proposal says. Of an iterator,
   start is its position and end the one wasm_string_advance gave from it. Like
   a view, the slice lives on its own. */
WASMString
wasm_string_slice(WASMString str_obj, uint32 start, uint32 end,
                  StringViewType type);

/* stringview_wtf16.get_codeunit */
int16
wasm_string_get_wtf16_codeunit(WASMString str_obj, int32 pos);

/* stringview_iter.next */
/* The code point at pos, or -1 at the end. The interpreters (not yet AOT)
   then move the iterator one code point on with wasm_string_advance, which
   must move past a code point this function gave: if it fails, the iterator
   stays where it was. So each next decodes the code point twice. */
uint32
wasm_string_next_codepoint(WASMString str_obj, uint32 pos);

/* stringview_iter.rewind */
uint32
wasm_string_rewind(WASMString str_obj, uint32 pos, uint32 count,
                   uint32 *target_pos);

/******************* application functions *****************/

void
wasm_string_dump(WASMString str_obj);

#ifdef __cplusplus
} /* end of extern "C" */
#endif

#endif /* end of _STRING_OBJECT_H_ */
