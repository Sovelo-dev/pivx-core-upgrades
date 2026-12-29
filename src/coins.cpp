// Copyright (c) 2012-2014 The Bitcoin developers
// Copyright (c) 2015-2021 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "coins.h"

#include "consensus/consensus.h"
#include "invalid.h"
#include "logging.h"
#include "random.h"
#include "version.h"

#include <assert.h>

bool CCoinsView::GetCoin(const COutPoint& outpoint, Coin& coin) const { return false; }
bool CCoinsView::HaveCoin(const COutPoint& outpoint) const { return false; }
uint256 CCoinsView::GetBestBlock() const { return UINT256_ZERO; }
std::vector<uint256> CCoinsView::GetHeadBlocks() const { return std::vector<uint256>(); }
CCoinsViewCursor *CCoinsView::Cursor() const { return 0; }

bool CCoinsView::BatchWrite(CCoinsMap& mapCoins,
                            const uint256& hashBlock,
                            ShieldedCache& sapling,
                            PoolCache& pool) { return false; }

// Sapling
bool CCoinsView::GetSaplingAnchorAt(const uint256 &rt, SaplingMerkleTree &tree) const { return false; }
bool CCoinsView::GetNullifier(const uint256 &nullifier) const { return false; }
uint256 CCoinsView::GetBestAnchor() const { return uint256(); };
bool CCoinsView::GetPoolTree(const uint256& root, std::vector<unsigned char>& tree) const { return false; }
bool CCoinsView::GetPoolMark(const uint256& mark) const { return false; }
uint256 CCoinsView::GetBestPoolRoot() const { return uint256(); }

CCoinsViewBacked::CCoinsViewBacked(CCoinsView* viewIn) : base(viewIn) {}
bool CCoinsViewBacked::GetCoin(const COutPoint& outpoint, Coin& coin) const { return base->GetCoin(outpoint, coin); }
bool CCoinsViewBacked::HaveCoin(const COutPoint& outpoint) const { return base->HaveCoin(outpoint); }
uint256 CCoinsViewBacked::GetBestBlock() const { return base->GetBestBlock(); }
std::vector<uint256> CCoinsViewBacked::GetHeadBlocks() const { return base->GetHeadBlocks(); }
void CCoinsViewBacked::SetBackend(CCoinsView& viewIn) { base = &viewIn; }
CCoinsViewCursor *CCoinsViewBacked::Cursor() const { return base->Cursor(); }
size_t CCoinsViewBacked::EstimateSize() const { return base->EstimateSize(); }

bool CCoinsViewBacked::BatchWrite(CCoinsMap& mapCoins,
                                  const uint256& hashBlock,
                                  ShieldedCache& sapling,
                                  PoolCache& pool)
{ return base->BatchWrite(mapCoins, hashBlock, sapling, pool); }

// Sapling
bool CCoinsViewBacked::GetSaplingAnchorAt(const uint256 &rt, SaplingMerkleTree &tree) const { return base->GetSaplingAnchorAt(rt, tree); }
bool CCoinsViewBacked::GetNullifier(const uint256 &nullifier) const { return base->GetNullifier(nullifier); }
uint256 CCoinsViewBacked::GetBestAnchor() const { return base->GetBestAnchor(); }
bool CCoinsViewBacked::GetPoolTree(const uint256& root, std::vector<unsigned char>& tree) const { return base->GetPoolTree(root, tree); }
bool CCoinsViewBacked::GetPoolMark(const uint256& mark) const { return base->GetPoolMark(mark); }
uint256 CCoinsViewBacked::GetBestPoolRoot() const { return base->GetBestPoolRoot(); }

SaltedOutpointHasher::SaltedOutpointHasher() : k0(GetRand(std::numeric_limits<uint64_t>::max())), k1(GetRand(std::numeric_limits<uint64_t>::max())) {}
SaltedIdHasher::SaltedIdHasher() : k0(GetRand(std::numeric_limits<uint64_t>::max())), k1(GetRand(std::numeric_limits<uint64_t>::max())) {}

