/*
 * Copyright (C) 2026 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* poll_oneoff, on a clock and on the ends of a pipe */

#include <pthread.h>
#include <signal.h>

#include <thread>

#include "wasi_test_fixture.h"
#include "wasm_exec_env.h"

static const uint64_t MILLISECOND = 1000000;
/* A timeout that only a test that fails waits for */
static const uint64_t LONG = 5000 * MILLISECOND;

class WasiPollTest : public WasiTest
{
  protected:
    static const uint32_t EVENTS = DATA + 0x1000;

    int pipe_fds[2] = { -1, -1 };

    /* The module reads the pipe as its fd 0 and writes it as its fd 1 */
    void SetUp() override
    {
        ASSERT_NO_FATAL_FAILURE(WasiTest::SetUp());
        ASSERT_EQ(0, pipe(pipe_fds));
        InstanceOptions options;
        options.dirs = { box };
        options.stdio[0] = pipe_fds[0];
        options.stdio[1] = pipe_fds[1];
        ASSERT_NO_FATAL_FAILURE(start(options));
    }

    void TearDown() override
    {
        WasiTest::TearDown();
        for (int fd : pipe_fds)
            if (fd >= 0)
                close(fd);
    }

    static __wasi_subscription_t clock(uint64_t userdata, uint64_t timeout,
                                       uint32_t id = __WASI_CLOCK_MONOTONIC,
                                       uint16_t flags = 0)
    {
        __wasi_subscription_t subscription;
        memset(&subscription, 0, sizeof(subscription));
        subscription.userdata = userdata;
        subscription.u.type = __WASI_EVENTTYPE_CLOCK;
        subscription.u.u.clock.clock_id = id;
        subscription.u.u.clock.timeout = timeout;
        subscription.u.u.clock.flags = flags;
        return subscription;
    }

    static __wasi_subscription_t ready(uint64_t userdata, uint8_t type,
                                       uint32_t fd)
    {
        __wasi_subscription_t subscription;
        memset(&subscription, 0, sizeof(subscription));
        subscription.userdata = userdata;
        subscription.u.type = type;
        subscription.u.u.fd_readwrite.fd = (__wasi_fd_t)fd;
        return subscription;
    }

    std::vector<__wasi_event_t> poll(
        const std::vector<__wasi_subscription_t> &subscriptions)
    {
        std::vector<__wasi_event_t> events;
        for (size_t i = 0; i < subscriptions.size(); i++)
            put(DATA + (uint32_t)(i * sizeof(subscriptions[0])),
                subscriptions[i]);
        put<uint32_t>(OUT, 0);
        EXPECT_EQ(__WASI_ESUCCESS, call("poll_oneoff", DATA, EVENTS,
                                        (uint32_t)subscriptions.size(), OUT));
        for (uint32_t i = 0; i < get<uint32_t>(OUT); i++)
            events.push_back(get<__wasi_event_t>(
                EVENTS + i * (uint32_t)sizeof(__wasi_event_t)));
        return events;
    }

    static void expect_event(const __wasi_event_t &event, uint64_t userdata,
                             uint8_t type, uint32_t error)
    {
        EXPECT_EQ(userdata, event.userdata);
        EXPECT_EQ(type, event.type) << userdata;
        EXPECT_EQ(error, event.error) << userdata;
    }
};

TEST_F(WasiPollTest, AClockAloneIsASleep)
{
    for (uint32_t id : { __WASI_CLOCK_MONOTONIC, __WASI_CLOCK_REALTIME }) {
        uint64_t before = host_clock(CLOCK_MONOTONIC);
        std::vector<__wasi_event_t> events =
            poll({ clock(7, 3 * MILLISECOND, id) });
        EXPECT_LE(before + 3 * MILLISECOND, host_clock(CLOCK_MONOTONIC));
        ASSERT_EQ(1u, events.size());
        expect_event(events[0], 7, __WASI_EVENTTYPE_CLOCK, __WASI_ESUCCESS);
    }
}

TEST_F(WasiPollTest, AClockEndsTheWaitForADescriptor)
{
    uint64_t before = host_clock(CLOCK_MONOTONIC);
    std::vector<__wasi_event_t> events = poll(
        { ready(1, __WASI_EVENTTYPE_FD_READ, 0), clock(2, 3 * MILLISECOND) });
    EXPECT_LE(before + 3 * MILLISECOND, host_clock(CLOCK_MONOTONIC));
    ASSERT_EQ(1u, events.size());
    expect_event(events[0], 2, __WASI_EVENTTYPE_CLOCK, __WASI_ESUCCESS);
}

