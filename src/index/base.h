// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.
// Based on the BaseIndex design in Bitcoin Core 0.21.0 (MIT).

#ifndef PIVX_INDEX_BASE_H
#define PIVX_INDEX_BASE_H

#include "compat/endian.h"
#include "dbwrapper.h"
#include "threadinterrupt.h"
#include "util/system.h"
#include "validation.h"

#include <atomic>
#include <thread>

// One writer extends a contiguous chain of records. Readers can run concurrently.
template <typename Record>
class BaseIndex
{
    using Maker = Record (*)(const CBlockIndex*, const Record&);
    const std::string m_name;
    CDBWrapper m_db;
    Maker m_make;
    std::atomic<const CBlockIndex*> m_best{nullptr};
    CThreadInterrupt m_interrupt;
    std::thread m_thread;

    static std::pair<char, uint32_t> Key(int height)
    {
        return {'t', static_cast<uint32_t>(htobe32(height))};
    }

    void Resume()
    {
        int high;
        if (!m_db.Read('B', high)) {
            if (m_db.IsEmpty()) return;
            throw std::runtime_error("Missing index height");
        }
        if (high < 0) throw std::runtime_error("Invalid index height");

        LOCK(cs_main);
        high = std::min(high, chainActive.Height());
        // Up to the committed height, matching hashes form a single prefix.
        int low = 0;
        while (low <= high) {
            int mid = low + (high - low) / 2;
            Record record;
            if (!m_db.Read(Key(mid), record)) throw std::runtime_error("Missing index record");
            if (record.hash == chainActive[mid]->GetBlockHash()) {
                m_best = chainActive[mid];
                if (mid == high) break;
                low = mid + 1;
            } else {
                high = mid - 1;
            }
        }
    }

    void ThreadSync()
    {
        ScheduleBatchPriority();
        auto last = std::chrono::steady_clock::now();
        while (!m_interrupt) {
            try {
                if (!CheckDiskSpace(GetDataDir(), 200 << 20))
                    throw std::runtime_error("Low disk space");
                if (!SyncNext()) {
                    m_interrupt.sleep_for(std::chrono::seconds(1));
                    last = std::chrono::steady_clock::now();
                    continue;
                }
                auto now = std::chrono::steady_clock::now();
                if (now - last >= std::chrono::seconds(30)) {
                    LogPrintf("%s reached height %d\n", m_name, GetBest()->nHeight);
                    last = now;
                }
            } catch (const std::exception& e) {
                LogPrintf("%s: %s. Retrying in one minute\n", m_name, e.what());
                m_interrupt.sleep_for(std::chrono::minutes(1));
            }
        }
    }

public:
    BaseIndex(const std::string& name, const fs::path& path, Maker make,
              size_t cache, bool memory, bool wipe) :
        m_name(name), m_db(path, cache, memory, wipe), m_make(make)
    {
        m_interrupt.reset();
        Resume();
        LogPrintf("%s goes on after height %d\n", m_name, GetBest() ? GetBest()->nHeight : -1);
    }

    const CBlockIndex* GetBest() const { return m_best.load(); }

    bool Read(const CBlockIndex* block, Record& record) const
    {
        try {
            return m_db.Read(Key(block->nHeight), record) && record.hash == block->GetBlockHash();
        } catch (const dbwrapper_error&) {
            return false;
        }
    }

    // Call manually only when the worker is stopped.
    bool SyncNext()
    {
        const CBlockIndex* next;
        {
            LOCK(cs_main);
            if (!chainActive.Tip()) return false;
            const auto* fork = chainActive.FindFork(GetBest());
            next = fork ? chainActive.Next(fork) : chainActive.Genesis();
            if (!next) return false;
        }
        Record previous{};
        if (next->pprev && !Read(next->pprev, previous))
            throw std::runtime_error("Missing previous index record");
        Record record = m_make(next, previous);
        record.hash = next->GetBlockHash();
        CDBBatch batch(CLIENT_VERSION);
        batch.Write(Key(next->nHeight), record);
        batch.Write('B', next->nHeight);
        m_db.WriteBatch(batch);
        m_best = next;
        return true;
    }

    void Start()
    {
        m_thread = std::thread([this] { TraceThread("index", [this] { ThreadSync(); }); });
    }

    void Interrupt() { m_interrupt(); }

    ~BaseIndex()
    {
        Interrupt();
        if (m_thread.joinable()) m_thread.join();
    }
};

#endif // PIVX_INDEX_BASE_H