CCoinsViewCache::CCoinsViewCache(CCoinsView *baseIn) : CCoinsViewBacked(baseIn), cachedCoinsUsage(0) {}

size_t CCoinsViewCache::DynamicMemoryUsage() const {
    return memusage::DynamicUsage(cacheCoins) +
           memusage::DynamicUsage(saplingCache.mapAnchors) +
           memusage::DynamicUsage(saplingCache.mapNullifiers) +
           memusage::DynamicUsage(poolCache.mapTrees) +
           memusage::DynamicUsage(poolCache.mapMarks) +
           cachedCoinsUsage;
}

CCoinsMap::iterator CCoinsViewCache::FetchCoin(const COutPoint& outpoint) const
{
    CCoinsMap::iterator it = cacheCoins.find(outpoint);
    if (it != cacheCoins.end())
        return it;
    Coin tmp;
    if (!base->GetCoin(outpoint, tmp))
        return cacheCoins.end();
    CCoinsMap::iterator ret = cacheCoins.emplace(std::piecewise_construct, std::forward_as_tuple(outpoint), std::forward_as_tuple(std::move(tmp))).first;
    if (ret->second.coin.IsSpent()) {
        // The parent only has an empty entry for this outpoint; we can consider our
        // version as fresh.
        ret->second.flags = CCoinsCacheEntry::FRESH;
    }
    cachedCoinsUsage += memusage::DynamicUsage(ret->second.coin);
    return ret;
}

bool CCoinsViewCache::GetCoin(const COutPoint& outpoint, Coin& coin) const
{
    CCoinsMap::const_iterator it = FetchCoin(outpoint);
    if (it != cacheCoins.end()) {
        coin = it->second.coin;
        return true;
    }
    return false;
}

void CCoinsViewCache::AddCoin(const COutPoint& outpoint, Coin&& coin, bool possible_overwrite) {
    assert(!coin.IsSpent());
    if (coin.out.scriptPubKey.IsUnspendable()) return;
    if (coin.out.IsZerocoinMint()) return;
    CCoinsMap::iterator it;
    bool inserted;
    std::tie(it, inserted) = cacheCoins.emplace(std::piecewise_construct, std::forward_as_tuple(outpoint), std::tuple<>());
    bool fresh = false;
    if (!inserted) {
        cachedCoinsUsage -= it->second.coin.DynamicMemoryUsage();
    }
    if (!possible_overwrite) {
        if (!it->second.coin.IsSpent()) {
            throw std::logic_error("Adding new coin that replaces non-pruned entry");
        }
        fresh = !(it->second.flags & CCoinsCacheEntry::DIRTY);
    }
    it->second.coin = std::move(coin);
    it->second.flags |= CCoinsCacheEntry::DIRTY | (fresh ? CCoinsCacheEntry::FRESH : 0);
    cachedCoinsUsage += it->second.coin.DynamicMemoryUsage();
}

void AddCoins(CCoinsViewCache& cache, const CTransaction& tx, int nHeight, bool check, bool fSkipInvalid)
{
    bool fCoinbase = tx.IsCoinBase();
    bool fCoinstake = tx.IsCoinStake();
    const uint256& txid = tx.GetHash();
    for (size_t i = 0; i < tx.vout.size(); ++i) {
        const COutPoint out(txid, i);
        // Don't add fraudulent/banned outputs
        if (fSkipInvalid && invalid_out::ContainsOutPoint(out)) {
            cache.SpendCoin(out);   // no-op if the coin is not in the cache
            continue;
        }
        bool overwrite = check && cache.HaveCoin(out);
        cache.AddCoin(out, Coin(tx.vout[i], nHeight, fCoinbase, fCoinstake), overwrite);
    }
}

void CCoinsViewCache::SpendCoin(const COutPoint& outpoint, Coin* moveout)
{
    CCoinsMap::iterator it = FetchCoin(outpoint);
    if (it == cacheCoins.end()) return;
    cachedCoinsUsage -= it->second.coin.DynamicMemoryUsage();
    if (moveout) {
        *moveout = std::move(it->second.coin);
    }
    if (it->second.flags & CCoinsCacheEntry::FRESH) {
        cacheCoins.erase(it);
    } else {
        it->second.flags |= CCoinsCacheEntry::DIRTY;
        it->second.coin.Clear();
    }
}

