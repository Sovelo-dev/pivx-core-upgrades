// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

// The stored filters with changed records, and with a chain that moves while others ask.

#include "test/filterchain.h"
#include "index/blockfilterindex.h"

#include <functional>
#include <limits>

namespace {
struct ReviewChain : FilterChain {
    ~ReviewChain() { g_block_filter_index.reset(); }

    void Open()
    {
        g_block_filter_index.reset();
        g_block_filter_index = std::make_unique<BlockFilterIndex>(1 << 20);
    }

    CBlockIndex* Extend(CBlockIndex* tip, int height)
    {
        while (tip->nHeight < height) tip = Add(tip);
        Move(tip);
        return tip;
    }

    void Move(CBlockIndex* tip) { WITH_LOCK(cs_main, chainActive.SetTip(tip)); }

    // Change the database by hand while nobody has it open.
    void Change(const std::function<void(CDBWrapper&)>& change)
    {
        g_block_filter_index.reset();
        CDBWrapper db(BlockFilterIndex::Path(), 1 << 20);
        change(db);
    }

    static std::pair<char, uint32_t> Key(int height) { return {'t', htobe32(height)}; }

    // All answers from height 0, one for each count.
    static std::vector<std::string> Headers(int tip)
    {
        std::vector<std::string> result;
        for (int count = 1; count <= tip + 1; ++count)
            result.push_back(Ask(0, count, "getblockfilterheader").write());
        return result;
    }
};
}

BOOST_FIXTURE_TEST_SUITE(blockfilterindex_review_tests, ReviewChain)

BOOST_AUTO_TEST_CASE(changed_records_are_never_an_answer)
{
    auto* fork = Extend(genesis, 10);
    auto* one = Extend(fork, 40);
    auto* two = Extend(fork, 40);
    const auto filters_two = Ask(0).write();
    const auto headers_two = Headers(40);
    Move(one);
    const auto filters = Ask(0).write();
    const auto headers = Headers(40);

    Open();
    while (g_block_filter_index->SyncNext()) {}
    BOOST_REQUIRE(g_block_filter_index->GetBest() == one);

    // The record of another block at height 10, none at height 11, half a one at height 12.
    Change([](CDBWrapper& db) {
        BlockFilterEntry entry;
        BOOST_REQUIRE(db.Read(Key(11), entry));
        db.Write(Key(10), entry);
        db.Erase(Key(11));
        db.Write(Key(12), entry.hash);
    });
    Open();
    BOOST_REQUIRE(g_block_filter_index->GetBest() == one);
    for (int height : {10, 11, 12, 13}) {
        BlockFilterEntry entry;
        const auto* block = WITH_LOCK(cs_main, return chainActive[height]);
        BOOST_CHECK_EQUAL(g_block_filter_index->Read(block, entry), height == 13);
    }
    BOOST_CHECK_EQUAL(Ask(0).write(), filters);
    BOOST_CHECK(Headers(40) == headers);

    // The next block to store stands on the changed record. Nothing is built on it.
    Move(two);
    BOOST_CHECK_THROW(g_block_filter_index->SyncNext(), std::runtime_error);
    BOOST_CHECK(g_block_filter_index->GetBest() == one);
    BOOST_CHECK_EQUAL(Ask(0).write(), filters_two);
    BOOST_CHECK(Headers(40) == headers_two);
}

BOOST_AUTO_TEST_CASE(damaged_progress_is_refused)
{
    auto* tip = Extend(genesis, 40);
    Open();
    while (g_block_filter_index->SyncNext()) {}
    Extend(tip, 50);

    Change([](CDBWrapper& db) { db.Write('B', 45); });
    BOOST_CHECK_THROW(Open(), std::runtime_error);
    Change([](CDBWrapper& db) { db.Write('B', -1); });
    BOOST_CHECK_THROW(Open(), std::runtime_error);
    Change([](CDBWrapper& db) { db.Erase('B'); });
    BOOST_CHECK_THROW(Open(), std::runtime_error);
    Change([](CDBWrapper& db) { db.Write('B', std::numeric_limits<int>::max()); });
    BOOST_CHECK_THROW(Open(), std::runtime_error);

    // A height that is too low only costs work.
    Change([](CDBWrapper& db) { db.Write('B', 7); });
    Open();
    BOOST_CHECK_EQUAL(g_block_filter_index->GetBest()->nHeight, 7);
    while (g_block_filter_index->SyncNext()) {}
    BOOST_CHECK_EQUAL(g_block_filter_index->GetBest()->nHeight, 50);
    const auto with = Headers(50);
    g_block_filter_index.reset();
    BOOST_CHECK(Headers(50) == with);
}

BOOST_AUTO_TEST_CASE(answers_while_the_chain_and_the_writer_move)
{
    auto* fork = Extend(genesis, 20);
    auto* one = Extend(fork, 80);
    const auto headers_one = Headers(80);
    const auto filters_one = Ask(15, 30)["filters"].write();
    auto* two = Extend(fork, 80);
    const auto headers_two = Headers(80);
    const auto filters_two = Ask(15, 30)["filters"].write();
    BOOST_REQUIRE(headers_one[80] != headers_two[80]);
    Open();

    std::atomic<bool> stop{false};
    std::atomic<int> first{0}, second{0}, refused{0}, wrong{0}, stored{0};
    std::vector<std::thread> threads;
    threads.emplace_back([&] {
        try {
            while (!stop) {
                if (g_block_filter_index->SyncNext()) ++stored;
            }
        } catch (const std::exception&) {
            ++wrong;
        }
    });
    for (int thread = 0; thread < 2; ++thread) {
        threads.emplace_back([&, thread] {
            for (int i = thread; !stop; ++i) {
                const int count = 22 + i % 60; // the last block is always above the fork
                for (bool header : {true, false}) {
                    const auto answer = header ? Ask(0, count, "getblockfilterheader") : Ask(15, 30);
                    const std::string text = header ? answer.write() : answer["filters"].write();
                    if (text == (header ? headers_one[count - 1] : filters_one)) {
                        ++first;
                    } else if (text == (header ? headers_two[count - 1] : filters_two)) {
                        ++second;
                    } else if (answer["code"].isNum() && answer["message"].get_str() == "The chain changed, try again") {
                        ++refused;
                    } else {
                        ++wrong;
                    }
                }
            }
        });
    }
    for (int i = 0; i < 400; ++i) {
        Move(i % 2 ? two : one);
        std::this_thread::sleep_for(std::chrono::milliseconds(i % 5));
    }
    stop = true;
    for (auto& thread : threads) thread.join();
    BOOST_TEST_MESSAGE(first << " and " << second << " answers, " << refused << " refused, " << stored << " stored");
    BOOST_CHECK_EQUAL(wrong, 0);
    BOOST_CHECK(first > 0);
    BOOST_CHECK(second > 0);
    BOOST_CHECK(stored > 81);

    while (g_block_filter_index->SyncNext()) {}
    BOOST_CHECK(g_block_filter_index->GetBest() == two);
    BOOST_CHECK(Headers(80) == headers_two);
    Open();
    BOOST_CHECK(g_block_filter_index->GetBest() == two);
}

BOOST_AUTO_TEST_SUITE_END()
