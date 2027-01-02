// Copyright (c) 2011-2014 The Bitcoin developers
// Copyright (c) 2017-2021 The PIVX Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "sync.h"

#include "logging.h"
#include "utilstrencodings.h"
#include "util/threadnames.h"

#include <stdio.h>
#include <system_error>
#include <map>
#include <memory>
#include <set>

#ifdef DEBUG_LOCKCONTENTION
#if !defined(HAVE_THREAD_LOCAL)
static_assert(false, "thread_local is not supported");
#endif
void PrintLockContention(const char* pszName, const char* pszFile, int nLine)
{
    LogPrintf("LOCKCONTENTION: %s\n", pszName);
    LogPrintf("Locker: %s:%d\n", pszFile, nLine);
}
#endif /* DEBUG_LOCKCONTENTION */

#ifdef DEBUG_LOCKORDER
//
// Early deadlock detection.
// Problem being solved:
//    Thread 1 locks  A, then B, then C
//    Thread 2 locks  D, then C, then A
//     --> may result in deadlock between the two threads, depending on when they run.
// Solution implemented here:
// Keep track of pairs of locks: (A before B), (A before C), etc.
// Complain if any thread tries to lock in a different order.
//

struct CLockLocation {
    CLockLocation(
        const char* pszName,
        const char* pszFile,
        int nLine,
        bool fTryIn,
        const std::string& thread_name)
        : fTry(fTryIn),
          mutexName(pszName),
          sourceFile(pszFile),
          m_thread_name(thread_name),
          sourceLine(nLine) {}

    std::string ToString() const
    {
        return strprintf(
            "%s %s:%s%s (in thread %s)",
            mutexName, sourceFile, itostr(sourceLine), (fTry ? " (TRY)" : ""), m_thread_name);
    }

    std::string Name() const
    {
        return mutexName;
    }

private:
    bool fTry;
    std::string mutexName;
    std::string sourceFile;
    std::string m_thread_name;
    int sourceLine;
};

typedef std::vector<std::pair<void*, CLockLocation> > LockStack;
typedef std::map<std::pair<void*, void*>, LockStack> LockOrders;
typedef std::set<std::pair<void*, void*> > InvLockOrders;

struct LockData {
    // Very ugly hack: as the global constructs and destructors run single
    // threaded, we use this boolean to know whether LockData still exists,
    // as DeleteLock can get called by global RecursiveMutex destructors
    // after LockData disappears.
    bool available;
    LockData() : available(true) {}
    ~LockData() { available = false; }

    LockOrders lockorders;
    InvLockOrders invlockorders;
    std::mutex dd_mutex;
};
LockData& GetLockData() {
    static LockData lockdata;
    return lockdata;
}

static thread_local LockStack g_lockstack;

static std::string DescribeLockOrder(const LockStack& stack, void* first, void* second)
{
    std::string result;
    for (const auto& entry : stack) {
        if (entry.first == first) result += " (1)";
        if (entry.first == second) result += " (2)";
        result += " " + entry.second.ToString() + "\n";
    }
    return result;
}

[[noreturn]] static void potential_deadlock_detected(const LockStack& previous, const LockStack& current,
                                                    const CLockLocation& held)
{
    const auto& requested = current.back();
    void* first = requested.first;
    void* second = previous.back().first;
    const std::string message = strprintf("potential deadlock detected: %s -> %s -> %s",
                                         requested.second.Name(), held.Name(), requested.second.Name());
    const std::string report = strprintf(
        "POTENTIAL DEADLOCK DETECTED\n"
        "Previous lock order was:\n%s"
        "Current lock order is:\n%s"
        "Last lock requested: %s\n",
        DescribeLockOrder(previous, first, second), DescribeLockOrder(current, first, second),
        requested.second.ToString());
    LogPrintf("%s", report);
    std::cerr << report;
    if (g_debug_lockorder_abort) abort();
    throw std::logic_error(message);
}

