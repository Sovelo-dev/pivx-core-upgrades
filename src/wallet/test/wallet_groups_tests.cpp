// Copyright (c) 2012-2014 The Bitcoin Core developers
// Copyright (c) 2019-2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "wallet/test/wallet_test_fixture.h"
#include "coincontrol.h"
#include "utilstrencodings.h"

#include <boost/test/unit_test.hpp>

BOOST_FIXTURE_TEST_SUITE(wallet_groups_tests, WalletTestingSetup)

BOOST_AUTO_TEST_CASE(select_by_destination)
{
    const CPubKey a(ParseHex("03b0da749730dc9b4b1f4a14d6902877a92541f5368778853d9c4a0cb7802dcfb2"));
    const CPubKey b(ParseHex("03909a67962e0ea1f61deb649f6bc3f4cef38c4f35504e51ec112de5c384df7ba0"));
    const auto addrA = GetScriptForDestination(a.GetID());
    const auto addrB = GetScriptForDestination(b.GetID());
    CCoinControl control;
    std::vector<std::unique_ptr<CWalletTx>> transactions;
    std::vector<COutput> coins;
    const auto add = [&](int amount, const CScript& script, int depth = 10, bool mine = false) {
        CMutableTransaction tx;
        tx.nLockTime = transactions.size();
        tx.vout.emplace_back(amount * COIN, script);
        if (mine) tx.vin.resize(1);
        auto wtx = std::make_unique<CWalletTx>(&m_wallet, MakeTransactionRef(std::move(tx)));
        // Model our change as in wallet_tests.cpp.
        if (mine) wtx->m_amounts[CWalletTx::DEBIT].Set(ISMINE_SPENDABLE, 1);
        coins.emplace_back(wtx.get(), 0, depth, true, true, true);
        transactions.push_back(std::move(wtx));
    };
    using Inputs = std::set<std::pair<const CWalletTx*, unsigned int>>;
    const auto check = [&](CAmount target, std::initializer_list<size_t> indices) {
        Inputs chosen, expected;
        CAmount total = 0, value = 0;
        for (auto i : indices) {
            expected.emplace(coins.at(i).tx, 0);
            value += coins.at(i).Value();
        }
        BOOST_REQUIRE(m_wallet.SelectCoinsToSpend(coins, target, chosen, total, &control));
        BOOST_CHECK(chosen == expected);
        BOOST_CHECK_EQUAL(total, value);
    };

    for (const auto& script : {addrA, GetScriptForRawPubKey(a)}) {
        coins.clear();
        add(3, addrA);
        add(2, script);
        add(4, addrB);
        control.m_avoid_partial_spends = false;
        check(3 * COIN, {0});
        control.m_avoid_partial_spends = true;
        check(3 * COIN, {2});
        check(9 * COIN / 2, {0, 1});
        check(8 * COIN, {0, 1, 2});
    }

    coins.clear();
    for (int i = 0; i < 100; ++i) add(1, addrA);
    Inputs chosen;
    CAmount total = 0;
    BOOST_REQUIRE(m_wallet.SelectCoinsToSpend(coins, 5 * COIN, chosen, total, &control));
    BOOST_CHECK_EQUAL(chosen.size(), 100U);
    BOOST_CHECK_EQUAL(total, 100 * COIN);
    add(1, addrA);
    BOOST_REQUIRE(m_wallet.SelectCoinsToSpend(coins, 5 * COIN, chosen, total, &control));
    BOOST_CHECK_EQUAL(chosen.size(), 5U);
    BOOST_CHECK_EQUAL(total, 5 * COIN);

    coins.clear();
    add(3, addrA);
    add(2, addrA, 0, true);
    check(5 * COIN / 2, {0});
    coins.pop_back();
    add(2, GetScriptForStakeDelegation(b.GetID(), a.GetID()));
    check(5 * COIN / 2, {0});

    coins.clear();
    const auto multi = GetScriptForMultisig(2, {a, b});
    add(3, multi);
    add(2, multi);
    check(5 * COIN / 2, {0});

    coins.clear();
    add(6, addrA);
    add(10000, addrA);
    check(5 * COIN, {0});

    coins.clear();
    add(3, addrA);
    add(2, addrA, 2);
    add(9, addrB);
    check(5 * COIN / 2, {2});
    coins.pop_back();
    check(5 * COIN / 2, {0, 1});
    coins.back().fSpendable = false;
    check(5 * COIN / 2, {0});
    chosen.clear();
    total = 0;
    BOOST_CHECK(!m_wallet.SelectCoinsToSpend(coins, 4 * COIN, chosen, total, &control));

    // CreateTransaction supplies only the requested output in this mode.
    coins.pop_back();
    control.Select(COutPoint(coins.front().tx->GetHash(), 0));
    check(COIN, {0});
}

BOOST_AUTO_TEST_CASE(setting_and_override)
{
    const std::string option = "-avoidpartialspends";
    const auto saved = gArgs.GetArg(option, "0");
    gArgs.ForceSetArg(option, "1");
    CCoinControl control;
    BOOST_CHECK(CWallet::AvoidPartialSpends(nullptr));
    BOOST_CHECK(CWallet::AvoidPartialSpends(&control));
    gArgs.ForceSetArg(option, "0");
    BOOST_CHECK(!CWallet::AvoidPartialSpends(nullptr));
    BOOST_CHECK(CWallet::AvoidPartialSpends(&control));
    control.SetNull();
    BOOST_CHECK(!CWallet::AvoidPartialSpends(&control));
    gArgs.ForceSetArg(option, saved);
}

BOOST_AUTO_TEST_SUITE_END()
