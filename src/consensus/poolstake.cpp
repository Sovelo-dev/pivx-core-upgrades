// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#include "consensus/poolstake.h"

#include <algorithm>
#include <limits>

/** Seconds in a time slot (15) times base units per unit of stake weight (100) */
static const uint32_t WORK_TO_STAKE = 1500;

PoolStakeParams GetPoolStakeParams(bool fRegTest)
{
    PoolStakeParams params;
    params.nMark = fRegTest ? 20 : 1440;
    params.nWeek = fRegTest ? 40 : 7 * 1440;
    params.nQuarter = fRegTest ? 120 : 90 * 1440;
    params.nTarget = fRegTest ? 50 : 5000000 * COIN;
    params.nLeastPay = 0;
    params.nLeastBlocks = 525600;
    return params;
}

int LastMark(int nHeight, const PoolStakeParams& params)
{
    if (nHeight < 1) return -1;
    return (nHeight - 1) / params.nMark * params.nMark;
}

CAmount MeasuredStake(int nMarkHeight, int nBlocks, const arith_uint256& workLast, const arith_uint256& workFirst, int64_t nTimeLast, int64_t nTimeFirst)
{
    if (nMarkHeight < nBlocks || workLast <= workFirst || nTimeLast <= nTimeFirst) return 0;

    const CAmount nMost = std::numeric_limits<CAmount>::max();
    arith_uint256 work = workLast - workFirst;
    if (work.bits() > 200) return nMost; // 2^200 or more: the product below could overflow

    // Unsigned, so that the difference of any two times fits
    const uint64_t nSeconds = (uint64_t)nTimeLast - (uint64_t)nTimeFirst;
    work *= WORK_TO_STAKE;
    work /= arith_uint256(nSeconds);
    return work > arith_uint256((uint64_t)nMost) ? nMost : (CAmount)work.GetLow64();
}

CAmount PoolStake(CAmount nWeekStake, CAmount nQuarterStake)
{
    return std::min(nWeekStake, nQuarterStake);
}

CAmount ScalePay(CAmount nFull, CAmount nTarget, CAmount nStake)
{
    if (nFull <= 0 || nTarget <= 0 || nStake >= nTarget) return 0;
    if (nStake <= 0) return nFull;

    // Multiply first, divide last. The product has at most 126 bits.
    arith_uint256 pay((uint64_t)nFull);
    pay *= arith_uint256((uint64_t)(nTarget - nStake));
    pay /= arith_uint256((uint64_t)nTarget);
    return (CAmount)pay.GetLow64();
}

CAmount PublicPay(CAmount nFull, CAmount nStake, int nHeight, int nStart, const PoolStakeParams& params)
{
    if (nStart < 0 || nHeight < nStart) return nFull;

    CAmount nPay = ScalePay(nFull, params.nTarget, nStake);
    if (nHeight < (int64_t)nStart + params.nLeastBlocks) {
        nPay = std::max(nPay, std::min(nFull, params.nLeastPay));
    }
    return nPay;
}

std::pair<int, int> StakeMarks(int nHeight, const PoolStakeParams& params)
{
    // C++ cuts toward zero, so a height below the first mark is treated apart
    if (nHeight < params.nMark) return std::make_pair(-1, -1);
    const int nNewest = (nHeight - params.nMark) / params.nMark * params.nMark;
    return std::make_pair(nNewest, nNewest == 0 ? -1 : nNewest - params.nMark);
}

bool IsStakeSize(CAmount nAmount)
{
    return nAmount == 100 * COIN || nAmount == 1000 * COIN || nAmount == 5000 * COIN;
}