TEST_F(WasiPollTest, TheFirstOfTwoClocksEndsTheWait)
{
    uint64_t before = host_clock(CLOCK_MONOTONIC);
    std::vector<__wasi_event_t> events =
        poll({ clock(1, LONG), clock(2, 30 * MILLISECOND) });
    EXPECT_LE(before + 30 * MILLISECOND, host_clock(CLOCK_MONOTONIC));
    ASSERT_EQ(1u, events.size());
    expect_event(events[0], 2, __WASI_EVENTTYPE_CLOCK, __WASI_ESUCCESS);

    /* there is an event for each one that ended */
    events = poll(
        { clock(1, 0), clock(2, LONG), clock(3, 0, __WASI_CLOCK_REALTIME) });
    ASSERT_EQ(2u, events.size());
    expect_event(events[0], 1, __WASI_EVENTTYPE_CLOCK, __WASI_ESUCCESS);
    expect_event(events[1], 3, __WASI_EVENTTYPE_CLOCK, __WASI_ESUCCESS);
}

/* Not cut to the milliseconds of poll, nor to one of the slices of the wait */
TEST_F(WasiPollTest, AClockBesideADescriptorIsWaitedForInFull)
{
    for (uint64_t wait : { MILLISECOND * 9 / 10, 1100 * MILLISECOND }) {
        uint64_t before = host_clock(CLOCK_MONOTONIC);
        std::vector<__wasi_event_t> events =
            poll({ ready(1, __WASI_EVENTTYPE_FD_READ, 0), clock(2, wait) });
        EXPECT_LE(before + wait, host_clock(CLOCK_MONOTONIC));
        ASSERT_EQ(1u, events.size());
        expect_event(events[0], 2, __WASI_EVENTTYPE_CLOCK, __WASI_ESUCCESS);
    }
}

TEST_F(WasiPollTest, TheLongestTimeDoesNotEnd)
{
    std::vector<__wasi_event_t> events =
        poll({ clock(1, UINT64_MAX), clock(2, 3 * MILLISECOND),
               clock(3, UINT64_MAX, __WASI_CLOCK_REALTIME,
                     __WASI_SUBSCRIPTION_CLOCK_ABSTIME) });
    ASSERT_EQ(1u, events.size());
    expect_event(events[0], 2, __WASI_EVENTTYPE_CLOCK, __WASI_ESUCCESS);
}

/* A signal of the host process ends neither a sleep nor a poll */
TEST_F(WasiPollTest, ASignalDoesNotEndTheWait)
{
    struct sigaction action, old;
    memset(&action, 0, sizeof(action));
    action.sa_handler = [](int) {};
    ASSERT_EQ(0, sigaction(SIGUSR2, &action, &old));

    for (bool descriptor : { false, true }) {
        const uint64_t wait = 100 * MILLISECOND;
        std::vector<__wasi_subscription_t> subscriptions = { clock(1, wait) };
        if (descriptor)
            subscriptions.push_back(ready(2, __WASI_EVENTTYPE_FD_READ, 0));
        pthread_t self = pthread_self();
        uint64_t before = host_clock(CLOCK_MONOTONIC);
        std::thread other([self] {
            for (int i = 0; i < 8; i++) {
                usleep(10000);
                pthread_kill(self, SIGUSR2);
            }
        });
        std::vector<__wasi_event_t> events = poll(subscriptions);
        EXPECT_LE(before + wait, host_clock(CLOCK_MONOTONIC));
        other.join();
        ASSERT_EQ(1u, events.size());
        expect_event(events[0], 1, __WASI_EVENTTYPE_CLOCK, __WASI_ESUCCESS);
    }
    EXPECT_EQ(0, sigaction(SIGUSR2, &old, nullptr));
}

#if WASM_ENABLE_THREAD_MGR != 0
TEST_F(WasiPollTest, ATerminatedInstanceDoesNotWait)
{
    for (bool descriptor : { false, true }) {
        put(DATA, clock(1, LONG));
        put(DATA + (uint32_t)sizeof(__wasi_subscription_t),
            ready(2, __WASI_EVENTTYPE_FD_READ, 0));
        uint64_t before = host_clock(CLOCK_MONOTONIC);
        wasm_module_inst_t terminated = inst;
        std::thread other([terminated] {
            usleep(50000);
            wasm_runtime_terminate(terminated);
        });
        EXPECT_EQ(TRAPPED,
                  call("poll_oneoff", DATA, EVENTS, descriptor ? 2u : 1u, OUT));
        EXPECT_GT(before + LONG, host_clock(CLOCK_MONOTONIC));
        other.join();
        EXPECT_NE(std::string::npos, trap.find("terminated by user")) << trap;

        /* the instance stays terminated */
        unload();
        InstanceOptions options;
        options.stdio[0] = pipe_fds[0];
        options.stdio[1] = pipe_fds[1];
        ASSERT_NO_FATAL_FAILURE(start(options));
    }
}
#elif WASM_ENABLE_STOP != 0
TEST_F(WasiPollTest, AStoppedCallWaitsForLessThanItAsked)
{
    for (bool descriptor : { false, true }) {
        put(DATA, clock(1, LONG));
        put(DATA + (uint32_t)sizeof(__wasi_subscription_t),
            ready(2, __WASI_EVENTTYPE_FD_READ, 0));
        uint64_t before = host_clock(CLOCK_MONOTONIC);
        wasm_exec_env_t stopped = exec_env;
        std::thread other([stopped] {
            usleep(50000);
            wasm_exec_env_stop(stopped);
        });
        EXPECT_EQ(TRAPPED,
                  call("poll_oneoff", DATA, EVENTS, descriptor ? 2u : 1u, OUT));
        EXPECT_GT(before + LONG, host_clock(CLOCK_MONOTONIC));
        other.join();
        EXPECT_NE(std::string::npos, trap.find("stopped")) << trap;

        /* the exec_env stays stopped */
        unload();
        InstanceOptions options;
        options.stdio[0] = pipe_fds[0];
        options.stdio[1] = pipe_fds[1];
        ASSERT_NO_FATAL_FAILURE(start(options));
    }
}
#endif

