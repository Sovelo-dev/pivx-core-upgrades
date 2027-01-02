// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "wallet/test/wallet_test_fixture.h"

#include <boost/test/unit_test.hpp>

BOOST_FIXTURE_TEST_SUITE(wallet_groups_review_tests, WalletTestingSetup)

// Whatever lies in the wallet: each coin that can be spent is in exactly one group, and only coins of one address share one.
BOOST_AUTO_TEST_CASE(every_coin_in_exactly_one_group)
{
    FastRandomContext rng(true);
    const CAmount deposit = Params().GetConsensus().nMNCollateralAmt;
    std::vector<CPubKey> keys;
    for (int i = 0; i < 4; ++i) {
        CKey key;
        key.MakeNewKey(true);
        keys.push_back(key.GetPubKey());
    }

    size_t shared = 0, crowded = 0;
    for (int round = 0; round < 40; ++round) {
        std::vector<std::unique_ptr<CWalletTx>> transactions;
        std::vector<COutput> coins;
        std::map<CTxDestination, size_t> expected;
        size_t alone = 0, spendable = 0;
        const int count = round < 20 ? rng.randrange(40) : 300 + rng.randrange(600);
        for (int n = 0; n < count; ++n) {
            const CPubKey& key = keys[rng.randrange(round % 4 + 1)];
            CTxDestination dest = key.GetID();
            CScript script = GetScriptForDestination(dest);
            bool single = false;
            switch (rng.randrange(8)) {
            case 0: script = GetScriptForRawPubKey(key); break;
            case 1: dest = CScriptID(script); script = GetScriptForDestination(dest); break;
            case 2: script = GetScriptForStakeDelegation(keys[3].GetID(), key.GetID()); single = true; break;
            case 3: script = GetScriptForMultisig(1, {key, keys[3]}); single = true; break;
            default: break;
            }
            const CAmount value = rng.randrange(10) ? 1 + rng.randrange(COIN) : deposit - 1 + rng.randrange(3);
            const int depth = rng.randrange(10) ? 1 + rng.randrange(20) : 0;
            const bool can_spend = rng.randrange(10);
            CMutableTransaction tx;
            tx.nLockTime = n;
            tx.vout.emplace_back(COIN, CScript());
            tx.vout.emplace_back(value, script);
            transactions.push_back(std::make_unique<CWalletTx>(&m_wallet, MakeTransactionRef(std::move(tx))));
            coins.emplace_back(transactions.back().get(), 1, depth, can_spend, true, true);
            if (!can_spend) continue;
            ++spendable;
            if (single || depth == 0 || value == deposit) ++alone;
            else ++expected[dest];
        }

        size_t group_count = alone;
        for (const auto& entry : expected) {
            group_count += entry.second > MAX_GROUP_COINS ? entry.second : 1;
            if (entry.second > MAX_GROUP_COINS) ++crowded;
        }
        for (const bool whole : {false, true}) {
            const auto groups = GroupOutputs(coins, whole);
            BOOST_CHECK_EQUAL(groups.size(), whole ? group_count : spendable);
            std::set<const CWalletTx*> seen;
            for (const auto& group : groups) {
                BOOST_REQUIRE(!group.coins.empty() && group.coins.size() <= MAX_GROUP_COINS);
                if (group.coins.size() > 1) ++shared;
                CTxDestination first;
                CAmount value = 0;
                for (const auto& coin : group.coins) {
                    BOOST_CHECK(coin.fSpendable);
                    BOOST_CHECK_EQUAL(coin.i, 1);
                    BOOST_CHECK(seen.insert(coin.tx).second);
                    value += coin.tx->tx->vout[1].nValue;
                    if (group.coins.size() == 1) continue;
                    CTxDestination dest;
                    BOOST_REQUIRE(ExtractDestination(coin.tx->tx->vout[1].scriptPubKey, dest));
                    if (&coin == &group.coins.front()) first = dest;
                    BOOST_CHECK(dest == first);
                }
                BOOST_CHECK_EQUAL(group.value, value);
            }
            BOOST_CHECK_EQUAL(seen.size(), spendable);
        }
    }
    // The random wallets must have met both cases.
    BOOST_CHECK(shared > 0);
    BOOST_CHECK(crowded > 0);
}

BOOST_AUTO_TEST_SUITE_END()
