// Copyright (c) 2018 The Zcash developers
// Copyright (c) 2020-2022 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "consensus/upgrades.h"

/**
 * General information about each network upgrade.
 * Ordered by Consensus::UpgradeIndex.
 *
 * If the upgrade name has many words, use the '_' character to divide them.
 * We are using it in the -nuparams startup arg and input it with spaces is just ugly.
 */
const struct NUInfo NetworkUpgradeInfo[Consensus::MAX_NETWORK_UPGRADES] = {
        {
                /*.strName =*/ "Base",
                /*.strInfo =*/ "PIVX network",
        },
        {
                /*.strName =*/ "PoS",
                /*.strInfo =*/ "Proof of Stake Consensus activation",
        },
        {
                /*.strName =*/ "PoS_v2",
                /*.strInfo =*/ "New selection for stake modifier",
        },
        {
                /*.strName =*/ "Zerocoin",
                /*.strInfo =*/ "ZeroCoin protocol activation - start block v4",
        },
        {
                /*.strName =*/ "Zerocoin_v2",
                /*.strInfo =*/ "New zerocoin serials and zPOS start",
        },
        {
                /*.strName =*/ "BIP65",
                /*.strInfo =*/ "CLTV (BIP65) activation - start block v5",
        },
        {
                /*.strName =*/ "Zerocoin_Public",
                /*.strInfo =*/ "Activation of zerocoin public spends (spend v3)",
        },
        {
                /*.strName =*/ "PIVX_v3.4",
                /*.strInfo =*/ "New 256-bit stake modifier - start block v6",
        },
        {
                /*.strName =*/ "PIVX_v4.0",
                /*.strInfo =*/ "New message sigs - start block v7 - time protocol - zc spend v4",
        },
        {
                /*.strName =*/ "v5_shield",
                /*.strInfo =*/ "Sapling Shield - start block v8 - start transaction v3",
        },
        {
                /*.strName =*/ "PIVX_v5.2",
                /*.strInfo =*/ "New cold-staking rules",
        },
        {
                /*.strName =*/ "PIVX_v5.3",
                /*.strInfo =*/ "New staking rules",
        },
        {
                /*.strName =*/ "PIVX_v5.5",
                /*.strInfo =*/ "New rewards structure",
        },
        {
                /*.strName =*/ "PIVX_v5.6",
                /*.strInfo =*/ "Exchange address",
        },
        {
                /*.strName =*/ "v6_evo",
                /*.strInfo =*/ "Deterministic Masternodes",
        },
        {
                /*.strName =*/ "Easier_wins",
                /*.strInfo =*/ "Easier staking wins",
        },
        {
                /*.strName =*/ "Split_pay",
                /*.strInfo =*/ "Split payments",
        },
        {
                /*.strName =*/ "Emission_cut",
                /*.strInfo =*/ "Reduced emission",
        },
        {
                /*.strName =*/ "Mn_addresses",
                /*.strInfo =*/ "Masternode addresses",
        },
        {
                /*.strName =*/ "Shield_v2",
                /*.strInfo =*/ "Shield version 2",
        },
        {
                /*.strName =*/ "Pool_stakes",
                /*.strInfo =*/ "Pool staking",
        },
        {
                /*.strName =*/ "Pay_scale",
                /*.strInfo =*/ "Payment scale",
        },
        {
                /*.strName =*/ "Stake_exit",
                /*.strInfo =*/ "Stake exit",
        },
        {
                /*.strName =*/ "Test_dummy",
                /*.strInfo =*/ "Test dummy info",
        },
};

