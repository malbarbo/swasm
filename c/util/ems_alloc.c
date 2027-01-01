/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include "util/ems_gc_internal.h"

#if WASM_ENABLE_GC != 0
#define LOCK_HEAP(heap)                                                \
    do {                                                               \
        if (!heap->is_doing_reclaim)                                   \
            /* If the heap is doing reclaim, it must have been locked, \
            we should not lock the heap again. */                      \
            os_mutex_lock(&heap->lock);                                \
    } while (0)
#define UNLOCK_HEAP(heap)                                              \
    do {                                                               \
        if (!heap->is_doing_reclaim)                                   \
            /* If the heap is doing reclaim, it must have been locked, \
               and will be unlocked after reclaim, we should not       \
               unlock the heap again. */                               \
            os_mutex_unlock(&heap->lock);                              \
    } while (0)
#else
#define LOCK_HEAP(heap) os_mutex_lock(&heap->lock)
#define UNLOCK_HEAP(heap) os_mutex_unlock(&heap->lock)
#endif

static inline bool
hmu_is_in_heap(void *hmu, gc_uint8 *heap_base_addr, gc_uint8 *heap_end_addr)
{
    gc_uint8 *addr = (gc_uint8 *)hmu;
    return (addr >= heap_base_addr && addr < heap_end_addr) ? true : false;
}

/* The slot of p's parent that points to p, or NULL if none does */
static inline hmu_tree_node_t **
parent_slot(hmu_tree_node_t *p)
{
    /* Don't use `&p->parent->right` to avoid compiler warning */
    uint8 *parent = (uint8 *)p->parent;

    if (p == p->parent->right)
        return (hmu_tree_node_t **)(parent + offsetof(hmu_tree_node_t, right));
    if (p == p->parent->left)
        return (hmu_tree_node_t **)(parent + offsetof(hmu_tree_node_t, left));
    return NULL;
}

/**
 * Remove a node from the tree it belongs to
 *
 * @param p the node to remove, can not be NULL, can not be the ROOT node
 *        the node will be removed from the tree, and the left, right and
 *        parent pointers of the node @p will be set to be NULL. Other fields
 *        won't be touched. The tree will be re-organized so that the order
 *        conditions are still satisfied.
 */
static bool
remove_tree_node(gc_heap_t *heap, hmu_tree_node_t *p)
{
    hmu_tree_node_t *q = NULL, **slot = NULL;
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    hmu_tree_node_t *root = heap->kfc_tree_root, *parent;
    gc_uint8 *base_addr = heap->base_addr;
    gc_uint8 *end_addr = base_addr + heap->current_size;
#endif

    bh_assert(p);

#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    parent = p->parent;
    if (!parent || p == root /* p can not be the ROOT node */
        || !hmu_is_in_heap(p, base_addr, end_addr)
        || (parent != root && !hmu_is_in_heap(parent, base_addr, end_addr))) {
        goto fail;
    }
#endif

    /* get the slot which holds pointer to node p; p should be a child of
       its parent */
    if (!(slot = parent_slot(p)))
        goto fail;

    /**
     * algorithms used to remove node p
     * case 1: if p has no left child, replace p with its right child
     * case 2: if p has no right child, replace p with its left child
     * case 3: otherwise, find p's predecessor, remove it from the tree
     *         and replace p with it.
     * use predecessor can keep the left <= root < right condition.
     */

    if (!p->left) {
        /* move right child up*/
        *slot = p->right;
        if (p->right) {
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
            if (!hmu_is_in_heap(p->right, base_addr, end_addr)) {
                goto fail;
            }
#endif
            p->right->parent = p->parent;
        }

        p->left = p->right = p->parent = NULL;
        return true;
    }

    if (!p->right) {
        /* move left child up*/
        *slot = p->left;
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
        if (!hmu_is_in_heap(p->left, base_addr, end_addr)) {
            goto fail;
        }
#endif
        /* p->left can never be NULL unless it is corrupted. */
        p->left->parent = p->parent;

        p->left = p->right = p->parent = NULL;
        return true;
    }

    /* both left & right exist, find p's predecessor at first*/
    q = p->left;
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    if (!hmu_is_in_heap(q, base_addr, end_addr)) {
        goto fail;
    }
#endif
    while (q->right) {
        q = q->right;
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
        if (!hmu_is_in_heap(q, base_addr, end_addr)) {
            goto fail;
        }
#endif
    }

    /* remove from the tree*/
    if (!remove_tree_node(heap, q))
        return false;

    *slot = q;
    q->parent = p->parent;
    q->left = p->left;
    q->right = p->right;
    if (q->left) {
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
        if (!hmu_is_in_heap(q->left, base_addr, end_addr)) {
            goto fail;
        }
#endif
        q->left->parent = q;
    }
    if (q->right) {
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
        if (!hmu_is_in_heap(q->right, base_addr, end_addr)) {
            goto fail;
        }
#endif
        q->right->parent = q;
    }

    p->left = p->right = p->parent = NULL;

    return true;
fail:
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    heap->is_heap_corrupted = true;
#endif
    return false;
}

/**
 * Remove a large free chunk from the tree or from the list of its size
 *
 * @param p the chunk to remove; if it is the node of its size in the tree,
 *        the next chunk of that size takes its place there
 */
