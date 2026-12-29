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

/* Go back to the start, and drop the entries, to read them again */
void
dir_list_clear(struct dir_list *list);

void
dir_list_drop_entries(struct dir_list *list);

/* Say whether there was memory for it */
bool
dir_list_add(struct dir_list *list, __wasi_inode_t inode,
             __wasi_filetype_t type, const char *name);

/* The name of the entry at the place, which goes on, or NULL at the end */
const char *
dir_list_next(struct dir_list *list, __wasi_dirent_t *entry);

void
dir_list_free(struct dir_list *list);

#endif /* end of _DIR_LIST_H */