static void push_lock(void* c, const CLockLocation& locklocation)
{
    LockData& lockdata = GetLockData();
    std::lock_guard<std::mutex> lock(lockdata.dd_mutex);

    // Check every pair before recording any of them. A rejected request
    // must leave both the thread stack and the shared history unchanged.
    for (const auto& held : g_lockstack) {
        if (held.first == c) break;
        const auto previous = lockdata.lockorders.find({c, held.first});
        if (previous != lockdata.lockorders.end()) {
            LockStack current = g_lockstack;
            current.emplace_back(c, locklocation);
            potential_deadlock_detected(previous->second, current, held.second);
        }
    }

    g_lockstack.emplace_back(c, locklocation);
    for (const auto& held : g_lockstack) {
        if (held.first == c) break;
        const auto order = std::make_pair(held.first, c);
        if (lockdata.lockorders.count(order)) continue;
        lockdata.lockorders.emplace(order, g_lockstack);
        lockdata.invlockorders.emplace(c, held.first);
    }
}

static void pop_lock()
{
    g_lockstack.pop_back();
}

void EnterCritical(const char* pszName, const char* pszFile, int nLine, void* cs, bool fTry)
{
    const auto& name = util::ThreadGetInternalName();
    static thread_local const std::string id = strprintf("%s", std::this_thread::get_id());
    push_lock(cs, CLockLocation(pszName, pszFile, nLine, fTry, name.empty() ? id : name));
}

void CheckLastCritical(void* cs, std::string& lockname, const char* guardname, const char* file, int line)
{
    if (!g_lockstack.empty()) {
        const auto& lastlock = g_lockstack.back();
        if (lastlock.first == cs) {
            lockname = lastlock.second.Name();
            return;
        }
    }
    throw std::system_error(EPERM, std::generic_category(), strprintf("%s:%s %s was not most recent critical section locked", file, line, guardname));
}

void LeaveCritical()
{
    pop_lock();
}

std::string LocksHeld()
{
    std::string result;
    for (const std::pair<void*, CLockLocation>& i : g_lockstack)
        result += i.second.ToString() + std::string("\n");
    return result;
}

void AssertLockHeldInternal(const char* pszName, const char* pszFile, int nLine, void* cs)
{
    for (const std::pair<void*, CLockLocation>& i : g_lockstack)
        if (i.first == cs)
            return;
    fprintf(stderr, "Assertion failed: lock %s not held in %s:%i; locks held:\n%s", pszName, pszFile, nLine, LocksHeld().c_str());
    abort();
}

void AssertLockNotHeldInternal(const char* pszName, const char* pszFile, int nLine, void* cs)
{
    for (const std::pair<void*, CLockLocation>& i : g_lockstack) {
        if (i.first == cs) {
            tfm::format(std::cerr, "Assertion failed: lock %s held in %s:%i; locks held:\n%s", pszName, pszFile, nLine, LocksHeld());
            abort();
        }
    }
}

void DeleteLock(void* cs)
{
    LockData& lockdata = GetLockData();
    if (!lockdata.available) {
        // We're already shutting down.
        return;
    }
    std::lock_guard<std::mutex> lock(lockdata.dd_mutex);
    std::pair<void*, void*> item = std::make_pair(cs, nullptr);
    LockOrders::iterator it = lockdata.lockorders.lower_bound(item);
    while (it != lockdata.lockorders.end() && it->first.first == cs) {
        std::pair<void*, void*> invitem = std::make_pair(it->first.second, it->first.first);
        lockdata.invlockorders.erase(invitem);
        lockdata.lockorders.erase(it++);
    }
    InvLockOrders::iterator invit = lockdata.invlockorders.lower_bound(item);
    while (invit != lockdata.invlockorders.end() && invit->first == cs) {
        std::pair<void*, void*> invinvitem = std::make_pair(invit->second, invit->first);
        lockdata.lockorders.erase(invinvitem);
        lockdata.invlockorders.erase(invit++);
    }
}

bool g_debug_lockorder_abort = true;

#endif /* DEBUG_LOCKORDER */
