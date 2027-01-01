// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "arith_uint256.h"
#include "rpc/server.h"
#include "sapling/sapling_core_write.h"
#include "txmempool.h"
#include "validation.h"

#include <algorithm>
#include <chrono>
#include <thread>

#include <boost/test/unit_test.hpp>

namespace {
struct CompactMempoolReviewSetup : RegTestingSetup {
    CBlockIndex* const genesis = WITH_LOCK(cs_main, return chainActive[0]);
    std::vector<CTransactionRef> added;
    uint64_t serial{0};

    ~CompactMempoolReviewSetup()
    {
        for (const auto& tx : added) mempool.removeRecursive(*tx);
    }

    CMutableTransaction Make(size_t spends, size_t outputs = 0)
    {
        CMutableTransaction tx;
        tx.nVersion = CTransaction::SAPLING;
        tx.sapData->vShieldedSpend.resize(spends);
        for (auto& spend : tx.sapData->vShieldedSpend)
            spend.nullifier = ArithToUint256(arith_uint256(++serial));
        tx.sapData->vShieldedOutput.resize(outputs);
        tx.nLockTime = ++serial;
        return tx;
    }

    std::string Add(const CMutableTransaction& tx)
    {
        const auto entry = TestMemPoolEntryHelper().FromTx(tx);
        added.push_back(entry.GetSharedTx());
        BOOST_REQUIRE(mempool.addUnchecked(added.back()->GetHash(), entry, false));
        return added.back()->GetHash().GetHex();
    }

    // A payment whose txid stands behind the given one.
    std::string AddBehind(const std::string& txid, size_t spends)
    {
        CMutableTransaction tx = Make(spends);
        while (tx.GetHash().GetHex() <= txid) ++tx.nLockTime;
        return Add(tx);
    }

    // What a payment counts beyond its spends and outputs.
    size_t Extra()
    {
        UniValue vtx(UniValue::VARR);
        return AppendCompactSaplingTx(CTransaction(Make(1)), 0, vtx) - 1;
    }

    static UniValue Ask(const std::vector<std::string>& known = {})
    {
        JSONRPCRequest request;
        request.strMethod = "getcompactmempool";
        UniValue ids(UniValue::VARR);
        for (const auto& id : known) ids.push_back(id);
        request.params = UniValue(UniValue::VARR);
        request.params.push_back(ids);
        request.fHelp = false;
        return tableRPC[request.strMethod]->actor(request);
    }

    static std::vector<std::string> Ids(const UniValue& answer)
    {
        std::vector<std::string> ids;
        for (const auto& tx : answer["vtx"].getValues()) ids.push_back(tx["txid"].get_str());
        return ids;
    }
};
}

BOOST_FIXTURE_TEST_SUITE(compactmempool_review_tests, CompactMempoolReviewSetup)

// The sum is exactly 20,000 after the second payment: the third one stays out.
BOOST_AUTO_TEST_CASE(stops_exactly_at_the_limit)
{
    const size_t extra = Extra();
    std::vector<std::string> ids{Add(Make(4000 - extra, 6000))};
    ids.push_back(AddBehind(ids[0], 10000 - extra));
    UniValue answer = Ask();
    BOOST_CHECK(Ids(answer) == ids);
    BOOST_CHECK(answer["complete"].get_bool());

    ids.push_back(AddBehind(ids[1], 1));
    answer = Ask();
    BOOST_CHECK(Ids(answer) == std::vector<std::string>(ids.begin(), ids.begin() + 2));
    BOOST_CHECK(!answer["complete"].get_bool());
    answer = Ask({ids[0], ids[1]});
    BOOST_CHECK(Ids(answer) == std::vector<std::string>{ids[2]});
    BOOST_CHECK(answer["complete"].get_bool());
    // Known payments do not count.
    BOOST_CHECK(Ask({ids[1]})["complete"].get_bool());
}

// One below the limit: the next payment comes as a whole, however large it is.
BOOST_AUTO_TEST_CASE(goes_on_one_below_the_limit)
{
    const size_t extra = Extra();
    std::vector<std::string> ids{Add(Make(10000 - extra))};
    ids.push_back(AddBehind(ids[0], 9999 - extra));
    ids.push_back(AddBehind(ids[1], 20001));
    ids.push_back(AddBehind(ids[2], 1));
    const UniValue answer = Ask();
    BOOST_CHECK(Ids(answer) == std::vector<std::string>(ids.begin(), ids.begin() + 3));
    BOOST_CHECK(!answer["complete"].get_bool());
    BOOST_CHECK_EQUAL(answer["vtx"][2]["spends"].size(), 20001U);
}

// A client that follows the help text gets every payment once and comes to an end.
BOOST_AUTO_TEST_CASE(client_gets_everything_once)
{
    std::vector<std::string> all;
    for (int i = 0; i < 60; ++i) all.push_back(Add(Make(i * 37 % 1900, 1 + i * 53 % 700)));
    // Only a balance, without a spend or an output: still a shielded payment.
    CMutableTransaction bare = Make(0);
    bare.sapData->valueBalance = 1;
    all.push_back(Add(bare));
    std::sort(all.begin(), all.end());

    std::vector<std::string> known;
    bool complete = false;
    int rounds = 0;
    while (!complete && rounds < 60) {
        const UniValue answer = Ask(known);
        const auto ids = Ids(answer);
        BOOST_REQUIRE(!ids.empty());
        for (size_t i = 0; i < ids.size(); ++i)
            BOOST_CHECK_EQUAL(answer["vtx"][i]["index"].get_int(), (int)i);
        known.insert(known.end(), ids.begin(), ids.end());
        complete = answer["complete"].get_bool();
        ++rounds;
    }
    BOOST_CHECK(complete);
    BOOST_CHECK(rounds > 2);
    BOOST_CHECK(known == all);
    BOOST_CHECK(Ids(Ask(all)).empty());
}

// No block may come between the tip and the list of one answer. So a request that
// has to wait for the list keeps the chain locked until it has the list too.
BOOST_AUTO_TEST_CASE(tip_and_list_belong_together)
{
    const std::string id = Add(Make(1));
    UniValue answer;
    std::thread asker;
    bool chainLocked = false;
    {
        LOCK(mempool.cs);
        asker = std::thread([&] { answer = Ask(); });
        // Ten times in a row, because a short hold of the chain is not enough. Another
        // thread looks, because this one has the list and must not ask for the chain.
        std::thread([&] {
            int inRow = 0;
            for (int i = 0; i < 1000 && inRow < 10; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                TRY_LOCK(cs_main, chain);
                inRow = chain ? 0 : inRow + 1;
            }
            chainLocked = inRow == 10;
        }).join();
    }
    asker.join();
    BOOST_CHECK(chainLocked);
    BOOST_CHECK(Ids(answer) == std::vector<std::string>{id});
    BOOST_CHECK_EQUAL(answer["hash"].get_str(), genesis->GetBlockHash().GetHex());
}

BOOST_AUTO_TEST_SUITE_END()
