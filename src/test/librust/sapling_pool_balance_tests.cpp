// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "consensus/validation.h"
#include "sapling/transaction_builder.h"
#include "test/test_pivx.h"
#include "test/util/blocksutil.h"
#include "util/system.h"
#include "validation.h"

#include <boost/test/unit_test.hpp>

namespace {

CBlockIndex* RequireTip(const CBlock& block, CAmount balance)
{
    LOCK(cs_main);
    CBlockIndex* tip = chainActive.Tip();
    BOOST_REQUIRE(tip->GetBlockHash() == block.GetHash());
    BOOST_REQUIRE(tip->nChainSaplingValue);
    BOOST_REQUIRE_EQUAL(*tip->nChainSaplingValue, balance);
    return tip;
}

} // namespace

BOOST_FIXTURE_TEST_SUITE(sapling_pool_balance_tests, TestChain100Setup)

BOOST_AUTO_TEST_CASE(spend_last_base_unit)
{
    initZKSNARKS();
    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_V5_0, 101);
    const CScript minerScript = CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG;
    const CTxDestination dest = coinbaseKey.GetPubKey().GetID();
    for (int i = 0; i < 10; ++i) CreateAndProcessBlock({}, minerScript);
    BOOST_REQUIRE_EQUAL(WITH_LOCK(cs_main, return chainActive.Height()), 110);

    // Five rewards of 250 PIV fund one note, public change and a fee.
    const CAmount payout = 1000 * COIN;
    const CAmount fee = CENT;
    const CAmount balance = payout + fee;
    CBasicKeyStore keystore;
    BOOST_REQUIRE(keystore.AddKey(coinbaseKey));
    const auto sk = libzcash::SaplingSpendingKey::random();
    const auto fvk = sk.full_viewing_key();
    TransactionBuilder shield(Params().GetConsensus(), &keystore);
    for (int i = 0; i < 5; ++i) {
        const auto& tx = coinbaseTxns[i];
        const auto& coin = tx.vout[0];
        BOOST_REQUIRE_EQUAL(coin.nValue, 250 * COIN);
        shield.AddTransparentInput(COutPoint(tx.GetHash(), 0), coin.scriptPubKey, coin.nValue);
    }
    shield.AddSaplingOutput(fvk.ovk, sk.default_address(), balance, {});
    shield.AddTransparentOutput(dest, 250 * COIN - 2 * CENT);
    shield.SetFee(fee);
    const CTransaction deposit = shield.Build().GetTxOrThrow();
    BOOST_REQUIRE_EQUAL(deposit.sapData->vShieldedOutput.size(), 1U);
    const CBlock parent = CreateAndProcessBlock({CMutableTransaction(deposit)}, minerScript);
    CBlockIndex* parentIndex = RequireTip(parent, balance);

    const auto& out = deposit.sapData->vShieldedOutput.front();
    const auto ivk = fvk.in_viewing_key();
    const auto plaintext = libzcash::SaplingNotePlaintext::decrypt(out.encCiphertext, ivk, out.ephemeralKey, out.cmu);
    BOOST_REQUIRE(plaintext);
    const auto note = plaintext->note(ivk);
    BOOST_REQUIRE(note);
    SaplingMerkleTree tree;
    tree.append(out.cmu);
    TransactionBuilder spend(Params().GetConsensus());
    spend.AddSaplingSpend(sk.expanded_spending_key(), *note, tree.root(), tree.witness());
    spend.AddTransparentOutput(dest, payout);
    spend.SetFee(fee);
    const CMutableTransaction payment(spend.Build().GetTxOrThrow());
    BOOST_REQUIRE_EQUAL(payment.sapData->valueBalance, balance);

    // Use different coinbases so the rejected hash cannot mask the second result.
    auto shortBlock = std::make_shared<CBlock>(CreateBlock({payment}, minerScript));
    auto exactBlock = std::make_shared<CBlock>(CreateBlock({payment}, GetScriptForDestination(dest)));
    BOOST_REQUIRE(shortBlock->GetHash() != exactBlock->GetHash());
    BOOST_REQUIRE(shortBlock->hashPrevBlock == parent.GetHash());
    BOOST_REQUIRE(exactBlock->hashPrevBlock == parent.GetHash());

    // For the first block the parent balance is one base unit too low.
    {
        LOCK(cs_main);
        parentIndex->nChainSaplingValue = balance - 1;
    }
    ProcessBlockAndCheckRejectionReason(shortBlock, "turnstile-violation-sapling-shielded-pool", parentIndex->nHeight);
    {
        LOCK(cs_main);
        parentIndex->nChainSaplingValue = balance;
        BOOST_REQUIRE(chainActive.Tip() == parentIndex);
    }

    BOOST_REQUIRE(ProcessNewBlock(exactBlock, nullptr));
    CBlockIndex* exactIndex = RequireTip(*exactBlock, 0);
    const CBlock child = CreateAndProcessBlock({}, minerScript);
    RequireTip(child, 0);

    CValidationState state;
    {
        LOCK(cs_main);
        BOOST_REQUIRE(InvalidateBlock(state, Params(), exactIndex));
        RequireTip(parent, balance);
        BOOST_REQUIRE(ReconsiderBlock(state, exactIndex));
    }
    BOOST_REQUIRE(ActivateBestChain(state));
    RequireTip(child, 0);
}

BOOST_AUTO_TEST_SUITE_END()
