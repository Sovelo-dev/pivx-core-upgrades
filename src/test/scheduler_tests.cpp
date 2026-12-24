// Copyright (c) 2012-2013 The Bitcoin Core developers
// Copyright (c) 2017-2020 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "ctpl_stl.h"
#include "random.h"
#include "util/threadnames.h"
#include "scheduler.h"
#include "utiltime.h"
#if defined(HAVE_CONFIG_H)
#include "config/pivx-config.h"
#endif

#include <array>
#include <atomic>

#include <boost/thread.hpp>
#include <boost/test/unit_test.hpp>

BOOST_AUTO_TEST_SUITE(scheduler_tests)

static void microTask(CScheduler& s, boost::mutex& mutex, int& counter, int delta, std::chrono::system_clock::time_point rescheduleTime)
{
    {
        boost::unique_lock<boost::mutex> lock(mutex);
        counter += delta;
    }
    std::chrono::system_clock::time_point noTime = std::chrono::system_clock::time_point::min();
    if (rescheduleTime != noTime) {
        CScheduler::Function f = std::bind(&microTask, std::ref(s), std::ref(mutex), std::ref(counter), -delta + 1, noTime);
        s.schedule(f, rescheduleTime);
    }
}

BOOST_AUTO_TEST_CASE(manythreads)
{
    // Stress test: hundreds of microsecond-scheduled tasks,
    // serviced by 10 threads.
    //
    // So... ten shared counters, which if all the tasks execute
    // properly will sum to the number of tasks done.
    // Each task adds or subtracts from one of the counters a
    // random amount, and then schedules another task 0-1000
    // microseconds in the future to subtract or add from
    // the counter -random_amount+1, so in the end the shared
    // counters should sum to the number of initial tasks performed.
    CScheduler microTasks;

    boost::mutex counterMutex[10];
    int counter[10] = { 0 };
    FastRandomContext rng(42);
    auto zeroToNine = [](FastRandomContext& rc) -> int { return rc.randrange(10); }; // [0, 9]
    auto randomMsec = [](FastRandomContext& rc) -> int { return -11 + rc.randrange(1012); }; // [-11, 1000]
    auto randomDelta = [](FastRandomContext& rc) -> int { return -1000 + rc.randrange(2001); }; // [-1000, 1000]

    std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    std::chrono::system_clock::time_point now = start;
    std::chrono::system_clock::time_point first, last;
    size_t nTasks = microTasks.getQueueInfo(first, last);
    BOOST_CHECK(nTasks == 0);

    for (int i = 0; i < 100; ++i) {
        std::chrono::system_clock::time_point t = now + std::chrono::microseconds(randomMsec(rng));
        std::chrono::system_clock::time_point tReschedule = now + std::chrono::microseconds(500 + randomMsec(rng));
        int whichCounter = zeroToNine(rng);
        CScheduler::Function f = std::bind(&microTask, std::ref(microTasks),
                                             std::ref(counterMutex[whichCounter]), std::ref(counter[whichCounter]),
                                             randomDelta(rng), tReschedule);
        microTasks.schedule(f, t);
    }
    nTasks = microTasks.getQueueInfo(first, last);
    BOOST_CHECK(nTasks == 100);
    BOOST_CHECK(first < last);
    BOOST_CHECK(last > now);

    // As soon as these are created they will start running and servicing the queue
    boost::thread_group microThreads;
    for (int i = 0; i < 5; i++)
        microThreads.create_thread(std::bind(&CScheduler::serviceQueue, &microTasks));

    UninterruptibleSleep(std::chrono::microseconds{600});
    now = std::chrono::system_clock::now();

    // More threads and more tasks:
    for (int i = 0; i < 5; i++)
        microThreads.create_thread(std::bind(&CScheduler::serviceQueue, &microTasks));
    for (int i = 0; i < 100; i++) {
        std::chrono::system_clock::time_point t = now + std::chrono::microseconds(randomMsec(rng));
        std::chrono::system_clock::time_point tReschedule = now + std::chrono::microseconds(500 + randomMsec(rng));
        int whichCounter = zeroToNine(rng);
        CScheduler::Function f = std::bind(&microTask, std::ref(microTasks),
                                             std::ref(counterMutex[whichCounter]), std::ref(counter[whichCounter]),
                                             randomDelta(rng), tReschedule);
        microTasks.schedule(f, t);
    }

    // Drain the task queue then exit threads
    microTasks.stop(true);
    microThreads.join_all(); // ... wait until all the threads are done

    int counterSum = 0;
    for (int i = 0; i < 10; i++) {
        BOOST_CHECK(counter[i] != 0);
        counterSum += counter[i];
    }
    BOOST_CHECK_EQUAL(counterSum, 200);
}