static bool
remove_tree_chunk(gc_heap_t *heap, hmu_tree_node_t *p)
{
    hmu_tree_node_t *q = p->next, *parent = p->parent, **slot;
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    gc_uint8 *base_addr = heap->base_addr;
    gc_uint8 *end_addr = base_addr + heap->current_size;

    if (!hmu_is_in_heap(p, base_addr, end_addr)
        || (q && !hmu_is_in_heap(q, base_addr, end_addr))
        || (p->prev && !hmu_is_in_heap(p->prev, base_addr, end_addr))) {
        heap->is_heap_corrupted = true;
        return false;
    }
#endif

    if (p->prev) {
        /* a chunk of a list */
        p->prev->next = q;
        if (q)
            q->prev = p->prev;
        p->next = p->prev = NULL;
        return true;
    }
    if (!q)
        return remove_tree_node(heap, p);

    /* the next chunk of the size takes the place of the node */
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    if (!parent || p == heap->kfc_tree_root
        || (parent != heap->kfc_tree_root
            && !hmu_is_in_heap(parent, base_addr, end_addr))
        || (p->left && !hmu_is_in_heap(p->left, base_addr, end_addr))
        || (p->right && !hmu_is_in_heap(p->right, base_addr, end_addr))) {
        heap->is_heap_corrupted = true;
        return false;
    }
#endif
    if (!(slot = parent_slot(p))) {
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
        heap->is_heap_corrupted = true;
#endif
        return false;
    }
    *slot = q;
    q->prev = NULL;
    q->left = p->left;
    q->right = p->right;
    q->parent = parent;
    if (q->left)
        q->left->parent = q;
    if (q->right)
        q->right->parent = q;
    p->left = p->right = p->parent = p->next = NULL;
    return true;
}

static bool
unlink_hmu(gc_heap_t *heap, hmu_t *hmu)
{
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    gc_uint8 *base_addr, *end_addr;
#endif
    gc_size_t size;

    bh_assert(gci_is_heap_valid(heap));
    bh_assert(hmu && (gc_uint8 *)hmu >= heap->base_addr
              && (gc_uint8 *)hmu < heap->base_addr + heap->current_size);

#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    if (hmu_get_ut(hmu) != HMU_FC) {
        heap->is_heap_corrupted = true;
        return false;
    }
#endif

#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    base_addr = heap->base_addr;
    end_addr = base_addr + heap->current_size;
#endif
    size = hmu_get_size(hmu);

    if (HMU_IS_FC_NORMAL(size)) {
        uint32 node_idx = size >> 3;
        hmu_normal_node_t *node_prev = NULL, *node_next;
        hmu_normal_node_t *node = heap->kfc_normal_list[node_idx].next;

        while (node) {
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
            if (!hmu_is_in_heap(node, base_addr, end_addr)) {
                heap->is_heap_corrupted = true;
                return false;
            }
#endif
            node_next = get_hmu_normal_node_next(node);
            if ((hmu_t *)node == hmu) {
                if (!node_prev) /* list head */
                    heap->kfc_normal_list[node_idx].next = node_next;
                else
                    set_hmu_normal_node_next(node_prev, node_next);
                break;
            }
            node_prev = node;
            node = node_next;
        }

        if (!node) {
            LOG_ERROR("[GC_ERROR]couldn't find the node in the normal list\n");
        }
    }
    else {
        if (!remove_tree_chunk(heap, (hmu_tree_node_t *)hmu))
            return false;
    }
    return true;
}

static void
hmu_set_free_size(hmu_t *hmu)
{
    gc_size_t size;
    bh_assert(hmu && hmu_get_ut(hmu) == HMU_FC);

    size = hmu_get_size(hmu);
    *((uint32 *)((char *)hmu + size) - 1) = size;
}

/**
 * Add free chunk back to KFC
 *
 * @param heap should not be NULL and it should be a valid heap
 * @param hmu should not be NULL and it should be a HMU of length @size inside
 *        @heap hmu should be 8-bytes aligned
 * @param size should be positive and multiple of 8
 *        hmu with size @size will be added into KFC as a new FC.
 */
bool
gci_add_fc(gc_heap_t *heap, hmu_t *hmu, gc_size_t size)
{
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    gc_uint8 *base_addr, *end_addr;
#endif
    hmu_normal_node_t *np = NULL;
    hmu_tree_node_t *root = NULL, *tp = NULL, *node = NULL;
    uint32 node_idx;

    bh_assert(gci_is_heap_valid(heap));
    bh_assert(hmu && (gc_uint8 *)hmu >= heap->base_addr
              && (gc_uint8 *)hmu < heap->base_addr + heap->current_size);
    bh_assert(((gc_uint32)(uintptr_t)hmu_to_obj(hmu) & 7) == 0);
    bh_assert(size > 0
              && ((gc_uint8 *)hmu) + size
                     <= heap->base_addr + heap->current_size);
    bh_assert(!(size & 7));

#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    base_addr = heap->base_addr;
    end_addr = base_addr + heap->current_size;
#endif

    hmu_set_ut(hmu, HMU_FC);
    hmu_set_size(hmu, size);
    hmu_set_free_size(hmu);

    if (HMU_IS_FC_NORMAL(size)) {
        np = (hmu_normal_node_t *)hmu;
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
        if (!hmu_is_in_heap(np, base_addr, end_addr)) {
            heap->is_heap_corrupted = true;
            return false;
        }
#endif

        node_idx = size >> 3;
        set_hmu_normal_node_next(np, heap->kfc_normal_list[node_idx].next);
        heap->kfc_normal_list[node_idx].next = np;
        return true;
    }

    /* big block */
    node = (hmu_tree_node_t *)hmu;
    node->size = size;
    node->left = node->right = node->parent = NULL;
    node->next = node->prev = NULL;

    /* find proper node to link this new node to */
    root = heap->kfc_tree_root;
    tp = root;
    bh_assert(tp->size < size);
    while (1) {
        if (tp->size == size) {
            /* it goes after the node of its size */
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
            if (tp->next && !hmu_is_in_heap(tp->next, base_addr, end_addr)) {
                heap->is_heap_corrupted = true;
                return false;
            }
#endif
            node->next = tp->next;
            node->prev = tp;
            if (tp->next)
                tp->next->prev = node;
            tp->next = node;
            break;
        }
        if (tp->size < size) {
            if (!tp->right) {
                tp->right = node;
                node->parent = tp;
                break;
            }
            tp = tp->right;
        }
        else { /* tp->size > size */
            if (!tp->left) {
                tp->left = node;
                node->parent = tp;
                break;
            }
            tp = tp->left;
        }
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
        if (!hmu_is_in_heap(tp, base_addr, end_addr)) {
            heap->is_heap_corrupted = true;
            return false;
        }
#endif
    }
    return true;
}

