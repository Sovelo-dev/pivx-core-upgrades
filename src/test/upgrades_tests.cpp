// Copyright (c) 2017 The Zcash Core developers
// Copyright (c) 2020 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "chainparams.h"
#include "consensus/upgrades.h"
#include "optional.h"
#include "test/test_pivx.h"

#include <boost/test/unit_test.hpp>

struct UpgradesTest : public TestingSetup
{
    int DefaultActivation[Consensus::MAX_NETWORK_UPGRADES];
    UpgradesTest()
    {
        SelectParams(CBaseChainParams::REGTEST);
        // Save activation heights in DefaultActivation and set all upgrades to inactive.
        for (uint32_t idx = Consensus::BASE_NETWORK + 1; idx < Consensus::MAX_NETWORK_UPGRADES; idx++) {
            DefaultActivation[idx] = Params().GetConsensus().vUpgrades[idx].nActivationHeight;
            UpdateNetworkUpgradeParameters(Consensus::UpgradeIndex(idx), Consensus::NetworkUpgrade::NO_ACTIVATION_HEIGHT);
        }
    }
    ~UpgradesTest()
    {
        // Revert to default
        for (uint32_t idx = Consensus::BASE_NETWORK + 1; idx < Consensus::MAX_NETWORK_UPGRADES; idx++) {
            UpdateNetworkUpgradeParameters(Consensus::UpgradeIndex(idx), DefaultActivation[idx]);
        }
        SelectParams(CBaseChainParams::MAIN);
    }
};

BOOST_FIXTURE_TEST_SUITE(network_upgrades_tests, UpgradesTest)

BOOST_AUTO_TEST_CASE(upgrade_names_default_off)
{
    using namespace Consensus;
    const std::pair<UpgradeIndex, std::string> names[] = {
        {UPGRADE_EASIER_WINS, "Easier_wins"},
        {UPGRADE_SPLIT_PAY, "Split_pay"},
        {UPGRADE_EMISSION, "Emission_cut"},
        {UPGRADE_MN_ADDRESSES, "Mn_addresses"},
        {UPGRADE_SHIELD_V2, "Shield_v2"},
        {UPGRADE_POOL_STAKES, "Pool_stakes"},
        {UPGRADE_PAY_SCALE, "Pay_scale"},
        {UPGRADE_STAKE_EXIT, "Stake_exit"},
    };
    // The fixture disables upgrades. Read fresh defaults for each network.
    for (const auto& network : {CBaseChainParams::MAIN, CBaseChainParams::TESTNET, CBaseChainParams::REGTEST}) {
        const auto chain = CreateChainParams(network);
        const auto& params = chain->GetConsensus();
        for (const auto& entry : names) {
            const auto& upgrade = params.vUpgrades[entry.first];
            BOOST_CHECK_EQUAL(NetworkUpgradeInfo[entry.first].strName, entry.second);
            BOOST_CHECK_EQUAL(upgrade.nProtocolVersion, 0);
            BOOST_CHECK(upgrade.nActivationHeight == NetworkUpgrade::NO_ACTIVATION_HEIGHT);
        }
        std::string reason;
        BOOST_CHECK_MESSAGE(CheckUpgradeOrder(params, chain->IsRegTestNet(), reason), network << " " << reason);
    }
}

BOOST_AUTO_TEST_CASE(upgrade_order)
{
    using namespace Consensus;
    const auto check = [](std::initializer_list<std::pair<UpgradeIndex, int>> heights,
                          std::string first = "", std::string second = "") {
        Consensus::Params params{};
        params.vUpgrades[UPGRADE_V5_0].nActivationHeight = 300;
        for (const auto& entry : heights) {
            params.vUpgrades[entry.first].nActivationHeight = entry.second;
        }
        std::string reason;
        BOOST_CHECK_EQUAL(CheckUpgradeOrder(params, true, reason), first.empty());
        if (first.empty()) {
            BOOST_CHECK(reason.empty());
        } else {
            BOOST_CHECK_MESSAGE(reason.find(first) != std::string::npos, reason);
            BOOST_CHECK_MESSAGE(reason.find(second) != std::string::npos, reason);
        }
    };

    check({{UPGRADE_EASIER_WINS, 0}});
    check({{UPGRADE_EASIER_WINS, 500}, {UPGRADE_SPLIT_PAY, 500}});
    check({{UPGRADE_EASIER_WINS, 9}, {UPGRADE_EMISSION, 9}});
    check({{UPGRADE_EASIER_WINS, 300}, {UPGRADE_SPLIT_PAY, 300}, {UPGRADE_EMISSION, 300},
           {UPGRADE_MN_ADDRESSES, 300}, {UPGRADE_SHIELD_V2, 300}, {UPGRADE_POOL_STAKES, 300},
           {UPGRADE_PAY_SCALE, 300}, {UPGRADE_STAKE_EXIT, 301}});

    const std::pair<UpgradeIndex, int> wins{UPGRADE_EASIER_WINS, 500};
    const std::pair<UpgradeIndex, int> split{UPGRADE_SPLIT_PAY, 500};
    const std::pair<UpgradeIndex, int> pool{UPGRADE_POOL_STAKES, 500};
    check({{UPGRADE_EMISSION, 500}}, "Easier_wins", "Emission_cut");
    check({wins, split, pool, {UPGRADE_EMISSION, 499}}, "Easier_wins", "Emission_cut");
    check({{UPGRADE_EASIER_WINS, 501}, split, pool}, "Easier_wins", "Pool_stakes");
    check({wins, {UPGRADE_SPLIT_PAY, 501}, pool}, "Split_pay", "Pool_stakes");
    check({{UPGRADE_PAY_SCALE, 600}}, "Pool_stakes", "Pay_scale");
    check({wins, split, pool, {UPGRADE_PAY_SCALE, 499}}, "Pool_stakes", "Pay_scale");
    check({{UPGRADE_STAKE_EXIT, 500}}, "Pool_stakes", "Stake_exit");
    check({wins, split, pool, {UPGRADE_STAKE_EXIT, 500}}, "Pool_stakes", "Stake_exit");
    check({wins, split, pool, {UPGRADE_STAKE_EXIT, 499}}, "Pool_stakes", "Stake_exit");
    check({wins, split, pool, {UPGRADE_V5_0, 501}}, "v5_shield", "Pool_stakes");
    check({{UPGRADE_SHIELD_V2, 299}}, "v5_shield", "Shield_v2");
    check({{UPGRADE_SHIELD_V2, 300}, {UPGRADE_V5_0, -1}}, "v5_shield", "Shield_v2");
}

