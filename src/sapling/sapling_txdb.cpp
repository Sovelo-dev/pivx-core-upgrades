// Copyright (c) 2016-2020 The PIVX Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "txdb.h"

// Db keys
static const char DB_SAPLING_ANCHOR = 'Z';
static const char DB_SAPLING_NULLIFIER = 'S';
static const char DB_BEST_SAPLING_ANCHOR = 'z';

static const char DB_POOL_MARK = 'N';
static const char DB_POOL_TREE = 'O';
static const char DB_BEST_POOL_ROOT = 'o';

// Sapling
bool CCoinsViewDB::GetSaplingAnchorAt(const uint256 &rt, SaplingMerkleTree &tree) const {
    if (rt == SaplingMerkleTree::empty_root()) {
        SaplingMerkleTree new_tree;
        tree = new_tree;
        return true;
    }

    bool read = db.Read(std::make_pair(DB_SAPLING_ANCHOR, rt), tree);

    return read;
}

bool CCoinsViewDB::GetNullifier(const uint256 &nf) const {
    bool spent = false;
    return db.Read(std::make_pair(DB_SAPLING_NULLIFIER, nf), spent);
}

uint256 CCoinsViewDB::GetBestAnchor() const {
    uint256 hashBestAnchor;
    if (!db.Read(DB_BEST_SAPLING_ANCHOR, hashBestAnchor))
        return SaplingMerkleTree::empty_root();
    return hashBestAnchor;
}

void BatchWriteNullifiers(CDBBatch& batch, CNullifiersMap& mapToUse, const char& dbChar)
{
    size_t count = 0;
    size_t changed = 0;
    for (CNullifiersMap::iterator it = mapToUse.begin(); it != mapToUse.end();) {
        if (it->second.flags & CNullifiersCacheEntry::DIRTY) {
            if (!it->second.entered)
                batch.Erase(std::make_pair(dbChar, it->first));
            else
                batch.Write(std::make_pair(dbChar, it->first), true);
            changed++;
        }
        count++;
        CNullifiersMap::iterator itOld = it++;
        mapToUse.erase(itOld);
    }
    LogPrint(BCLog::COINDB, "Committed %u changed nullifiers (out of %u) to coin database...\n", (unsigned int)changed, (unsigned int)count);
}

template<typename Map, typename MapIterator, typename MapEntry, typename Tree>
void BatchWriteAnchors(CDBBatch& batch, Map& mapToUse, const char& dbChar)
{
    size_t count = 0;
    size_t changed = 0;
    for (MapIterator it = mapToUse.begin(); it != mapToUse.end();) {
        if (it->second.flags & MapEntry::DIRTY) {
            if (!it->second.entered)
                batch.Erase(std::make_pair(dbChar, it->first));
            else {
                if (it->first != Tree::empty_root()) {
                    batch.Write(std::make_pair(dbChar, it->first), it->second.tree);
                }
            }
            changed++;
        }
        count++;
        MapIterator itOld = it++;
        mapToUse.erase(itOld);
    }
    LogPrint(BCLog::COINDB, "Committed %u changed sapling anchors (out of %u) to coin database...\n", (unsigned int)changed, (unsigned int)count);
}

bool CCoinsViewDB::BatchWriteSapling(ShieldedCache& sapling, CDBBatch& batch) {

    ::BatchWriteAnchors<CAnchorsSaplingMap, CAnchorsSaplingMap::iterator, CAnchorsSaplingCacheEntry, SaplingMerkleTree>(batch, sapling.mapAnchors, DB_SAPLING_ANCHOR);
    ::BatchWriteNullifiers(batch, sapling.mapNullifiers, DB_SAPLING_NULLIFIER);
    if (!sapling.hashBestAnchor.IsNull())
        batch.Write(DB_BEST_SAPLING_ANCHOR, sapling.hashBestAnchor);
    return true;
}

namespace {
// Check the vector length before allocating its contents.
struct StoredPoolTree
{
    std::vector<unsigned char>& tree;

    template<typename Stream>
    void Unserialize(Stream& stream)
    {
        const auto size = ReadCompactSize(stream);
        if (size > PoolCache::MAX_TREE_SIZE || size != stream.size())
            throw std::ios_base::failure("Invalid pool tree size");
        tree.assign(stream.begin(), stream.end());
    }
};
}

bool CCoinsViewDB::GetPoolTree(const uint256& root, std::vector<unsigned char>& tree) const
{
    StoredPoolTree value{tree};
    return db.Read(std::make_pair(DB_POOL_TREE, root), value);
}

bool CCoinsViewDB::GetPoolMark(const uint256& mark) const
{
    return db.Exists(std::make_pair(DB_POOL_MARK, mark));
}

uint256 CCoinsViewDB::GetBestPoolRoot() const
{
    uint256 root;
    return db.Read(DB_BEST_POOL_ROOT, root) ? root : uint256();
}

void CCoinsViewDB::BatchWritePool(PoolCache& pool, CDBBatch& batch)
{
    if (!pool.mapMarks.empty())
        ::BatchWriteNullifiers(batch, pool.mapMarks, DB_POOL_MARK);
    for (const auto& item : pool.mapTrees) {
        if (!(item.second.flags & PoolTreeEntry::DIRTY)) continue;
        const auto key = std::make_pair(DB_POOL_TREE, item.first);
        if (item.second.entered)
            batch.Write(key, item.second.vchTree);
        else
            batch.Erase(key);
    }
    pool.mapTrees.clear();
    if (pool.known) {
        if (pool.hashBestRoot.IsNull())
            batch.Erase(DB_BEST_POOL_ROOT);
        else
            batch.Write(DB_BEST_POOL_ROOT, pool.hashBestRoot);
    }
}
