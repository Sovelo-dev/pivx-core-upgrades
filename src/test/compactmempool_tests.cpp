// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "arith_uint256.h"
#include "rpc/client.h"
#include "rpc/server.h"
#include "txmempool.h"
#include "validation.h"

#include <algorithm>
#include <boost/test/unit_test.hpp>

namespace {
struct CompactMempoolSetup : RegTestingSetup {
    std::vector<CTransactionRef> added;
    uint64_t serial{0};

    ~CompactMempoolSetup()
    {
        for (const auto& tx : added) mempool.removeRecursive(*tx);
    }

    std::string AddPayment(size_t spends)
    {
        CMutableTransaction tx;
        if (spends) {
            tx.nVersion = CTransaction::SAPLING;
            tx.sapData->vShieldedSpend.resize(spends);
            for (auto& spend : tx.sapData->vShieldedSpend)
                spend.nullifier = ArithToUint256(arith_uint256(++serial));
        } else {
            tx.vout.resize(1);
        }
        const auto entry = TestMemPoolEntryHelper().FromTx(tx);
        added.push_back(entry.GetSharedTx());
        const auto& hash = added.back()->GetHash();
        BOOST_REQUIRE(mempool.addUnchecked(hash, entry, false));
        return hash.GetHex();
    }

    static UniValue Scan(const std::string& known = "[]")
    {
        JSONRPCRequest request;
        request.strMethod = "getcompactmempool";
        request.params = RPCConvertValues(request.strMethod, {known});
        request.fHelp = false;
        return tableRPC[request.strMethod]->actor(request);
    }
};
}

BOOST_FIXTURE_TEST_SUITE(compactmempool_tests, CompactMempoolSetup)

BOOST_AUTO_TEST_CASE(limit_and_resume)
{
    std::vector<std::string> ids{AddPayment(10000), AddPayment(10000)};
    const UniValue exact = Scan();
    BOOST_CHECK(exact["complete"].get_bool());
    BOOST_CHECK_EQUAL(exact["vtx"].size(), 2U);

    ids.push_back(AddPayment(10000));
    std::sort(ids.begin(), ids.end());
    const UniValue first = Scan();
    BOOST_CHECK(!first["complete"].get_bool());
    BOOST_REQUIRE_EQUAL(first["vtx"].size(), 2U);
    UniValue known(UniValue::VARR);
    for (int i = 0; i < 2; ++i) {
        const auto& tx = first["vtx"][i];
        BOOST_CHECK_EQUAL(tx["txid"].get_str(), ids[i]);
        BOOST_CHECK_EQUAL(tx["spends"].size(), 10000U);
        known.push_back(tx["txid"]);
    }
    const UniValue last = Scan(known.write());
    BOOST_CHECK(last["complete"].get_bool());
    BOOST_REQUIRE_EQUAL(last["vtx"].size(), 1U);
    BOOST_CHECK_EQUAL(last["vtx"][0]["txid"].get_str(), ids[2]);
    BOOST_CHECK_EQUAL(last["vtx"][0]["index"].get_int(), 0);
}

BOOST_AUTO_TEST_CASE(shielded_only_in_txid_order)
{
    AddPayment(0);
    std::vector<std::string> ids;
    for (int i = 0; i < 10; ++i) ids.push_back(AddPayment(1));
    std::sort(ids.begin(), ids.end());
    const UniValue result = Scan();
    BOOST_CHECK(result["complete"].get_bool());
    BOOST_REQUIRE_EQUAL(result["vtx"].size(), ids.size());
    for (int i = 0; i < 10; ++i) {
        BOOST_CHECK_EQUAL(result["vtx"][i]["txid"].get_str(), ids[i]);
        BOOST_CHECK_EQUAL(result["vtx"][i]["index"].get_int(), i);
    }
}

BOOST_AUTO_TEST_SUITE_END()