// Compare every mix of small heights with the rules written out in plain form.
BOOST_AUTO_TEST_CASE(upgrade_order_all_mixes)
{
    using namespace Consensus;
    const UpgradeIndex idx[] = {UPGRADE_V5_0, UPGRADE_EASIER_WINS, UPGRADE_SPLIT_PAY, UPGRADE_EMISSION,
                                UPGRADE_SHIELD_V2, UPGRADE_POOL_STAKES, UPGRADE_PAY_SCALE, UPGRADE_STAKE_EXIT};
    const int never = 1000; // later than every height
    int good = 0, wrong = 0;
    for (int mix = 0; mix < (1 << 16); mix++) {
        Consensus::Params params{};
        int h[8];
        for (int i = 0; i < 8; i++) {
            const int height = ((mix >> (2 * i)) & 3) - 1; // -1, 0, 1, 2
            params.vUpgrades[idx[i]].nActivationHeight = height;
            h[i] = height < 0 ? never : height;
        }
        const int shield = h[0], wins = h[1], split = h[2], cut = h[3], v2 = h[4], pool = h[5], scale = h[6], leave = h[7];
        const bool expected = !(wins > std::min(pool, cut)) &&
                              !(split > pool) &&
                              !(scale != never && pool > scale) &&
                              !(leave != never && leave <= pool) &&
                              !(pool != never && pool < shield) &&
                              !(v2 != never && v2 < shield);
        std::string reason;
        const bool result = CheckUpgradeOrder(params, true, reason);
        if (result != expected || result != reason.empty()) wrong++;
        if (result) good++;
    }
    BOOST_CHECK_EQUAL(wrong, 0);
    BOOST_CHECK(good > 0 && good < (1 << 16));
}

BOOST_AUTO_TEST_CASE(networkUpgradeStateTest)
{
    const Consensus::Params& params = Params().GetConsensus();

    // Consensus::NetworkUpgrade::NO_ACTIVATION_HEIGHT
    BOOST_CHECK_EQUAL(
            NetworkUpgradeState(0, params, Consensus::UPGRADE_TESTDUMMY),
            UPGRADE_DISABLED);
    BOOST_CHECK_EQUAL(
            NetworkUpgradeState(1000000, params, Consensus::UPGRADE_TESTDUMMY),
            UPGRADE_DISABLED);

    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_TESTDUMMY, Consensus::NetworkUpgrade::ALWAYS_ACTIVE);

    BOOST_CHECK_EQUAL(
            NetworkUpgradeState(0, params, Consensus::UPGRADE_TESTDUMMY),
            UPGRADE_ACTIVE);
    BOOST_CHECK_EQUAL(
            NetworkUpgradeState(1000000, params, Consensus::UPGRADE_TESTDUMMY),
            UPGRADE_ACTIVE);

    int nActivationHeight = 100;
    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_TESTDUMMY, nActivationHeight);

    BOOST_CHECK_EQUAL(
            NetworkUpgradeState(0, params, Consensus::UPGRADE_TESTDUMMY),
            UPGRADE_PENDING);
    BOOST_CHECK_EQUAL(
            NetworkUpgradeState(nActivationHeight - 1, params, Consensus::UPGRADE_TESTDUMMY),
            UPGRADE_PENDING);
    BOOST_CHECK_EQUAL(
            NetworkUpgradeState(nActivationHeight, params, Consensus::UPGRADE_TESTDUMMY),
            UPGRADE_ACTIVE);
    BOOST_CHECK_EQUAL(
            NetworkUpgradeState(1000000, params, Consensus::UPGRADE_TESTDUMMY),
            UPGRADE_ACTIVE);
}

