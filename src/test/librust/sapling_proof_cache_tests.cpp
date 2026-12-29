// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#include "test/librust/sapling_test_fixture.h"
#include "test/librust/utiltest.h"

#include "consensus/validation.h"
#include "hash.h"
#include "primitives/block.h"
#include "sapling/sapling_util.h"
#include "sapling/sapling_validation.h"
#include "sapling/transaction_builder.h"
#include "txmempool.h"
#include "util/system.h"
#include "validation.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <boost/test/unit_test.hpp>

namespace {

typedef std::pair<uint64_t, uint64_t> Stats;

void SetCacheSize(const std::string& strMiB)
{
    gArgs.ForceSetArg("-maxshieldcachesize", strMiB);
    InitShieldProofCache();
}

void CheckStats(uint64_t nHits, uint64_t nMisses)
{
    const Stats stats = ShieldProofCacheStats();
    BOOST_CHECK_EQUAL(stats.first, nHits);
    BOOST_CHECK_EQUAL(stats.second, nMisses);
}

// Returns the reject reason, or an empty string when the transaction is good
std::string Check(const CTransaction& tx, int nHeight = 3, bool isMined = true)
{
    CValidationState state;
    if (SaplingValidation::ContextualCheckTransaction(tx, state, Params(), nHeight, isMined, false)) {
        BOOST_CHECK(state.IsValid());
        return "";
    }
    BOOST_CHECK(!state.GetRejectReason().empty());
    return state.GetRejectReason();
}

// One spend, two outputs (the second one is the change)
CTransaction MakeSpend()
{
    const auto sk = libzcash::SaplingSpendingKey::random();
    const auto pa = sk.default_address();
    const auto testNote = GetTestSaplingNote(pa, 100000000);
    TransactionBuilder builder(Params().GetConsensus());
    builder.AddSaplingSpend(sk.expanded_spending_key(), testNote.note, testNote.tree.root(), testNote.tree.witness());
    builder.AddSaplingOutput(sk.full_viewing_key().ovk, pa, 50000000, {});
    builder.SetFee(10000000);
    return builder.Build().GetTxOrThrow();
}

typedef std::function<void(CMutableTransaction&)> Change;

// Changes of one bit or one unit each, for a payment with one spend and two outputs
std::vector<std::pair<std::string, Change>> Changes()
{
    return {
        {"spend cv", [](CMutableTransaction& m) { *m.sapData->vShieldedSpend[0].cv.begin() ^= 1; }},
        {"spend root", [](CMutableTransaction& m) { *m.sapData->vShieldedSpend[0].anchor.begin() ^= 1; }},
        {"spend mark", [](CMutableTransaction& m) { *m.sapData->vShieldedSpend[0].nullifier.begin() ^= 1; }},
        {"spend rk", [](CMutableTransaction& m) { *m.sapData->vShieldedSpend[0].rk.begin() ^= 1; }},
        {"spend proof, first byte", [](CMutableTransaction& m) { m.sapData->vShieldedSpend[0].zkproof.front() ^= 1; }},
        {"spend proof, last byte", [](CMutableTransaction& m) { m.sapData->vShieldedSpend[0].zkproof.back() ^= 1; }},
        {"spend signature, first byte", [](CMutableTransaction& m) { m.sapData->vShieldedSpend[0].spendAuthSig.front() ^= 1; }},
        {"spend signature, last byte", [](CMutableTransaction& m) { m.sapData->vShieldedSpend[0].spendAuthSig.back() ^= 1; }},
        {"output cv", [](CMutableTransaction& m) { *m.sapData->vShieldedOutput[1].cv.begin() ^= 1; }},
        {"output cmu", [](CMutableTransaction& m) { *m.sapData->vShieldedOutput[1].cmu.begin() ^= 1; }},
        {"output key", [](CMutableTransaction& m) { *m.sapData->vShieldedOutput[1].ephemeralKey.begin() ^= 1; }},
        {"output ciphertext", [](CMutableTransaction& m) { m.sapData->vShieldedOutput[1].encCiphertext.back() ^= 1; }},
        {"output out ciphertext", [](CMutableTransaction& m) { m.sapData->vShieldedOutput[1].outCiphertext.back() ^= 1; }},
        {"output proof, first byte", [](CMutableTransaction& m) { m.sapData->vShieldedOutput[1].zkproof.front() ^= 1; }},
        {"output proof, last byte", [](CMutableTransaction& m) { m.sapData->vShieldedOutput[1].zkproof.back() ^= 1; }},
        {"amount up", [](CMutableTransaction& m) { m.sapData->valueBalance += 1; }},
        {"amount down", [](CMutableTransaction& m) { m.sapData->valueBalance -= 1; }},
        {"binding signature, first byte", [](CMutableTransaction& m) { m.sapData->bindingSig.front() ^= 1; }},
        {"binding signature, last byte", [](CMutableTransaction& m) { m.sapData->bindingSig.back() ^= 1; }},
        {"lock time", [](CMutableTransaction& m) { m.nLockTime ^= 1; }},
    };
}

struct CacheRegTestingSetup : public SaplingRegTestingSetup
{
    ~CacheRegTestingSetup() { SetCacheSize("0"); }
};

struct CacheChainSetup : public TestChain100Setup
{
    CacheChainSetup()
    {
        initZKSNARKS();
        UpdateNetworkUpgradeParameters(Consensus::UPGRADE_V5_0, 101);
    }
    ~CacheChainSetup() { SetCacheSize("0"); }
};

} // namespace

