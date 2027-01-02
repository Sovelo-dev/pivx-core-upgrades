// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/filterchain.h"
#include "index/blockfilterindex.h"

namespace {
struct IndexedChain : FilterChain {
    ~IndexedChain() { g_block_filter_index.reset(); }

    void Open(bool memory = true)
    {
        g_block_filter_index.reset();
        g_block_filter_index = std::make_unique<BlockFilterIndex>(16 << 20, memory);
    }

    CBlockIndex* Extend(CBlockIndex* tip, int height)
    {
        while (tip->nHeight < height) tip = Add(tip);
        WITH_LOCK(cs_main, chainActive.SetTip(tip));
        return tip;
    }

    void Finish(CBlockIndex* tip)
    {
        while (g_block_filter_index->SyncNext()) {}
        BOOST_REQUIRE(g_block_filter_index->GetBest() == tip);
    }
};
}

BOOST_FIXTURE_TEST_SUITE(blockfilterindex_tests, IndexedChain)

BOOST_AUTO_TEST_CASE(missing_undo)
{
    auto* middle = Extend(genesis, 2);
    auto* tip = Extend(middle, 4);
    Open();
    BOOST_REQUIRE(g_block_filter_index->SyncNext());
    BOOST_REQUIRE(g_block_filter_index->SyncNext());
    WITH_LOCK(cs_main, middle->nStatus &= ~BLOCK_HAVE_UNDO);
    BOOST_CHECK_THROW(g_block_filter_index->SyncNext(), std::runtime_error);
    BOOST_CHECK(g_block_filter_index->GetBest() == middle->pprev);
    BOOST_CHECK_EQUAL(Ask(2)["code"].get_int(), RPC_INTERNAL_ERROR);
    WITH_LOCK(cs_main, middle->nStatus |= BLOCK_HAVE_UNDO);
    Finish(tip);
}

BOOST_AUTO_TEST_CASE(same_answers_without_block_files)
{
    auto* large = Add(Extend(genesis, 19), 0, 1001);
    auto* tip = Extend(large, 40);
    auto answers = [] {
        std::vector<std::string> results;
        for (auto range : {std::make_pair(0, 21), {3, 8}, {20, 1}, {21, 50}, {40, 1}}) {
            for (auto method : {"getblockfilters", "getblockfilterheader"}) {
                const auto answer = Ask(range.first, range.second, method);
                BOOST_REQUIRE(answer["code"].isNull());
                results.push_back(answer.write());
            }
        }
        return results;
    };
    const auto expected = answers();
    const auto short_list = Ask(0)["filters"];
    BOOST_REQUIRE_EQUAL(short_list.size(), 21U);
    Open();
    Finish(tip);
    auto check = [&] {
        BOOST_CHECK(answers() == expected);
        // The large undo record ends the disk page. Encoded filters fit in one page.
        const auto full = Ask(0)["filters"];
        BOOST_REQUIRE_EQUAL(full.size(), 41U);
        for (size_t i = 0; i < short_list.size(); ++i)
            BOOST_CHECK_EQUAL(full[i].write(), short_list[i].write());
    };
    check();
    const auto status = WITH_LOCK(cs_main, return genesis->nStatus);
    {
        LOCK(cs_main);
        genesis->nStatus &= ~(BLOCK_HAVE_DATA | BLOCK_HAVE_UNDO);
        for (auto& block : indexes) block.nStatus &= ~(BLOCK_HAVE_DATA | BLOCK_HAVE_UNDO);
    }
    check();
    g_block_filter_index.reset();
    WITH_LOCK(cs_main, genesis->nStatus = status);
    for (auto method : {"getblockfilters", "getblockfilterheader"})
        BOOST_CHECK_EQUAL(Ask(1, 1, method)["code"].get_int(), RPC_INTERNAL_ERROR);
}

BOOST_AUTO_TEST_CASE(replace_branch_one_record_at_a_time)
{
    auto* fork = Extend(genesis, 50);
    auto* one = Extend(fork, 150);
    auto* two = Extend(fork, 150);
    const auto filters = Ask(0).write();
    const auto header = Ask(0, 151, "getblockfilterheader").write();
    WITH_LOCK(cs_main, chainActive.SetTip(one));
    Open();
    Finish(one);
    WITH_LOCK(cs_main, chainActive.SetTip(two));
    JSONRPCRequest info;
    info.strMethod = "getindexinfo";
    info.fHelp = false;
    info.params = UniValue(UniValue::VARR);
    int height = 50;
    do {
        auto status = tableRPC[info.strMethod]->actor(info)["basic block filter index"];
        BOOST_CHECK_EQUAL(status["best_block_height"].get_int(), height);
        BOOST_CHECK_EQUAL(status["synced"].get_bool(), height == 150);
        ++height;
        BOOST_REQUIRE_EQUAL(Ask(0).write(), filters);
        BOOST_REQUIRE_EQUAL(Ask(0, 151, "getblockfilterheader").write(), header);
    } while (g_block_filter_index->SyncNext());
    BOOST_CHECK(g_block_filter_index->GetBest() == two);
}