static inline void
take_free_size(gc_heap_t *heap, gc_size_t size)
{
    heap->total_free_size -= size;
    if (heap->current_size - heap->total_free_size > heap->highmark_size)
        heap->highmark_size = heap->current_size - heap->total_free_size;
}

#if WASM_ENABLE_GC != 0
static bool
give_region_back(gc_heap_t *heap)
{
    hmu_t *region = heap->region;

    if (!region)
        return true;
    heap->region = NULL;
    return gci_add_fc(heap, region, hmu_get_size(region));
}
#endif

/* Allocate size bytes at the start of a chunk that is in no list. What is
   left of it goes to the region or to the lists, or with the allocation if it
   is too small for a chunk. */
static inline hmu_t *
take_chunk(gc_heap_t *heap, hmu_t *hmu, gc_size_t chunk_size, gc_size_t size,
           bool to_region)
{
    hmu_t *next = (hmu_t *)((char *)hmu + size);
    gc_size_t rest = chunk_size - size;

    if (rest >= GC_SMALLEST_SIZE) {
#if WASM_ENABLE_GC != 0
        if (to_region) {
            next->header = 0;
            hmu_set_ut(next, HMU_FC);
            hmu_set_size(next, rest);
            heap->region = next;
        }
        else
#endif
            if (!gci_add_fc(heap, next, rest))
            return NULL;
        hmu_mark_pinuse(next);
    }
    else {
        size = chunk_size;
        next = (hmu_t *)((char *)hmu + size);
        if (hmu_is_in_heap(next, heap->base_addr,
                           heap->base_addr + heap->current_size))
            hmu_mark_pinuse(next);
    }

    (void)to_region;
    take_free_size(heap, size);
    hmu_set_size(hmu, size);
    return hmu;
}

/* Allocate size bytes in the first chunk of a normal list that has one */
static inline hmu_t *
take_normal_chunk(gc_heap_t *heap, uint32 node_idx, gc_size_t size,
                  bool to_region)
{
    hmu_normal_node_t *p = heap->kfc_normal_list[node_idx].next;

#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    if (!hmu_is_in_heap(p, heap->base_addr,
                        heap->base_addr + heap->current_size)
        || ((gc_int32)(uintptr_t)hmu_to_obj(p) & 7) != 0) {
        heap->is_heap_corrupted = true;
        return NULL;
    }
#endif

    heap->kfc_normal_list[node_idx].next = get_hmu_normal_node_next(p);
    return take_chunk(heap, (hmu_t *)p, node_idx << 3, size, to_region);
}

/**
 * Find a proper hmu for required memory size
 *
 * @param heap should not be NULL and should be a valid heap
 * @param size should cover the header and should be 8 bytes aligned
 *        GC will not be performed here.
 *        Heap extension will not be performed here.
 * @param is_wo whether it is for a WO
 *
 * @return hmu allocated if success, which will be aligned to 8 bytes,
 *         NULL otherwise
 */
static hmu_t *
alloc_hmu(gc_heap_t *heap, gc_size_t size, bool is_wo)
{
    uint32 node_idx;
    hmu_tree_node_t *root = NULL, *tp = NULL, *last_tp = NULL;
    uintptr_t tp_ret;
    bool to_region;

    bh_assert(gci_is_heap_valid(heap));
    bh_assert(size > 0 && !(size & 7));

#if WASM_ENABLE_GC != 0
    /* In doing reclaim, gc must not alloc memory again. */
    bh_assert(!heap->is_doing_reclaim);
#endif

    if (size < GC_SMALLEST_SIZE)
        size = GC_SMALLEST_SIZE;

    /* the small WOs that follow a large one go to the smallest chunk with
       room, not after it, where the chunks are large */
    to_region = is_wo && HMU_IS_FC_NORMAL(size);

#if WASM_ENABLE_GC != 0
    if (to_region) {
        hmu_t *region = heap->region;
        gc_size_t region_size;

        if (heap->reuse_holes && heap->kfc_normal_list[size >> 3].next)
            return take_normal_chunk(heap, size >> 3, size, false);

        region_size = region ? hmu_get_size(region) : 0;
        if (size <= region_size) {
            heap->region = NULL;
            return take_chunk(heap, region, region_size, size, true);
        }
    }
    if (!give_region_back(heap))
        return NULL;
#endif

    /* check normal list at first*/
    if (HMU_IS_FC_NORMAL(size)) {
        for (node_idx = size >> 3; node_idx < HMU_NORMAL_NODE_CNT; node_idx++) {
            if (heap->kfc_normal_list[node_idx].next)
                return take_normal_chunk(heap, node_idx, size, to_region);
        }
    }

    /* need to find a node in tree*/
    root = heap->kfc_tree_root;

    /* find the best node*/
    bh_assert(root);
    tp = root->right;
    while (tp) {
#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
        if (!hmu_is_in_heap(tp, heap->base_addr,
                            heap->base_addr + heap->current_size)) {
            heap->is_heap_corrupted = true;
            return NULL;
        }
#endif

        if (tp->size < size) {
            tp = tp->right;
            continue;
        }

        /* record the last node with size equal to or bigger than given size*/
        last_tp = tp;
        if (tp->size == size)
            break;
        tp = tp->left;
    }

    if (last_tp) {
        bh_assert(last_tp->size >= size);

        /* alloc in a chunk of the size of last_tp, the node itself when it is
           the only one, which leaves the tree as it is */
        if (last_tp->next)
            last_tp = last_tp->next;
        if (!remove_tree_chunk(heap, last_tp))
            return NULL;

        tp_ret = (uintptr_t)last_tp;
        return take_chunk(heap, (hmu_t *)tp_ret, last_tp->size, size,
                          to_region);
    }

    return NULL;
}