BOOST_AUTO_TEST_CASE(IsActivationHeightTest)
{
    const Consensus::Params& params = Params().GetConsensus();

    // Consensus::NetworkUpgrade::NO_ACTIVATION_HEIGHT
    BOOST_CHECK(!IsActivationHeight(-1, params, Consensus::UPGRADE_TESTDUMMY));
    BOOST_CHECK(!IsActivationHeight(0, params, Consensus::UPGRADE_TESTDUMMY));
    BOOST_CHECK(!IsActivationHeight(1, params, Consensus::UPGRADE_TESTDUMMY));
    BOOST_CHECK(!IsActivationHeight(1000000, params, Consensus::UPGRADE_TESTDUMMY));

    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_TESTDUMMY, Consensus::NetworkUpgrade::ALWAYS_ACTIVE);

    BOOST_CHECK(!IsActivationHeight(-1, params, Consensus::UPGRADE_TESTDUMMY));
    BOOST_CHECK(IsActivationHeight(0, params, Consensus::UPGRADE_TESTDUMMY));
    BOOST_CHECK(!IsActivationHeight(1, params, Consensus::UPGRADE_TESTDUMMY));
    BOOST_CHECK(!IsActivationHeight(1000000, params, Consensus::UPGRADE_TESTDUMMY));

    int nActivationHeight = 100;
    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_TESTDUMMY, nActivationHeight);

    BOOST_CHECK(!IsActivationHeight(-1, params, Consensus::UPGRADE_TESTDUMMY));
    BOOST_CHECK(!IsActivationHeight(0, params, Consensus::UPGRADE_TESTDUMMY));
    BOOST_CHECK(!IsActivationHeight(1, params, Consensus::UPGRADE_TESTDUMMY));
    BOOST_CHECK(!IsActivationHeight(nActivationHeight - 1, params, Consensus::UPGRADE_TESTDUMMY));
    BOOST_CHECK(IsActivationHeight(nActivationHeight, params, Consensus::UPGRADE_TESTDUMMY));
    BOOST_CHECK(!IsActivationHeight(nActivationHeight + 1, params, Consensus::UPGRADE_TESTDUMMY));
    BOOST_CHECK(!IsActivationHeight(1000000, params, Consensus::UPGRADE_TESTDUMMY));
}

BOOST_AUTO_TEST_CASE(IsActivationHeightForAnyUpgradeTest)
{
    const Consensus::Params& params = Params().GetConsensus();

    // Consensus::NetworkUpgrade::NO_ACTIVATION_HEIGHT
    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(-1, params));
    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(0, params));
    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(1, params));
    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(1000000, params));

    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_TESTDUMMY, Consensus::NetworkUpgrade::ALWAYS_ACTIVE);

    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(-1, params));
    BOOST_CHECK(IsActivationHeightForAnyUpgrade(0, params));
    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(1, params));
    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(1000000, params));

    int nActivationHeight = 100;
    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_TESTDUMMY, nActivationHeight);

    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(-1, params));
    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(0, params));
    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(1, params));
    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(nActivationHeight - 1, params));
    BOOST_CHECK(IsActivationHeightForAnyUpgrade(nActivationHeight, params));
    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(nActivationHeight + 1, params));
    BOOST_CHECK(!IsActivationHeightForAnyUpgrade(1000000, params));
}

BOOST_AUTO_TEST_CASE(NextActivationHeightTest)
{
    const Consensus::Params& params = Params().GetConsensus();

    // Consensus::NetworkUpgrade::NO_ACTIVATION_HEIGHT
    BOOST_CHECK(NextActivationHeight(-1, params) == nullopt);
    BOOST_CHECK(NextActivationHeight(0, params) == nullopt);
    BOOST_CHECK(NextActivationHeight(1, params) == nullopt);
    BOOST_CHECK(NextActivationHeight(1000000, params) == nullopt);

    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_TESTDUMMY, Consensus::NetworkUpgrade::ALWAYS_ACTIVE);

    BOOST_CHECK(NextActivationHeight(-1, params) == nullopt);
    BOOST_CHECK(NextActivationHeight(0, params) == nullopt);
    BOOST_CHECK(NextActivationHeight(1, params) == nullopt);
    BOOST_CHECK(NextActivationHeight(1000000, params) == nullopt);

    int nActivationHeight = 100;
    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_TESTDUMMY, nActivationHeight);

    BOOST_CHECK(NextActivationHeight(-1, params) == nullopt);
    BOOST_CHECK(NextActivationHeight(0, params) == nActivationHeight);
    BOOST_CHECK(NextActivationHeight(1, params) == nActivationHeight);
    BOOST_CHECK(NextActivationHeight(nActivationHeight - 1, params) == nActivationHeight);
    BOOST_CHECK(NextActivationHeight(nActivationHeight, params) == nullopt);
    BOOST_CHECK(NextActivationHeight(nActivationHeight + 1, params) == nullopt);
    BOOST_CHECK(NextActivationHeight(1000000, params) == nullopt);
}

BOOST_AUTO_TEST_SUITE_END()