BOOST_AUTO_TEST_CASE(resume_on_disk)
{
    auto* fork = Extend(genesis, 50);
    auto* one = Extend(fork, 150);
    auto* two = Extend(fork, 150);
    auto resume = [&](CBlockIndex* tip, int height) {
        g_block_filter_index.reset();
        WITH_LOCK(cs_main, chainActive.SetTip(tip));
        const auto filters = Ask(0).write();
        const auto header = Ask(0, 151, "getblockfilterheader").write();
        Open(false);
        BOOST_REQUIRE(g_block_filter_index->GetBest());
        BOOST_CHECK_EQUAL(g_block_filter_index->GetBest()->nHeight, height);
        Finish(tip);
        BOOST_CHECK_EQUAL(Ask(0).write(), filters);
        BOOST_CHECK_EQUAL(Ask(0, 151, "getblockfilterheader").write(), header);
    };
    WITH_LOCK(cs_main, chainActive.SetTip(one));
    Open(false);
    for (int i = 0; i <= 70; ++i) BOOST_REQUIRE(g_block_filter_index->SyncNext());
    resume(one, 70);
    resume(two, 50);
    auto* shorter = WITH_LOCK(cs_main, return chainActive[60]);
    resume(shorter, 60);
    resume(two, 150);
    WITH_LOCK(cs_main, chainActive.SetTip(one));
    for (int i = 0; i < 20; ++i) BOOST_REQUIRE(g_block_filter_index->SyncNext());
    resume(two, 50);
    WITH_LOCK(cs_main, chainActive.SetTip(nullptr));
    Open(false);
    BOOST_CHECK(!g_block_filter_index->GetBest());
    BOOST_CHECK(!g_block_filter_index->SyncNext());
    WITH_LOCK(cs_main, chainActive.SetTip(two));
    Finish(two);
    resume(two, 150);
}

BOOST_AUTO_TEST_CASE(missing_suffix_limit)
{
    auto* tip = Extend(genesis, 1005);
    const auto first = Ask(0, 6, "getblockfilterheader");
    JSONRPCRequest request;
    request.strMethod = "getblockfilterheader";
    request.fHelp = false;
    request.params = UniValue(UniValue::VARR);
    request.params.push_back(6);
    request.params.push_back(1000);
    request.params.push_back(first["header"]);
    const auto expected = tableRPC[request.strMethod]->actor(request);
    BOOST_REQUIRE_EQUAL(expected["height"].get_int(), tip->nHeight);
    Open();
    for (int i = 0; i < 5; ++i) BOOST_REQUIRE(g_block_filter_index->SyncNext());
    auto query = [] { return Ask(0, 5000, "getblockfilterheader"); };
    BOOST_REQUIRE(query()["code"].isNum());
    BOOST_CHECK_EQUAL(query()["code"].get_int(), RPC_MISC_ERROR);
    BOOST_CHECK_EQUAL(query()["message"].get_str(),
                      "The block filter index is not ready for this question, it has reached height 4");
    BOOST_REQUIRE(g_block_filter_index->SyncNext());
    BOOST_CHECK_EQUAL(query().write(), expected.write());
}

BOOST_AUTO_TEST_CASE(worker_reorg_and_interrupt)
{
    auto* one = Extend(genesis, 150);
    auto* two = Extend(genesis, 150);
    auto* end = Extend(two, 1150);
    WITH_LOCK(cs_main, chainActive.SetTip(one));
    Open(false);
    g_block_filter_index->Start();
    auto wait = [](CBlockIndex* target) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (g_block_filter_index->GetBest() != target && std::chrono::steady_clock::now() < deadline) {
            BOOST_REQUIRE_EQUAL(Ask(1, 1)["filters"].size(), 1U);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        BOOST_REQUIRE(g_block_filter_index->GetBest() == target);
    };
    wait(one);
    WITH_LOCK(cs_main, chainActive.SetTip(two));
    wait(two);
    WITH_LOCK(cs_main, chainActive.SetTip(end));
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (g_block_filter_index->GetBest() == two && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    BOOST_REQUIRE(g_block_filter_index->GetBest() != two);
    Open(false);
    Finish(end);
    BOOST_CHECK_EQUAL(Ask(0, 5000, "getblockfilterheader")["height"].get_int(), 1150);
}

BOOST_AUTO_TEST_SUITE_END()
