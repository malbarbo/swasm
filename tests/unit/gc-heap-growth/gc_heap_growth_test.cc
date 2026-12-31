/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "module_bytes.h"
#include "gtest/gtest.h"

#include "mem_alloc.h"
#include "wasm_export.h"
#include "wasm_runtime_common.h"
#include "wasm_runtime.h"

/* A module with
     $bytes  = (array (mut i8))
     $arrays = (array (mut (ref null $bytes)))
     (global $kept (mut (ref null $arrays)) (ref.null $arrays))
     (func (export "fill") (param $n i32) (param $len i32) (result i32))
       keeps in $kept an array of $n arrays of $len bytes, array i full of
       i + 1, and returns the sum of their last bytes
     (func (export "garbage") (param $m i32) (result i32))
       makes $m arrays of 1 KB and drops them, and returns 0 */
static Bytes
lib_module()
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes fill = {
        /* local.get $n array.new_default $arrays local.set $outer */
        0x20, 0x00, 0xfb, 0x07, 0x01, 0x21, 0x02,
        /* block loop: br_if 1 when $i >= $n */
        0x02, 0x40, 0x03, 0x40, 0x20, 0x03, 0x20, 0x00, 0x4f, 0x0d, 0x01,
        /* $outer[$i] = array.new $bytes ($i + 1) $len */
        0x20, 0x02, 0x20, 0x03, 0x20, 0x03, 0x41, 0x01, 0x6a, 0x20, 0x01, 0xfb,
        0x06, 0x00, 0xfb, 0x0e, 0x01,
        /* $i++ br 0 end end */
        0x20, 0x03, 0x41, 0x01, 0x6a, 0x21, 0x03, 0x0c, 0x00, 0x0b, 0x0b,
        /* $kept = $outer, $i = 0 */
        0x20, 0x02, 0x24, 0x00, 0x41, 0x00, 0x21, 0x03,
        /* block loop: br_if 1 when $i >= $n */
        0x02, 0x40, 0x03, 0x40, 0x20, 0x03, 0x20, 0x00, 0x4f, 0x0d, 0x01,
        /* $sum += $outer[$i][$len - 1] */
        0x20, 0x04, 0x20, 0x02, 0x20, 0x03, 0xfb, 0x0b, 0x01, 0x20, 0x01, 0x41,
        0x01, 0x6b, 0xfb, 0x0d, 0x00, 0x6a, 0x21, 0x04,
        /* $i++ br 0 end end, then $sum */
        0x20, 0x03, 0x41, 0x01, 0x6a, 0x21, 0x03, 0x0c, 0x00, 0x0b, 0x0b, 0x20,
        0x04
    };
    Bytes garbage = { /* loop: array.new_default $bytes 1024 drop */
                      0x03, 0x40, 0x41, 0x80, 0x08, 0xfb, 0x07, 0x00, 0x1a,
                      /* local.tee $m ($m - 1) br_if 0 end, then $m */
                      0x20, 0x00, 0x41, 0x01, 0x6b, 0x22, 0x00, 0x0d, 0x00,
                      0x0b, 0x20, 0x00
    };
    Bytes types = vec(4, { 0x5e, 0x78, 0x01,                   /* $bytes */
                           0x5e, 0x63, 0x00, 0x01,             /* $arrays */
                           0x60, 0x02, 0x7f, 0x7f, 0x01, 0x7f, /* fill */
                           0x60, 0x01, 0x7f, 0x01, 0x7f });    /* garbage */
    Bytes exports, code;

    append(exports, name("fill"));
    append(exports, { 0x00, 0x00 });
    append(exports, name("garbage"));
    append(exports, { 0x00, 0x01 });
    /* (ref null $arrays), then two i32 */
    append(code, code_entry({ 0x02, 0x01, 0x63, 0x01, 0x02, 0x7f }, fill));
    append(code, code_entry({ 0x00 }, garbage));

    append_section(m, 0x01, types);
    append_section(m, 0x03, vec(2, { 0x02, 0x03 }));
    /* (mut (ref null $arrays)) (ref.null $arrays) */
    append_section(m, 0x06, vec(1, { 0x63, 0x01, 0x01, 0xd0, 0x01, 0x0b }));
    append_section(m, 0x07, vec(2, exports));
    append_section(m, 0x0a, vec(2, code));
    return m;
}