BOOST_AUTO_TEST_SUITE(sapling_proof_cache_tests)

BOOST_FIXTURE_TEST_CASE(second_check_is_a_hit, CacheRegTestingSetup)
{
    const CTransaction tx = MakeSpend();

    SetCacheSize("1");
    CheckStats(0, 0);
    BOOST_CHECK_EQUAL(Check(tx, 3, false), "");
    CheckStats(0, 1);
    BOOST_CHECK_EQUAL(Check(tx, 3, true), "");
    CheckStats(1, 1);
    // A hit does not use the entry up: after a chain switch it is still there, at any height
    BOOST_CHECK_EQUAL(Check(tx, 2, false), "");
    BOOST_CHECK_EQUAL(Check(tx, 4, true), "");
    CheckStats(3, 1);

    // Another good payment has its own entry
    const CTransaction tx2 = MakeSpend();
    BOOST_CHECK_EQUAL(Check(tx2), "");
    CheckStats(3, 2);

    // A new setup forgets everything
    SetCacheSize("1");
    CheckStats(0, 0);
    BOOST_CHECK_EQUAL(Check(tx), "");
    CheckStats(0, 1);
}

BOOST_FIXTURE_TEST_CASE(size_limits, CacheRegTestingSetup)
{
    const CTransaction tx = MakeSpend();

    // Off without the option, with 0, and with a negative value
    CheckStats(0, 0);
    BOOST_CHECK_EQUAL(Check(tx), "");
    CheckStats(0, 0);
    for (const std::string size : {"0", "-1", "-9223372036854775808"}) {
        SetCacheSize(size);
        BOOST_CHECK_EQUAL(Check(tx), "");
        BOOST_CHECK_EQUAL(Check(tx), "");
        CheckStats(0, 0);
    }

    // Nothing was stored while it was off. Too large values are cut and work.
    for (const std::string size : {"1", "64", "65", "9223372036854775807"}) {
        SetCacheSize(size);
        BOOST_CHECK_EQUAL(Check(tx), "");
        CheckStats(0, 1);
        BOOST_CHECK_EQUAL(Check(tx), "");
        CheckStats(1, 1);
    }
}

BOOST_FIXTURE_TEST_CASE(changed_copies_are_refused, CacheRegTestingSetup)
{
    const CTransaction tx = MakeSpend();
    BOOST_REQUIRE_EQUAL(tx.sapData->vShieldedSpend.size(), 1);
    BOOST_REQUIRE_EQUAL(tx.sapData->vShieldedOutput.size(), 2);

    const auto vChanges = Changes();
    std::vector<CTransaction> vCopies;
    for (const auto& change : vChanges) {
        CMutableTransaction mtx(tx);
        change.second(mtx);
        vCopies.emplace_back(mtx);
        BOOST_CHECK_MESSAGE(vCopies.back().GetHash() != tx.GetHash(), change.first);
    }

    // The reasons without the memory
    SetCacheSize("0");
    std::vector<std::string> vReasons;
    for (size_t i = 0; i < vCopies.size(); i++) {
        vReasons.emplace_back(Check(vCopies[i]));
        BOOST_CHECK_MESSAGE(!vReasons.back().empty(), vChanges[i].first + " was accepted");
    }
    CheckStats(0, 0);

    // The same reasons while the good payment is remembered. A refusal is not stored either:
    // the second check of the same copy is a miss again.
    SetCacheSize("1");
    BOOST_CHECK_EQUAL(Check(tx), "");
    uint64_t nMisses = 1;
    for (size_t i = 0; i < vCopies.size(); i++) {
        for (int n = 0; n < 2; n++) {
            BOOST_CHECK_MESSAGE(Check(vCopies[i]) == vReasons[i], vChanges[i].first + " got another answer");
            CheckStats(0, ++nMisses);
        }
    }
    BOOST_CHECK_EQUAL(Check(tx), "");
    CheckStats(1, nMisses);
}

