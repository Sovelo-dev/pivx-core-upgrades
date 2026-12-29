// Copyright (c) 2016-2020 The ZCash developers
// Copyright (c) 2020-2021 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#include "sapling/sapling_validation.h"

#include "consensus/consensus.h" // for MAX_BLOCK_SIZE_CURRENT
#include "crypto/sha256.h"
#include "cuckoocache.h"
#include "hash.h" // for SerializeHash()
#include "random.h"
#include "script/interpreter.h" // for SigHash
#include "script/sigcache.h" // for SignatureCacheHasher
#include "consensus/validation.h" // for CValidationState
#include "util/system.h" // for error()
#include "consensus/upgrades.h" // for CurrentEpochBranchId()

#include <librustzcash.h>

#include <algorithm>
#include <atomic>

#include <boost/thread/locks.hpp>
#include <boost/thread/shared_mutex.hpp>

namespace {
/**
 * Memory of shielded transactions whose proofs and signatures are valid, to avoid
 * verifying them twice (once when accepted into the memory pool, and again in the block).
 * Built like CSignatureCache in script/sigcache.cpp. Refusals are never stored.
 */
class CShieldProofCache
{
private:
    //! Entries are SHA256(nonce || transaction hash || signature hash). The transaction hash is
    //! computed from the current bytes, including the proofs and the signatures. The stored id
    //! (CTransaction::GetHash) is not used: it does not follow a later change of sapData.
    uint256 nonce;
    typedef CuckooCache::cache<uint256, SignatureCacheHasher> map_type;
    map_type setValid;
    boost::shared_mutex cs_cache;
    //! Only written by Setup, before any other thread uses the cache
    bool fEnabled{false};
    std::atomic<uint64_t> nHits{0};
    std::atomic<uint64_t> nMisses{0};

public:
    //! Returns the number of elements that can be stored (0 = off)
    uint32_t Setup(size_t nBytes)
    {
        boost::unique_lock<boost::shared_mutex> lock(cs_cache);
        // A new nonce makes the entries of an earlier setup unreachable
        GetRandBytes(nonce.begin(), 32);
        nHits = 0;
        nMisses = 0;
        fEnabled = nBytes > 0;
        return fEnabled ? setValid.setup_bytes(nBytes) : 0;
    }

    bool IsEnabled() const { return fEnabled; }

    uint256 ComputeEntry(const uint256& txhash, const uint256& sighash) const
    {
        uint256 entry;
        CSHA256().Write(nonce.begin(), 32).Write(txhash.begin(), 32).Write(sighash.begin(), 32).Finalize(entry.begin());
        return entry;
    }

    bool Get(const uint256& entry)
    {
        boost::shared_lock<boost::shared_mutex> lock(cs_cache);
        // Never erase on a hit: after a chain switch the transaction can be checked again
        const bool fFound = setValid.contains(entry, false);
        ++(fFound ? nHits : nMisses);
        return fFound;
    }

    void Set(const uint256& entry)
    {
        boost::unique_lock<boost::shared_mutex> lock(cs_cache);
        setValid.insert(entry);
    }

    std::pair<uint64_t, uint64_t> Stats() const { return {nHits.load(), nMisses.load()}; }
};

static CShieldProofCache shieldProofCache;
} // namespace

void InitShieldProofCache()
{
    const int64_t nMiB = std::min(std::max((int64_t)0, gArgs.GetArg("-maxshieldcachesize", DEFAULT_MAX_SHIELD_CACHE_SIZE)), MAX_MAX_SHIELD_CACHE_SIZE);
    const uint32_t nElems = shieldProofCache.Setup((size_t)nMiB << 20);
    LogPrintf("Using %d MiB for shield proof cache, able to store %u elements\n", nMiB, nElems);
}

std::pair<uint64_t, uint64_t> ShieldProofCacheStats()
{
    return shieldProofCache.Stats();
}