/* The sum that fill returns */
static uint32_t
fill_sum(uint32_t n)
{
    uint32_t sum = 0;

    for (uint32_t i = 0; i < n; i++)
        sum += (i + 1) & 0xff;
    return sum;
}

/* A module that imports fill from "lib" and exports it again */
static Bytes
main_module()
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes import = name("lib"), exports = name("fill");

    append(import, name("fill"));
    append(import, { 0x00, 0x00 });
    append(exports, { 0x00, 0x00 });
    append_section(m, 0x01, vec(1, { 0x60, 0x02, 0x7f, 0x7f, 0x01, 0x7f }));
    append_section(m, 0x02, vec(1, import));
    append_section(m, 0x07, vec(1, exports));
    return m;
}

/* A module with funcs functions, function k returning k, all in a table, and
   (func (export "run") (param i32) (result i32)), which calls the function
   at that index of the table */
static Bytes
table_module(uint32_t funcs)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes func_types, table = { 0x70, 0x00 }, elem = { 0x00, 0x41, 0x00, 0x0b };
    Bytes indexes, code, exports = name("run");

    for (uint32_t k = 0; k < funcs; k++) {
        Bytes body = { 0x41 };

        func_types.push_back(0x00);
        append_leb(indexes, k);
        append_sleb(body, (int32_t)k); /* i32.const k */
        append(code, code_entry({ 0x00 }, body));
    }
    func_types.push_back(0x01);
    /* local.get 0 call_indirect (type 0) (table 0) */
    append(code, code_entry({ 0x00 }, { 0x20, 0x00, 0x11, 0x00, 0x00 }));
    append_leb(table, funcs);
    append(elem, vec(funcs, indexes));
    append_leb(exports, 0x00);
    append_leb(exports, funcs);

    append_section(m, 0x01,
                   vec(2, { 0x60, 0x00, 0x01, 0x7f,           /* () */
                            0x60, 0x01, 0x7f, 0x01, 0x7f })); /* run */
    append_section(m, 0x03, vec(funcs + 1, func_types));
    append_section(m, 0x04, vec(1, table));
    append_section(m, 0x07, vec(1, exports));
    append_section(m, 0x09, vec(1, elem));
    append_section(m, 0x0a, vec(funcs + 1, code));
    return m;
}

/* A module with `globals` immutable globals, each an array of 1 KB that
   its instantiation makes */
static Bytes
globals_module(uint32_t globals)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    /* (ref $bytes), immutable, i32.const 1024 array.new_default $bytes end */
    Bytes global = {
        0x64, 0x00, 0x00, 0x41, 0x80, 0x08, 0xfb, 0x07, 0x00, 0x0b
    };
    Bytes all;

    append(all, global, globals);
    append_section(m, 0x01, vec(1, { 0x5e, 0x78, 0x01 })); /* $bytes */
    append_section(m, 0x06, vec(globals, all));
    return m;
}

static Bytes lib_bytes;

static bool
read_module(package_type_t module_type, WASMName module_name,
            uint8_t **p_buffer, uint32_t *p_size)
{
    if (!wasm_name_is(module_name, "lib"))
        return false;
    *p_buffer = lib_bytes.data();
    *p_size = (uint32_t)lib_bytes.size();
    return true;
}

static void
free_module(uint8_t *buffer, uint32_t size)
{
}

static void *
test_malloc(unsigned int size)
{
    return malloc(size);
}

static void *
test_realloc(void *ptr, unsigned int size)
{
    return realloc(ptr, size);
}

static void
test_free(void *ptr)
{
    free(ptr);
}

