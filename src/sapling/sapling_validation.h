// Copyright (c) 2016-2020 The ZCash developers
// Copyright (c) 2020-2021 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef PIVX_SAPLING_SAPLING_VALIDATION_H
#define PIVX_SAPLING_SAPLING_VALIDATION_H

#include "chainparams.h"

#include <stdint.h>
#include <utility>

class CTransaction;
class CValidationState;

/** Default for -maxshieldcachesize, in MiB. 0 means off. */
static const int64_t DEFAULT_MAX_SHIELD_CACHE_SIZE = 0;
/** Maximum for -maxshieldcachesize, in MiB. One MiB holds 32768 entries. */
static const int64_t MAX_MAX_SHIELD_CACHE_SIZE = 64;

/**
 * Set up the memory of shielded transactions whose proofs and signatures were already verified.
 * To be called in AppInitMain/BasicTestingSetup, before any transaction is checked.
 * A further call (only done by tests) forgets all entries and resets the counters.
 */
void InitShieldProofCache();

/** Number of hits (first) and misses (second) since InitShieldProofCache. Both stay 0 when the memory is off. */
std::pair<uint64_t, uint64_t> ShieldProofCacheStats();

namespace SaplingValidation {

/** Context-independent validity checks */
// Note: for v3+, if the tx has no shielded data, this method returns true.
// Note2: This function only performs shielded data related checks, it does NOT checks regular inputs and outputs.
bool CheckTransaction(const CTransaction& tx, CValidationState& state, CAmount& nValueOut);
bool CheckTransactionWithoutProofVerification(const CTransaction& tx, CValidationState &state, CAmount& nValueOut);

/** Check a transaction contextually against a set of consensus rules */
// Note: if v5 upgrade wasn't enforced, this method returns true without performing any check.
bool ContextualCheckTransaction(const CTransaction &tx, CValidationState &state,
                                const CChainParams &chainparams, int nHeight, bool isMined,
                                bool sInitBlockDownload);

}; // End SaplingValidation namespace

#endif // PIVX_SAPLING_SAPLING_VALIDATION_H