BOOST_FIXTURE_TEST_CASE(copies_edited_in_memory_are_refused, CacheRegTestingSetup)
{
    const CTransaction tx = MakeSpend();

    // CTransaction lets its sapData be written, but keeps the old id. These copies are not rebuilt.
    std::vector<std::pair<std::string, CTransaction>> vEdited;
    for (const auto& change : Changes()) {
        CMutableTransaction mtx(tx);
        change.second(mtx);
        if (mtx.nLockTime != tx.nLockTime) continue; // const in CTransaction
        CTransaction edited(tx);
        edited.sapData = mtx.sapData;
        BOOST_CHECK_MESSAGE(edited.GetHash() == tx.GetHash(), change.first);
        BOOST_CHECK_MESSAGE(SerializeHash(edited) != tx.GetHash(), change.first);
        vEdited.emplace_back(change.first, edited);
    }
    BOOST_REQUIRE_EQUAL(vEdited.size(), 19);

    // The reasons without the memory
    SetCacheSize("0");
    std::vector<std::string> vReasons;
    for (const auto& edited : vEdited) {
        vReasons.emplace_back(Check(edited.second));
        BOOST_CHECK_MESSAGE(!vReasons.back().empty(), edited.first + " was accepted");
    }
    CheckStats(0, 0);

    // The same reasons while the good payment with the same id is remembered
    SetCacheSize("1");
    BOOST_CHECK_EQUAL(Check(tx), "");
    uint64_t nMisses = 1;
    for (size_t i = 0; i < vEdited.size(); i++) {
        for (int n = 0; n < 2; n++) {
            BOOST_CHECK_MESSAGE(Check(vEdited[i].second) == vReasons[i], vEdited[i].first + " got another answer");
            CheckStats(0, ++nMisses);
        }
    }

    // With the good bytes back, a copy is the remembered payment again
    vEdited[0].second.sapData = tx.sapData;
    BOOST_CHECK_EQUAL(Check(vEdited[0].second), "");
    CheckStats(1, nMisses);
}

BOOST_FIXTURE_TEST_CASE(refused_before_activation, CacheRegTestingSetup)
{
    const CTransaction tx = MakeSpend();
    SetCacheSize("1");
    BOOST_CHECK_EQUAL(Check(tx), "");
    CheckStats(0, 1);

    // The height rule comes first, also for a remembered payment
    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_V5_0, 50);
    BOOST_CHECK_EQUAL(Check(tx, 49), "bad-txns-invalid-sapling-act");
    CheckStats(0, 1);
    BOOST_CHECK_EQUAL(Check(tx, 50), "");
    CheckStats(1, 1);
}