static char pool[64 * 1024 * 1024];

#ifdef COUNT_ROOTSET_WALKS
/* The link sends the heap's calls for the roots here */
static uint32_t rootset_walks;

extern "C" bool
__real_wasm_runtime_traverse_gc_rootset(void *heap_owner, void *heap);

extern "C" bool
__wrap_wasm_runtime_traverse_gc_rootset(void *heap_owner, void *heap)
{
    rootset_walks++;
    return __real_wasm_runtime_traverse_gc_rootset(heap_owner, heap);
}
#endif

#ifdef __linux__
/* Whether a mapping that overlaps [start, end) was advised to use huge
   pages, the "hg" of its VmFlags in /proc/self/smaps */
static bool
advised_huge_pages(const void *start, const void *end)
{
    std::ifstream smaps("/proc/self/smaps");
    std::string line;
    bool overlaps = false;

    while (std::getline(smaps, line)) {
        uintptr_t lo, hi;
        char dash;
        std::istringstream header(line);

        if (header >> std::hex >> lo >> dash >> hi && dash == '-') {
            overlaps = lo < (uintptr_t)end && (uintptr_t)start < hi;
        }
        else if (overlaps && line.rfind("VmFlags:", 0) == 0) {
            std::istringstream flags(line.substr(8));
            std::string flag;

            while (flags >> flag)
                if (flag == "hg")
                    return true;
        }
    }
    return false;
}
#endif

class GCHeapGrowthTest : public testing::Test
{
  protected:
    /* Start the runtime as the runner does, with an allocator, or with a pool;
       gc_heap_size 0 is no size asked for */
    void start(uint32_t gc_heap_size, bool with_pool = false)
    {
        RuntimeInitArgs init_args;

        memset(&init_args, 0, sizeof(init_args));
        if (with_pool) {
            init_args.mem_alloc_type = Alloc_With_Pool;
            init_args.mem_alloc_option.pool.heap_buf = pool;
            init_args.mem_alloc_option.pool.heap_size = sizeof(pool);
        }
        else {
            init_args.mem_alloc_type = Alloc_With_Allocator;
            init_args.mem_alloc_option.allocator.malloc_func =
                (void *)test_malloc;
            init_args.mem_alloc_option.allocator.realloc_func =
                (void *)test_realloc;
            init_args.mem_alloc_option.allocator.free_func = (void *)test_free;
        }
        init_args.gc_heap_size = gc_heap_size;
        ASSERT_TRUE(wasm_runtime_full_init(&init_args));
        started = true;
        lib_bytes = lib_module();
        wasm_runtime_set_module_reader(read_module, free_module);
    }

    /* Load and instantiate bytes; the module keeps them */
    void instantiate(const Bytes &module_bytes)
    {
        bytes = module_bytes;
        module = wasm_runtime_load(bytes.data(), (uint32_t)bytes.size(),
                                   error_buf, sizeof(error_buf));
        ASSERT_NE(module, nullptr) << error_buf;
        inst = wasm_runtime_instantiate(module, 8192, 0, error_buf,
                                        sizeof(error_buf));
        ASSERT_NE(inst, nullptr) << error_buf;
        exec_env = wasm_runtime_create_exec_env(inst, 64 * 1024);
        ASSERT_NE(exec_env, nullptr);
    }

    /* Call the export func with argc i32 arguments in argv */
    bool call(const char *func, uint32_t argc, uint32_t argv[])
    {
        wasm_function_inst_t f =
            wasm_runtime_lookup_function(inst, wasm_name_of(func));

        EXPECT_NE(f, nullptr) << func;
        return f && wasm_runtime_call_wasm(exec_env, f, argc, argv);
    }

    /* The size and the free size of the GC heap */
    mem_alloc_info_t heap_info()
    {
        mem_alloc_info_t info;

        mem_allocator_get_alloc_info(
            wasm_runtime_get_gc_heap_handle((WASMModuleInstanceCommon *)inst),
            &info);
        return info;
    }

