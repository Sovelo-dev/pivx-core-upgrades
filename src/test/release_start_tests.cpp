// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "chainparams.h"
#include "consensus/upgrades.h"

#include <boost/test/unit_test.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

using namespace Consensus;

static const char* const tooEarly = "v6_evo must start at least 129600 blocks before Pay_scale";

static void SetHeights(Consensus::Params& params, int v6, int pool, int scale)
{
    params.vUpgrades[UPGRADE_V5_0].nActivationHeight = 0;
    params.vUpgrades[UPGRADE_V6_0].nActivationHeight = v6;
    for (auto idx : {UPGRADE_EASIER_WINS, UPGRADE_SPLIT_PAY, UPGRADE_POOL_STAKES}) {
        params.vUpgrades[idx].nActivationHeight = pool;
    }
    params.vUpgrades[UPGRADE_PAY_SCALE].nActivationHeight = scale;
}

BOOST_AUTO_TEST_SUITE(release_start_tests)

// The network itself says whether it is the local test network, as at the start of the program.
BOOST_AUTO_TEST_CASE(flag_of_every_network)
{
    const int none = NetworkUpgrade::NO_ACTIVATION_HEIGHT;
    for (const auto& network : {CBaseChainParams::MAIN, CBaseChainParams::TESTNET, CBaseChainParams::REGTEST}) {
        const auto chain = CreateChainParams(network);
        const std::string expected = network == CBaseChainParams::REGTEST ? "" : tooEarly;
        const auto check = [&](int v6, int pool, int scale, const std::string& reason) {
            auto params = chain->GetConsensus();
            SetHeights(params, v6, pool, scale);
            std::string found;
            BOOST_TEST_CONTEXT("network " << network << " v6 " << v6 << " pool " << pool << " scale " << scale) {
                BOOST_CHECK_EQUAL(CheckUpgradeOrder(params, chain->IsRegTestNet(), found), reason.empty());
                BOOST_CHECK_EQUAL(found, reason);
            }
        };
        check(none, 7000000, 7000000, expected);
        check(7000000, 7000000, 7129599, expected);
        check(7000000, 7000000, 7129600, "");
        // Pool stakes alone do not need the 90 days
        check(7000000, 7000001, none, "");
        check(none, 7000001, none, "");
        // An older reason comes first
        check(7000000, 7000001, 7000000, "Pool_stakes must start at or before Pay_scale");
    }
}

// Every mix of edge heights, against the written rule in 64 bits.
BOOST_AUTO_TEST_CASE(distance_all_mixes)
{
    const int none = NetworkUpgrade::NO_ACTIVATION_HEIGHT;
    const int top = std::numeric_limits<int>::max();
    const std::vector<int> heights{none, 0, 1, 129598, 129599, 129600, 129601, 259199, 259200,
                                   top - 129601, top - 129600, top - 129599, top - 1, top};
    int refused = 0, accepted = 0, older = 0;
    for (int v6 : heights) for (int pool : heights) for (int scale : heights) {
        Consensus::Params params{};
        SetHeights(params, v6, pool, scale);
        std::string regtest = "old text", other = "old text";
        const bool okRegtest = CheckUpgradeOrder(params, true, regtest);
        const bool okOther = CheckUpgradeOrder(params, false, other);
        const bool far90 = scale == none || (v6 != none && int64_t{scale} >= int64_t{v6} + 129600);
        BOOST_TEST_CONTEXT("v6 " << v6 << " pool " << pool << " scale " << scale) {
            BOOST_CHECK_EQUAL(okRegtest, scale == none || (pool != none && pool <= scale));
            BOOST_CHECK_EQUAL(okOther, okRegtest && far90);
            BOOST_CHECK_EQUAL(okRegtest, regtest.empty());
            BOOST_CHECK_EQUAL(other, okRegtest && !far90 ? std::string(tooEarly) : regtest);
        }
        if (!okRegtest) older++;
        else if (okOther) accepted++;
        else refused++;
    }
    BOOST_CHECK(refused > 0 && accepted > 0 && older > 0);
}

BOOST_AUTO_TEST_SUITE_END()