#if WASM_ENABLE_GC != 0
static int
do_gc_heap(gc_heap_t *heap)
{
    int ret = GC_SUCCESS;
#if WASM_ENABLE_GC_PERF_PROFILING != 0
    uint64 start = 0, end = 0, time = 0;

    start = os_time_get_boot_us();
#endif
    if (heap->is_reclaim_enabled) {
        UNLOCK_HEAP(heap);
        ret = gci_gc_heap(heap);
        LOCK_HEAP(heap);
    }
#if WASM_ENABLE_GC_PERF_PROFILING != 0
    end = os_time_get_boot_us();
    time = end - start;
    heap->total_gc_time += time;
    if (time > heap->max_gc_time) {
        heap->max_gc_time = time;
    }
    heap->total_gc_count += 1;
#endif
    return ret;
}
#endif

#if WASM_ENABLE_GC != 0
/**
 * Grow a heap in place, by need bytes at least, and to twice its size if
 * there is room: the pages after its end become one free chunk
 *
 * @return whether the heap grew
 */
static bool
grow_heap(gc_heap_t *heap, gc_size_t need)
{
    uint64 target, end;
    gc_size_t old_size = heap->current_size, new_size;
    hmu_t *hmu;

    bh_assert(!heap->is_doing_reclaim);

    /* the new chunk is all an allocation can have: an allocation larger
       than the heap can ever give it fails without growing the heap */
    if (need > heap->limit_size - old_size)
        return false;

    /* the end of the heap is at the end of a page, as commit makes whole
       pages usable; base_addr is 4 bytes past a multiple of 8, and so is
       base_addr + new_size */
    target = (uint64)old_size + (old_size > need ? old_size : need);
    end = ((uint64)(uintptr_t)heap->base_addr + target + GC_HEAP_GROW_ALIGN - 1)
          & ~(uint64)(GC_HEAP_GROW_ALIGN - 1);
    target = (end - (uint64)(uintptr_t)heap->base_addr) & ~(uint64)7;
    new_size = target < heap->limit_size ? (gc_size_t)target : heap->limit_size;

    if (!give_region_back(heap)
        || !heap->commit(heap->base_addr + old_size, new_size - old_size))
        return false;

    /* a free chunk after the last one, which may be free too: pinuse keeps
       gc_free_vo from merging with it, and the next sweep merges the two */
    hmu = (hmu_t *)(heap->base_addr + old_size);
    hmu->header = 0;
    hmu_mark_pinuse(hmu);
    heap->current_size = new_size;
    if (!gci_add_fc(heap, hmu, new_size - old_size)) {
        heap->current_size = old_size;
        return false;
    }
    heap->total_free_size += new_size - old_size;
    gc_update_threshold(heap);
    return true;
}

/**
 * Collect, and grow the heap if what lives in it after a sweep is more than
 * 1/GC_HEAP_GROW_RATIO of it: collections would come more and more often
 */
static void
collect_heap(gc_heap_t *heap)
{
    uint32 sweep_count = heap->sweep_count;
    uint64 wanted;

    (void)do_gc_heap(heap);

    /* a collection may return without a sweep, as while the runtime pauses
       it, and then the free size is not what lives: the next try waits for
       an allocation to fail, or for the heap to grow or be swept, which set
       the threshold again */
    if (heap->sweep_count == sweep_count) {
        heap->gc_threshold = 0;
        return;
    }
    wanted = (uint64)(heap->current_size - heap->total_free_size)
             * GC_HEAP_GROW_RATIO;
    if (wanted > heap->limit_size)
        wanted = heap->limit_size;
    if (wanted > heap->current_size)
        (void)grow_heap(heap, (gc_size_t)(wanted - heap->current_size));
}
#endif

/**
 * Find a proper HMU with given size
 *
 * @param heap should not be NULL and should be a valid heap
 * @param size should cover the header and should be 8 bytes aligned
 * @param is_wo whether it is for a WO
 *
 * Note: This function will try several ways to satisfy the allocation request:
 *   1. Find a proper on available HMUs.
 *   2. GC will be triggered if 1 failed, and the heap grows if what lives in
 *      it is too much of it.
 *   3. Find a proper on available HMUS.
 *   4. Grow the heap, if it can, and find a proper HMU again, even if the GC
 *      could not run (the runtime pauses it while it instantiates).
 *   5. Return NULL if 4 failed
 *
 * @return hmu allocated if success, which will be aligned to 8 bytes,
 *         NULL otherwise
 */
static hmu_t *
alloc_hmu_ex(gc_heap_t *heap, gc_size_t size, bool is_wo)
{
    bh_assert(gci_is_heap_valid(heap));
    bh_assert(size > 0 && !(size & 7));

#if WASM_ENABLE_GC != 0
    hmu_t *ret;
    /* do_gc_heap fails while the runtime pauses the GC, and frees nothing:
       the free memory can still be used */
#if GC_IN_EVERY_ALLOCATION != 0
    /* collect on every GC_IN_EVERY_ALLOCATION-th allocation too */
    bool test_gc_due = ++heap->allocs_since_test_gc >= GC_IN_EVERY_ALLOCATION;
    if (test_gc_due)
        heap->allocs_since_test_gc = 0;
#else
    bool test_gc_due = false;
#endif
    if (!test_gc_due && heap->total_free_size >= heap->gc_threshold
        && (ret = alloc_hmu(heap, size, is_wo)))
        return ret;
    collect_heap(heap);
    if ((ret = alloc_hmu(heap, size, is_wo)) || !grow_heap(heap, size))
        return ret;
    /* the new chunk has room for it */
    return alloc_hmu(heap, size, is_wo);
#else
    return alloc_hmu(heap, size, is_wo);
#endif
}

/* Convert object pointer to HMU pointer - handles aligned allocations */
hmu_t *
obj_to_hmu(gc_object_t obj)
{
    /* Check for aligned allocation magic signature */
    if (gc_is_aligned_allocation(obj)) {
        /* This is an aligned allocation, read offset */
        uint32_t *offset_ptr = ALIGNED_ALLOC_GET_OFFSET_PTR(obj);
        return (hmu_t *)((char *)obj - *offset_ptr);
    }

    /* Normal allocation: standard offset */
    return (hmu_t *)((gc_uint8 *)(obj)-OBJ_PREFIX_SIZE) - 1;
}