    void TearDown() override
    {
        if (exec_env)
            wasm_runtime_destroy_exec_env(exec_env);
        if (inst)
            wasm_runtime_deinstantiate(inst);
        if (module)
            wasm_runtime_unload(module);
        if (started)
            wasm_runtime_destroy();
    }

    bool started = false;
    Bytes bytes;
    wasm_module_t module = nullptr;
    wasm_module_inst_t inst = nullptr;
    wasm_exec_env_t exec_env = nullptr;
    char error_buf[128] = { 0 };
};

/* 8 MB kept alive, far more than the 128 KB the heap had before */
TEST_F(GCHeapGrowthTest, keeps_more_than_the_initial_size)
{
    ASSERT_NO_FATAL_FAILURE(start(0));
    ASSERT_NO_FATAL_FAILURE(instantiate(lib_module()));
    uint32_t argv[2] = { 128, 64 * 1024 };

    ASSERT_TRUE(call("fill", 2, argv)) << wasm_runtime_get_exception(inst);
    EXPECT_EQ(argv[0], fill_sum(128));
}

/* One array of 16 MB, more than twice the heap */
TEST_F(GCHeapGrowthTest, one_large_allocation)
{
    ASSERT_NO_FATAL_FAILURE(start(0));
    ASSERT_NO_FATAL_FAILURE(instantiate(lib_module()));
    uint32_t argv[2] = { 1, 16 * 1024 * 1024 };

    ASSERT_TRUE(call("fill", 2, argv)) << wasm_runtime_get_exception(inst);
    EXPECT_EQ(argv[0], fill_sum(1));
}

/* A table of 10000 distinct functions makes a function object for each when
   it is instantiated, with the collection paused, as the clang of sc.wasm
   does; 128 KB held some 5000 */
TEST_F(GCHeapGrowthTest, instantiates_a_large_table)
{
    ASSERT_NO_FATAL_FAILURE(start(0));
    ASSERT_NO_FATAL_FAILURE(instantiate(table_module(10000)));
    uint32_t argv[1] = { 9999 };

    ASSERT_TRUE(call("run", 1, argv)) << wasm_runtime_get_exception(inst);
    EXPECT_EQ(argv[0], 9999u);
}

#ifdef COUNT_ROOTSET_WALKS
/* While the instantiation pauses the collection, a try that could not
   collect is not tried again until the heap is full or grows: the 12000
   arrays of the globals, 12 MB, tried 2419 times */
TEST_F(GCHeapGrowthTest, does_not_retry_a_paused_collection)
{
    ASSERT_NO_FATAL_FAILURE(start(0));
    rootset_walks = 0;
    ASSERT_NO_FATAL_FAILURE(instantiate(globals_module(12000)));
    /* 0 would be a link that did not wrap the calls */
    EXPECT_GT(rootset_walks, 0u);
    EXPECT_LT(rootset_walks, 50u);
}
#endif

/* The heap is a third live or less after a collection: with 8 MB kept, the
   1 KB arrays of garbage grow it to 24 MB at least, where growing only when
   an allocation fails would stop at 16 MB */
TEST_F(GCHeapGrowthTest, grows_after_a_collection)
{
    ASSERT_NO_FATAL_FAILURE(start(0));
    ASSERT_NO_FATAL_FAILURE(instantiate(lib_module()));
    uint32_t argv[2] = { 128, 64 * 1024 };

    ASSERT_TRUE(call("fill", 2, argv)) << wasm_runtime_get_exception(inst);
    argv[0] = 50000;
    ASSERT_TRUE(call("garbage", 1, argv)) << wasm_runtime_get_exception(inst);
    EXPECT_GE(heap_info().total_size, 24u * 1024 * 1024);
}

