// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "chainparams.h"
#include "consensus/upgrades.h"

#include <boost/test/unit_test.hpp>

#include <limits>

BOOST_AUTO_TEST_SUITE(release_distance_tests)

using namespace Consensus;

static void SetPoolHeight(Consensus::Params& params, int height)
{
    for (auto upgrade : {UPGRADE_EASIER_WINS, UPGRADE_SPLIT_PAY, UPGRADE_POOL_STAKES}) {
        params.vUpgrades[upgrade].nActivationHeight = height;
    }
}

static const std::string distanceError = "v6_evo must start at least 129600 blocks before Pay_scale";

static void CheckScale(Consensus::Params& params, int height, bool regtest, const std::string& expected)
{
    BOOST_TEST_CONTEXT("Pay_scale " << height << ", regtest " << regtest) {
        params.vUpgrades[UPGRADE_PAY_SCALE].nActivationHeight = height;
        std::string reason;
        BOOST_CHECK_EQUAL(CheckUpgradeOrder(params, regtest, reason), expected.empty());
        BOOST_CHECK_EQUAL(reason, expected);
    }
}

BOOST_AUTO_TEST_CASE(main_and_regtest)
{
    for (bool regtest : {false, true}) {
        auto params = CreateChainParams(CBaseChainParams::MAIN)->GetConsensus();
        SetPoolHeight(params, 6100000);
        const std::string rejectedOnMain = regtest ? "" : distanceError;
        auto& v6 = params.vUpgrades[UPGRADE_V6_0].nActivationHeight;
        v6 = NetworkUpgrade::NO_ACTIVATION_HEIGHT;
        CheckScale(params, 6200000, regtest, rejectedOnMain);
        CheckScale(params, NetworkUpgrade::NO_ACTIVATION_HEIGHT, regtest, "");

        v6 = 6000000;
        CheckScale(params, 6129599, regtest, rejectedOnMain);
        CheckScale(params, 6129600, regtest, "");
        CheckScale(params, 6129601, regtest, "");

        v6 = 6200000;
        CheckScale(params, 6150000, regtest, rejectedOnMain);

        v6 = 6000000;
        params.vUpgrades[UPGRADE_POOL_STAKES].nActivationHeight = NetworkUpgrade::NO_ACTIVATION_HEIGHT;
        CheckScale(params, 6200000, regtest, "Pool_stakes must start at or before Pay_scale");
        CheckScale(params, 6129599, regtest, "Pool_stakes must start at or before Pay_scale");
    }
}

BOOST_AUTO_TEST_CASE(public_test_network)
{
    auto params = CreateChainParams(CBaseChainParams::TESTNET)->GetConsensus();
    SetPoolHeight(params, 5000);
    CheckScale(params, 134599, false, distanceError);
    CheckScale(params, 134600, false, "");
}

BOOST_AUTO_TEST_CASE(height_limits)
{
    Consensus::Params params{};
    SetPoolHeight(params, 0);
    params.vUpgrades[UPGRADE_V5_0].nActivationHeight = 0;
    params.vUpgrades[UPGRADE_V6_0].nActivationHeight = 0;
    CheckScale(params, 129599, false, distanceError);
    CheckScale(params, 129600, false, "");

    const int maximum = std::numeric_limits<int>::max();
    params.vUpgrades[UPGRADE_V6_0].nActivationHeight = maximum;
    CheckScale(params, maximum, false, distanceError);
    params.vUpgrades[UPGRADE_V6_0].nActivationHeight = maximum - 129600;
    CheckScale(params, maximum, false, "");
}

BOOST_AUTO_TEST_SUITE_END()
