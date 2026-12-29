// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#ifndef PIVX_CONSENSUS_POOLSTAKE_H
#define PIVX_CONSENSUS_POOLSTAKE_H

#include "amount.h"
#include "arith_uint256.h"

#include <stdint.h>
#include <utility>

/**
 * Pay and age rules for stakes that come from the shielded pool, as plain
 * functions with whole numbers. They read no chain, no clock and no option.
 * Nothing in the node calls them yet.
 *
 * A "mark" is a block whose height is a multiple of nMark.
 */
struct PoolStakeParams {
    int nMark;         //!< blocks between two marks
    int nWeek;         //!< blocks of the short measure
    int nQuarter;      //!< blocks of the long measure
    CAmount nTarget;   //!< pool stake at which the pay of public stakers reaches zero
    CAmount nLeastPay; //!< the least public pay in the first nLeastBlocks blocks (0 = off)
    int nLeastBlocks;  //!< for so many blocks after the start nLeastPay holds
};

/** The numbers of the rule. The local test network has small ones, so that a short chain shows the whole rule. */
PoolStakeParams GetPoolStakeParams(bool fRegTest);

/** The mark that decides for block nHeight: the last one below it, never the block itself. -1 if there is none. */
int LastMark(int nHeight, const PoolStakeParams& params);

/**
 * The stake (in base units) that did the given work in the nBlocks blocks up to the mark nMarkHeight.
 * workLast and nTimeLast belong to the mark, workFirst and nTimeFirst to the block nBlocks before it.
 * 0 if there are not enough blocks, no work or no time. Never more than the largest int64_t.
 */
CAmount MeasuredStake(int nMarkHeight, int nBlocks, const arith_uint256& workLast, const arith_uint256& workFirst, int64_t nTimeLast, int64_t nTimeFirst);

/** The pool stake that counts: the smaller one of the two measures. */
CAmount PoolStake(CAmount nWeekStake, CAmount nQuarterStake);

/** nFull * (nTarget - nStake) / nTarget, rounded down. Always between 0 and nFull. */
CAmount ScalePay(CAmount nFull, CAmount nTarget, CAmount nStake);

/**
 * What a public staker earns in block nHeight, when the scale starts with block nStart.
 * A negative nStart (NO_ACTIVATION_HEIGHT) means that the scale never starts.
 */
CAmount PublicPay(CAmount nFull, CAmount nStake, int nHeight, int nStart, const PoolStakeParams& params);

/**
 * The two marks (newest, second) against which a new pool stake in block nHeight may be proven.
 * The newest one is at least nMark blocks old. A mark that does not exist is -1.
 */
std::pair<int, int> StakeMarks(int nHeight, const PoolStakeParams& params);

/** The sizes a new pool stake may have: exactly 100, 1,000 or 5,000 PIV. */
bool IsStakeSize(CAmount nAmount);

#endif // PIVX_CONSENSUS_POOLSTAKE_H