/* Linked modules share the heap of the one the host instantiated */
TEST_F(GCHeapGrowthTest, grows_the_heap_of_linked_modules)
{
    ASSERT_NO_FATAL_FAILURE(start(0));
    ASSERT_NO_FATAL_FAILURE(instantiate(main_module()));
    uint32_t argv[2] = { 128, 64 * 1024 };

    ASSERT_TRUE(call("fill", 2, argv)) << wasm_runtime_get_exception(inst);
    EXPECT_EQ(argv[0], fill_sum(128));
}

/* The size asked for is the most the heap grows to */
TEST_F(GCHeapGrowthTest, keeps_to_the_size_asked_for)
{
    ASSERT_NO_FATAL_FAILURE(start(256 * 1024));
    ASSERT_NO_FATAL_FAILURE(instantiate(lib_module()));
    uint32_t argv[2] = { 128, 64 * 1024 };

    EXPECT_FALSE(call("fill", 2, argv));
    EXPECT_LE(heap_info().total_size, 256u * 1024);
}

/* With a pool, all memory comes from the pool: the heap keeps its size */
TEST_F(GCHeapGrowthTest, does_not_grow_with_a_pool)
{
    ASSERT_NO_FATAL_FAILURE(start(0, true));
    ASSERT_NO_FATAL_FAILURE(instantiate(lib_module()));
    uint32_t argv[2] = { 128, 64 * 1024 };

    EXPECT_FALSE(call("fill", 2, argv));
    EXPECT_LE(heap_info().total_size, 128u * 1024);
}

/* An allocation larger than the heap can ever be fails without growing the
   heap to its limit first */
TEST_F(GCHeapGrowthTest, does_not_grow_for_what_can_never_fit)
{
    ASSERT_NO_FATAL_FAILURE(start(64 * 1024 * 1024));
    ASSERT_NO_FATAL_FAILURE(instantiate(lib_module()));
    uint32_t argv[2] = { 1, 100 * 1024 * 1024 };

    EXPECT_FALSE(call("fill", 2, argv));
    EXPECT_LT(heap_info().total_size, 16u * 1024 * 1024);
}

/* A size asked for in one runtime does not hold for the next one, started
   with wasm_runtime_init, which asks for none */
TEST_F(GCHeapGrowthTest, a_new_runtime_forgets_the_size_asked_for)
{
    ASSERT_NO_FATAL_FAILURE(start(256 * 1024));
    wasm_runtime_destroy();
    started = false;
    ASSERT_TRUE(wasm_runtime_init());
    started = true;
    wasm_runtime_set_module_reader(read_module, free_module);
    ASSERT_NO_FATAL_FAILURE(instantiate(lib_module()));
    uint32_t argv[2] = { 128, 64 * 1024 };

    ASSERT_TRUE(call("fill", 2, argv)) << wasm_runtime_get_exception(inst);
    EXPECT_EQ(argv[0], fill_sum(128));
}

#ifdef __linux__
/* The heap asks for no huge pages, as when it came from malloc: with
   transparent huge pages on defrag=madvise, an advised region stalls each
   fault on direct compaction, which cost the jwonder up to half a second
   at its start */
TEST_F(GCHeapGrowthTest, does_not_advise_huge_pages)
{
    const size_t size = 4 * 1024 * 1024;
    void *control = os_mmap(NULL, size, MMAP_PROT_READ | MMAP_PROT_WRITE,
                            MMAP_MAP_NONE, os_get_invalid_handle());

    ASSERT_NE(control, nullptr);
    bool advised = advised_huge_pages(control, (char *)control + size);
    os_munmap(control, size);
    if (!advised)
        GTEST_SKIP() << "the kernel takes no advice on huge pages";

    ASSERT_NO_FATAL_FAILURE(start(0));
    ASSERT_NO_FATAL_FAILURE(instantiate(lib_module()));
    WASMModuleInstanceExtraCommon *common =
        get_extra_common((WASMModuleInstanceCommon *)inst);

    ASSERT_GT(common->gc_heap_reserved, 0u);
    EXPECT_FALSE(advised_huge_pages(
        common->gc_heap_pool, common->gc_heap_pool + common->gc_heap_reserved));
}
#endif