#if BH_ENABLE_GC_VERIFY == 0
gc_object_t
gc_alloc_vo(void *vheap, gc_size_t size)
#else
gc_object_t
gc_alloc_vo_internal(void *vheap, gc_size_t size, const char *file, int line)
#endif
{
    gc_heap_t *heap = (gc_heap_t *)vheap;
    hmu_t *hmu = NULL;
    gc_object_t ret = (gc_object_t)NULL;
    gc_size_t tot_size = 0, tot_size_unaligned;

    /* hmu header + prefix + obj + suffix */
    tot_size_unaligned = size + OBJ_EXTRA_SIZE;
    /* aligned size*/
    tot_size = GC_ALIGN_8(tot_size_unaligned);
    if (tot_size < size)
        /* integer overflow */
        return NULL;

#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    if (heap->is_heap_corrupted) {
        LOG_ERROR("[GC_ERROR]Heap is corrupted, allocate memory failed.\n");
        return NULL;
    }
#endif

    LOCK_HEAP(heap);

    hmu = alloc_hmu_ex(heap, tot_size, false);
    if (!hmu)
        goto finish;

    bh_assert(hmu_get_size(hmu) >= tot_size);
    /* the total size allocated may be larger than
       the required size, reset it here */
    tot_size = hmu_get_size(hmu);

#if GC_STAT_DATA != 0
    heap->total_size_allocated += tot_size;
#endif

    hmu_set_ut(hmu, HMU_VO);
    hmu_unfree_vo(hmu);

#if BH_ENABLE_GC_VERIFY != 0
    hmu_init_prefix_and_suffix(hmu, tot_size, file, line);
#endif

    ret = hmu_to_obj(hmu);
    if (tot_size > tot_size_unaligned)
        /* clear buffer appended by GC_ALIGN_8() */
        memset((uint8 *)ret + size, 0, tot_size - tot_size_unaligned);

finish:
    UNLOCK_HEAP(heap);
    return ret;
}

#if BH_ENABLE_GC_VERIFY == 0
gc_object_t
gc_alloc_vo_aligned(void *vheap, gc_size_t size, gc_size_t alignment)
#else
gc_object_t
gc_alloc_vo_aligned_internal(void *vheap, gc_size_t size, gc_size_t alignment,
                             const char *file, int line)
#endif
{
    gc_heap_t *heap = (gc_heap_t *)vheap;
    hmu_t *hmu = NULL;
    gc_object_t ret = NULL;
    gc_size_t tot_size, tot_size_unaligned;
    gc_uint8 *base_obj;
    uintptr_t aligned_addr;
    uint32_t offset, alignment_log2;
    uint32_t max_alignment;

    /* Get system page size for maximum alignment check */
    max_alignment = (uint32_t)os_getpagesize();

    /* Validation */
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        /* Zero or not power of 2 */
        return NULL;
    }

    if (alignment < GC_MIN_ALIGNMENT) {
        alignment = GC_MIN_ALIGNMENT;
    }

    if (alignment > max_alignment) {
        /* Exceeds page size */
        return NULL;
    }

    if (size % alignment != 0) {
        /* POSIX requirement: size must be multiple of alignment */
        return NULL;
    }

    if (size > SIZE_MAX - GC_ALIGNED_SMALLEST_SIZE(alignment)) {
        /* Would overflow */
        return NULL;
    }

#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    if (heap->is_heap_corrupted) {
        LOG_ERROR("[GC_ERROR]Heap is corrupted, allocate memory failed.\n");
        return NULL;
    }
#endif

    /* Calculate total size needed */
    tot_size_unaligned = size + OBJ_EXTRA_SIZE + ALIGNED_ALLOC_EXTRA_OVERHEAD
                         + (alignment > 8 ? (alignment - 8) : 8);
    tot_size = GC_ALIGN_8(tot_size_unaligned);

    if (tot_size < size) {
        /* Integer overflow */
        return NULL;
    }

    LOCK_HEAP(heap);

    hmu = alloc_hmu_ex(heap, tot_size, false);
    if (!hmu)
        goto finish;

    bh_assert(hmu_get_size(hmu) >= tot_size);
    tot_size = hmu_get_size(hmu);

#if GC_STAT_DATA != 0
    heap->total_size_allocated += tot_size;
#endif

    /* Get base object pointer */
    base_obj = (gc_uint8 *)hmu + HMU_SIZE + OBJ_PREFIX_SIZE;

    /* Find next aligned address, reserving space for metadata */
    aligned_addr =
        (((uintptr_t)base_obj + ALIGNED_ALLOC_METADATA_SIZE + alignment - 1)
         & ~(uintptr_t)(alignment - 1));
    ret = (gc_object_t)aligned_addr;

    /* Verify we have enough space */
    bh_assert((gc_uint8 *)ret + size + OBJ_SUFFIX_SIZE
              <= (gc_uint8 *)hmu + tot_size);

    /* Calculate offset from HMU to returned pointer */
    offset = (uint32_t)((char *)ret - (char *)hmu);

    /* Calculate log2 of alignment for magic value */
    alignment_log2 = 0;
    while ((1U << alignment_log2) < alignment) {
        alignment_log2++;
    }

    /* Store offset before returned pointer */
    *ALIGNED_ALLOC_GET_OFFSET_PTR(ret) = offset;

    /* Store magic with encoded alignment */
    *ALIGNED_ALLOC_GET_MAGIC_PTR(ret) =
        ALIGNED_ALLOC_MAGIC_VALUE | alignment_log2;

    /* Initialize HMU */
    hmu_set_ut(hmu, HMU_VO);
    hmu_unfree_vo(hmu);

#if BH_ENABLE_GC_VERIFY != 0
    hmu_init_prefix_and_suffix(hmu, tot_size, file, line);
#endif

finish:
    UNLOCK_HEAP(heap);
    return ret;
}

#if BH_ENABLE_GC_VERIFY == 0
gc_object_t
gc_realloc_vo(void *vheap, void *ptr, gc_size_t size)
#else
gc_object_t
gc_realloc_vo_internal(void *vheap, void *ptr, gc_size_t size, const char *file,
                       int line)
