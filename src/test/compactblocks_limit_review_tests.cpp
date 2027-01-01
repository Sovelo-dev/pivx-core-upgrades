// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "arith_uint256.h"
#include "chainparams.h"
#include "pow.h"
#include "rpc/protocol.h"
#include "rpc/server.h"
#include "validation.h"

#include <memory>

#include <boost/test/unit_test.hpp>

namespace {
// How often a block holds each kind of payment.
struct Load {
    size_t spendOnly{0};   // one spend
    size_t outputOnly{0};  // one output
    size_t balanceOnly{0}; // a value balance without spends and outputs
    size_t emptyPrivate{0}; // the Sapling version without private data
    size_t open{0};        // no private part at all
};

// Blocks on the disk and in the active chain, without the checks of a new block.
struct LimitSetup : RegTestingSetup {
    CBlockIndex* const genesis = WITH_LOCK(cs_main, return chainActive[0]);
    std::vector<std::unique_ptr<uint256>> hashes;
    std::vector<std::unique_ptr<CBlockIndex>> indexes;
    FlatFilePos next{1, 0};
    uint64_t number{0};

    ~LimitSetup() { WITH_LOCK(cs_main, chainActive.SetTip(genesis)); }

    void SetTip(CBlockIndex* tip) { WITH_LOCK(cs_main, chainActive.SetTip(tip)); }

    CBlockIndex* Add(CBlockIndex* prev, const Load& load)
    {
        CBlock block;
        block.hashPrevBlock = prev->GetBlockHash();
        block.nTime = prev->nTime + 60;
        block.nBits = UintToArith256(Params().GetConsensus().powLimit).GetCompact();
        block.hashMerkleRoot = ArithToUint256(arith_uint256(++number));

        const auto add = [&](size_t times, int kind) {
            for (size_t i = 0; i < times; ++i) {
                CMutableTransaction mtx;
                mtx.nLockTime = ++number;
                if (kind) mtx.nVersion = CTransaction::SAPLING;
                if (kind < 2) mtx.vout.resize(1);
                if (kind == 2) mtx.sapData->vShieldedSpend.resize(1);
                if (kind == 3) mtx.sapData->vShieldedOutput.resize(1);
                if (kind == 4) mtx.sapData->valueBalance = 1;
                block.vtx.push_back(MakeTransactionRef(mtx));
            }
        };
        // The unlisted ones stand before and behind the listed ones.
        add(1 + load.open, 0);
        add(load.spendOnly, 2);
        add(load.emptyPrivate, 1);
        add(load.outputOnly, 3);
        add(load.balanceOnly, 4);
        add(load.open, 0);
        while (UintToArith256(block.GetHash()) > UintToArith256(Params().GetConsensus().powLimit)) ++block.nNonce;

        FlatFilePos pos = next;
        BOOST_REQUIRE(WriteBlockToDisk(block, pos));
        next.nPos = pos.nPos + GetSerializeSize(block, CLIENT_VERSION);

        hashes.push_back(std::make_unique<uint256>(block.GetHash()));
        indexes.push_back(std::make_unique<CBlockIndex>(block));
        CBlockIndex* index = indexes.back().get();
        index->phashBlock = hashes.back().get();
        index->pprev = prev;
        index->nHeight = prev->nHeight + 1;
        LOCK(cs_main);
        index->nFile = pos.nFile;
        index->nDataPos = pos.nPos;
        index->nStatus |= BLOCK_HAVE_DATA;
        return index;
    }
};

UniValue Ask(int start, int count = 1000)
{
    JSONRPCRequest request;
    request.strMethod = "getcompactblocks";
    request.params = UniValue(UniValue::VARR);
    request.params.push_back(start);
    request.params.push_back(count);
    request.fHelp = false;
    return tableRPC[request.strMethod]->actor(request);
}

int LastHeight(const UniValue& list) { return find_value(list[list.size() - 1], "height").get_int(); }

// The count as a client can do it, only from what the answer shows.
size_t Count(const UniValue& block)
{
    const UniValue& vtx = find_value(block, "vtx");
    size_t count = 0;
    for (size_t i = 0; i < vtx.size(); ++i)
        count += 1 + find_value(vtx[i], "spends").size() + find_value(vtx[i], "outputs").size();
    return count;
}
}

