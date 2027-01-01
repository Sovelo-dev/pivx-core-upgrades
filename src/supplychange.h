// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#ifndef PIVX_SUPPLYCHANGE_H
#define PIVX_SUPPLYCHANGE_H

#include "amount.h"

class CBlock;
class CBlockUndo;

struct SupplyChange {
    CAmount stakers{0};
    CAmount masternodes{0};
    CAmount treasury{0};
    CAmount created{0};
    CAmount fees{0};
    CAmount dataoutputs{0};
    CAmount pool_in{0};
    CAmount pool_out{0};

    CAmount Burned() const { return fees + dataoutputs; }
    CAmount TotalChange() const { return created - Burned(); }
    CAmount ShieldChange() const { return pool_in - pool_out; }
    CAmount TransparentChange() const { return TotalChange() - ShieldChange(); }
};

// Add one validated Sapling-era block. Leave sums unchanged on failure.
bool AddSupplyChange(const CBlock& block, const CBlockUndo& undo, int nHeight, SupplyChange& sums);

#endif