#endif
{
    gc_heap_t *heap = (gc_heap_t *)vheap;
    hmu_t *hmu = NULL, *hmu_old = NULL, *hmu_next;
    gc_object_t ret = (gc_object_t)NULL, obj_old = (gc_object_t)ptr;
    gc_size_t tot_size, tot_size_unaligned, tot_size_old = 0, tot_size_next;
    gc_size_t obj_size, obj_size_old;
    gc_uint8 *base_addr, *end_addr;
    hmu_type_t ut;

    /* hmu header + prefix + obj + suffix */
    tot_size_unaligned = HMU_SIZE + OBJ_PREFIX_SIZE + size + OBJ_SUFFIX_SIZE;
    /* aligned size*/
    tot_size = GC_ALIGN_8(tot_size_unaligned);
    if (tot_size < size)
        /* integer overflow */
        return NULL;

#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    if (heap->is_heap_corrupted) {
        LOG_ERROR("[GC_ERROR]Heap is corrupted, allocate memory failed.\n");
        return NULL;
    }
#endif

    LOCK_HEAP(heap);

    /* Check if this is an aligned allocation - not supported. The header of a
       block is read under the lock: who frees the block before it writes
       there. */
    if (gc_is_aligned_allocation(obj_old)) {
        UNLOCK_HEAP(heap);
        LOG_ERROR("[GC_ERROR]gc_realloc_vo does not support aligned "
                  "allocations\n");
        return NULL;
    }

    if (obj_old) {
        hmu_old = obj_to_hmu(obj_old);
        tot_size_old = hmu_get_size(hmu_old);
        if (tot_size <= tot_size_old) {
            /* current node already meets requirement */
            UNLOCK_HEAP(heap);
            return obj_old;
        }
    }

    /* read under the lock: a heap may grow */
    base_addr = heap->base_addr;
    end_addr = base_addr + heap->current_size;

#if WASM_ENABLE_GC != 0
    if (!give_region_back(heap)) {
        UNLOCK_HEAP(heap);
        return NULL;
    }
#endif

    if (hmu_old) {
        hmu_next = (hmu_t *)((char *)hmu_old + tot_size_old);
        if (hmu_is_in_heap(hmu_next, base_addr, end_addr)) {
            ut = hmu_get_ut(hmu_next);
            tot_size_next = hmu_get_size(hmu_next);
            if (ut == HMU_FC && tot_size <= tot_size_old + tot_size_next) {
                /* current node and next node meets requirement */
                if (!unlink_hmu(heap, hmu_next))
                    goto finish;
                /* take_chunk counts the old block too */
                heap->total_free_size += tot_size_old;
                if (!take_chunk(heap, hmu_old, tot_size_old + tot_size_next,
                                tot_size, false))
                    goto finish;
                tot_size = hmu_get_size(hmu_old);
#if GC_STAT_DATA != 0
                heap->total_size_allocated += tot_size - tot_size_old;
#endif
                memset((char *)hmu_old + tot_size_old, 0,
                       tot_size - tot_size_old);
#if BH_ENABLE_GC_VERIFY != 0
                hmu_init_prefix_and_suffix(hmu_old, tot_size, file, line);
#endif
                UNLOCK_HEAP(heap);
                return obj_old;
            }
        }
    }

    hmu = alloc_hmu_ex(heap, tot_size, false);
    if (!hmu)
        goto finish;

    bh_assert(hmu_get_size(hmu) >= tot_size);
    /* the total size allocated may be larger than
       the required size, reset it here */
    tot_size = hmu_get_size(hmu);

#if GC_STAT_DATA != 0
    heap->total_size_allocated += tot_size;
#endif

    hmu_set_ut(hmu, HMU_VO);
    hmu_unfree_vo(hmu);

#if BH_ENABLE_GC_VERIFY != 0
    hmu_init_prefix_and_suffix(hmu, tot_size, file, line);
#endif

    ret = hmu_to_obj(hmu);

finish:

    if (ret) {
        obj_size = tot_size - HMU_SIZE - OBJ_PREFIX_SIZE - OBJ_SUFFIX_SIZE;
        memset(ret, 0, obj_size);
        if (obj_old) {
            obj_size_old =
                tot_size_old - HMU_SIZE - OBJ_PREFIX_SIZE - OBJ_SUFFIX_SIZE;
            bh_memcpy_s(ret, obj_size, obj_old, obj_size_old);
        }
    }

    UNLOCK_HEAP(heap);

    if (ret && obj_old)
        gc_free_vo(vheap, obj_old);

    return ret;
}

#if GC_MANUALLY != 0
void
gc_free_wo(void *vheap, void *ptr)
{
    gc_heap_t *heap = (gc_heap_t *)vheap;
    gc_object_t *obj = (gc_object_t *)ptr;
    hmu_t *hmu = obj_to_hmu(obj);

    bh_assert(gci_is_heap_valid(heap));
    bh_assert(obj);
    bh_assert((gc_uint8 *)hmu >= heap->base_addr
              && (gc_uint8 *)hmu < heap->base_addr + heap->current_size);
    bh_assert(hmu_get_ut(hmu) == HMU_WO);

    hmu_unmark_wo(hmu);
    (void)heap;
}
#endif

/* see ems_gc.h for description*/
#if BH_ENABLE_GC_VERIFY == 0
gc_object_t
gc_alloc_wo(void *vheap, gc_size_t size)
#else
gc_object_t
gc_alloc_wo_internal(void *vheap, gc_size_t size, const char *file, int line)
#endif
{
    gc_heap_t *heap = (gc_heap_t *)vheap;
    hmu_t *hmu = NULL;
    gc_object_t ret = (gc_object_t)NULL;
    gc_size_t tot_size = 0;

    /* hmu header + prefix + obj + suffix */
    tot_size = GC_ALIGN_8(HMU_SIZE + OBJ_PREFIX_SIZE + size + OBJ_SUFFIX_SIZE);
    if (tot_size < size)
        /* integer overflow */
        return NULL;

#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    if (heap->is_heap_corrupted) {
        os_printf("[GC_ERROR]Heap is corrupted, allocate memory failed.\n");
        return NULL;
    }