BOOST_FIXTURE_TEST_SUITE(compactblocks_limit_review_tests, LimitSetup)

// One below the limit goes on, the limit itself stops. Payments that are not listed never count.
BOOST_AUTO_TEST_CASE(exact_edge_with_unlisted_payments)
{
    // 2 * 6000 + 2 * 3999 + 1 = 19,999
    CBlockIndex* tip = Add(genesis, {6000, 3999, 1, 50, 50});
    tip = Add(tip, {0, 0, 0, 3000, 3000});
    tip = Add(tip, {0, 0, 1, 0, 0});
    tip = Add(tip, {1, 0, 0, 0, 0});
    SetTip(tip);

    const UniValue list = Ask(1);
    BOOST_CHECK_EQUAL(Count(list[0]), 19999U);
    BOOST_CHECK_EQUAL(LastHeight(list), 3);
    BOOST_CHECK_EQUAL(find_value(list[1], "vtx").size(), 0U);
    BOOST_CHECK_EQUAL(LastHeight(Ask(1, 2)), 2);
    BOOST_CHECK_EQUAL(LastHeight(Ask(2)), 4);
}

// Every answer is as long as the limit allows and no longer, from every start.
BOOST_AUTO_TEST_CASE(every_answer_can_be_recounted)
{
    CBlockIndex* tip = genesis;
    for (size_t i = 1; i <= 24; ++i)
        tip = Add(tip, {i * 977 % 2500, i * 1409 % 2500, i % 3, i % 5, i % 7});
    SetTip(tip);

    bool stopped = false;
    for (int start = 1; start <= tip->nHeight; ++start) {
        const UniValue list = Ask(start);
        size_t before = 0;
        for (size_t i = 0; i + 1 < list.size(); ++i) before += Count(list[i]);
        BOOST_CHECK(before < 20000);
        if (LastHeight(list) == tip->nHeight) continue;
        BOOST_CHECK(before + Count(list[list.size() - 1]) >= 20000);
        stopped = true;
    }
    BOOST_CHECK(stopped);
}

// The chain changes between two answers. The client sees it and goes back, and the limit
// is counted anew on the other branch. A bad block behind the limit does no harm.
BOOST_AUTO_TEST_CASE(other_branch_between_two_answers)
{
    CBlockIndex* fork = Add(genesis, {5000, 0, 0, 0, 0});
    CBlockIndex* one = Add(Add(fork, {5000, 0, 0, 0, 0}), {1, 0, 0, 0, 0});
    CBlockIndex* two = Add(Add(fork, {4999, 0, 1, 0, 0}), {0, 1, 0, 0, 0});
    two = Add(two, {1, 0, 0, 0, 0});

    SetTip(one);
    WITH_LOCK(cs_main, one->nStatus &= ~BLOCK_HAVE_DATA);
    const UniValue first = Ask(1);
    BOOST_CHECK_EQUAL(LastHeight(first), 2);
    BOOST_CHECK_EXCEPTION(Ask(3), UniValue, [](const UniValue& error) {
        return find_value(error, "code").get_int() == RPC_INTERNAL_ERROR;
    });

    SetTip(two);
    const UniValue second = Ask(3);
    BOOST_CHECK_EQUAL(LastHeight(second), 4);
    BOOST_CHECK(find_value(second[0], "previousblockhash").get_str() != find_value(first[1], "hash").get_str());
    // 10,000 + 9,999 + 2: here the limit falls one block later.
    const UniValue again = Ask(1);
    BOOST_CHECK_EQUAL(LastHeight(again), 3);
    BOOST_CHECK_EQUAL(find_value(again[0], "hash").get_str(), find_value(first[0], "hash").get_str());
    BOOST_CHECK_EQUAL(find_value(again[2], "hash").get_str(), find_value(second[0], "hash").get_str());
}

BOOST_AUTO_TEST_SUITE_END()