BOOST_FIXTURE_TEST_CASE(mempool_block_and_double_spend, CacheChainSetup)
{
    const CScript minerScript = CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG;
    const auto tipHash = [] { return WITH_LOCK(cs_main, return chainActive.Tip()->GetBlockHash()); };
    SetCacheSize("1");

    // Shield the first coinbase into one note
    CBasicKeyStore keystore;
    keystore.AddKey(coinbaseKey);
    const auto sk = libzcash::SaplingSpendingKey::random();
    const auto fvk = sk.full_viewing_key();
    const auto pa = sk.default_address();
    const CTxOut& coin = coinbaseTxns[0].vout[0];
    const CAmount nNote = coin.nValue - COIN;
    TransactionBuilder shield(Params().GetConsensus(), &keystore);
    shield.AddTransparentInput(COutPoint(coinbaseTxns[0].GetHash(), 0), coin.scriptPubKey, coin.nValue);
    shield.AddSaplingOutput(fvk.ovk, pa, nNote, {});
    shield.SetFee(COIN);
    const CTransaction txShield = shield.Build().GetTxOrThrow();
    BOOST_REQUIRE_EQUAL(txShield.sapData->vShieldedOutput.size(), 1);
    const CBlock blockShield = CreateAndProcessBlock({CMutableTransaction(txShield)}, minerScript);
    BOOST_REQUIRE(tipHash() == blockShield.GetHash());

    // Spend the note into the pool, first into the waiting list
    const OutputDescription& out = txShield.sapData->vShieldedOutput[0];
    const auto ivk = fvk.in_viewing_key();
    const auto plaintext = libzcash::SaplingNotePlaintext::decrypt(out.encCiphertext, ivk, out.ephemeralKey, out.cmu);
    BOOST_REQUIRE(plaintext);
    const auto note = plaintext->note(ivk);
    BOOST_REQUIRE(note);
    SaplingMerkleTree tree;
    tree.append(out.cmu);
    TransactionBuilder spend(Params().GetConsensus());
    spend.AddSaplingSpend(sk.expanded_spending_key(), *note, tree.root(), tree.witness());
    spend.AddSaplingOutput(fvk.ovk, pa, nNote - COIN, {});
    spend.SetFee(COIN);
    const CTransaction txSpend = spend.Build().GetTxOrThrow();

    Stats before = ShieldProofCacheStats();
    {
        LOCK(cs_main);
        CValidationState state;
        BOOST_REQUIRE_MESSAGE(AcceptToMemoryPool(mempool, state, MakeTransactionRef(txSpend), false, nullptr),
                              state.GetRejectReason());
    }
    CheckStats(before.first, before.second + 1);

    // In the block the proofs of the same payment are not verified again
    before = ShieldProofCacheStats();
    const CBlock blockSpend = CreateAndProcessBlock({CMutableTransaction(txSpend)}, minerScript);
    BOOST_REQUIRE(tipHash() == blockSpend.GetHash());
    BOOST_CHECK(!mempool.exists(txSpend.GetHash()));
    BOOST_CHECK(ShieldProofCacheStats().first > before.first);
    BOOST_CHECK_EQUAL(ShieldProofCacheStats().second, before.second);

    // The same payment a second time is a double spend, although its proof is remembered
    before = ShieldProofCacheStats();
    const CBlock blockAgain = CreateBlock({CMutableTransaction(txSpend)}, minerScript);
    {
        LOCK(cs_main);
        CValidationState state;
        BOOST_CHECK(!TestBlockValidity(state, blockAgain, chainActive.Tip(), true, true, false));
        BOOST_CHECK_EQUAL(state.GetRejectReason(), "bad-txns-sapling-requirements-not-met");
        CValidationState statePool;
        BOOST_CHECK(!AcceptToMemoryPool(mempool, statePool, MakeTransactionRef(txSpend), false, nullptr));
        BOOST_CHECK_EQUAL(statePool.GetRejectReason(), "bad-txns-shielded-requirements-not-met");
    }
    BOOST_CHECK_EQUAL(ShieldProofCacheStats().second, before.second);
    ProcessNewBlock(std::make_shared<const CBlock>(blockAgain), nullptr);
    BOOST_CHECK(tipHash() == blockSpend.GetHash());

    // A chain switch brings the payment back to the waiting list, without a new proof check
    before = ShieldProofCacheStats();
    {
        LOCK(cs_main);
        CValidationState state;
        BOOST_CHECK(InvalidateBlock(state, Params(), chainActive.Tip()));
    }
    BOOST_CHECK(tipHash() == blockShield.GetHash());
    BOOST_CHECK(mempool.exists(txSpend.GetHash()));
    BOOST_CHECK(ShieldProofCacheStats().first > before.first);
    BOOST_CHECK_EQUAL(ShieldProofCacheStats().second, before.second);
}

// A remembered payment with a root that this chain does not know is still refused.
// MakeSpend uses a local tree, so its root is absent at this tip.
BOOST_FIXTURE_TEST_CASE(remembered_payment_with_unknown_root, CacheChainSetup)
{
    const CTransaction tx = MakeSpend();
    const auto refused = [&] {
        LOCK(cs_main);
        CValidationState state;
        BOOST_CHECK(!AcceptToMemoryPool(mempool, state, MakeTransactionRef(tx), false, nullptr));
        BOOST_CHECK_EQUAL(state.GetRejectReason(), "bad-txns-shielded-requirements-not-met");
        BOOST_CHECK(!mempool.exists(tx.GetHash()));
    };
    SetCacheSize("0");
    refused();
    CheckStats(0, 0);
    SetCacheSize("4");
    BOOST_CHECK_EQUAL(Check(tx, 101), "");
    CheckStats(0, 1);
    refused();
}

BOOST_AUTO_TEST_SUITE_END()