static const Coin coinEmpty;

const Coin& CCoinsViewCache::AccessCoin(const COutPoint& outpoint) const
{
    CCoinsMap::const_iterator it = FetchCoin(outpoint);
    if (it == cacheCoins.end()) {
        return coinEmpty;
    } else {
        return it->second.coin;
    }
}

bool CCoinsViewCache::HaveCoin(const COutPoint& outpoint) const
{
    CCoinsMap::const_iterator it = FetchCoin(outpoint);
    return (it != cacheCoins.end() && !it->second.coin.IsSpent());
}

bool CCoinsViewCache::HaveCoinInCache(const COutPoint& outpoint) const
{
    CCoinsMap::const_iterator it = cacheCoins.find(outpoint);
    return it != cacheCoins.end();
}

uint256 CCoinsViewCache::GetBestBlock() const
{
    if (hashBlock.IsNull())
        hashBlock = base->GetBestBlock();
    return hashBlock;
}

void CCoinsViewCache::SetBestBlock(const uint256& hashBlockIn)
{
    hashBlock = hashBlockIn;
}

template<typename Map, typename MapIterator, typename MapEntry>
void BatchWriteAnchors(
        Map &mapAnchors,
        Map &cacheAnchors,
        size_t &cachedCoinsUsage
)
{
    for (MapIterator child_it = mapAnchors.begin(); child_it != mapAnchors.end();)
    {
        if (child_it->second.flags & MapEntry::DIRTY) {
            MapIterator parent_it = cacheAnchors.find(child_it->first);

            if (parent_it == cacheAnchors.end()) {
                MapEntry& entry = cacheAnchors[child_it->first];
                entry.entered = child_it->second.entered;
                entry.tree = child_it->second.tree;
                entry.flags = MapEntry::DIRTY;

                cachedCoinsUsage += entry.tree.DynamicMemoryUsage();
            } else {
                if (parent_it->second.entered != child_it->second.entered) {
                    // The parent may have removed the entry.
                    parent_it->second.entered = child_it->second.entered;
                    parent_it->second.flags |= MapEntry::DIRTY;
                }
            }
        }

        MapIterator itOld = child_it++;
        mapAnchors.erase(itOld);
    }
}

void BatchWriteNullifiers(CNullifiersMap &mapNullifiers, CNullifiersMap &cacheNullifiers)
{
    for (CNullifiersMap::iterator child_it = mapNullifiers.begin(); child_it != mapNullifiers.end();) {
        if (child_it->second.flags & CNullifiersCacheEntry::DIRTY) { // Ignore non-dirty entries (optimization).
            CNullifiersMap::iterator parent_it = cacheNullifiers.find(child_it->first);

            if (parent_it == cacheNullifiers.end()) {
                CNullifiersCacheEntry& entry = cacheNullifiers[child_it->first];
                entry.entered = child_it->second.entered;
                entry.flags = CNullifiersCacheEntry::DIRTY;
            } else {
                if (parent_it->second.entered != child_it->second.entered) {
                    parent_it->second.entered = child_it->second.entered;
                    parent_it->second.flags |= CNullifiersCacheEntry::DIRTY;
                }
            }
        }
        CNullifiersMap::iterator itOld = child_it++;
        mapNullifiers.erase(itOld);
    }
}