namespace SaplingValidation {

// Verifies that Shielded txs are properly formed and performs content-independent checks
bool CheckTransaction(const CTransaction& tx, CValidationState& state, CAmount& nValueOut)
{
    bool hasSaplingData = tx.hasSaplingData();

    // v1 must not have shielded data.
    if (!tx.isSaplingVersion() && hasSaplingData) {
        return state.DoS(100, error("%s: Not Sapling version with Sapling data", __func__ ),
                         REJECT_INVALID, "bad-txns-form-not-sapling");
    }

    // if the tx has no shielded data, return true. No check needed.
    if (!hasSaplingData) {
        return true;
    }

    // From here, all of the checks are done in v3+ transactions.

    // if the tx has shielded data, cannot be a coinstake, coinbase, zcspend and zcmint
    if (tx.IsCoinStake() || tx.IsCoinBase() || tx.HasZerocoinSpendInputs() || tx.HasZerocoinMintOutputs())
        return state.DoS(100, error("%s: Sapling version with invalid data", __func__),
                         REJECT_INVALID, "bad-txns-invalid-sapling");

    // Upgrade enforced, basic version rules passing, let's check it
    return CheckTransactionWithoutProofVerification(tx, state, nValueOut);
}

bool CheckTransactionWithoutProofVerification(const CTransaction& tx, CValidationState& state, CAmount& nValueOut)
{
    // Basic checks that don't depend on any context
    const Consensus::Params& consensus = Params().GetConsensus();
    // If the tx got to this point, must be v3+.
    assert(tx.isSaplingVersion());

    // Check for non-zero valueBalance when there are no Sapling inputs or outputs
    if (tx.sapData->vShieldedSpend.empty() && tx.sapData->vShieldedOutput.empty() && tx.sapData->valueBalance != 0) {
        return state.DoS(100, error("%s: tx.sapData->valueBalance has no sources or sinks", __func__ ),
                         REJECT_INVALID, "bad-txns-valuebalance-nonzero");
    }

    // Check for overflow valueBalance
    if (tx.sapData->valueBalance > consensus.nMaxMoneyOut || tx.sapData->valueBalance < -consensus.nMaxMoneyOut) {
        return state.DoS(100, error("%s: abs(tx.sapData->valueBalance) too large", __func__),
                         REJECT_INVALID, "bad-txns-valuebalance-toolarge");
    }

    if (tx.sapData->valueBalance < 0) {
        // NB: negative valueBalance "takes" money from the transparent value pool just as outputs do
        nValueOut += -tx.sapData->valueBalance;

        if (!consensus.MoneyRange(nValueOut)) {
            return state.DoS(100, error("%s: txout total out of range", __func__ ),
                             REJECT_INVALID, "bad-txns-txouttotal-toolarge");
        }
    }

    // Ensure input values do not exceed consensus.nMaxMoneyOut
    // We have not resolved the txin values at this stage,
    // but we do know what the shielded tx claim to add
    // to the value pool.

    // NB: positive valueBalance "adds" money to the transparent value pool, just as inputs do
    if (tx.sapData->valueBalance > 0 && !consensus.MoneyRange(tx.sapData->valueBalance)) {
        return state.DoS(100, error("%s: txin total out of range", __func__ ),
                         REJECT_INVALID, "bad-txns-txintotal-toolarge");
    }

    // Check for duplicate sapling nullifiers in this transaction
    {
        std::set<uint256> vSaplingNullifiers;
        for (const SpendDescription& spend_desc : tx.sapData->vShieldedSpend) {
            if (vSaplingNullifiers.count(spend_desc.nullifier))
                return state.DoS(100, error("%s: duplicate nullifiers", __func__ ),
                                 REJECT_INVALID, "bad-spend-description-nullifiers-duplicate");

            vSaplingNullifiers.insert(spend_desc.nullifier);
        }
    }

    return true;
}

/**
* Check a transaction contextually against a set of consensus rules valid at a given block height.
*
* Notes:
* 1. AcceptToMemoryPool calls CheckTransaction and this function.
* 2. ProcessNewBlock calls AcceptBlock, which calls CheckBlock (which calls CheckTransaction)
*    and ContextualCheckBlock (which calls this function).
* 3. For consensus rules that relax restrictions (where a transaction that is invalid at
*    nHeight can become valid at a later height), we make the bans conditional on not
*    being in Initial Block Download mode.
* 4. The isInitBlockDownload argument is a function parameter to assist with testing.
*
*/
bool ContextualCheckTransaction(
        const CTransaction& tx,
        CValidationState &state,
        const CChainParams& chainparams,
        const int nHeight,
        const bool isMined,
        bool isInitBlockDownload)
{
    const int DOS_LEVEL_BLOCK = 100;
    // DoS level set to 10 to be more forgiving.
    const int DOS_LEVEL_MEMPOOL = 10;

    // For constricting rules, we don't need to account for IBD mode.
    auto dosLevelConstricting = isMined ? DOS_LEVEL_BLOCK : DOS_LEVEL_MEMPOOL;
    // For rules that are relaxing (or might become relaxing when a future
    // network upgrade is implemented), we need to account for IBD mode.
    auto dosLevelPotentiallyRelaxing = isMined ? DOS_LEVEL_BLOCK : (
            isInitBlockDownload ? 0 : DOS_LEVEL_MEMPOOL);

    // If Sapling is not active return quickly and don't perform any check here.
    // basic data checks are performed in CheckTransaction which is ALWAYS called before ContextualCheckTransaction.
    if (!chainparams.GetConsensus().NetworkUpgradeActive(nHeight, Consensus::UPGRADE_V5_0)) {
        // If the v5 upgrade was not enforced, then let's not perform any check
        if (tx.IsShieldedTx()) {
            return state.DoS(dosLevelConstricting, error("%s: Sapling not activated", __func__),
                             REJECT_INVALID, "bad-txns-invalid-sapling-act");
        }
        return true;
    }

    // Reject transactions with invalid version
    if (!tx.isSaplingVersion() && tx.hasSaplingData()) {
        return state.DoS(
                dosLevelConstricting,
                error("%s: Sapling version too low", __func__ ),
                REJECT_INVALID, "bad-tx-sapling-version-too-low");
    }

    bool hasShieldedData = tx.hasSaplingData();
    // A coinbase/coinstake transaction cannot have output descriptions nor shielded spends
    if (tx.IsCoinBase() || tx.IsCoinStake()) {
        if (hasShieldedData)
            return state.DoS(
                    dosLevelPotentiallyRelaxing,
                    error("%s: coinbase/coinstake has output/spend descriptions", __func__ ),
                    REJECT_INVALID, "bad-cs-has-shielded-data");
    }

    if (hasShieldedData) {
        uint256 dataToBeSigned;

        if (tx.HasExchangeAddr() && Params().GetConsensus().NetworkUpgradeActive(nHeight, Consensus::UPGRADE_V5_6)) {
            return state.DoS(100, error("%s: Sapling version with invalid data", __func__),
                REJECT_INVALID, "bad-txns-exchange-addr-has-sapling");
        }

        // Empty output script.
        CScript scriptCode;
        try {
            dataToBeSigned = SignatureHash(scriptCode, tx, NOT_AN_INPUT, SIGHASH_ALL, 0, SIGVERSION_SAPLING);
        } catch (const std::logic_error& ex) {
            // A logic error should never occur because we pass NOT_AN_INPUT and
            // SIGHASH_ALL to SignatureHash().
            return state.DoS(100, error("%s: error computing signature hash", __func__ ),
                             REJECT_INVALID, "error-computing-signature-hash");
        }

        // Skip the proofs and signatures if this node has already verified them for this very
        // transaction. They do not depend on the chain. All other checks always run.
        const bool fUseCache = shieldProofCache.IsEnabled();
        uint256 cacheEntry;
        if (fUseCache) {
            cacheEntry = shieldProofCache.ComputeEntry(SerializeHash(tx), dataToBeSigned);
            if (shieldProofCache.Get(cacheEntry)) return true;
        }

        // Sapling verification process
        auto ctx = librustzcash_sapling_verification_ctx_init();

        for (const SpendDescription &spend : tx.sapData->vShieldedSpend) {
            if (!librustzcash_sapling_check_spend(
                    ctx,
                    spend.cv.begin(),
                    spend.anchor.begin(),
                    spend.nullifier.begin(),
                    spend.rk.begin(),
                    spend.zkproof.begin(),
                    spend.spendAuthSig.begin(),
                    dataToBeSigned.begin())) {
                librustzcash_sapling_verification_ctx_free(ctx);
                return state.DoS(
                        dosLevelPotentiallyRelaxing,
                        error("%s: Sapling spend description invalid", __func__ ),
                        REJECT_INVALID, "bad-txns-sapling-spend-description-invalid");
            }
        }

        for (const OutputDescription &output : tx.sapData->vShieldedOutput) {
            if (!librustzcash_sapling_check_output(
                    ctx,
                    output.cv.begin(),
                    output.cmu.begin(),
                    output.ephemeralKey.begin(),
                    output.zkproof.begin())) {
                librustzcash_sapling_verification_ctx_free(ctx);
                // This should be a non-contextual check, but we check it here
                // as we need to pass over the outputs anyway in order to then
                // call librustzcash_sapling_final_check().
                return state.DoS(100, error("%s: Sapling output description invalid", __func__ ),
                                 REJECT_INVALID, "bad-txns-sapling-output-description-invalid");
            }
        }

        if (!librustzcash_sapling_final_check(
                ctx,
                tx.sapData->valueBalance,
                tx.sapData->bindingSig.begin(),
                dataToBeSigned.begin())) {
            librustzcash_sapling_verification_ctx_free(ctx);
            return state.DoS(
                    dosLevelPotentiallyRelaxing,
                    error("%s: Sapling binding signature invalid", __func__ ),
                    REJECT_INVALID, "bad-txns-sapling-binding-signature-invalid");
        }

        librustzcash_sapling_verification_ctx_free(ctx);

        // Everything was verified: remember it
        if (fUseCache) shieldProofCache.Set(cacheEntry);
    }
    return true;
}


} // End SaplingValidation namespace
