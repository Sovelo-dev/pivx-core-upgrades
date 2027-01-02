// Copyright (c) 2012-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "sync.h"
#include "test/test_pivx.h"

#include <boost/test/unit_test.hpp>

#ifdef DEBUG_LOCKORDER
#include "util/threadnames.h"

#include <iostream>
#include <sstream>
#endif

namespace {
#ifdef DEBUG_LOCKORDER
struct LockReportCapture {
    std::ostringstream output;
    std::streambuf* const original{std::cerr.rdbuf(output.rdbuf())};
    const bool abort_on_error{g_debug_lockorder_abort};

    LockReportCapture() { g_debug_lockorder_abort = false; }
    ~LockReportCapture()
    {
        g_debug_lockorder_abort = abort_on_error;
        std::cerr.rdbuf(original);
    }
};

template <typename MutexType>
void TestPotentialDeadLockDetected(MutexType& mutex1, MutexType& mutex2)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        int previous_line;
        {
            previous_line = __LINE__ + 1;
            LOCK2(mutex1, mutex2);
        }
        std::string message, report;
        int current_line;
        {
            LockReportCapture capture;
            try {
                current_line = __LINE__ + 1;
                LOCK2(mutex2, mutex1);
            } catch (const std::logic_error& e) {
                message = e.what();
            }
            report = capture.output.str();
        }
        BOOST_CHECK_EQUAL(message, "potential deadlock detected: mutex1 -> mutex2 -> mutex1");
        BOOST_CHECK_EQUAL(LocksHeld(), "");
        std::ostringstream thread;
        const auto& name = util::ThreadGetInternalName();
        if (name.empty()) {
            thread << std::this_thread::get_id();
        } else {
            thread << name;
        }
        const auto location = [&thread](int line) {
            return std::string(" ") + __FILE__ + ":" + std::to_string(line) +
                   " (in thread " + thread.str() + ")\n";
        };
        BOOST_CHECK_EQUAL(report,
            "POTENTIAL DEADLOCK DETECTED\n"
            "Previous lock order was:\n"
            " (1) mutex1" + location(previous_line) +
            " (2) mutex2" + location(previous_line) +
            "Current lock order is:\n"
            " (2) mutex2" + location(current_line) +
            " (1) mutex1" + location(current_line) +
            "Last lock requested: mutex1" + location(current_line));
    }
}
#else
template <typename MutexType>
void TestPotentialDeadLockDetected(MutexType& mutex1, MutexType& mutex2)
{
    {
        LOCK2(mutex1, mutex2);
    }
    bool error_thrown = false;
    try {
        LOCK2(mutex2, mutex1);
    } catch (const std::logic_error& e) {
        BOOST_CHECK_EQUAL(e.what(), "potential deadlock detected");
        error_thrown = true;
    }
    BOOST_CHECK(!error_thrown);
}
#endif
} // namespace

BOOST_FIXTURE_TEST_SUITE(sync_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(potential_deadlock_detected)
{
    RecursiveMutex rmutex1, rmutex2;
    TestPotentialDeadLockDetected(rmutex1, rmutex2);

    Mutex mutex1, mutex2;
    TestPotentialDeadLockDetected(mutex1, mutex2);
}

#ifdef DEBUG_LOCKORDER
BOOST_AUTO_TEST_CASE(rejected_request_records_no_partial_order)
{
    Mutex outer, mutex1, mutex2;
    {
        LOCK2(mutex1, mutex2);
    }
    {
        LOCK2(outer, mutex2);
        const auto before = LocksHeld();
        LockReportCapture capture;
        BOOST_CHECK_THROW({ LOCK(mutex1); }, std::logic_error);
        BOOST_CHECK_EQUAL(LocksHeld(), before);
    }
    // The failed request must not have recorded outer before mutex1.
    {
        LockReportCapture capture;
        BOOST_CHECK_NO_THROW({ LOCK2(mutex1, outer); });
    }
    BOOST_CHECK_EQUAL(LocksHeld(), "");
}
#endif

BOOST_AUTO_TEST_SUITE_END()