bool CCoinsViewCache::BatchWrite(CCoinsMap& mapCoins,
                                 const uint256& hashBlockIn,
                                 ShieldedCache& sapling,
                                 PoolCache& pool)
{
    if (!pool.ValidTreeSizes()) return false;

    for (CCoinsMap::iterator it = mapCoins.begin(); it != mapCoins.end(); it = mapCoins.erase(it)) {
        // Ignore non-dirty entries (optimization).
        if (!(it->second.flags & CCoinsCacheEntry::DIRTY)) {
            continue;
        }
        CCoinsMap::iterator itUs = cacheCoins.find(it->first);
        if (itUs == cacheCoins.end()) {
            // The parent cache does not have an entry, while the child does
            // We can ignore it if it's both FRESH and pruned in the child
            if (!(it->second.flags & CCoinsCacheEntry::FRESH && it->second.coin.IsSpent())) {
                // Otherwise we will need to create it in the parent
                // and move the data up and mark it as dirty
                CCoinsCacheEntry& entry = cacheCoins[it->first];
                entry.coin = std::move(it->second.coin);
                cachedCoinsUsage += memusage::DynamicUsage(entry.coin);
                entry.flags = CCoinsCacheEntry::DIRTY;
                // We can mark it FRESH in the parent if it was FRESH in the child
                // Otherwise it might have just been flushed from the parent's cache
                // and already exist in the grandparent
                if (it->second.flags & CCoinsCacheEntry::FRESH) {
                    entry.flags |= CCoinsCacheEntry::FRESH;
                }
            }
        } else {
            // Assert that the child cache entry was not marked FRESH if the
            // parent cache entry has unspent outputs. If this ever happens,
            // it means the FRESH flag was misapplied and there is a logic
            // error in the calling code.
            if ((it->second.flags & CCoinsCacheEntry::FRESH) && !itUs->second.coin.IsSpent()) {
                throw std::logic_error("FRESH flag misapplied to cache entry for base transaction with spendable outputs");
            }

            // Found the entry in the parent cache
            if ((itUs->second.flags & CCoinsCacheEntry::FRESH) && it->second.coin.IsSpent()) {
                // The grandparent does not have an entry, and the child is
                // modified and being pruned. This means we can just delete
                // it from the parent.
                cachedCoinsUsage -= memusage::DynamicUsage(itUs->second.coin);
                cacheCoins.erase(itUs);
            } else {
                // A normal modification.
                cachedCoinsUsage -= memusage::DynamicUsage(itUs->second.coin);
                itUs->second.coin = std::move(it->second.coin);
                cachedCoinsUsage += memusage::DynamicUsage(itUs->second.coin);
                itUs->second.flags |= CCoinsCacheEntry::DIRTY;
                // NOTE: It is possible the child has a FRESH flag here in
                // the event the entry we found in the parent is pruned. But
                // we must not copy that FRESH flag to the parent as that
                // pruned state likely still needs to be communicated to the
                // grandparent.
            }
        }
    }

    // Sapling
    ::BatchWriteAnchors<CAnchorsSaplingMap, CAnchorsSaplingMap::iterator, CAnchorsSaplingCacheEntry>(sapling.mapAnchors, saplingCache.mapAnchors, cachedCoinsUsage);
    ::BatchWriteNullifiers(sapling.mapNullifiers, saplingCache.mapNullifiers);
    saplingCache.hashBestAnchor = sapling.hashBestAnchor;

    for (auto& item : pool.mapTrees) {
        if (!(item.second.flags & PoolTreeEntry::DIRTY)) continue;
        auto& entry = poolCache.mapTrees[item.first];
        cachedCoinsUsage -= memusage::DynamicUsage(entry.vchTree);
        entry = std::move(item.second);
        cachedCoinsUsage += memusage::DynamicUsage(entry.vchTree);
    }
    pool.mapTrees.clear();
    ::BatchWriteNullifiers(pool.mapMarks, poolCache.mapMarks);
    if (pool.known) {
        poolCache.hashBestRoot = pool.hashBestRoot;
        poolCache.known = true;
    }

    hashBlock = hashBlockIn;
    return true;
}

bool CCoinsViewCache::Flush()
{
    bool fOk = base->BatchWrite(cacheCoins, hashBlock, saplingCache, poolCache);
    cacheCoins.clear();
    saplingCache.mapAnchors.clear();
    saplingCache.mapNullifiers.clear();
    poolCache.mapTrees.clear();
    poolCache.mapMarks.clear();
    poolCache.known = false;
    cachedCoinsUsage = 0;
    return fOk;
}

void CCoinsViewCache::Uncache(const COutPoint& outpoint)
{
    CCoinsMap::iterator it = cacheCoins.find(outpoint);
    if (it != cacheCoins.end() && it->second.flags == 0) {
        cachedCoinsUsage -= it->second.coin.DynamicMemoryUsage();
        cacheCoins.erase(it);
    }
}

