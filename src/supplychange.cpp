// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "supplychange.h"

#include "coins.h"
#include "primitives/block.h"
#include "undo.h"
#include "validation.h"

bool AddSupplyChange(const CBlock& block, const CBlockUndo& undo, int nHeight, SupplyChange& sums)
{
    if (undo.vtxundo.size() + 1 != block.vtx.size()) return false;

    SupplyChange next = sums;
    const bool staked = block.IsProofOfStake();
    CAmount created = 0;
    CAmount fees = 0;
    CAmount others = 0;
    for (size_t i = 0; i < block.vtx.size(); ++i) {
        const auto& tx = *block.vtx[i];
        const CAmount balance = tx.sapData ? tx.sapData->valueBalance : 0;
        // Check before negating a negative balance or calling GetValueOut.
        constexpr CAmount limit = CAmount{1} << 62;
        if (balance < next.pool_in - limit || balance > limit - next.pool_out) return false;
        if (balance < 0) next.pool_in -= balance;
        else next.pool_out += balance;

        for (const auto& output : tx.vout) {
            if (output.scriptPubKey.IsUnspendable()) next.dataoutputs += output.nValue;
        }
        const CAmount out = tx.GetValueOut();
        if (i == 0) {
            if (tx.vout.empty()) return false;
            created = out;
            others = staked ? out : out - tx.vout.front().nValue;
            continue;
        }

        const auto& coins = undo.vtxundo[i - 1].vprevout;
        if (coins.size() != tx.vin.size()) return false;
        CAmount in = tx.GetShieldedValueIn();
        for (const auto& coin : coins) in += coin.out.nValue;
        if (staked && i == 1) {
            created += out - in;
            // Before version 6 the coinstake itself paid other recipients.
            if (others == 0 && tx.vout.size() >= 3) others = tx.vout.back().nValue;
        } else {
            fees += in - out;
        }
    }

    if (staked) next.fees += fees;
    else created -= fees; // Miners collect fees in the coinbase.

    next.created += created;
    if (created > GetBlockValue(nHeight)) next.treasury += others;
    else if (others == GetMasternodePayment(nHeight)) next.masternodes += others;
    next.stakers = next.created - next.treasury - next.masternodes;
    sums = next;
    return true;
}
