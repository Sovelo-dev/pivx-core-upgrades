// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "supplychange.h"

#include "coins.h"
#include "primitives/block.h"
#include "pubkey.h"
#include "script/standard.h"
#include "test/test_pivx.h"
#include "undo.h"

#include <boost/test/unit_test.hpp>

namespace {
constexpr int HEIGHT = 5000000;
constexpr CAmount TENTH = COIN / 10;

struct Sample {
    CBlock block;
    CBlockUndo undo;

    explicit Sample(std::initializer_list<CAmount> rewards = {0})
    {
        CMutableTransaction tx;
        tx.vin.resize(1);
        for (CAmount value : rewards) tx.vout.emplace_back(value, CScript() << OP_TRUE);
        block.vtx.push_back(MakeTransactionRef(tx));
    }

    void Stake(std::initializer_list<int> payouts, bool cold = false)
    {
        CMutableTransaction tx;
        tx.vout.resize(1);
        tx.vout.front().SetEmpty();
        CScript script = CScript() << OP_TRUE;
        if (cold) script = GetScriptForStakeDelegation(CKeyID(), CKeyID());
        for (int value : payouts) tx.vout.emplace_back(value * COIN, value == 6 ? CScript() << OP_TRUE : script);
        Spend(tx, 1000 * COIN, script);
        BOOST_REQUIRE(block.IsProofOfStake());
    }

    void Spend(CMutableTransaction tx, CAmount input, const CScript& script)
    {
        undo.vtxundo.emplace_back();
        if (input) {
            tx.vin.emplace_back(uint256S("01"), 0);
            undo.vtxundo.back().vprevout.emplace_back(CTxOut(input, script), HEIGHT - 1, false, false);
        }
        block.vtx.push_back(MakeTransactionRef(tx));
    }

    void Pay(CAmount input, CAmount output, CAmount balance, bool data = false)
    {
        CMutableTransaction tx;
        tx.nVersion = CTransaction::TxVersion::SAPLING;
        tx.sapData->valueBalance = balance;
        if (output) tx.vout.emplace_back(output, CScript() << (data ? OP_RETURN : OP_TRUE));
        Spend(tx, input, CScript() << OP_TRUE);
    }

    void Check(CAmount stake, CAmount mn, CAmount budget, CAmount fees = 0,
               CAmount data = 0, CAmount deposits = 0, CAmount withdrawals = 0) const
    {
        SupplyChange sums;
        BOOST_REQUIRE(AddSupplyChange(block, undo, HEIGHT, sums));
        BOOST_CHECK_EQUAL(sums.stakers, stake);
        BOOST_CHECK_EQUAL(sums.masternodes, mn);
        BOOST_CHECK_EQUAL(sums.treasury, budget);
        BOOST_CHECK_EQUAL(sums.created, stake + mn + budget);
        BOOST_CHECK_EQUAL(sums.fees, fees);
        BOOST_CHECK_EQUAL(sums.dataoutputs, data);
        BOOST_CHECK_EQUAL(sums.Burned(), fees + data);
        BOOST_CHECK_EQUAL(sums.pool_in, deposits);
        BOOST_CHECK_EQUAL(sums.pool_out, withdrawals);
        BOOST_CHECK_EQUAL(sums.ShieldChange(), deposits - withdrawals);
        BOOST_CHECK_EQUAL(sums.TotalChange(), stake + mn + budget - fees - data);

        CAmount transparent = 0;
        for (const auto& tx : block.vtx)
            for (const auto& out : tx->vout)
                if (!out.scriptPubKey.IsUnspendable()) transparent += out.nValue;
        for (const auto& entry : undo.vtxundo)
            for (const auto& coin : entry.vprevout) transparent -= coin.out.nValue;
        BOOST_CHECK_EQUAL(sums.TransparentChange(), transparent);
    }

    void Reject() const
    {
        SupplyChange sums{1, 2, 3, 6, 4, 5, 7, 8};
        BOOST_CHECK(!AddSupplyChange(block, undo, HEIGHT, sums));
        BOOST_CHECK_EQUAL(sums.stakers, 1);
        BOOST_CHECK_EQUAL(sums.masternodes, 2);
        BOOST_CHECK_EQUAL(sums.treasury, 3);
        BOOST_CHECK_EQUAL(sums.created, 6);
        BOOST_CHECK_EQUAL(sums.fees, 4);
        BOOST_CHECK_EQUAL(sums.dataoutputs, 5);
        BOOST_CHECK_EQUAL(sums.pool_in, 7);
        BOOST_CHECK_EQUAL(sums.pool_out, 8);
    }
};
}

BOOST_FIXTURE_TEST_SUITE(supplychange_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(stake_rewards)
{
    for (bool cold : {false, true}) {
        Sample single;
        single.Stake({1004, 6}, cold);
        single.Check(4 * COIN, 6 * COIN, 0);
        Sample split;
        split.Stake({502, 502, 6}, cold);
        split.Check(4 * COIN, 6 * COIN, 0);
    }
    Sample single;
    single.Stake({1010});
    single.Check(10 * COIN, 0, 0);
    Sample split;
    split.Stake({505, 505});
    split.Check(10 * COIN, 0, 0);
    Sample budget;
    budget.Stake({1010, 2000});
    budget.Check(10 * COIN, 0, 2000 * COIN);
}

BOOST_AUTO_TEST_CASE(coinbase_payments)
{
    Sample mn({54 * TENTH, 6 * TENTH});
    mn.Stake({1004});
    mn.Check(4 * COIN, 6 * COIN, 0);
    Sample budget({2000 * COIN});
    budget.Stake({1010});
    budget.Check(10 * COIN, 0, 2000 * COIN);
    Sample mined({41 * TENTH, 6 * COIN});
    mined.Pay(COIN, 9 * TENTH, 0);
    mined.Check(4 * COIN, 6 * COIN, 0);
}

BOOST_AUTO_TEST_CASE(pool_and_burns)
{
    Sample sample;
    sample.Stake({1010});
    sample.Pay(100 * COIN, 0, -999 * TENTH);
    sample.Pay(0, 499 * TENTH, 50 * COIN);
    sample.Pay(0, 0, TENTH);
    sample.Pay(50 * COIN, 50 * COIN, 0, true);
    sample.Check(10 * COIN, 0, 0, 3 * TENTH, 50 * COIN, 999 * TENTH, 501 * TENTH);
}

BOOST_AUTO_TEST_CASE(no_partial_sums)
{
    Sample sample;
    sample.Stake({1004, 6});
    sample.Pay(100 * COIN, 0, -999 * TENTH);
    sample.Pay(50 * COIN, 50 * COIN, 0, true);
    sample.undo.vtxundo.back().vprevout.clear();
    sample.Reject();
    sample.undo.vtxundo.pop_back();
    sample.Reject();

    constexpr CAmount limit = CAmount{1} << 62;
    for (CAmount balance : {-limit - 1, -limit, limit, limit + 1}) {
        Sample huge;
        huge.Stake({1010});
        huge.Pay(0, 0, balance);
        huge.Reject();
    }
}

BOOST_AUTO_TEST_SUITE_END()