unsigned int CCoinsViewCache::GetCacheSize() const
{
    return cacheCoins.size();
}

CAmount CCoinsViewCache::GetValueIn(const CTransaction& tx) const
{
    if (tx.IsCoinBase())
        return 0;

    CAmount nResult = 0;
    for (const CTxIn& in : tx.vin) {
        if (in.IsZerocoinSpend() || in.IsZerocoinPublicSpend()) {
            nResult += in.nSequence * COIN;
        } else {
            nResult += AccessCoin(in.prevout).out.nValue;
        }
    }

    // Sapling
    nResult += tx.GetShieldedValueIn();

    return nResult;
}

bool CCoinsViewCache::HaveInputs(const CTransaction& tx) const
{
    if (!tx.IsCoinBase() && !tx.HasZerocoinSpendInputs()) {
        for (unsigned int i = 0; i < tx.vin.size(); i++) {
            if (!HaveCoin(tx.vin[i].prevout)) {
                return false;
            }
        }
    }
    return true;
}

int CCoinsViewCache::GetCoinDepthAtHeight(const COutPoint& output, int nHeight) const
{
    const Coin& coin = AccessCoin(output);
    if (!coin.IsSpent())
        return nHeight - coin.nHeight + 1;
    return -1;
}

CAmount CCoinsViewCache::GetTotalAmount() const
{
    CAmount nTotal = 0;

    std::unique_ptr<CCoinsViewCursor> pcursor(Cursor());
    while (pcursor->Valid()) {
        Coin coin;
        if (pcursor->GetValue(coin) && !coin.IsSpent()) {
            nTotal += coin.out.nValue;
        }
        pcursor->Next();
    }

    return nTotal;
}

bool CCoinsViewCache::PruneInvalidEntries()
{
    // Prune zerocoin Mints and fraudulent/frozen outputs
    bool loaded = invalid_out::LoadOutpoints();
    assert(loaded);
    for (const COutPoint& out: invalid_out::setInvalidOutPoints) {
        if (HaveCoin(out)) {
            LogPrintf("Pruning invalid output %s\n", out.ToString());
            SpendCoin(out);
        }
    }
    return Flush();
}

static const size_t MAX_OUTPUTS_PER_BLOCK = MAX_BLOCK_SIZE_CURRENT /  ::GetSerializeSize(CTxOut(), PROTOCOL_VERSION); // TODO: merge with similar definition in undo.h.

const Coin& AccessByTxid(const CCoinsViewCache& view, const uint256& txid)
{
    COutPoint iter(txid, 0);
    while (iter.n < MAX_OUTPUTS_PER_BLOCK) {
        const Coin& alternate = view.AccessCoin(iter);
        if (!alternate.IsSpent()) return alternate;
        ++iter.n;
    }
    return coinEmpty;
}

// Pool 2

bool PoolCache::ValidTreeSizes() const
{
    for (const auto& item : mapTrees) {
        if (item.second.vchTree.size() > MAX_TREE_SIZE) return false;
    }
    return true;
}

uint256 CCoinsViewCache::GetBestPoolRoot() const
{
    // Only a push or pop needs to propagate a root on flush.
    return poolCache.known ? poolCache.hashBestRoot : base->GetBestPoolRoot();
}

bool CCoinsViewCache::GetPoolTree(const uint256& root, std::vector<unsigned char>& tree) const
{
    auto it = poolCache.mapTrees.find(root);
    if (it == poolCache.mapTrees.end()) {
        std::vector<unsigned char> bytes;
        if (!base->GetPoolTree(root, bytes) || bytes.size() > PoolCache::MAX_TREE_SIZE)
            return false;
        it = poolCache.mapTrees.emplace(root, PoolTreeEntry{}).first;
        it->second.entered = true;
        it->second.vchTree = std::move(bytes);
        cachedCoinsUsage += memusage::DynamicUsage(it->second.vchTree);
    }
    if (!it->second.entered) return false;
    tree = it->second.vchTree;
    return true;
}