bool CheckUpgradeOrder(const Consensus::Params& params, bool fRegTest, std::string& strReason)
{
    using namespace Consensus;
    strReason.clear();
    const auto inOrder = [&](UpgradeIndex first, UpgradeIndex second, bool strict = false) {
        const int start = params.vUpgrades[first].nActivationHeight;
        const int dependent = params.vUpgrades[second].nActivationHeight;
        if (dependent == NetworkUpgrade::NO_ACTIVATION_HEIGHT) return true;
        if (start != NetworkUpgrade::NO_ACTIVATION_HEIGHT &&
            (strict ? start < dependent : start <= dependent)) return true;

        strReason = NetworkUpgradeInfo[first].strName +
                    (strict ? " must start before " : " must start at or before ") +
                    NetworkUpgradeInfo[second].strName;
        return false;
    };

    const bool ordered =
           inOrder(UPGRADE_EASIER_WINS, UPGRADE_EMISSION) &&
           inOrder(UPGRADE_EASIER_WINS, UPGRADE_POOL_STAKES) &&
           inOrder(UPGRADE_SPLIT_PAY, UPGRADE_POOL_STAKES) &&
           inOrder(UPGRADE_POOL_STAKES, UPGRADE_PAY_SCALE) &&
           inOrder(UPGRADE_POOL_STAKES, UPGRADE_STAKE_EXIT, true) &&
           inOrder(UPGRADE_V5_0, UPGRADE_POOL_STAKES) &&
           inOrder(UPGRADE_V5_0, UPGRADE_SHIELD_V2);
    if (!ordered) return false;

    // Heights alone cannot show that ChainLocks worked for 90 days without a
    // gap. People must verify that history before they give Pay_scale a start
    // height.
    const int payScale = params.vUpgrades[UPGRADE_PAY_SCALE].nActivationHeight;
    const int v6 = params.vUpgrades[UPGRADE_V6_0].nActivationHeight;
    if (!fRegTest && payScale != NetworkUpgrade::NO_ACTIVATION_HEIGHT &&
        (v6 == NetworkUpgrade::NO_ACTIVATION_HEIGHT || payScale - v6 < PAY_SCALE_MIN_V6_BLOCKS)) {
        strReason = "v6_evo must start at least " + std::to_string(PAY_SCALE_MIN_V6_BLOCKS) + " blocks before Pay_scale";
        return false;
    }
    return true;
}

UpgradeState NetworkUpgradeState(
        int nHeight,
        const Consensus::Params& params,
        Consensus::UpgradeIndex idx)
{
    assert(nHeight >= 0);
    assert(idx >= Consensus::BASE_NETWORK && idx < Consensus::MAX_NETWORK_UPGRADES);
    auto nActivationHeight = params.vUpgrades[idx].nActivationHeight;

    if (nActivationHeight == Consensus::NetworkUpgrade::NO_ACTIVATION_HEIGHT) {
        return UPGRADE_DISABLED;
    } else if (nHeight >= nActivationHeight) {
        // From ZIP200:
        //
        // ACTIVATION_HEIGHT
        //     The block height at which the network upgrade rules will come into effect.
        //
        //     For removal of ambiguity, the block at height ACTIVATION_HEIGHT - 1 is
        //     subject to the pre-upgrade consensus rules.
        return UPGRADE_ACTIVE;
    } else {
        return UPGRADE_PENDING;
    }
}

bool NetworkUpgradeActive(
        int nHeight,
        const Consensus::Params& params,
        Consensus::UpgradeIndex idx)
{
    return NetworkUpgradeState(nHeight, params, idx) == UPGRADE_ACTIVE;
}

int CurrentEpoch(int nHeight, const Consensus::Params& params) {
    for (auto idxInt = Consensus::MAX_NETWORK_UPGRADES - 1; idxInt > Consensus::BASE_NETWORK; idxInt--) {
        if (NetworkUpgradeActive(nHeight, params, Consensus::UpgradeIndex(idxInt))) {
            return idxInt;
        }
    }
    return Consensus::BASE_NETWORK;
}

bool IsActivationHeight(
        int nHeight,
        const Consensus::Params& params,
        Consensus::UpgradeIndex idx)
{
    assert(idx >= Consensus::BASE_NETWORK && idx < Consensus::MAX_NETWORK_UPGRADES);

    // Don't count BASE_NETWORK as an activation height
    if (idx == Consensus::BASE_NETWORK) {
        return false;
    }

    return nHeight >= 0 && nHeight == params.vUpgrades[idx].nActivationHeight;
}

bool IsActivationHeightForAnyUpgrade(
        int nHeight,
        const Consensus::Params& params)
{
    if (nHeight < 0) {
        return false;
    }

    for (int idx = Consensus::BASE_NETWORK + 1; idx < (int) Consensus::MAX_NETWORK_UPGRADES; idx++) {
        if (nHeight == params.vUpgrades[idx].nActivationHeight)
            return true;
    }

    return false;
}

Optional<int> NextEpoch(int nHeight, const Consensus::Params& params) {
    if (nHeight < 0) {
        return nullopt;
    }

    // BASE_NETWORK is never pending
    for (auto idx = Consensus::BASE_NETWORK + 1; idx < Consensus::MAX_NETWORK_UPGRADES; idx++) {
        if (NetworkUpgradeState(nHeight, params, Consensus::UpgradeIndex(idx)) == UPGRADE_PENDING) {
            return idx;
        }
    }

    return nullopt;
}

Optional<int> NextActivationHeight(
        int nHeight,
        const Consensus::Params& params)
{
    auto idx = NextEpoch(nHeight, params);
    if (idx) {
        return params.vUpgrades[idx.get()].nActivationHeight;
    }
    return nullopt;
}