#endif

    LOCK_HEAP(heap);

    hmu = alloc_hmu_ex(heap, tot_size, true);
    if (!hmu)
        goto finish;

    /* Don't memset the memory to improve performance, the caller should
       decide whether to memset it or not */

    bh_assert(hmu_get_size(hmu) >= tot_size);
    /* the total size allocated may be larger than
       the required size, reset it here */
    tot_size = hmu_get_size(hmu);

#if GC_STAT_DATA != 0
    heap->total_size_allocated += tot_size;
#endif

    hmu_set_ut(hmu, HMU_WO);
#if GC_MANUALLY != 0
    hmu_mark_wo(hmu);
#else
    hmu_unmark_wo(hmu);
#endif

#if BH_ENABLE_GC_VERIFY != 0
    hmu_init_prefix_and_suffix(hmu, tot_size, file, line);
#endif

    ret = hmu_to_obj(hmu);

finish:
    UNLOCK_HEAP(heap);
    return ret;
}

/**
 * Do some checking to see if given pointer is a possible valid heap
 * @return GC_TRUE if all checking passed, GC_FALSE otherwise
 */
int
gci_is_heap_valid(gc_heap_t *heap)
{
    if (!heap)
        return GC_FALSE;
    if (heap->heap_id != (gc_handle_t)heap)
        return GC_FALSE;

    return GC_TRUE;
}

#if BH_ENABLE_GC_VERIFY == 0
int
gc_free_vo(void *vheap, gc_object_t obj)
#else
int
gc_free_vo_internal(void *vheap, gc_object_t obj, const char *file, int line)
#endif
{
    gc_heap_t *heap = (gc_heap_t *)vheap;
    gc_uint8 *base_addr, *end_addr;
    hmu_t *hmu = NULL;
    hmu_t *prev = NULL;
    hmu_t *next = NULL;
    gc_size_t size = 0;
    hmu_type_t ut;
    int ret = GC_SUCCESS;

    if (!obj) {
        return GC_SUCCESS;
    }

#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    if (heap->is_heap_corrupted) {
        LOG_ERROR("[GC_ERROR]Heap is corrupted, free memory failed.\n");
        return GC_ERROR;
    }
#endif

    LOCK_HEAP(heap);

    /* read under the lock: who frees the block before this one writes in its
       header, and a heap may grow */
    hmu = obj_to_hmu(obj);
    base_addr = heap->base_addr;
    end_addr = base_addr + heap->current_size;

#if WASM_ENABLE_GC != 0
    if (!give_region_back(heap)) {
        ret = GC_ERROR;
        goto out;
    }
#endif

    if (hmu_is_in_heap(hmu, base_addr, end_addr)) {
#if BH_ENABLE_GC_VERIFY != 0
        hmu_verify(heap, hmu);
#endif
        ut = hmu_get_ut(hmu);
        if (ut == HMU_VO) {
            if (hmu_is_vo_freed(hmu)) {
                bh_assert(0);
                ret = GC_ERROR;
                goto out;
            }

            size = hmu_get_size(hmu);

            heap->total_free_size += size;

#if GC_STAT_DATA != 0
            heap->total_size_freed += size;
#endif

            if (!hmu_get_pinuse(hmu)) {
                prev = (hmu_t *)((char *)hmu - *((int *)hmu - 1));

                if (hmu_is_in_heap(prev, base_addr, end_addr)
                    && hmu_get_ut(prev) == HMU_FC) {
                    size += hmu_get_size(prev);
                    hmu = prev;
                    if (!unlink_hmu(heap, prev)) {
                        ret = GC_ERROR;
                        goto out;
                    }
                }
            }

            next = (hmu_t *)((char *)hmu + size);
            if (hmu_is_in_heap(next, base_addr, end_addr)) {
                if (hmu_get_ut(next) == HMU_FC) {
                    size += hmu_get_size(next);
                    if (!unlink_hmu(heap, next)) {
                        ret = GC_ERROR;
                        goto out;
                    }
                    next = (hmu_t *)((char *)hmu + size);
                }
            }

            if (!gci_add_fc(heap, hmu, size)) {
                ret = GC_ERROR;
                goto out;
            }

            if (hmu_is_in_heap(next, base_addr, end_addr)) {
                hmu_unmark_pinuse(next);
            }
        }
        else {
            ret = GC_ERROR;
            goto out;
        }
        ret = GC_SUCCESS;
        goto out;
    }

out:
    UNLOCK_HEAP(heap);
    return ret;
}

void
gc_dump_heap_stats(gc_heap_t *heap)
{
    os_printf("heap: %p, heap start: %p\n", heap, heap->base_addr);
    os_printf("total free: %" PRIu32 ", current: %" PRIu32
              ", highmark: %" PRIu32 "\n",
              heap->total_free_size, heap->current_size, heap->highmark_size);
#if GC_STAT_DATA != 0
    os_printf("total size allocated: %" PRIu64 ", total size freed: %" PRIu64
              ", total occupied: %" PRIu64 "\n",
              heap->total_size_allocated, heap->total_size_freed,
              heap->total_size_allocated - heap->total_size_freed);
#endif
}

uint32
gc_get_heap_highmark_size(gc_heap_t *heap)
{
    return heap->highmark_size;
}