BOOST_AUTO_TEST_CASE(rename_pool_then_stop)
{
    for (const int workers : {0, 1, 4}) {
        ctpl::thread_pool pool(workers);
        RenameThreadPool(pool, "scheduler-test");
        std::vector<std::future<bool>> checks;
        for (int i = 0; i < workers; ++i) {
            checks.push_back(pool.push([](int id) {
#ifdef HAVE_THREAD_LOCAL
                return util::ThreadGetInternalName() == "scheduler-test-" + std::to_string(id);
#else
                return true;
#endif
            }));
        }
        pool.stop(true);
        for (auto& check : checks) {
            BOOST_CHECK(check.get());
        }
        BOOST_CHECK_EQUAL(pool.size(), 0);
    }
}

BOOST_AUTO_TEST_CASE(singlethreadedscheduler_pending_includes_running)
{
    CScheduler scheduler;
    SingleThreadedSchedulerClient queue(&scheduler);
    size_t pending_during_callback{0};
    queue.AddToProcessQueue([&] { pending_during_callback = queue.CallbacksPending(); });

    BOOST_CHECK_EQUAL(queue.CallbacksPending(), 1U);
    queue.EmptyQueue();
    BOOST_CHECK_EQUAL(pending_during_callback, 1U);
    BOOST_CHECK_EQUAL(queue.CallbacksPending(), 0U);
}

BOOST_AUTO_TEST_CASE(singlethreadedscheduler_ordered)
{
    CScheduler scheduler;

    // each queue should be well ordered with respect to itself but not other queues
    SingleThreadedSchedulerClient queue1(&scheduler);
    SingleThreadedSchedulerClient queue2(&scheduler);

    // create more threads than queues
    // if the queues only permit execution of one task at once then
    // the extra threads should effectively be doing nothing
    // if they don't we'll get out of order behaviour
    boost::thread_group threads;
    for (int i = 0; i < 5; ++i) {
        threads.create_thread(boost::bind(&CScheduler::serviceQueue, &scheduler));
    }

    // Record each queue separately. Only the test thread may use the
    // Boost.Test reporter, even though the two queues run concurrently.
    struct ExecutionOrder {
        std::array<int, 100> observed{};
        std::atomic<size_t> count{0};

        void Record(int id)
        {
            // Keep distinct slots even if callbacks unexpectedly overlap.
            const size_t slot = count.fetch_add(1, std::memory_order_relaxed);
            if (slot < observed.size()) observed[slot] = id;
        }
    };
    ExecutionOrder first;
    ExecutionOrder second;
    for (int i = 0; i < 100; ++i) {
        queue1.AddToProcessQueue([i, &first]() { first.Record(i); });
        queue2.AddToProcessQueue([i, &second]() { second.Record(i); });
    }

    // finish up
    scheduler.stop(true);
    threads.join_all();

    BOOST_REQUIRE_EQUAL(first.count.load(), first.observed.size());
    BOOST_REQUIRE_EQUAL(second.count.load(), second.observed.size());
    for (int i = 0; i < 100; ++i) {
        BOOST_CHECK_EQUAL(first.observed[i], i);
        BOOST_CHECK_EQUAL(second.observed[i], i);
    }
}

BOOST_AUTO_TEST_SUITE_END()
