/*
 * Copyright (C) 2026 The authors of swasm.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "platform/dir_list.h"

/* Make room for `needed` bytes in `*block`, which has `*size` */
static bool
grow_block(void **block, uint32 *size, uint64 needed)
{
    uint64 new_size = *size > 0 ? *size : 1024;
    void *grown;

    if (needed <= *size)
        return true;
    while (new_size < needed)
        new_size *= 2;
    if (new_size > UINT32_MAX || !(grown = BH_MALLOC((uint32)new_size)))
        return false;
    if (*block != NULL) {
        memcpy(grown, *block, *size);
        BH_FREE(*block);
    }
    *block = grown;
    *size = (uint32)new_size;
    return true;
}

void
dir_list_clear(struct dir_list *list)
{
    list->place = __WASI_DIRCOOKIE_START;
    dir_list_drop_entries(list);
}

void
dir_list_drop_entries(struct dir_list *list)
{
    list->is_read = false;
    list->count = list->names_used = 0;
}

bool
dir_list_add(struct dir_list *list, __wasi_inode_t inode,
             __wasi_filetype_t type, const char *name)
{
    size_t length = strlen(name) + 1;

    if (!grow_block((void **)&list->entries, &list->entries_size,
                    (list->count + (uint64)1) * sizeof(*list->entries))
        || !grow_block((void **)&list->names, &list->names_size,
                       list->names_used + (uint64)length))
        return false;
    list->entries[list->count++] =
        (struct dir_list_entry){ .inode = inode,
                                 .name = list->names_used,
                                 .type = type };
    memcpy(list->names + list->names_used, name, length);
    list->names_used += (uint32)length;
    return true;
}

const char *
dir_list_next(struct dir_list *list, __wasi_dirent_t *entry)
{
    if (list->place >= list->count)
        return NULL;

    const struct dir_list_entry *listed = &list->entries[list->place++];
    const char *name = list->names + listed->name;

    entry->d_next = list->place;
    entry->d_ino = listed->inode;
    entry->d_type = listed->type;
    entry->d_namlen = (__wasi_dirnamlen_t)strlen(name);
    return name;
}

void
dir_list_free(struct dir_list *list)
{
    if (list->entries != NULL)
        BH_FREE(list->entries);
    if (list->names != NULL)
        BH_FREE(list->names);
}
