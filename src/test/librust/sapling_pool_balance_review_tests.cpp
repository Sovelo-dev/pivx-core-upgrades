// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "consensus/validation.h"
#include "evo/deterministicmns.h"
#include "sapling/transaction_builder.h"
#include "util/blockstatecatcher.h"
#include "util/system.h"
#include "validation.h"
#include "validationinterface.h"

#include <boost/test/unit_test.hpp>

namespace {

uint256 TipHash()
{
    return WITH_LOCK(cs_main, return chainActive.Tip()->GetBlockHash());
}

// The balance of the pool after a block. The block must be known, and its balance too.
CAmount Balance(const uint256& hash)
{
    LOCK(cs_main);
    const CBlockIndex* index = LookupBlockIndex(hash);
    BOOST_REQUIRE(index);
    BOOST_REQUIRE(index->nChainSaplingValue);
    return *index->nChainSaplingValue;
}

} // namespace

BOOST_FIXTURE_TEST_SUITE(sapling_pool_balance_review_tests, TestChain100Setup)

// A longer branch takes one base unit more than the pool holds. The node goes back to its own
// branch with nothing spent, the same payment is good there, and a restart keeps all of it.
BOOST_AUTO_TEST_CASE(overdrawn_branch_and_restart)
{
    initZKSNARKS();
    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_V5_0, 101);
    const CScript script = CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG;
    const CTxDestination dest = coinbaseKey.GetPubKey().GetID();
    CreateAndProcessBlock({}, script);

    const CTxOut& coin = coinbaseTxns[0].vout[0];
    const CAmount balance = coin.nValue - CENT;
    CBasicKeyStore keystore;
    BOOST_REQUIRE(keystore.AddKey(coinbaseKey));
    const auto sk = libzcash::SaplingSpendingKey::random();
    const auto fvk = sk.full_viewing_key();
    TransactionBuilder shield(Params().GetConsensus(), &keystore);
    shield.AddTransparentInput(COutPoint(coinbaseTxns[0].GetHash(), 0), coin.scriptPubKey, coin.nValue);
    shield.AddSaplingOutput(fvk.ovk, sk.default_address(), balance, {});
    shield.SetFee(CENT);
    const CTransaction deposit = shield.Build().GetTxOrThrow();
    const uint256 parent = CreateAndProcessBlock({CMutableTransaction(deposit)}, script).GetHash();
    BOOST_REQUIRE(TipHash() == parent);
    BOOST_REQUIRE_EQUAL(Balance(parent), balance);

    const auto& out = deposit.sapData->vShieldedOutput.at(0);
    const auto ivk = fvk.in_viewing_key();
    const auto plaintext = libzcash::SaplingNotePlaintext::decrypt(out.encCiphertext, ivk, out.ephemeralKey, out.cmu);
    BOOST_REQUIRE(plaintext);
    const auto note = plaintext->note(ivk);
    BOOST_REQUIRE(note);
    SaplingMerkleTree tree;
    tree.append(out.cmu);
    TransactionBuilder spend(Params().GetConsensus());
    spend.AddSaplingSpend(sk.expanded_spending_key(), *note, tree.root(), tree.witness());
    spend.AddTransparentOutput(dest, balance - CENT);
    spend.SetFee(CENT);
    const CTransaction payment = spend.Build().GetTxOrThrow();
    const uint256 nullifier = payment.sapData->vShieldedSpend.at(0).nullifier;
    const COutPoint paid(payment.GetHash(), 0);
    const auto isSpent = [&] {
        LOCK(cs_main);
        const bool spent = pcoinsTip->GetNullifier(nullifier);
        BOOST_CHECK_EQUAL(pcoinsTip->HaveCoin(paid), spent);
        return spent;
    };

    // The payment waits in a block next to the tip. No rule about the balance is asked yet.
    const auto overdrawn = std::make_shared<CBlock>(CreateBlock({CMutableTransaction(payment)}, script));
    const uint256 own = CreateAndProcessBlock({}, GetScriptForDestination(dest)).GetHash();
    BOOST_REQUIRE(TipHash() == own);
    WITH_LOCK(cs_main, LookupBlockIndex(parent)->nChainSaplingValue = balance - 1);
    BOOST_REQUIRE(ProcessNewBlock(overdrawn, nullptr));
    BOOST_REQUIRE(TipHash() == own);
    BOOST_CHECK_EQUAL(Balance(overdrawn->GetHash()), -1);

    // An empty block on top makes that branch the longest one.
    CBlockIndex* overdrawnIndex = WITH_LOCK(cs_main, return LookupBlockIndex(overdrawn->GetHash()));
    const auto child = std::make_shared<CBlock>(CreateBlock({}, script, true, false, false, overdrawnIndex));
    BOOST_REQUIRE(child->hashPrevBlock == overdrawn->GetHash());
    {
        BlockStateCatcherWrapper catcher(overdrawn->GetHash());
        catcher.registerEvent();
        ProcessNewBlock(child, nullptr);
        BOOST_REQUIRE(catcher.get().found);
        BOOST_CHECK_EQUAL(catcher.get().state.GetRejectReason(), "turnstile-violation-sapling-shielded-pool");
    }
    BOOST_CHECK_EQUAL(Balance(child->GetHash()), -1);
    BOOST_REQUIRE(TipHash() == own);
    BOOST_CHECK_EQUAL(Balance(own), balance);
    BOOST_CHECK(!isSpent());
    WITH_LOCK(cs_main, LookupBlockIndex(parent)->nChainSaplingValue = balance);

    // On its own branch the node takes the same payment, down to zero.
    BOOST_TEST_CHECKPOINT("the payment on the own branch");
    const uint256 exact = CreateAndProcessBlock({CMutableTransaction(payment)}, script).GetHash();
    BOOST_REQUIRE(TipHash() == exact);
    BOOST_CHECK_EQUAL(Balance(exact), 0);
    BOOST_CHECK(isSpent());

    // A restart counts the balances again from the disk, and the refused branch stays refused.
    FlushStateToDisk();
    SyncWithValidationInterfaceQueue();
    {
        LOCK(cs_main);
        deterministicMNManager->SetTipIndex(nullptr);
        UnloadBlockIndex();
        mapPrevBlockIndex.clear();
        std::string error;
        BOOST_REQUIRE_MESSAGE(LoadBlockIndex(error), error);
        BOOST_REQUIRE(LoadChainTip(Params()));
        // As at a real start: nothing may point to an entry of the old index.
        deterministicMNManager->SetTipIndex(chainActive.Tip());
        BOOST_CHECK(LookupBlockIndex(overdrawn->GetHash())->nStatus & BLOCK_FAILED_VALID);
    }
    CValidationState state;
    BOOST_REQUIRE(ActivateBestChain(state));
    BOOST_REQUIRE(TipHash() == exact);
    BOOST_CHECK_EQUAL(Balance(parent), balance);
    BOOST_CHECK_EQUAL(Balance(own), balance);
    BOOST_CHECK_EQUAL(Balance(exact), 0);
    BOOST_CHECK(isSpent());
    BOOST_TEST_CHECKPOINT("a block after the restart");
    const uint256 next = CreateAndProcessBlock({}, script).GetHash();
    BOOST_REQUIRE(TipHash() == next);
    BOOST_CHECK_EQUAL(Balance(next), 0);
}

BOOST_AUTO_TEST_SUITE_END()