void
gci_dump(gc_heap_t *heap)
{
    hmu_t *cur = NULL, *end = NULL;
    hmu_type_t ut;
    gc_size_t size;
    int i = 0, p, mark;
    char inuse = 'U';

    cur = (hmu_t *)heap->base_addr;
    end = (hmu_t *)((char *)heap->base_addr + heap->current_size);

    while (cur < end) {
        ut = hmu_get_ut(cur);
        size = hmu_get_size(cur);
        p = hmu_get_pinuse(cur);
        mark = hmu_is_wo_marked(cur);

        if (ut == HMU_VO)
            inuse = 'V';
        else if (ut == HMU_WO)
            inuse = hmu_is_wo_marked(cur) ? 'W' : 'w';
        else if (ut == HMU_FC)
            inuse = 'F';

#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
        if (size == 0 || size > (uint32)((uint8 *)end - (uint8 *)cur)) {
            LOG_ERROR("[GC_ERROR]Heap is corrupted, heap dump failed.\n");
            heap->is_heap_corrupted = true;
            return;
        }
#endif

        os_printf("#%d %08" PRIx32 " %" PRIx32 " %d %d"
                  " %c %" PRId32 "\n",
                  i, (uint32)((char *)cur - (char *)heap->base_addr),
                  (uint32)ut, p, mark, inuse, (int32)hmu_obj_size(size));
#if BH_ENABLE_GC_VERIFY != 0
        if (inuse == 'V') {
            gc_object_prefix_t *prefix = (gc_object_prefix_t *)(cur + 1);
            os_printf("#%s:%d\n", prefix->file_name, prefix->line_no);
        }
#endif

        cur = (hmu_t *)((char *)cur + size);
        i++;
    }

#if BH_ENABLE_GC_CORRUPTION_CHECK != 0
    if (cur != end) {
        LOG_ERROR("[GC_ERROR]Heap is corrupted, heap dump failed.\n");
        heap->is_heap_corrupted = true;
    }
#else
    bh_assert(cur == end);
#endif
}

#if WASM_ENABLE_GC != 0
extra_info_node_t *
gc_search_extra_info_node(gc_handle_t handle, gc_object_t obj,
                          gc_size_t *p_index)
{
    gc_heap_t *vheap = (gc_heap_t *)handle;
    int32 low = 0, high = vheap->extra_info_node_cnt - 1;
    int32 mid;
    extra_info_node_t *node;

    if (!vheap->extra_info_nodes)
        return NULL;

    while (low <= high) {
        mid = (low + high) / 2;
        node = vheap->extra_info_nodes[mid];

        if (obj == node->obj) {
            if (p_index) {
                *p_index = mid;
            }
            return node;
        }
        else if (obj < node->obj) {
            high = mid - 1;
        }
        else {
            low = mid + 1;
        }
    }

    if (p_index) {
        *p_index = low;
    }
    return NULL;
}

static bool
insert_extra_info_node(gc_heap_t *vheap, extra_info_node_t *node)
{
    gc_size_t index;
    extra_info_node_t *orig_node;

    if (!vheap->extra_info_nodes) {
        vheap->extra_info_nodes = vheap->extra_info_normal_nodes;
        vheap->extra_info_node_capacity = sizeof(vheap->extra_info_normal_nodes)
                                          / sizeof(extra_info_node_t *);
        vheap->extra_info_nodes[0] = node;
        vheap->extra_info_node_cnt = 1;
        return true;
    }

    /* extend array */
    if (vheap->extra_info_node_cnt == vheap->extra_info_node_capacity) {
        extra_info_node_t **new_nodes = NULL;
        gc_size_t new_capacity = vheap->extra_info_node_capacity * 3 / 2;
        gc_size_t total_size = sizeof(extra_info_node_t *) * new_capacity;

        new_nodes = (extra_info_node_t **)BH_MALLOC(total_size);
        if (!new_nodes) {
            LOG_ERROR("alloc extra info nodes failed");
            return false;
        }

        bh_memcpy_s(new_nodes, total_size, vheap->extra_info_nodes,
                    sizeof(extra_info_node_t *) * vheap->extra_info_node_cnt);
        if (vheap->extra_info_nodes != vheap->extra_info_normal_nodes) {
            BH_FREE(vheap->extra_info_nodes);
        }

        vheap->extra_info_nodes = new_nodes;
        vheap->extra_info_node_capacity = new_capacity;
    }

    orig_node = gc_search_extra_info_node(vheap, node->obj, &index);
    if (orig_node) {
        /* replace the old node */
        vheap->extra_info_nodes[index] = node;
        BH_FREE(orig_node);
    }
    else {
        bh_memmove_s(vheap->extra_info_nodes + index + 1,
                     (vheap->extra_info_node_capacity - index - 1)
                         * sizeof(extra_info_node_t *),
                     vheap->extra_info_nodes + index,
                     (vheap->extra_info_node_cnt - index)
                         * sizeof(extra_info_node_t *));
        vheap->extra_info_nodes[index] = node;
        vheap->extra_info_node_cnt += 1;
    }

    return true;
}

bool
gc_set_finalizer(gc_handle_t handle, gc_object_t obj, gc_finalizer_t cb,
                 void *data)
{
    extra_info_node_t *node = NULL;
    gc_heap_t *vheap = (gc_heap_t *)handle;

    node = (extra_info_node_t *)BH_MALLOC(sizeof(extra_info_node_t));

    if (!node) {
        LOG_ERROR("alloc a new extra info node failed");
        return GC_FALSE;
    }
    memset(node, 0, sizeof(extra_info_node_t));

    node->finalizer = cb;
    node->obj = obj;
    node->data = data;

    LOCK_HEAP(vheap);
    if (!insert_extra_info_node(vheap, node)) {
        BH_FREE(node);
        UNLOCK_HEAP(vheap);
        return GC_FALSE;
    }
    UNLOCK_HEAP(vheap);

    gct_vm_set_extra_info_flag(obj, true);
    return GC_TRUE;
}

void
gc_unset_finalizer(gc_handle_t handle, gc_object_t obj)
{
    gc_size_t index;
    gc_heap_t *vheap = (gc_heap_t *)handle;
    extra_info_node_t *node;

    LOCK_HEAP(vheap);
    node = gc_search_extra_info_node(vheap, obj, &index);

    if (!node) {
        UNLOCK_HEAP(vheap);
        return;
    }

    BH_FREE(node);
    bh_memmove_s(
        vheap->extra_info_nodes + index,
        (vheap->extra_info_node_capacity - index) * sizeof(extra_info_node_t *),
        vheap->extra_info_nodes + index + 1,
        (vheap->extra_info_node_cnt - index - 1) * sizeof(extra_info_node_t *));
    vheap->extra_info_node_cnt -= 1;
    UNLOCK_HEAP(vheap);

    gct_vm_set_extra_info_flag(obj, false);
}
#endif