bool CCoinsViewCache::PushPoolTree(const uint256& root, const std::vector<unsigned char>& tree)
{
    if (tree.size() > PoolCache::MAX_TREE_SIZE) return false;
    if (root == GetBestPoolRoot()) return true;
    if (root.IsNull()) return false;

    auto& entry = poolCache.mapTrees[root];
    cachedCoinsUsage -= memusage::DynamicUsage(entry.vchTree);
    entry.vchTree = tree;
    cachedCoinsUsage += memusage::DynamicUsage(entry.vchTree);
    entry.entered = true;
    entry.flags = PoolTreeEntry::DIRTY;
    poolCache.hashBestRoot = root;
    poolCache.known = true;
    return true;
}

bool CCoinsViewCache::PopPoolTree(const uint256& oldRoot)
{
    const auto current = GetBestPoolRoot();
    if (current == oldRoot) return true;
    std::vector<unsigned char> tree;
    if (current.IsNull() || (!oldRoot.IsNull() && !GetPoolTree(oldRoot, tree))) return false;

    // Mask the parent's copy even when this cache never read the current tree.
    auto& entry = poolCache.mapTrees[current];
    cachedCoinsUsage -= memusage::DynamicUsage(entry.vchTree);
    entry = PoolTreeEntry{};
    entry.flags = PoolTreeEntry::DIRTY;
    poolCache.hashBestRoot = oldRoot;
    poolCache.known = true;
    return true;
}

bool CCoinsViewCache::GetPoolMark(const uint256& mark) const
{
    auto it = poolCache.mapMarks.find(mark);
    if (it != poolCache.mapMarks.end()) return it->second.entered;
    const bool spent = base->GetPoolMark(mark);
    poolCache.mapMarks[mark].entered = spent;
    return spent;
}

bool CCoinsViewCache::SetPoolMark(const uint256& mark, bool spent)
{
    if (GetPoolMark(mark) == spent) return false;
    auto& entry = poolCache.mapMarks.at(mark);
    entry.entered = spent;
    entry.flags = CNullifiersCacheEntry::DIRTY;
    return true;
}

// Sapling

bool CCoinsViewCache::GetSaplingAnchorAt(const uint256 &rt, SaplingMerkleTree &tree) const {

    CAnchorsSaplingMap::const_iterator it = saplingCache.mapAnchors.find(rt);
    if (it != saplingCache.mapAnchors.end()) {
        if (it->second.entered) {
            tree = it->second.tree;
            return true;
        } else {
            return false;
        }
    }

    if (!base->GetSaplingAnchorAt(rt, tree)) {
        return false;
    }

    CAnchorsSaplingMap::iterator ret = saplingCache.mapAnchors.insert(std::make_pair(rt, CAnchorsSaplingCacheEntry())).first;
    ret->second.entered = true;
    ret->second.tree = tree;
    cachedCoinsUsage += ret->second.tree.DynamicMemoryUsage();

    return true;
}

bool CCoinsViewCache::GetNullifier(const uint256 &nullifier) const {
    CNullifiersMap* cacheToUse = &saplingCache.mapNullifiers;
    CNullifiersMap::iterator it = cacheToUse->find(nullifier);
    if (it != cacheToUse->end())
        return it->second.entered;

    CNullifiersCacheEntry entry;
    bool tmp = base->GetNullifier(nullifier);
    entry.entered = tmp;

    cacheToUse->insert(std::make_pair(nullifier, entry));
    return tmp;
}

template<typename Tree, typename Cache, typename CacheIterator, typename CacheEntry>
void CCoinsViewCache::AbstractPushAnchor(
        const Tree &tree,
        const uint256 &currentRoot,
        Cache &cacheAnchors,
        uint256 &hash
)
{
    uint256 newrt = tree.root();

    // We don't want to overwrite an anchor we already have.
    // This occurs when a block doesn't modify mapAnchors at all,
    // because there are no joinsplits. We could get around this a
    // different way (make all blocks modify mapAnchors somehow)
    // but this is simpler to reason about.
    if (currentRoot != newrt) {
        auto insertRet = cacheAnchors.insert(std::make_pair(newrt, CacheEntry()));
        CacheIterator ret = insertRet.first;

        ret->second.entered = true;
        ret->second.tree = tree;
        ret->second.flags = CacheEntry::DIRTY;

        if (insertRet.second) {
            // An insert took place
            cachedCoinsUsage += ret->second.tree.DynamicMemoryUsage();
        }

        hash = newrt;
    }
}

