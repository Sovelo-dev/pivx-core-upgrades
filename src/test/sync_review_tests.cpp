// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#include "sync.h"
#include "test/test_pivx.h"

#include <boost/test/unit_test.hpp>

#include <string>
#include <thread>

#ifdef DEBUG_LOCKORDER
#include "util/threadnames.h"

#include <iostream>
#include <new>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>

#ifndef WIN32
#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#endif

namespace {
#ifdef DEBUG_LOCKORDER
// Lets the checker throw, and collects what it writes to standard error.
struct CheckerThrows {
    std::ostringstream output;
    std::streambuf* const old_buffer{std::cerr.rdbuf(output.rdbuf())};
    const bool old_abort{g_debug_lockorder_abort};
    CheckerThrows() { g_debug_lockorder_abort = false; }
    ~CheckerThrows()
    {
        g_debug_lockorder_abort = old_abort;
        std::cerr.rdbuf(old_buffer);
    }
};

// Names the present thread and returns how the checker must print it: by its
// name, or by its ID where the build keeps no thread names (macOS, Windows).
std::string NameThread(std::string name)
{
    util::ThreadSetInternalName(std::move(name));
    std::ostringstream shown;
    if (util::ThreadGetInternalName().empty()) {
        shown << std::this_thread::get_id();
    } else {
        shown << util::ThreadGetInternalName();
    }
    return " (in thread " + shown.str() + ")\n";
}

std::string At(int line, const std::string& thread)
{
    return std::string(" ") + __FILE__ + ":" + std::to_string(line) + thread;
}
#endif
} // namespace

BOOST_FIXTURE_TEST_SUITE(sync_review_tests, BasicTestingSetup)

// Taking a recursive mutex again is no second order. It runs in every build.
BOOST_AUTO_TEST_CASE(taking_a_held_recursive_mutex_again_is_no_mistake)
{
    RecursiveMutex a, b;
    int count = 0;
    for (int i = 0; i < 2; ++i) {
        LOCK(a);
        LOCK(b);
        LOCK(a);
        LOCK(b);
        ++count;
    }
    BOOST_CHECK_EQUAL(count, 2);
}

#ifdef DEBUG_LOCKORDER
// The first order comes from a thread that has ended. Where the build
// keeps thread names, its name is longer than the space inside a std::string,
// so it must have been copied. Other locks are held around the two, and the
// wrong request is a TRY_LOCK.
BOOST_AUTO_TEST_CASE(report_names_an_ended_thread_and_all_held_locks)
{
    Mutex outer, wanted, between, held;
    int line1 = 0;
    std::string t1;
    std::thread first([&] {
        t1 = NameThread("the-first-thread-with-a-name-that-needs-the-heap");
        line1 = __LINE__ + 1;
        LOCK(wanted);
        LOCK(between);
        LOCK(held);
    });
    first.join();

    for (int attempt = 0; attempt < 2; ++attempt) {
        int line2 = 0;
        std::string t2, message, report, before, after;
        std::thread second([&] {
            t2 = NameThread("the-second-thread-with-another-name-on-the-heap");
            line2 = __LINE__ + 1;
            LOCK(outer);
            LOCK(held);
            before = LocksHeld();
            CheckerThrows capture;
            try {
                TRY_LOCK(wanted, got);
            } catch (const std::logic_error& e) {
                message = e.what();
            }
            report = capture.output.str();
            after = LocksHeld();
        });
        second.join();

        BOOST_CHECK_EQUAL(message, "potential deadlock detected: wanted -> held -> wanted");
        BOOST_CHECK_EQUAL(before, "outer" + At(line2, t2) + "held" + At(line2 + 1, t2));
        BOOST_CHECK_EQUAL(after, before);
        BOOST_CHECK_EQUAL(report,
            "POTENTIAL DEADLOCK DETECTED\n"
            "Previous lock order was:\n"
            " (1) wanted" + At(line1, t1) +
            " between" + At(line1 + 1, t1) +
            " (2) held" + At(line1 + 2, t1) +
            "Current lock order is:\n"
            " outer" + At(line2, t2) +
            " (2) held" + At(line2 + 1, t2) +
            " (1) wanted" + At(line2 + 5, " (TRY)" + t2) +
            "Last lock requested: wanted" + At(line2 + 5, " (TRY)" + t2));
    }

    // The mutex that was refused is free, and the right order still works.
    CheckerThrows capture;
    BOOST_CHECK_NO_THROW({
        LOCK(wanted);
        LOCK(held);
    });
    BOOST_CHECK_EQUAL(capture.output.str(), "");
    BOOST_CHECK_EQUAL(LocksHeld(), "");
}

// A refused request must leave nothing behind that outlives its mutex: a new
// mutex at the same address starts without a history.
BOOST_AUTO_TEST_CASE(a_new_mutex_at_the_same_address_has_no_history)
{
    Mutex other;
    std::aligned_storage<sizeof(Mutex), alignof(Mutex)>::type place;
    CheckerThrows capture;

    Mutex* mutex = new (&place) Mutex;
    {
        LOCK(*mutex);
        LOCK(other);
    }
    {
        LOCK(other);
        BOOST_CHECK_THROW({ LOCK(*mutex); }, std::logic_error);
    }
    mutex->~Mutex();

    mutex = new (&place) Mutex;
    BOOST_CHECK_NO_THROW({
        LOCK(other);
        LOCK(*mutex);
    });
    // The new order counts from now on.
    {
        LOCK(*mutex);
        BOOST_CHECK_THROW({ LOCK(other); }, std::logic_error);
    }
    mutex->~Mutex();
    BOOST_CHECK_EQUAL(LocksHeld(), "");
}

#ifndef WIN32
// What a developer meets: the checker stops the program. A child process makes
// the mistake, and both orders must stand in its standard error output.
BOOST_AUTO_TEST_CASE(a_stopped_program_has_written_both_orders)
{
    BOOST_REQUIRE(g_debug_lockorder_abort);
    Mutex mutex1, mutex2;
    {
        LOCK(mutex1);
        LOCK(mutex2);
    }

    int fds[2];
    BOOST_REQUIRE_EQUAL(pipe(fds), 0);
    const pid_t child = fork();
    BOOST_REQUIRE(child >= 0);
    if (child == 0) {
        signal(SIGABRT, SIG_DFL); // not the handler of the test framework
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        try {
            LOCK(mutex2);
            LOCK(mutex1);
        } catch (...) {
            _exit(2);
        }
        _exit(1);
    }
    close(fds[1]);
    std::string output;
    char buffer[512];
    ssize_t count;
    while ((count = read(fds[0], buffer, sizeof(buffer))) > 0) output.append(buffer, count);
    close(fds[0]);

    int status = 0;
    BOOST_REQUIRE_EQUAL(waitpid(child, &status, 0), child);
    BOOST_CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);

    const size_t previous = output.find("Previous lock order was:\n (1) mutex1 ");
    const size_t current = output.find("Current lock order is:\n (2) mutex2 ");
    const size_t last = output.find("Last lock requested: mutex1 ");
    BOOST_CHECK_MESSAGE(previous != std::string::npos && current != std::string::npos &&
                        last != std::string::npos && previous < current && current < last, output);
}
#endif
#endif

BOOST_AUTO_TEST_SUITE_END()
