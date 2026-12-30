// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "chainparams.h"
#include "coins.h"
#include "rpc/protocol.h"
#include "rpc/server.h"
#include "sapling/incrementalmerkletree.h"
#include "sapling/sapling_core_write.h"
#include "validation.h"

#include <boost/test/unit_test.hpp>

namespace {
struct TreeStateSetup : RegTestingSetup {
    const int oldV5 = Params().GetConsensus().vUpgrades[Consensus::UPGRADE_V5_0].nActivationHeight;

    TreeStateSetup() { UpdateNetworkUpgradeParameters(Consensus::UPGRADE_V5_0, Consensus::NetworkUpgrade::ALWAYS_ACTIVE); }
    ~TreeStateSetup() { UpdateNetworkUpgradeParameters(Consensus::UPGRADE_V5_0, oldV5); }
};

UniValue AskFirstBlock()
{
    JSONRPCRequest request;
    request.strMethod = "getsaplingtreestate";
    request.params = UniValue(UniValue::VARR);
    request.params.push_back(0);
    request.fHelp = false;
    BOOST_REQUIRE(tableRPC[request.strMethod]);
    return tableRPC[request.strMethod]->actor(request);
}

int ErrorOfFirstBlock()
{
    try {
        AskFirstBlock();
    } catch (const UniValue& error) {
        return find_value(error, "code").get_int();
    }
    return 0;
}
}

BOOST_FIXTURE_TEST_SUITE(saplingtreestate_review_tests, TreeStateSetup)

// A tree that is not there is an error. It is never shown as an empty tree.
BOOST_AUTO_TEST_CASE(missing_tree_is_a_database_error)
{
    SaplingMerkleTree tree;
    tree.append(uint256S("1234")); // not 1, that is the empty leaf
    BOOST_REQUIRE(tree.root() != SaplingMerkleTree::empty_root());
    CBlockIndex* first = WITH_LOCK(cs_main, return chainActive[0]);
    BOOST_REQUIRE(first);

    WITH_LOCK(cs_main, first->hashFinalSaplingRoot = tree.root());
    // Two times: the first question must not leave an entry in the cache.
    BOOST_CHECK_EQUAL(ErrorOfFirstBlock(), RPC_DATABASE_ERROR);
    BOOST_CHECK_EQUAL(ErrorOfFirstBlock(), RPC_DATABASE_ERROR);

    WITH_LOCK(cs_main, pcoinsTip->PushAnchor(tree));
    const UniValue state = AskFirstBlock();
    BOOST_CHECK_EQUAL(find_value(state, "finalroot").get_str(), tree.root().GetHex());
    BOOST_CHECK_EQUAL(find_value(state, "finalstate").get_str(), EncodeHexSaplingTree(tree));

    WITH_LOCK(cs_main, pcoinsTip->PopAnchor(SaplingMerkleTree::empty_root()));
    BOOST_CHECK_EQUAL(ErrorOfFirstBlock(), RPC_DATABASE_ERROR);

    WITH_LOCK(cs_main, first->hashFinalSaplingRoot = SaplingMerkleTree::empty_root());
    BOOST_CHECK_EQUAL(find_value(AskFirstBlock(), "finalstate").get_str(), "000000");
}

BOOST_AUTO_TEST_SUITE_END()
