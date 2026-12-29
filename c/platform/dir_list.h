/*
 * Copyright (C) 2026 The authors of swasm.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The entries of a directory, all read at the start of a list, for a system
   with no place in a directory that stays the same while its files come and go.
   The place that a guest sees is an index of them. */

#ifndef _DIR_LIST_H
#define _DIR_LIST_H

#include "platform/platform_api_extension.h"

struct dir_list_entry {
    __wasi_inode_t inode;
    /* where its name starts in `names` */
    uint32 name;
    __wasi_filetype_t type;
};

/* One with only zeros is empty, and was not read */
struct dir_list {
    bool is_read;
    __wasi_dircookie_t place;
    struct dir_list_entry *entries;
    uint32 count, entries_size;
    char *names;
    uint32 names_used, names_size;
};

/* Go back to the start, where the entries are read again */
void
dir_list_rewind(struct dir_list *list);

/* Say whether there was memory for it */
bool
dir_list_add(struct dir_list *list, __wasi_inode_t inode,
             __wasi_filetype_t type, const char *name);

/* Give the entry at the place, which goes on, or a name that is NULL at the
   end. The first time `fill` adds all the entries of `context`. */
__wasi_errno_t
dir_list_read(struct dir_list *list,
              __wasi_errno_t (*fill)(void *context, struct dir_list *list),
              void *context, __wasi_dirent_t *entry, const char **name);

void
dir_list_free(struct dir_list *list);

#endif /* end of _DIR_LIST_H */