TEST_F(WasiPollTest, AFileIsAlwaysReady)
{
    host_write("box/file", "data");
    uint32_t fd = open_file("file");

    std::vector<__wasi_event_t> events =
        poll({ ready(1, __WASI_EVENTTYPE_FD_READ, fd),
               ready(2, __WASI_EVENTTYPE_FD_WRITE, fd), clock(3, LONG) });
    ASSERT_EQ(2u, events.size());
    expect_event(events[0], 1, __WASI_EVENTTYPE_FD_READ, __WASI_ESUCCESS);
    expect_event(events[1], 2, __WASI_EVENTTYPE_FD_WRITE, __WASI_ESUCCESS);
}

TEST_F(WasiPollTest, AnEndOfThePipeThatIsGoneIsAnEvent)
{
    ASSERT_EQ(0, close(pipe_fds[1]));
    pipe_fds[1] = -1;
    std::vector<__wasi_event_t> events =
        poll({ ready(1, __WASI_EVENTTYPE_FD_READ, 0), clock(2, LONG) });
    ASSERT_EQ(1u, events.size());
    expect_event(events[0], 1, __WASI_EVENTTYPE_FD_READ, __WASI_ESUCCESS);
    EXPECT_EQ(__WASI_EVENT_FD_READWRITE_HANGUP, events[0].u.fd_readwrite.flags);
}

TEST_F(WasiPollTest, AWriteWithNoReaderIsAnErrorOfItsEvent)
{
    ASSERT_EQ(0, close(pipe_fds[0]));
    pipe_fds[0] = -1;
    std::vector<__wasi_event_t> events =
        poll({ ready(1, __WASI_EVENTTYPE_FD_WRITE, 1), clock(2, LONG) });
    ASSERT_EQ(1u, events.size());
    EXPECT_EQ(1u, events[0].userdata);
    EXPECT_EQ(__WASI_EVENTTYPE_FD_WRITE, events[0].type);
    EXPECT_NE(__WASI_ESUCCESS, events[0].error);
}

TEST_F(WasiPollTest, ADescriptorThatCannotBePolledIsAnErrorOfItsEvent)
{
    host_write("box/file", "data");
    uint32_t fd = open_file("file", __WASI_RIGHT_FD_READ);

    std::vector<__wasi_event_t> events =
        poll({ ready(1, __WASI_EVENTTYPE_FD_READ, 1000),
               ready(2, __WASI_EVENTTYPE_FD_READ, fd), clock(3, LONG) });
    ASSERT_EQ(2u, events.size());
    expect_event(events[0], 1, __WASI_EVENTTYPE_FD_READ, __WASI_EBADF);
    expect_event(events[1], 2, __WASI_EVENTTYPE_FD_READ, __WASI_ENOTCAPABLE);
}

TEST_F(WasiPollTest, ANonblockingPipeNeverWaits)
{
    uint32_t written = 0;
    std::string bytes;

    ASSERT_EQ(__WASI_ESUCCESS, fd_fdstat_set_flags(0, __WASI_FDFLAG_NONBLOCK));
    ASSERT_EQ(__WASI_ESUCCESS, fd_fdstat_set_flags(1, __WASI_FDFLAG_NONBLOCK));
    EXPECT_EQ(__WASI_EAGAIN, fd_read(0, { 8 }, &bytes));
    EXPECT_EQ(__WASI_ESUCCESS, fd_write(1, { "data" }, &written));
    EXPECT_EQ(__WASI_ESUCCESS, fd_read(0, { 8 }, &bytes));
    EXPECT_EQ("data", bytes);

    const std::string block(4096, 'x');
    uint32_t err = __WASI_ESUCCESS;
    for (int i = 0; i < 10000 && err == __WASI_ESUCCESS; i++)
        err = fd_write(1, { block }, &written);
    EXPECT_EQ(__WASI_EAGAIN, err);
}

TEST_F(WasiPollTest, AnArrayThatCrossesTheEndOfTheMemoryTraps)
{
    const uint32_t end = MEMORY_SIZE - 3;
    put(DATA, clock(1, MILLISECOND));

    expect_out_of_bounds("subscriptions",
                         call("poll_oneoff", end, EVENTS, 1u, OUT));
    expect_out_of_bounds("events", call("poll_oneoff", DATA, end, 1u, OUT));
    expect_out_of_bounds("count", call("poll_oneoff", DATA, EVENTS, 1u, end));
}