template void CCoinsViewCache::AbstractPushAnchor<SaplingMerkleTree, CAnchorsSaplingMap,
        CAnchorsSaplingMap::iterator, CAnchorsSaplingCacheEntry>(
        const SaplingMerkleTree&, const uint256&, CAnchorsSaplingMap&, uint256&);

template<> void CCoinsViewCache::PushAnchor(const SaplingMerkleTree &tree)
{
    AbstractPushAnchor<SaplingMerkleTree, CAnchorsSaplingMap, CAnchorsSaplingMap::iterator, CAnchorsSaplingCacheEntry>(
            tree,
            GetBestAnchor(),
            saplingCache.mapAnchors,
            saplingCache.hashBestAnchor
    );
}

template<>
void CCoinsViewCache::BringBestAnchorIntoCache(
        const uint256 &currentRoot,
        SaplingMerkleTree &tree
)
{
    assert(GetSaplingAnchorAt(currentRoot, tree));
}

template<typename Tree, typename Cache, typename CacheEntry>
void CCoinsViewCache::AbstractPopAnchor(
        const uint256 &newrt,
        const uint256 &currentRoot,
        Cache &cacheAnchors,
        uint256 &hash
)
{
    // Blocks might not change the commitment tree, in which
    // case restoring the "old" anchor during a reorg must
    // have no effect.
    if (currentRoot != newrt) {
        // Bring the current best anchor into our local cache
        // so that its tree exists in memory.
        {
            Tree tree;
            BringBestAnchorIntoCache(currentRoot, tree);
        }

        // Mark the anchor as unentered, removing it from view
        cacheAnchors[currentRoot].entered = false;

        // Mark the cache entry as dirty so it's propagated
        cacheAnchors[currentRoot].flags = CacheEntry::DIRTY;

        // Mark the new root as the best anchor
        hash = newrt;
    }
}

void CCoinsViewCache::PopAnchor(const uint256 &newrt) {
    AbstractPopAnchor<SaplingMerkleTree, CAnchorsSaplingMap, CAnchorsSaplingCacheEntry>(
            newrt,
            GetBestAnchor(),
            saplingCache.mapAnchors,
            saplingCache.hashBestAnchor
    );
}

void CCoinsViewCache::SetNullifiers(const CTransaction& tx, bool spent) {
    if (tx.sapData) {
        for (const SpendDescription& spendDescription : tx.sapData->vShieldedSpend) {
            std::pair<CNullifiersMap::iterator, bool> ret = saplingCache.mapNullifiers.insert(
                    std::make_pair(spendDescription.nullifier, CNullifiersCacheEntry()));
            ret.first->second.entered = spent;
            ret.first->second.flags |= CNullifiersCacheEntry::DIRTY;
        }
    }
}

uint256 CCoinsViewCache::GetBestAnchor() const {
    if (saplingCache.hashBestAnchor.IsNull())
        saplingCache.hashBestAnchor = base->GetBestAnchor();
    return saplingCache.hashBestAnchor;
}

bool CCoinsViewCache::HaveShieldedRequirements(const CTransaction& tx) const
{
    if (tx.IsShieldedTx()) {
        for (const SpendDescription &spendDescription : tx.sapData->vShieldedSpend) {
            if (GetNullifier(spendDescription.nullifier)) // Prevent double spends
                return false;

            SaplingMerkleTree tree;
            if (!GetSaplingAnchorAt(spendDescription.anchor, tree)) {
                return false;
            }
        }
    }

    return true;
}

bool CCoinsViewCache::GetUTXOCoin(const COutPoint& outpoint, Coin& coin) const
{
    return GetCoin(outpoint, coin) && !coin.IsSpent();
}
