// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "budget/budgetproposal.h"
#include "chainparams.h"
#include "coins.h"
#include "evo/providertx.h"
#include "evo/specialtx_validation.h"
#include "messagesigner.h"
#include "random.h"
#include "script/standard.h"
#include "validation.h"

#include <boost/test/unit_test.hpp>

BOOST_AUTO_TEST_SUITE(poolstake_payee_tests)

static CKeyID TestID(unsigned char id)
{
    CKeyID result;
    result.begin()[0] = id;
    return result;
}

static CScript PoolStake()
{
    return GetScriptForPoolStake(TestID(1), TestID(2));
}

static ProRegPL Registration()
{
    CBLSSecretKey op;
    op.MakeNewKey();
    ProRegPL pl;
    pl.keyIDOwner = TestID(3);
    pl.keyIDVoting = TestID(4);
    pl.pubKeyOperator = op.GetPublicKey();
    pl.scriptPayout = GetScriptForDestination(TestID(5));
    pl.collateralOutpoint.n = 0;
    return pl;
}

static CMutableTransaction RegistrationTx(const CTxOut& output)
{
    CMutableTransaction tx;
    tx.nVersion = CTransaction::TxVersion::SAPLING;
    tx.nType = CTransaction::TxType::PROREG;
    tx.vin.emplace_back(GetRandHash(), 0);
    tx.vout.push_back(output);
    return tx;
}

BOOST_FIXTURE_TEST_CASE(treasury_payee, TestingSetup)
{
    CBudgetProposal ordinary("payee", "", 1, GetScriptForDestination(TestID(2)), 10 * COIN, 43200, GetRandHash());
    BOOST_CHECK(ordinary.IsWellFormed(100 * COIN));

    CBudgetProposal pool("payee", "", 1, PoolStake(), 10 * COIN, 43200, GetRandHash());
    BOOST_CHECK(!pool.IsWellFormed(100 * COIN));
    BOOST_CHECK_EQUAL(pool.IsInvalidReason(), "bad-payout-is-stake");
}

static void CheckCollateralResult(bool accepted, const CValidationState& state, const std::string& reason)
{
    BOOST_CHECK_EQUAL(accepted, reason.empty());
    BOOST_CHECK_EQUAL(state.GetRejectReason(), reason);
    if (!reason.empty()) {
        int score = 0;
        BOOST_CHECK(state.IsInvalid(score));
        BOOST_CHECK_EQUAL(state.GetRejectCode(), REJECT_INVALID);
        BOOST_CHECK_EQUAL(score, reason == "bad-collateral-is-stake" ? 10 : 100);
    }
}

BOOST_FIXTURE_TEST_CASE(internal_collateral, TestingSetup)
{
    LOCK(cs_main);
    auto pl = Registration();
    auto check = [&](const CScript& script, CAmount amount, const std::string& reason) EXCLUSIVE_LOCKS_REQUIRED(cs_main) {
        auto tx = RegistrationTx(CTxOut(amount, script));
        pl.inputsHash = CalcTxInputsHash(CTransaction(tx));
        SetTxPayload(tx, pl);
        CValidationState state;
        const bool accepted = CheckSpecialTxNoContext(CTransaction(tx), state);
        CheckCollateralResult(accepted, state, reason);
    };

    const auto ordinary = GetScriptForDestination(TestID(2));
    check(ordinary, 10000 * COIN, "");
    check(ordinary, 10000 * COIN - 1, "bad-protx-collateral-amount");
    check(PoolStake(), 10000 * COIN, "bad-collateral-is-stake");
    check(PoolStake(), 5000 * COIN, "bad-collateral-is-stake");
}

BOOST_FIXTURE_TEST_CASE(external_collateral, RegTestingSetup)
{
    LOCK(cs_main);
    const auto* genesis = chainActive.Genesis();
    BOOST_REQUIRE(genesis);
    CKey collateral;
    collateral.MakeNewKey(true);
    const auto owner = collateral.GetPubKey().GetID();
    auto tx = RegistrationTx(CTxOut(COIN, GetScriptForDestination(TestID(6))));
    auto pl = Registration();
    pl.collateralOutpoint.hash = GetRandHash();
    pl.inputsHash = CalcTxInputsHash(CTransaction(tx));
    BOOST_REQUIRE(CMessageSigner::SignMessage(pl.MakeSignString(), pl.vchSig, collateral));
    SetTxPayload(tx, pl);

    auto check = [&](const CScript& script, CAmount amount, const std::string& reason) EXCLUSIVE_LOCKS_REQUIRED(cs_main) {
        CCoinsView base;
        CCoinsViewCache view(&base);
        view.AddCoin(pl.collateralOutpoint, Coin(CTxOut(amount, script), 0, false, false), false);
        CValidationState state;
        const bool accepted = CheckSpecialTx(CTransaction(tx), genesis, &view, state);
        CheckCollateralResult(accepted, state, reason);
    };

    const auto oldHeight = Params().GetConsensus().vUpgrades[Consensus::UPGRADE_V6_0].nActivationHeight;
    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_V6_0, 1);
    check(GetScriptForDestination(owner), 100 * COIN, "");
    const auto pool = GetScriptForPoolStake(TestID(1), owner);
    check(pool, 100 * COIN, "bad-collateral-is-stake");
    check(pool, 50 * COIN, "bad-collateral-is-stake");
    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_V6_0, oldHeight);
}

BOOST_FIXTURE_TEST_CASE(masternode_payees, TestingSetup)
{
    auto pl = Registration();
    CValidationState valid;
    BOOST_REQUIRE(pl.IsTriviallyValid(valid));

    pl.scriptOperatorPayout = PoolStake();
    CValidationState operatorState;
    BOOST_CHECK(!pl.IsTriviallyValid(operatorState));
    BOOST_CHECK_EQUAL(operatorState.GetRejectReason(), "bad-protx-operator-payee");

    pl.scriptOperatorPayout.clear();
    pl.scriptPayout = PoolStake();
    CValidationState ownerState;
    BOOST_CHECK(!pl.IsTriviallyValid(ownerState));
    BOOST_CHECK_EQUAL(ownerState.GetRejectReason(), "bad-protx-payee");

    ProUpRegPL update;
    update.proTxHash = GetRandHash();
    update.pubKeyOperator = pl.pubKeyOperator;
    update.keyIDVoting = pl.keyIDVoting;
    update.scriptPayout = GetScriptForDestination(TestID(5));
    BOOST_REQUIRE(update.IsTriviallyValid(valid));
    update.scriptPayout = PoolStake();
    CValidationState updateState;
    BOOST_CHECK(!update.IsTriviallyValid(updateState));
    BOOST_CHECK_EQUAL(updateState.GetRejectReason(), "bad-protx-payee");
}

BOOST_AUTO_TEST_SUITE_END()
