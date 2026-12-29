// Copyright (c) 2014 The Bitcoin Core developers
// Copyright (c) 2019-2021 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "test/test_pivx.h"

#include "clientversion.h"
#include "coins.h"
#include "crypto/sha256.h"
#include "streams.h"
#include "txdb.h"
#include "util/system.h"
#include "script/standard.h"
#include "uint256.h"
#include "undo.h"
#include "utilstrencodings.h"
#include "util/system.h"
#include "random.h"

#include "sapling/incrementalmerkletree.h"

#include <vector>
#include <map>
#include <memory>
#include <set>
#include <string>

#include <boost/test/unit_test.hpp>

int ApplyTxInUndo(Coin&& undo, CCoinsViewCache& view, const COutPoint& out);
void UpdateCoins(const CTransaction& tx, CCoinsViewCache& inputs, CTxUndo &txundo, int nHeight, bool fSkipInvalid = false);

namespace
{
//! equality test
bool operator==(const Coin &a, const Coin &b) {
    // Empty Coin objects are always equal.
    if (a.IsSpent() && b.IsSpent()) return true;
    return a.fCoinBase == b.fCoinBase &&
           a.fCoinStake == b.fCoinStake &&
           a.nHeight == b.nHeight &&
           a.out == b.out;
}

class CCoinsViewTest : public CCoinsView
{
    uint256 hashBestBlock_;
    std::map<COutPoint, Coin> map_;

    // Sapling
    uint256 hashBestSaplingAnchor_;
    std::map<uint256, SaplingMerkleTree> mapSaplingAnchors_;
    std::map<uint256, bool> mapSaplingNullifiers_;

public:
    CCoinsViewTest() {
        hashBestSaplingAnchor_ = SaplingMerkleTree::empty_root();
    }

    bool GetCoin(const COutPoint& outpoint, Coin& coin) const
    {
        std::map<COutPoint, Coin>::const_iterator it = map_.find(outpoint);
        if (it == map_.end()) {
            return false;
        }
        coin = it->second;
        if (coin.IsSpent() && InsecureRandBool() == 0) {
            // Randomly return false in case of an empty entry.
            return false;
        }
        return true;
    }

    bool HaveCoin(const COutPoint& outpoint) const
    {
        Coin coin;
        return GetCoin(outpoint, coin);
    }

    uint256 GetBestBlock() const { return hashBestBlock_; }

    // Sapling

    bool GetSaplingAnchorAt(const uint256& rt, SaplingMerkleTree &tree) const {
        if (rt == SaplingMerkleTree::empty_root()) {
            SaplingMerkleTree new_tree;
            tree = new_tree;
            return true;
        }

        std::map<uint256, SaplingMerkleTree>::const_iterator it = mapSaplingAnchors_.find(rt);
        if (it == mapSaplingAnchors_.end()) {
            return false;
        } else {
            tree = it->second;
            return true;
        }
    }

    bool GetNullifier(const uint256 &nf) const
    {
        const std::map<uint256, bool>* mapToUse = &mapSaplingNullifiers_;
        std::map<uint256, bool>::const_iterator it = mapToUse->find(nf);
        if (it == mapToUse->end()) {
            return false;
        } else {
            // The map shouldn't contain any false entries.
            assert(it->second);
            return true;
        }
    }

    uint256 GetBestAnchor() const {
        return hashBestSaplingAnchor_;
    }

    void BatchWriteNullifiers(CNullifiersMap& mapNullifiers, std::map<uint256, bool>& cacheNullifiers)
    {
        for (CNullifiersMap::iterator it = mapNullifiers.begin(); it != mapNullifiers.end(); ) {
            if (it->second.flags & CNullifiersCacheEntry::DIRTY) {
                // Same optimization used in CCoinsViewDB is to only write dirty entries.
                if (it->second.entered) {
                    cacheNullifiers[it->first] = true;
                } else {
                    cacheNullifiers.erase(it->first);
                }
            }
            mapNullifiers.erase(it++);
        }
    }

    template<typename Tree, typename Map, typename MapEntry>
    void BatchWriteAnchors(Map& mapAnchors, std::map<uint256, Tree>& cacheAnchors)
    {
        for (auto it = mapAnchors.begin(); it != mapAnchors.end(); ) {
            if (it->second.flags & MapEntry::DIRTY) {
                // Same optimization used in CCoinsViewDB is to only write dirty entries.
                if (it->second.entered) {
                    if (it->first != Tree::empty_root()) {
                        auto ret = cacheAnchors.insert(std::make_pair(it->first, Tree())).first;
                        ret->second = it->second.tree;
                    }
                } else {
                    cacheAnchors.erase(it->first);
                }
            }
            mapAnchors.erase(it++);
        }
    }

    bool BatchWrite(CCoinsMap& mapCoins,
                    const uint256& hashBlock,
                    ShieldedCache& sapling,
                    PoolCache& pool) override
    {
        for (CCoinsMap::iterator it = mapCoins.begin(); it != mapCoins.end(); ) {
            if (it->second.flags & CCoinsCacheEntry::DIRTY) {
                // Same optimization used in CCoinsViewDB is to only write dirty entries.
                map_[it->first] = it->second.coin;
                if (it->second.coin.IsSpent() && InsecureRandRange(3) == 0) {
                    // Randomly delete empty entries on write.
                    map_.erase(it->first);
                }
            }
            mapCoins.erase(it++);
        }

        BatchWriteAnchors<SaplingMerkleTree, CAnchorsSaplingMap, CAnchorsSaplingCacheEntry>(sapling.mapAnchors, mapSaplingAnchors_);
        BatchWriteNullifiers(sapling.mapNullifiers, mapSaplingNullifiers_);

        if (!hashBlock.IsNull())
            hashBestBlock_ = hashBlock;
        if (!sapling.hashBestAnchor.IsNull())
            hashBestSaplingAnchor_ = sapling.hashBestAnchor;
        return true;
    }
};

class TxWithNullifiers
{
public:
    CTransactionRef tx;
    uint256 saplingNullifier;

    TxWithNullifiers()
    {
        CMutableTransaction mutableTx;

        saplingNullifier = GetRandHash();
        SpendDescription sd;
        sd.nullifier = saplingNullifier;
        mutableTx.sapData->vShieldedSpend.push_back(sd);
        tx = MakeTransactionRef(CTransaction(mutableTx));
    }
};


class CCoinsViewCacheTest : public CCoinsViewCache
{
public:
    explicit CCoinsViewCacheTest(CCoinsView* base) : CCoinsViewCache(base) {}

    using CCoinsViewCache::AbstractPushAnchor;

    void SelfTest() const
    {
        // Manually recompute the dynamic usage of the whole data, and compare it.
        size_t ret = memusage::DynamicUsage(cacheCoins) +
                     memusage::DynamicUsage(saplingCache.mapAnchors) +
                     memusage::DynamicUsage(saplingCache.mapNullifiers) +
                     memusage::DynamicUsage(poolCache.mapTrees) +
                     memusage::DynamicUsage(poolCache.mapMarks);
        for (const auto& item : poolCache.mapTrees)
            ret += memusage::DynamicUsage(item.second.vchTree);
        size_t count = 0;
        for (const auto& entry : cacheCoins) {
            ret += memusage::DynamicUsage(entry.second.coin);
            ++count;
        }
        BOOST_CHECK_EQUAL(GetCacheSize(), count);
        BOOST_CHECK_EQUAL(memusage::DynamicUsage(*this), ret);
    }

    CCoinsMap& map() { return cacheCoins; }
    size_t& usage() { return cachedCoinsUsage; }
};

}

template<typename Tree> bool GetAnchorAt(const CCoinsViewCache &cache, const uint256 &rt, Tree &tree);
template<> bool GetAnchorAt(const CCoinsViewCache &cache, const uint256 &rt, SaplingMerkleTree &tree) { return cache.GetSaplingAnchorAt(rt, tree); }

BOOST_FIXTURE_TEST_SUITE(coins_tests, BasicTestingSetup)

namespace {
// Include trailing bytes that a typed read might ignore.
struct StoredValue
{
    std::vector<unsigned char> bytes;
    template<typename Stream>
    void Unserialize(Stream& stream)
    {
        bytes.assign(stream.begin(), stream.end());
    }
};

class GoldenCoinsDB : public CCoinsViewDB
{
public:
    explicit GoldenCoinsDB(bool memory = true) : CCoinsViewDB(1 << 20, memory) {}

    bool HasPoolRoot() const { return db.Exists('o'); }

    void WriteTree(const uint256& root, const std::vector<unsigned char>& bytes)
    {
        BOOST_REQUIRE(db.Write(std::make_pair('O', root), bytes));
    }

    void HashRows(CSHA256& hash)
    {
        std::unique_ptr<CDBIterator> it(db.NewIterator());
        for (it->SeekToFirst(); it->Valid(); it->Next()) {
            const auto key = it->GetKey();
            StoredValue value;
            BOOST_REQUIRE(it->GetValue(value));
            hash.Write(reinterpret_cast<const unsigned char*>(key.data()), key.size());
            hash.Write(value.bytes.data(), value.bytes.size());
        }
    }
};

CTransaction ShieldedSpend(const uint256& anchor, const uint256& nullifier)
{
    CMutableTransaction tx;
    tx.nVersion = CTransaction::SAPLING;
    SpendDescription spend;
    spend.anchor = anchor;
    spend.nullifier = nullifier;
    tx.sapData->vShieldedSpend.push_back(spend);
    return CTransaction(tx);
}
}

static void CheckGoldenRows(bool readPool)
{
    GoldenCoinsDB db;
    CSHA256 hash;
    SaplingMerkleTree tree;
    tree.append(uint256S("01"));
    const auto first = tree.root();
    const auto kept = ShieldedSpend(first, uint256S("11"));
    const auto undone = ShieldedSpend(first, uint256S("12"));
    CCoinsViewCache cache(&db);
    if (readPool) {
        std::vector<unsigned char> bytes;
        BOOST_CHECK(cache.GetBestPoolRoot().IsNull());
        BOOST_CHECK(!cache.GetPoolTree(first, bytes));
        BOOST_CHECK(!cache.GetPoolMark(uint256S("11")));
    }
    cache.PushAnchor(tree);
    tree.append(uint256S("02"));
    const auto second = tree.root();
    cache.PushAnchor(tree);
    BOOST_REQUIRE(cache.HaveShieldedRequirements(kept));
    cache.SetNullifiers(kept, true);
    cache.SetNullifiers(undone, true);

    // The old cache counted two 64-byte trees plus the three maps.
    // Bucket counts and node sizes depend on the standard library.
    CAnchorsSaplingMap anchors;
    anchors[first];
    anchors[second];
    CNullifiersMap marks;
    marks[uint256S("11")];
    marks[uint256S("12")];
    PoolCache unused;
    if (readPool) unused.mapMarks[uint256S("11")];
    const auto maps = [&] {
        return memusage::DynamicUsage(CCoinsMap{}) + memusage::DynamicUsage(anchors) +
               memusage::DynamicUsage(marks) + memusage::DynamicUsage(unused.mapTrees) +
               memusage::DynamicUsage(unused.mapMarks);
    };
    BOOST_CHECK_EQUAL(cache.DynamicMemoryUsage(), maps() + 128);
    cache.SetBestBlock(uint256S("a1"));
    BOOST_REQUIRE(cache.Flush());
    db.HashRows(hash);
    anchors.clear();
    marks.clear();
    unused.mapMarks.clear();
    BOOST_CHECK_EQUAL(cache.DynamicMemoryUsage(), maps());
    BOOST_CHECK(!cache.HaveShieldedRequirements(kept));
    BOOST_CHECK(!cache.HaveShieldedRequirements(undone));

    CCoinsViewCache fork(&db);
    BOOST_REQUIRE(fork.GetBestAnchor() == second);
    BOOST_CHECK(!fork.HaveShieldedRequirements(kept));
    fork.PopAnchor(first);
    fork.SetNullifiers(undone, false);
    fork.SetBestBlock(uint256S("a2"));
    BOOST_REQUIRE(fork.Flush());
    db.HashRows(hash);

    CCoinsViewCache reloaded(&db);
    BOOST_CHECK(reloaded.GetBestAnchor() == first);
    BOOST_CHECK(!reloaded.HaveShieldedRequirements(kept));
    BOOST_CHECK(reloaded.HaveShieldedRequirements(undone));
    BOOST_CHECK(!reloaded.HaveShieldedRequirements(ShieldedSpend(second, uint256S("12"))));
    BOOST_CHECK(!reloaded.HaveShieldedRequirements(ShieldedSpend(uint256S("ff"), uint256S("12"))));

    // SHA256 of consecutive key and value bytes in database order at both tips.
    unsigned char digest[CSHA256::OUTPUT_SIZE];
    hash.Finalize(digest);
    BOOST_CHECK_EQUAL(HexStr(digest), "db354144d558a914bcdbc6fdbac93067c65e556288920255557adbc5cda745f4");
}

BOOST_AUTO_TEST_CASE(shielded_cache_golden)
{
    SetDataDir("coins_golden");
    ClearDatadirCache();
    CheckGoldenRows(false);
}

BOOST_AUTO_TEST_CASE(pool2_empty_writes_nothing)
{
    SetDataDir("coins_golden");
    ClearDatadirCache();
    CheckGoldenRows(true);
}

namespace {
struct PoolDiskSetup : BasicTestingSetup
{
    const std::string previous{gArgs.GetArg("-datadir", "")};

    PoolDiskSetup()
    {
        SetDataDir("pool2");
        ClearDatadirCache();
    }

    ~PoolDiskSetup()
    {
        gArgs.ForceSetArg("-datadir", previous);
        ClearDatadirCache();
    }
};
}

BOOST_FIXTURE_TEST_CASE(pool2_marks, PoolDiskSetup)
{
    const auto mark = uint256S("11");
    const auto other = uint256S("12");
    {
        GoldenCoinsDB db(false);
        CCoinsViewCache parent(&db);
        CCoinsViewCache child(&parent);
        child.SetNullifiers(ShieldedSpend(uint256S("01"), mark), true);
        BOOST_CHECK(!child.GetPoolMark(mark));
        BOOST_REQUIRE(child.SetPoolMark(mark, true));
        BOOST_CHECK(!child.SetPoolMark(mark, true));
        BOOST_REQUIRE(child.SetPoolMark(other, true));
        BOOST_CHECK(!child.GetNullifier(other));
        BOOST_REQUIRE(child.Flush());
        BOOST_CHECK(!parent.SetPoolMark(mark, true));
        BOOST_REQUIRE(parent.SetPoolMark(other, false));
        parent.SetBestBlock(uint256S("a1"));
        BOOST_REQUIRE(parent.Flush());
        BOOST_CHECK(!db.GetPoolMark(other));
        BOOST_CHECK(!db.HasPoolRoot());
    }
    GoldenCoinsDB db(false);
    CCoinsViewCache cache(&db);
    BOOST_CHECK(cache.GetPoolMark(mark));
    BOOST_CHECK(!cache.SetPoolMark(mark, true));
    BOOST_REQUIRE(cache.SetPoolMark(mark, false));
    cache.SetBestBlock(uint256S("a2"));
    BOOST_REQUIRE(cache.Flush());
    BOOST_CHECK(!db.GetPoolMark(mark));
    BOOST_CHECK(db.GetNullifier(mark));
}

BOOST_AUTO_TEST_CASE(pool2_roots)
{
    GoldenCoinsDB db;
    CCoinsViewBacked view(&db);
    CCoinsViewCacheTest parent(&view);
    CCoinsViewCacheTest child(&parent);
    const auto first = uint256S("21");
    const auto second = uint256S("22");
    const std::vector<unsigned char> full(4096, 42);
    std::vector<unsigned char> bytes;
    BOOST_REQUIRE(child.PushPoolTree(first, full));
    BOOST_REQUIRE(child.PushPoolTree(first, {1}));
    BOOST_REQUIRE(child.PopPoolTree(first));
    BOOST_REQUIRE(child.GetPoolTree(first, bytes));
    BOOST_CHECK(bytes == full);
    BOOST_CHECK(child.usage() >= full.size());
    child.SelfTest();
    BOOST_REQUIRE(child.PushPoolTree(second, {2}));
    BOOST_REQUIRE(child.Flush());
    parent.SelfTest();
    BOOST_CHECK(parent.GetBestPoolRoot() == second);
    parent.SetBestBlock(uint256S("a1"));
    BOOST_REQUIRE(parent.Flush());
    parent.SelfTest();
    BOOST_CHECK(view.GetBestPoolRoot() == second);
    BOOST_REQUIRE(child.PopPoolTree(first));
    BOOST_CHECK(!child.GetPoolTree(second, bytes));
    BOOST_CHECK(!child.PopPoolTree(second));
    BOOST_REQUIRE(child.Flush());
    BOOST_CHECK(!parent.GetPoolTree(second, bytes));
    parent.SelfTest();
    BOOST_REQUIRE(child.PushPoolTree(second, {3}));
    BOOST_REQUIRE(child.Flush());
    parent.SelfTest();
    parent.SetBestBlock(uint256S("a2"));
    BOOST_REQUIRE(parent.Flush());
    BOOST_REQUIRE(view.GetPoolTree(second, bytes));
    BOOST_CHECK(bytes == std::vector<unsigned char>{3});
    BOOST_REQUIRE(view.GetPoolTree(first, bytes));
    BOOST_CHECK(bytes == full);

    SaplingMerkleTree tree;
    tree.append(uint256S("01"));
    parent.PushAnchor(tree);
    BOOST_CHECK(!parent.GetPoolTree(tree.root(), bytes));
    BOOST_REQUIRE(parent.Flush());
    BOOST_CHECK(!db.GetPoolTree(tree.root(), bytes));
    BOOST_CHECK(!db.GetSaplingAnchorAt(first, tree));
}

BOOST_AUTO_TEST_CASE(pool2_tree_limit)
{
    GoldenCoinsDB db;
    CCoinsViewCache cache(&db);
    const auto root = uint256S("31");
    const std::vector<unsigned char> large(4097, 1);
    BOOST_CHECK(!cache.PushPoolTree(root, large));
    BOOST_CHECK(cache.GetBestPoolRoot().IsNull());
    PoolCache pool;
    pool.mapTrees[root].vchTree = large;
    pool.mapTrees[root].entered = true;
    pool.mapTrees[root].flags = PoolTreeEntry::DIRTY;
    ShieldedCache sapling;
    CCoinsMap coins;
    BOOST_CHECK(!cache.BatchWrite(coins, uint256S("a1"), sapling, pool));
    BOOST_CHECK(!db.BatchWrite(coins, uint256S("a1"), sapling, pool));
    BOOST_CHECK(db.GetBestBlock().IsNull());
    db.WriteTree(root, large);
    std::vector<unsigned char> bytes;
    BOOST_CHECK(!cache.GetPoolTree(root, bytes));
    BOOST_CHECK(bytes.empty());
}

BOOST_AUTO_TEST_CASE(pool2_untouched_child)
{
    GoldenCoinsDB db;
    CCoinsViewCache parent(&db);
    const auto root = uint256S("41");
    BOOST_REQUIRE(parent.PushPoolTree(root, {4}));
    CCoinsViewCache child(&parent);
    child.SetBestBlock(uint256S("a1"));
    BOOST_REQUIRE(child.Flush());
    BOOST_CHECK(parent.GetBestPoolRoot() == root);
    BOOST_REQUIRE(parent.Flush());
    BOOST_CHECK(db.GetBestPoolRoot() == root);
}

BOOST_FIXTURE_TEST_CASE(pool2_pop_to_nothing, PoolDiskSetup)
{
    const auto root = uint256S("51");
    {
        GoldenCoinsDB db(false);
        CCoinsViewCache parent(&db);
        CCoinsViewCache child(&parent);
        BOOST_REQUIRE(parent.PushPoolTree(root, {5}));
        parent.SetBestBlock(uint256S("a1"));
        BOOST_REQUIRE(parent.Flush());
        BOOST_REQUIRE(db.HasPoolRoot());
        BOOST_REQUIRE(child.PopPoolTree(uint256()));
        BOOST_CHECK(child.GetBestPoolRoot().IsNull());
        child.SetBestBlock(uint256S("a2"));
        BOOST_REQUIRE(child.Flush());
        BOOST_CHECK(parent.GetBestPoolRoot().IsNull());
        BOOST_REQUIRE(parent.Flush());
    }
    GoldenCoinsDB db(false);
    BOOST_CHECK(db.GetBestBlock() == uint256S("a2"));
    BOOST_CHECK(!db.HasPoolRoot());
    BOOST_CHECK(db.GetBestPoolRoot().IsNull());
    std::vector<unsigned char> bytes;
    BOOST_CHECK(!db.GetPoolTree(root, bytes));
}

BOOST_FIXTURE_TEST_CASE(pool2_pop_restart, PoolDiskSetup)
{
    const auto first = uint256S("61");
    const auto second = uint256S("62");
    const auto transient = uint256S("63");
    {
        GoldenCoinsDB db(false);
        CCoinsViewCache cache(&db);
        BOOST_REQUIRE(cache.PushPoolTree(first, {1}));
        BOOST_REQUIRE(cache.PushPoolTree(second, {2}));
        cache.SetBestBlock(uint256S("a1"));
        BOOST_REQUIRE(cache.Flush());
        BOOST_CHECK(db.GetBestPoolRoot() == second);
        BOOST_REQUIRE(cache.PopPoolTree(first));
        BOOST_REQUIRE(cache.PushPoolTree(transient, {3}));
        BOOST_REQUIRE(cache.PopPoolTree(first));
        cache.SetBestBlock(uint256S("a2"));
        BOOST_REQUIRE(cache.Flush());
    }
    GoldenCoinsDB db(false);
    CCoinsViewCache cache(&db);
    BOOST_CHECK(cache.GetBestPoolRoot() == first);
    std::vector<unsigned char> bytes;
    BOOST_REQUIRE(cache.GetPoolTree(first, bytes));
    BOOST_CHECK(bytes == std::vector<unsigned char>{1});
    BOOST_CHECK(!cache.GetPoolTree(second, bytes));
    BOOST_CHECK(!cache.GetPoolTree(transient, bytes));
    BOOST_REQUIRE(cache.PushPoolTree(second, {2}));
    cache.SetBestBlock(uint256S("a3"));
    BOOST_REQUIRE(cache.Flush());
    BOOST_CHECK(db.GetPoolTree(second, bytes));
}

namespace {

typedef std::vector<unsigned char> Pool2Bytes;
typedef std::map<Pool2Bytes, Pool2Bytes> Pool2Rows;

//! A value that is written without a length in front.
struct Pool2RawValue
{
    Pool2Bytes bytes;
    template<typename Stream>
    void Serialize(Stream& stream) const
    {
        for (const unsigned char c : bytes) stream << c;
    }
};

class Pool2RowsDB : public CCoinsViewDB
{
public:
    explicit Pool2RowsDB(bool memory) : CCoinsViewDB(1 << 20, memory) {}

    //! Every row that is not a coin, as raw bytes.
    Pool2Rows ReadRows()
    {
        Pool2Rows rows;
        std::unique_ptr<CDBIterator> it(db.NewIterator());
        for (it->SeekToFirst(); it->Valid(); it->Next()) {
            const auto key = it->GetKey();
            StoredValue value;
            BOOST_REQUIRE(it->GetValue(value));
            const Pool2Bytes name(key.begin(), key.end());
            if (name[0] != 'C') rows[name] = value.bytes;
        }
        return rows;
    }

    void WriteRaw(char letter, const uint256& hash, const Pool2Bytes& bytes)
    {
        BOOST_REQUIRE(db.Write(std::make_pair(letter, hash), Pool2RawValue{bytes}));
    }
    void WriteRawBest(const Pool2Bytes& bytes) { BOOST_REQUIRE(db.Write('o', Pool2RawValue{bytes})); }
};

Pool2Bytes Pool2Key(char letter, const uint256& hash = uint256())
{
    Pool2Bytes key(1, letter);
    if (!hash.IsNull()) key.insert(key.end(), hash.begin(), hash.end());
    return key;
}

struct Pool2Block
{
    uint256 id;
    uint256 root; // null: the pool has no tree yet
    Pool2Bytes tree;
    std::vector<uint256> marks;
};

//! The rows that a chain must leave behind, written down without the cache or the database code.
Pool2Rows Pool2ExpectedRows(const std::vector<Pool2Block>& chain)
{
    Pool2Rows rows;
    for (const Pool2Block& block : chain) {
        for (const uint256& mark : block.marks) rows[Pool2Key('N', mark)] = {1};
        if (block.root.IsNull()) continue;
        const size_t size = block.tree.size();
        Pool2Bytes value;
        if (size < 253) {
            value = {(unsigned char)size};
        } else {
            value = {253, (unsigned char)(size & 255), (unsigned char)(size >> 8)};
        }
        value.insert(value.end(), block.tree.begin(), block.tree.end());
        rows[Pool2Key('O', block.root)] = value;
    }
    const uint256& best = chain.back().root;
    if (!best.IsNull()) rows[Pool2Key('o')] = Pool2Bytes(best.begin(), best.end());
    const uint256& tip = chain.back().id;
    rows[Pool2Key('B')] = Pool2Bytes(tip.begin(), tip.end());
    return rows;
}

} // namespace

// Connect and disconnect random blocks through two caches, back to no tree at all, with partial
// batches and with a database that is closed and opened again. A plain list of blocks is the judge.
BOOST_FIXTURE_TEST_CASE(pool2_follows_the_chain, PoolDiskSetup)
{
    gArgs.ForceSetArg("-dbbatchsize", "1"); // each coin is a partial write
    std::unique_ptr<Pool2RowsDB> db(new Pool2RowsDB(false));
    std::unique_ptr<CCoinsViewCacheTest> tip(new CCoinsViewCacheTest(db.get()));

    std::vector<Pool2Block> chain(1);
    chain[0].id = InsecureRand256();
    std::vector<Pool2Block> undone;
    std::vector<uint256> seenRoots{InsecureRand256()};
    std::vector<uint256> seenMarks{InsecureRand256()};
    int restarts = 0, again = 0, nothing = 0, same = 0;

    for (int i = 0; i < 600; i++) {
        CCoinsViewCacheTest view(tip.get());
        // 30 steps mostly forward, then 30 steps back: the chain always returns to its start.
        const bool back = (i / 30) % 2 || InsecureRandRange(10) < 2;
        if (chain.size() > 1 && back) {
            const Pool2Block block = chain.back();
            chain.pop_back();
            view.SpendCoin(COutPoint(block.id, 0));
            for (const uint256& mark : block.marks) BOOST_REQUIRE(view.SetPoolMark(mark, false));
            BOOST_REQUIRE(view.PopPoolTree(chain.back().root));
            if (chain.back().root.IsNull() && !block.root.IsNull()) nothing++;
            view.SetBestBlock(chain.back().id);
            undone.push_back(block);
        } else {
            Pool2Block block;
            if (!undone.empty() && InsecureRandBool()) {
                block = undone.back();
                undone.pop_back();
                again++;
            } else {
                undone.clear();
                block.id = InsecureRand256();
                block.root = chain.back().root;
                block.tree = chain.back().tree;
                if (InsecureRandRange(3) > 0) {
                    block.root = InsecureRand256();
                    block.tree.assign(InsecureRandRange(4) ? InsecureRandRange(300) : 4096, (unsigned char)InsecureRandRange(256));
                    seenRoots.push_back(block.root);
                } else {
                    same++;
                }
                // A mark that a disconnect set free may be used again, by another block.
                const uint256 old = seenMarks[InsecureRandRange(seenMarks.size())];
                if (!view.GetPoolMark(old)) block.marks.push_back(old);
                if (InsecureRandBool()) {
                    block.marks.push_back(InsecureRand256());
                    seenMarks.push_back(block.marks.back());
                }
            }
            for (const uint256& mark : block.marks) {
                BOOST_REQUIRE(view.SetPoolMark(mark, true));
                BOOST_REQUIRE(!view.SetPoolMark(mark, true));
            }
            view.AddCoin(COutPoint(block.id, 0), Coin(CTxOut(1, CScript() << OP_TRUE), chain.size(), false, false), false);
            if (!block.root.IsNull()) BOOST_REQUIRE(view.PushPoolTree(block.root, block.tree));
            view.SetBestBlock(block.id);
            chain.push_back(block);
        }
        // Sometimes work is thrown away, as for a block that turns out to be bad.
        if (InsecureRandRange(8) == 0) {
            CCoinsViewCache bad(&view);
            const uint256 junk = InsecureRand256();
            BOOST_REQUIRE(bad.PushPoolTree(junk, {1}));
            BOOST_REQUIRE(bad.SetPoolMark(junk, true));
            seenRoots.push_back(junk);
            seenMarks.push_back(junk);
        }
        view.SelfTest();
        BOOST_REQUIRE(view.Flush());
        tip->SelfTest();

        if (InsecureRandRange(6) == 0) {
            BOOST_REQUIRE(tip->Flush());
            tip->SelfTest();
            BOOST_REQUIRE(db->ReadRows() == Pool2ExpectedRows(chain));
            if (InsecureRandBool()) {
                tip.reset();
                db.reset();
                db.reset(new Pool2RowsDB(false));
                tip.reset(new CCoinsViewCacheTest(db.get()));
                BOOST_REQUIRE(db->ReadRows() == Pool2ExpectedRows(chain));
                restarts++;
            }
        }

        std::map<uint256, Pool2Bytes> trees;
        std::map<uint256, bool> marks;
        for (const Pool2Block& block : chain) {
            if (!block.root.IsNull()) trees[block.root] = block.tree;
            for (const uint256& mark : block.marks) marks[mark] = true;
        }
        BOOST_REQUIRE(tip->GetBestPoolRoot() == chain.back().root);
        for (int n = 0; n < 10; n++) {
            const uint256& root = seenRoots[InsecureRandRange(seenRoots.size())];
            const uint256& mark = seenMarks[InsecureRandRange(seenMarks.size())];
            Pool2Bytes bytes;
            BOOST_REQUIRE_EQUAL(tip->GetPoolTree(root, bytes), trees.count(root) == 1);
            if (trees.count(root)) BOOST_REQUIRE(bytes == trees[root]);
            BOOST_REQUIRE_EQUAL(tip->GetPoolMark(mark), marks.count(mark) == 1);
            // Nothing of this pool may be seen by the first one.
            SaplingMerkleTree tree;
            BOOST_REQUIRE(!tip->GetNullifier(mark));
            BOOST_REQUIRE(!tip->GetSaplingAnchorAt(root, tree));
        }
    }
    // The random way must have met the cases that matter.
    BOOST_CHECK(restarts > 0);
    BOOST_CHECK(again > 0);
    BOOST_CHECK(nothing > 0);
    BOOST_CHECK(same > 0);

    tip.reset();
    db.reset();
    gArgs.ForceSetArg("-dbbatchsize", std::to_string(nDefaultDbBatchSize));
}

// Damaged rows are never a tree, and a refused step back changes nothing.
BOOST_AUTO_TEST_CASE(pool2_damaged_rows)
{
    const auto root = uint256S("71");
    const auto tipRoot = uint256S("72");
    Pool2Bytes tooLarge(3 + 4097, 7);
    tooLarge[0] = 253;
    tooLarge[1] = 1;
    tooLarge[2] = 16;
    const std::vector<Pool2Bytes> damaged{
        {},                                             // no length
        {3, 1, 2},                                      // cut
        {2, 1, 2, 3},                                   // a byte too many
        {253, 1, 0, 9},                                 // a length in a longer form than needed
        {253, 1},                                       // cut in the length
        {254, 255, 255, 255, 1},                        // a large length without bytes
        {255, 255, 255, 255, 255, 255, 255, 255, 255},  // the largest length
        tooLarge,
    };
    for (const Pool2Bytes& value : damaged) {
        Pool2RowsDB db(true);
        CCoinsViewCacheTest cache(&db);
        db.WriteRaw('O', root, value);
        BOOST_REQUIRE(cache.PushPoolTree(tipRoot, {8}));
        Pool2Bytes bytes{42};
        BOOST_CHECK(!db.GetPoolTree(root, bytes));
        BOOST_CHECK(!cache.GetPoolTree(root, bytes));
        BOOST_CHECK(bytes == Pool2Bytes{42});
        BOOST_CHECK(!cache.PopPoolTree(root));
        BOOST_CHECK(cache.GetBestPoolRoot() == tipRoot);
        BOOST_CHECK(cache.GetPoolTree(tipRoot, bytes));
        BOOST_CHECK(bytes == Pool2Bytes{8});
        cache.SelfTest();
    }

    Pool2RowsDB db(true);
    CCoinsViewCacheTest cache(&db);
    // A mark counts as used whatever its value says.
    db.WriteRaw('N', root, {0});
    db.WriteRaw('N', tipRoot, {});
    BOOST_CHECK(!cache.SetPoolMark(root, true));
    BOOST_CHECK(!cache.SetPoolMark(tipRoot, true));
    // A best root that is cut is no root.
    db.WriteRawBest(Pool2Bytes(31, 1));
    BOOST_CHECK(cache.GetBestPoolRoot().IsNull());
    // The null root is no tree, and there is nothing to take back.
    BOOST_CHECK(cache.PushPoolTree(uint256(), {1}));
    Pool2Bytes bytes;
    BOOST_CHECK(!cache.GetPoolTree(uint256(), bytes));
    BOOST_CHECK(!cache.PopPoolTree(root));
    // A tree without bytes is a tree.
    BOOST_REQUIRE(cache.PushPoolTree(root, {}));
    BOOST_CHECK(!cache.PushPoolTree(uint256(), {1}));
    cache.SetBestBlock(uint256S("a1"));
    BOOST_REQUIRE(cache.Flush());
    bytes = {1};
    BOOST_CHECK(db.GetPoolTree(root, bytes));
    BOOST_CHECK(bytes.empty());
}

BOOST_AUTO_TEST_CASE(shielded_cache_current_root)
{
    CCoinsViewTest base;
    CCoinsViewCacheTest cache(&base);
    SaplingMerkleTree tree;
    tree.append(uint256S("03"));
    cache.PushAnchor(tree);

    // The same tree is new to the other pool even though Sapling has it.
    ShieldedCache other;
    const auto currentRoot = SaplingMerkleTree::empty_root();
    cache.AbstractPushAnchor<SaplingMerkleTree, CAnchorsSaplingMap,
            CAnchorsSaplingMap::iterator, CAnchorsSaplingCacheEntry>(
            tree, currentRoot, other.mapAnchors, other.hashBestAnchor);
    BOOST_CHECK(other.hashBestAnchor == tree.root());
    BOOST_REQUIRE_EQUAL(other.mapAnchors.count(tree.root()), 1U);
    BOOST_CHECK(other.mapAnchors.at(tree.root()).entered);
}

BOOST_AUTO_TEST_CASE(shielded_cache_failed_flush)
{
    CCoinsView base; // BatchWrite returns false without consuming either map.
    CCoinsViewCache cache(&base);
    SaplingMerkleTree tree;
    tree.append(uint256S("04"));
    cache.PushAnchor(tree);
    cache.SetNullifiers(ShieldedSpend(tree.root(), uint256S("13")), true);
    BOOST_REQUIRE(!cache.Flush());
    BOOST_CHECK(cache.GetBestAnchor() == tree.root());
    SaplingMerkleTree result;
    BOOST_CHECK(!cache.GetSaplingAnchorAt(tree.root(), result));
    BOOST_CHECK(!cache.GetNullifier(uint256S("13")));
}

void checkNullifierCache(const CCoinsViewCache &cache, const TxWithNullifiers &txWithNullifiers, bool shouldBeInCache) {
    // Check if the nullifiers either are or are not in the cache
    bool containsSaplingNullifier = cache.GetNullifier(txWithNullifiers.saplingNullifier);
    BOOST_CHECK(containsSaplingNullifier == shouldBeInCache);
}

BOOST_AUTO_TEST_CASE(nullifier_regression_test)
{
    // Correct behavior:
    {
    CCoinsViewTest base;
    CCoinsViewCache cache1(&base);

    TxWithNullifiers txWithNullifiers;

    // Insert a nullifier into the base.
    cache1.SetNullifiers(*txWithNullifiers.tx, true);
    checkNullifierCache(cache1, txWithNullifiers, true);
    cache1.Flush(); // Flush to base.

    // Remove the nullifier from cache
    cache1.SetNullifiers(*txWithNullifiers.tx, false);

    // The nullifier now should be `false`.
    checkNullifierCache(cache1, txWithNullifiers, false);
    }

    // Also correct behavior:
    {
        CCoinsViewTest base;
        CCoinsViewCache cache1(&base);

        TxWithNullifiers txWithNullifiers;

        // Insert a nullifier into the base.
        cache1.SetNullifiers(*txWithNullifiers.tx, true);
        checkNullifierCache(cache1, txWithNullifiers, true);
        cache1.Flush(); // Flush to base.

        // Remove the nullifier from cache
        cache1.SetNullifiers(*txWithNullifiers.tx, false);
        cache1.Flush(); // Flush to base.

        // The nullifier now should be `false`.
        checkNullifierCache(cache1, txWithNullifiers, false);
    }

    // Works because we bring it from the parent cache:
    {
        CCoinsViewTest base;
        CCoinsViewCache cache1(&base);

        // Insert a nullifier into the base.
        TxWithNullifiers txWithNullifiers;
        cache1.SetNullifiers(*txWithNullifiers.tx, true);
        checkNullifierCache(cache1, txWithNullifiers, true);
        cache1.Flush(); // Empties cache.

        // Create cache on top.
        {
            // Remove the nullifier.
            CCoinsViewCache cache2(&cache1);
            checkNullifierCache(cache2, txWithNullifiers, true);
            cache1.SetNullifiers(*txWithNullifiers.tx, false);
            cache2.Flush(); // Empties cache, flushes to cache1.
        }

        // The nullifier now should be `false`.
        checkNullifierCache(cache1, txWithNullifiers, false);
    }

    // Was broken:
    {
        CCoinsViewTest base;
        CCoinsViewCache cache1(&base);

        // Insert a nullifier into the base.
        TxWithNullifiers txWithNullifiers;
        cache1.SetNullifiers(*txWithNullifiers.tx, true);
        cache1.Flush(); // Empties cache.

        // Create cache on top.
        {
            // Remove the nullifier.
            CCoinsViewCache cache2(&cache1);
            cache2.SetNullifiers(*txWithNullifiers.tx, false);
            cache2.Flush(); // Empties cache, flushes to cache1.
        }

        // The nullifier now should be `false`.
        checkNullifierCache(cache1, txWithNullifiers, false);
    }
}

template<typename Tree> void anchorPopRegressionTestImpl()
{
    // Correct behavior:
    {
        CCoinsViewTest base;
        CCoinsViewCache cache1(&base);

        // Create dummy anchor/commitment
        Tree tree;
        tree.append(GetRandHash());

        // Add the anchor
        cache1.PushAnchor(tree);
        cache1.Flush();

        // Remove the anchor
        cache1.PopAnchor(Tree::empty_root());
        cache1.Flush();

        // Add the anchor back
        cache1.PushAnchor(tree);
        cache1.Flush();

        // The base contains the anchor, of course!
        {
            Tree checkTree;
            BOOST_CHECK(GetAnchorAt(cache1, tree.root(), checkTree));
            BOOST_CHECK(checkTree.root() == tree.root());
        }
    }

    // Previously incorrect behavior
    {
        CCoinsViewTest base;
        CCoinsViewCache cache1(&base);

        // Create dummy anchor/commitment
        Tree tree;
        tree.append(GetRandHash());

        // Add the anchor and flush to disk
        cache1.PushAnchor(tree);
        cache1.Flush();

        // Remove the anchor, but don't flush yet!
        cache1.PopAnchor(Tree::empty_root());

        {
            CCoinsViewCache cache2(&cache1); // Build cache on top
            cache2.PushAnchor(tree); // Put the same anchor back!
            cache2.Flush(); // Flush to cache1
        }

        // cache2's flush kinda worked, i.e. cache1 thinks the
        // tree is there, but it didn't bring down the correct
        // treestate...
        {
            Tree checktree;
            BOOST_CHECK(GetAnchorAt(cache1, tree.root(), checktree));
            BOOST_CHECK(checktree.root() == tree.root()); // Oh, shucks.
        }

        // Flushing cache won't help either, just makes the inconsistency
        // permanent.
        cache1.Flush();
        {
            Tree checktree;
            BOOST_CHECK(GetAnchorAt(cache1, tree.root(), checktree));
            BOOST_CHECK(checktree.root() == tree.root()); // Oh, shucks.
        }
    }
}

BOOST_AUTO_TEST_CASE(anchor_pop_regression_test)
{
    anchorPopRegressionTestImpl<SaplingMerkleTree>();
}

template<typename Tree> void anchorRegressionTestImpl()
{
    // Correct behavior:
    {
        CCoinsViewTest base;
        CCoinsViewCache cache1(&base);

        // Insert anchor into base.
        Tree tree;
        tree.append(GetRandHash());

        cache1.PushAnchor(tree);
        cache1.Flush();

        cache1.PopAnchor(Tree::empty_root());
        BOOST_CHECK(cache1.GetBestAnchor() == Tree::empty_root());
        BOOST_CHECK(!GetAnchorAt(cache1, tree.root(), tree));
    }

    // Also correct behavior:
    {
        CCoinsViewTest base;
        CCoinsViewCache cache1(&base);

        // Insert anchor into base.
        Tree tree;
        tree.append(GetRandHash());
        cache1.PushAnchor(tree);
        cache1.Flush();

        cache1.PopAnchor(Tree::empty_root());
        cache1.Flush();
        BOOST_CHECK(cache1.GetBestAnchor() == Tree::empty_root());
        BOOST_CHECK(!GetAnchorAt(cache1, tree.root(), tree));
    }

    // Works because we bring the anchor in from parent cache.
    {
        CCoinsViewTest base;
        CCoinsViewCache cache1(&base);

        // Insert anchor into base.
        Tree tree;
        tree.append(GetRandHash());
        cache1.PushAnchor(tree);
        cache1.Flush();

        {
            // Pop anchor.
            CCoinsViewCache cache2(&cache1);
            BOOST_CHECK(GetAnchorAt(cache2, tree.root(), tree));
            cache2.PopAnchor(Tree::empty_root());
            cache2.Flush();
        }

        BOOST_CHECK(cache1.GetBestAnchor() == Tree::empty_root());
        BOOST_CHECK(!GetAnchorAt(cache1, tree.root(), tree));
    }

    // Was broken:
    {
        CCoinsViewTest base;
        CCoinsViewCache cache1(&base);

        // Insert anchor into base.
        Tree tree;
        tree.append(GetRandHash());
        cache1.PushAnchor(tree);
        cache1.Flush();

        {
            // Pop anchor.
            CCoinsViewCache cache2(&cache1);
            cache2.PopAnchor(Tree::empty_root());
            cache2.Flush();
        }

        BOOST_CHECK(cache1.GetBestAnchor() == Tree::empty_root());
        BOOST_CHECK(!GetAnchorAt(cache1, tree.root(), tree));
    }
}

BOOST_AUTO_TEST_CASE(anchor_regression_test)
{
    anchorRegressionTestImpl<SaplingMerkleTree>();
}

BOOST_AUTO_TEST_CASE(nullifiers_test)
{
    CCoinsViewTest base;
    CCoinsViewCache cache(&base);

    TxWithNullifiers txWithNullifiers;
    checkNullifierCache(cache, txWithNullifiers, false);
    cache.SetNullifiers(*txWithNullifiers.tx, true);
    checkNullifierCache(cache, txWithNullifiers, true);
    cache.Flush();

    CCoinsViewCache cache2(&base);

    checkNullifierCache(cache2, txWithNullifiers, true);
    cache2.SetNullifiers(*txWithNullifiers.tx, false);
    checkNullifierCache(cache2, txWithNullifiers, false);
    cache2.Flush();

    CCoinsViewCache cache3(&base);

    checkNullifierCache(cache3, txWithNullifiers, false);
}

template<typename Tree> void anchorsFlushImpl()
{
    CCoinsViewTest base;
    uint256 newrt;
    {
        CCoinsViewCache cache(&base);
        Tree tree;
        BOOST_CHECK(GetAnchorAt(cache, cache.GetBestAnchor(), tree));
        tree.append(GetRandHash());

        newrt = tree.root();

        cache.PushAnchor(tree);
        cache.Flush();
    }

    {
        CCoinsViewCache cache(&base);
        Tree tree;
        BOOST_CHECK(GetAnchorAt(cache, cache.GetBestAnchor(), tree));

        // Get the cached entry.
        BOOST_CHECK(GetAnchorAt(cache, cache.GetBestAnchor(), tree));

        uint256 check_rt = tree.root();

        BOOST_CHECK(check_rt == newrt);
    }
}

BOOST_AUTO_TEST_CASE(anchors_flush_test)
{
    anchorsFlushImpl<SaplingMerkleTree>();
}

template<typename Tree> void anchorsTestImpl()
{
    // TODO: These tests should be more methodical.
    //       Or, integrate with Bitcoin's tests later.

    CCoinsViewTest base;
    CCoinsViewCache cache(&base);

    BOOST_CHECK(cache.GetBestAnchor() == Tree::empty_root());

    {
        Tree tree;

        BOOST_CHECK(GetAnchorAt(cache, cache.GetBestAnchor(), tree));
        BOOST_CHECK(cache.GetBestAnchor() == tree.root());
        tree.append(GetRandHash());
        tree.append(GetRandHash());
        tree.append(GetRandHash());
        tree.append(GetRandHash());
        tree.append(GetRandHash());
        tree.append(GetRandHash());
        tree.append(GetRandHash());

        Tree save_tree_for_later;
        save_tree_for_later = tree;

        uint256 newrt = tree.root();
        uint256 newrt2;

        cache.PushAnchor(tree);
        BOOST_CHECK(cache.GetBestAnchor() == newrt);

        {
            Tree confirm_same;
            BOOST_CHECK(GetAnchorAt(cache, cache.GetBestAnchor(), confirm_same));

            BOOST_CHECK(confirm_same.root() == newrt);
        }

        tree.append(GetRandHash());
        tree.append(GetRandHash());

        newrt2 = tree.root();

        cache.PushAnchor(tree);
        BOOST_CHECK(cache.GetBestAnchor() == newrt2);

        Tree test_tree;
        BOOST_CHECK(GetAnchorAt(cache, cache.GetBestAnchor(), test_tree));

        BOOST_CHECK(tree.root() == test_tree.root());

        {
            Tree test_tree2;
            GetAnchorAt(cache, newrt, test_tree2);

            BOOST_CHECK(test_tree2.root() == newrt);
        }

        {
            cache.PopAnchor(newrt);
            Tree obtain_tree;
            assert(!GetAnchorAt(cache, newrt2, obtain_tree)); // should have been popped off
            assert(GetAnchorAt(cache, newrt, obtain_tree));

            assert(obtain_tree.root() == newrt);
        }
    }
}

BOOST_AUTO_TEST_CASE(anchors_test)
{
    anchorsTestImpl<SaplingMerkleTree>();
}

static const unsigned int NUM_SIMULATION_ITERATIONS = 40000;

// This is a large randomized insert/remove simulation test on a variable-size
// stack of caches on top of CCoinsViewTest.
//
// It will randomly create/update/delete Coin entries to a tip of caches, with
// txids picked from a limited list of random 256-bit hashes. Occasionally, a
// new tip is added to the stack of caches, or the tip is flushed and removed.
//
// During the process, booleans are kept to make sure that the randomized
// operation hits all branches.
BOOST_AUTO_TEST_CASE(coins_cache_simulation_test)
{
    // Various coverage trackers.
    bool removed_all_caches = false;
    bool reached_4_caches = false;
    bool added_an_entry = false;
    bool added_an_unspendable_entry = false;
    bool removed_an_entry = false;
    bool updated_an_entry = false;
    bool found_an_entry = false;
    bool missed_an_entry = false;
    bool uncached_an_entry = false;

    // A simple map to track what we expect the cache stack to represent.
    std::map<COutPoint, Coin> result;

    // The cache stack.
    CCoinsViewTest base; // A CCoinsViewTest at the bottom.
    std::vector<CCoinsViewCacheTest*> stack; // A stack of CCoinsViewCaches on top.
    stack.push_back(new CCoinsViewCacheTest(&base)); // Start with one cache.

    // Use a limited set of random transaction ids, so we do test overwriting entries.
    std::vector<uint256> txids;
    txids.resize(NUM_SIMULATION_ITERATIONS / 8);
    for (unsigned int i = 0; i < txids.size(); i++) {
        txids[i] = InsecureRand256();
    }

    for (unsigned int i = 0; i < NUM_SIMULATION_ITERATIONS; i++) {
        // Do a random modification.
        {
            uint256 txid = txids[InsecureRandRange(txids.size())]; // txid we're going to modify in this iteration.
            Coin& coin = result[COutPoint(txid, 0)];
            const Coin& entry = (InsecureRandRange(500) == 0) ?
                                    AccessByTxid(*stack.back(), txid) : stack.back()->AccessCoin(COutPoint(txid, 0)
                                );
            BOOST_CHECK(coin == entry);
            if (InsecureRandRange(5) == 0 || coin.IsSpent()) {
                Coin newcoin;
                newcoin.out.nValue = InsecureRand32();
                newcoin.nHeight = 1;
                if (InsecureRandRange(16) == 0 && coin.IsSpent()) {
                    newcoin.out.scriptPubKey.assign(1 + (InsecureRand32() & 0x3F), OP_RETURN);
                    BOOST_CHECK(newcoin.out.scriptPubKey.IsUnspendable());
                    added_an_unspendable_entry = true;
                } else {
                    newcoin.out.scriptPubKey.assign(InsecureRand32() & 0x3F, 0); // Random sizes so we can test memory usage accounting
                    (coin.IsSpent() ? added_an_entry : updated_an_entry) = true;
                    coin = newcoin;
                }
                stack.back()->AddCoin(COutPoint(txid, 0), std::move(newcoin), !coin.IsSpent() || InsecureRandBool());
            } else {
                removed_an_entry = true;
                coin.Clear();
                stack.back()->SpendCoin(COutPoint(txid, 0));
            }
        }

        // One every 10 iterations, remove a random entry from the cache
        if (InsecureRandRange(10) == 0) {
            COutPoint out(txids[InsecureRandRange(txids.size())], 0);
            int cacheid = InsecureRandRange(stack.size());
            stack[cacheid]->Uncache(out);
            uncached_an_entry |= !stack[cacheid]->HaveCoinInCache(out);
        }

        // Once every 1000 iterations and at the end, verify the full cache.
        if (InsecureRandRange(1000) == 1 || i == NUM_SIMULATION_ITERATIONS - 1) {
            for (const auto& entry : result) {
                bool have = stack.back()->HaveCoin(entry.first);
                const Coin& coin = stack.back()->AccessCoin(entry.first);
                BOOST_CHECK(have == !coin.IsSpent());
                BOOST_CHECK(coin == entry.second);
                if (coin.IsSpent()) {
                    missed_an_entry = true;
                } else {
                    BOOST_CHECK(stack.back()->HaveCoinInCache(entry.first));
                    found_an_entry = true;
                }
            }
            for (const CCoinsViewCacheTest *test : stack) {
                test->SelfTest();
            }
        }

        if (InsecureRandRange(100) == 0) {
            // Every 100 iterations, flush an intermediate cache
            if (stack.size() > 1 && InsecureRandBool() == 0) {
                unsigned int flushIndex = InsecureRandRange(stack.size() - 1) == 0;
                stack[flushIndex]->Flush();
            }
        }

        if (InsecureRandRange(100) == 0) {
            // Every 100 iterations, change the cache stack.
            if (stack.size() > 0 && InsecureRandBool() == 0) {
                //Remove the top cache
                stack.back()->Flush();
                delete stack.back();
                stack.pop_back();
            }
            if (stack.size() == 0 || (stack.size() < 4 && InsecureRandBool())) {
                //Add a new cache
                CCoinsView* tip = &base;
                if (stack.size() > 0) {
                    tip = stack.back();
                } else {
                    removed_all_caches = true;
                }
                stack.push_back(new CCoinsViewCacheTest(tip));
                if (stack.size() == 4) {
                    reached_4_caches = true;
                }
            }
        }
    }

    // Clean up the stack.
    while (stack.size() > 0) {
        delete stack.back();
        stack.pop_back();
    }

    // Verify coverage.
    BOOST_CHECK(removed_all_caches);
    BOOST_CHECK(reached_4_caches);
    BOOST_CHECK(added_an_entry);
    BOOST_CHECK(added_an_unspendable_entry);
    BOOST_CHECK(removed_an_entry);
    BOOST_CHECK(updated_an_entry);
    BOOST_CHECK(found_an_entry);
    BOOST_CHECK(missed_an_entry);
    BOOST_CHECK(uncached_an_entry);
}

// Store of all necessary tx and undo data for next test
typedef std::map<COutPoint, std::tuple<CTransaction,CTxUndo,Coin>> UtxoData;
UtxoData utxoData;

UtxoData::iterator FindRandomFrom(const std::set<COutPoint>& utxoSet) {
    assert(utxoSet.size());
    auto utxoSetIt = utxoSet.lower_bound(COutPoint(GetRandHash(), 0));
    if (utxoSetIt == utxoSet.end()) {
        utxoSetIt = utxoSet.begin();
    }
    auto utxoDataIt = utxoData.find(*utxoSetIt);
    assert(utxoDataIt != utxoData.end());
    return utxoDataIt;
}

// This test is similar to the previous test
// except the emphasis is on testing the functionality of UpdateCoins
// random txs are created and UpdateCoins is used to update the cache stack
BOOST_AUTO_TEST_CASE(updatecoins_simulation_test)
{
    // A simple map to track what we expect the cache stack to represent.
    std::map<COutPoint, Coin> result;

    // The cache stack.
    CCoinsViewTest base; // A CCoinsViewTest at the bottom.
    std::vector<CCoinsViewCacheTest*> stack; // A stack of CCoinsViewCaches on top.
    stack.push_back(new CCoinsViewCacheTest(&base)); // Start with one cache.

    // Track the txids we've used in various sets
    std::set<COutPoint> coinbase_coins;
    std::set<COutPoint> disconnected_coins;
    std::set<COutPoint> utxoset;

    for (unsigned int i = 0; i < NUM_SIMULATION_ITERATIONS; i++) {
        uint32_t randiter = InsecureRand32();

        // 19/20 txs add a new transaction
        if (randiter % 20 < 19) {
            CMutableTransaction tx;
            tx.vin.resize(1);
            tx.vout.resize(1);
            tx.vout[0].nValue = i; //Keep txs unique unless intended to duplicate
            unsigned int height = InsecureRand32();
            Coin old_coin;

            // 2/20 times create a new coinbase
            if (randiter % 20 < 2 || coinbase_coins.size() < 10) {
                // PIVX: don't test for duplicate coinbases as those are not possible due to
                // BIP34 enforced since the beginning.
                assert(CTransaction(tx).IsCoinBase());
                coinbase_coins.insert(COutPoint(tx.GetHash(), 0));
            }

            // 17/20 times reconnect previous or add a regular tx
            else {
                COutPoint prevout;
                // 1/20 times reconnect a previously disconnected tx
                if (randiter % 20 == 2 && disconnected_coins.size()) {
                    auto utxod = FindRandomFrom(coinbase_coins);
                    tx = std::get<0>(utxod->second);
                    prevout = tx.vin[0].prevout;
                    // PIVX: no duplicates
                    BOOST_CHECK(!utxoset.count(prevout));
                    disconnected_coins.erase(utxod->first);
                    continue;
                }

                // 16/20 times create a regular tx
                else {
                    auto utxod = FindRandomFrom(utxoset);
                    prevout = utxod->first;

                    // Construct the tx to spend the coins of prevouthash
                    tx.vin[0].prevout = prevout;
                    assert(!CTransaction(tx).IsCoinBase());
                }
                // In this simple test coins only have two states, spent or unspent, save the unspent state to restore
                old_coin = result[prevout];

                // Update the expected result of prevouthash to know these coins are spent
                result[prevout].Clear();

                utxoset.erase(prevout);

            }
            // Update the expected result to know about the new output coins
            assert(tx.vout.size() == 1);
            const COutPoint outpoint(tx.GetHash(), 0);
            result[outpoint] = Coin(tx.vout[0], height, CTransaction(tx).IsCoinBase(), CTransaction(tx).IsCoinStake());

            // Call UpdateCoins on the top cache
            CTxUndo undo;
            UpdateCoins(tx, *(stack.back()), undo, height);

            // Update the utxo set for future spends
            utxoset.insert(outpoint);

            // Track this tx and undo info to use later
            utxoData.emplace(outpoint, std::make_tuple(tx,undo,old_coin));

        } else if (utxoset.size()) {
            //1/20 times undo a previous transaction
            auto utxod = FindRandomFrom(utxoset);

            CTransaction& tx = std::get<0>(utxod->second);
            CTxUndo& undo = std::get<1>(utxod->second);
            Coin& orig_coin = std::get<2>(utxod->second);

            // Update the expected result
            // Remove new outputs
            result[utxod->first].Clear();
            // If not coinbase restore prevout
            if (!tx.IsCoinBase()) {
                result[tx.vin[0].prevout] = orig_coin;
            }

            // Disconnect the tx from the current UTXO
            // See code in DisconnectBlock
            // remove outputs
            stack.back()->SpendCoin(utxod->first);

            // restore inputs
            if (!tx.IsCoinBase()) {
                const COutPoint &out = tx.vin[0].prevout;
                Coin coin = undo.vprevout[0];
                ApplyTxInUndo(std::move(coin), *(stack.back()), out);
            }
            // Store as a candidate for reconnection
            disconnected_coins.insert(utxod->first);

            // Update the utxoset
            utxoset.erase(utxod->first);
            if (!tx.IsCoinBase())
                utxoset.insert(tx.vin[0].prevout);
        }

        // Once every 1000 iterations and at the end, verify the full cache.
        if (InsecureRandRange(1000) == 1 || i == NUM_SIMULATION_ITERATIONS - 1) {
            for (const auto& entry : result) {
                bool have = stack.back()->HaveCoin(entry.first);
                const Coin& coin = stack.back()->AccessCoin(entry.first);
                BOOST_CHECK(have == !coin.IsSpent());
                BOOST_CHECK(coin == entry.second);
            }
        }

        // One every 10 iterations, remove a random entry from the cache
        if (utxoset.size() > 1 && InsecureRandRange(20) == 0) {
            stack[InsecureRandRange(stack.size())]->Uncache(FindRandomFrom(utxoset)->first);
        }
        if (disconnected_coins.size() > 1 && InsecureRandRange(20) == 0) {
            stack[InsecureRandRange(stack.size())]->Uncache(FindRandomFrom(disconnected_coins)->first);
        }

        if (InsecureRandRange(100) == 0) {
            // Every 100 iterations, change the cache stack.
            if (stack.size() > 0 && InsecureRandBool() == 0) {
                stack.back()->Flush();
                delete stack.back();
                stack.pop_back();
            }
            if (stack.size() == 0 || (stack.size() < 4 && InsecureRandBool())) {
                CCoinsView* tip = &base;
                if (stack.size() > 0) {
                    tip = stack.back();
                }
                stack.push_back(new CCoinsViewCacheTest(tip));
            }
        }
    }

    // Clean up the stack.
    while (stack.size() > 0) {
        delete stack.back();
        stack.pop_back();
    }
}

BOOST_AUTO_TEST_CASE(ccoins_serialization)
{
    // Good example
    CDataStream ss1(ParseHex("00835800816115944e077fe7c803cfa57f29b36bf87c1d35"), SER_DISK, CLIENT_VERSION);
    Coin cc1;
    ss1 >> cc1;
    BOOST_CHECK_EQUAL(cc1.out.nValue, 60000000000ULL);
    BOOST_CHECK_EQUAL(HexStr(cc1.out.scriptPubKey), HexStr(GetScriptForDestination(CKeyID(uint160(ParseHex("816115944e077fe7c803cfa57f29b36bf87c1d35"))))));

    // Good example
    CDataStream ss2(ParseHex("8dcb7ebbd123008c988f1a4a4de2161e0f50aac7f17e7f9555caa4"), SER_DISK, CLIENT_VERSION);
    Coin cc2;
    ss2 >> cc2;
    BOOST_CHECK_EQUAL(cc2.fCoinBase, true);
    BOOST_CHECK_EQUAL(cc2.nHeight, 59807);
    BOOST_CHECK_EQUAL(cc2.out.nValue, 110397);
    BOOST_CHECK_EQUAL(HexStr(cc2.out.scriptPubKey), HexStr(GetScriptForDestination(CKeyID(uint160(ParseHex("8c988f1a4a4de2161e0f50aac7f17e7f9555caa4"))))));

    // PIVX: Example with fCoinStake
    CDataStream ss2b(ParseHex("97b401808b63008c988f1a4a4de2161e0f50aac7f17e7f9555caa4"), SER_DISK, CLIENT_VERSION);
    Coin cc2b;
    ss2b >> cc2b;
    BOOST_CHECK_EQUAL(cc2b.fCoinBase, false);
    BOOST_CHECK_EQUAL(cc2b.fCoinStake, true);
    BOOST_CHECK_EQUAL(cc2b.nHeight, 100000);
    BOOST_CHECK_EQUAL(cc2b.out.nValue, 2002 * COIN);
    BOOST_CHECK_EQUAL(HexStr(cc2b.out.scriptPubKey), HexStr(GetScriptForDestination(CKeyID(uint160(ParseHex("8c988f1a4a4de2161e0f50aac7f17e7f9555caa4"))))));

    // Smallest possible example
    CDataStream ss3(ParseHex("000006"), SER_DISK, CLIENT_VERSION);
    Coin cc3;
    ss3 >> cc3;
    BOOST_CHECK_EQUAL(cc3.fCoinBase, false);
    BOOST_CHECK_EQUAL(cc3.nHeight, 0);
    BOOST_CHECK_EQUAL(cc3.out.nValue, 0);
    BOOST_CHECK_EQUAL(cc3.out.scriptPubKey.size(), 0);

    // scriptPubKey that ends beyond the end of the stream
    CDataStream ss4(ParseHex("000007"), SER_DISK, CLIENT_VERSION);
    try {
        Coin cc4;
        ss4 >> cc4;
        BOOST_CHECK_MESSAGE(false, "We should have thrown");
    } catch (const std::ios_base::failure& e) {
    }

    // Very large scriptPubKey (3*10^9 bytes) past the end of the stream
    CDataStream tmp(SER_DISK, CLIENT_VERSION);
    uint64_t x = 3000000000ULL;
    tmp << VARINT(x);
    BOOST_CHECK_EQUAL(HexStr(tmp), "8a95c0bb00");
    CDataStream ss5(ParseHex("00008a95c0bb00"), SER_DISK, CLIENT_VERSION);
    try {
        Coin cc5;
        ss5 >> cc5;
        BOOST_CHECK_MESSAGE(false, "We should have thrown");
    } catch (const std::ios_base::failure& e) {
    }
}

const static COutPoint OUTPOINT;
const static CAmount PRUNED = -1;
const static CAmount ABSENT = -2;
const static CAmount FAIL = -3;
const static CAmount VALUE1 = 100;
const static CAmount VALUE2 = 200;
const static CAmount VALUE3 = 300;
const static char DIRTY = CCoinsCacheEntry::DIRTY;
const static char FRESH = CCoinsCacheEntry::FRESH;
const static char NO_ENTRY = -1;

const static auto FLAGS = {char(0), FRESH, DIRTY, char(DIRTY | FRESH)};
const static auto CLEAN_FLAGS = {char(0), FRESH};
const static auto ABSENT_FLAGS = {NO_ENTRY};

void SetCoinsValue(CAmount value, Coin& coin)
{
    assert(value != ABSENT);
    coin.Clear();
    assert(coin.IsSpent());
    if (value != PRUNED) {
        coin.out.nValue = value;
        coin.nHeight = 1;
        assert(!coin.IsSpent());
    }
}

size_t InsertCoinsMapEntry(CCoinsMap& map, CAmount value, char flags)
{
    if (value == ABSENT) {
        assert(flags == NO_ENTRY);
        return 0;
    }
    assert(flags != NO_ENTRY);
    CCoinsCacheEntry entry;
    entry.flags = flags;
    SetCoinsValue(value, entry.coin);
    auto inserted = map.emplace(OUTPOINT, std::move(entry));
    assert(inserted.second);
    return inserted.first->second.coin.DynamicMemoryUsage();
}

void GetCoinsMapEntry(const CCoinsMap& map, CAmount& value, char& flags)
{
    auto it = map.find(OUTPOINT);
    if (it == map.end()) {
        value = ABSENT;
        flags = NO_ENTRY;
    } else {
        if (it->second.coin.IsSpent()) {
            value = PRUNED;
        } else {
            value = it->second.coin.out.nValue;
        }
        flags = it->second.flags;
        assert(flags != NO_ENTRY);
    }
}

void WriteCoinsViewEntry(CCoinsView& view, CAmount value, char flags)
{
    CCoinsMap map;
    InsertCoinsMapEntry(map, value, flags);
    ShieldedCache sapling;
    PoolCache pool;
    view.BatchWrite(map, {}, sapling, pool);
}

class SingleEntryCacheTest
{
public:
    SingleEntryCacheTest(CAmount base_value, CAmount cache_value, char cache_flags)
    {
        WriteCoinsViewEntry(base, base_value, base_value == ABSENT ? NO_ENTRY : DIRTY);
        cache.usage() += InsertCoinsMapEntry(cache.map(), cache_value, cache_flags);
    }

    CCoinsView root;
    CCoinsViewCacheTest base{&root};
    CCoinsViewCacheTest cache{&base};
};

void CheckAccessCoin(CAmount base_value, CAmount cache_value, CAmount expected_value, char cache_flags, char expected_flags)
{
    SingleEntryCacheTest test(base_value, cache_value, cache_flags);
    test.cache.AccessCoin(OUTPOINT);
    test.cache.SelfTest();

    CAmount result_value;
    char result_flags;
    GetCoinsMapEntry(test.cache.map(), result_value, result_flags);
    BOOST_CHECK_EQUAL(result_value, expected_value);
    BOOST_CHECK_EQUAL(result_flags, expected_flags);
}

BOOST_AUTO_TEST_CASE(ccoins_access)
{
    /* Check AccessCoin behavior, requesting a coin from a cache view layered on
     * top of a base view, and checking the resulting entry in the cache after
     * the access.
     *
     *               Base    Cache   Result  Cache        Result
     *               Value   Value   Value   Flags        Flags
     */
    CheckAccessCoin(ABSENT, ABSENT, ABSENT, NO_ENTRY   , NO_ENTRY   );
    CheckAccessCoin(ABSENT, PRUNED, PRUNED, 0          , 0          );
    CheckAccessCoin(ABSENT, PRUNED, PRUNED, FRESH      , FRESH      );
    CheckAccessCoin(ABSENT, PRUNED, PRUNED, DIRTY      , DIRTY      );
    CheckAccessCoin(ABSENT, PRUNED, PRUNED, DIRTY|FRESH, DIRTY|FRESH);
    CheckAccessCoin(ABSENT, VALUE2, VALUE2, 0          , 0          );
    CheckAccessCoin(ABSENT, VALUE2, VALUE2, FRESH      , FRESH      );
    CheckAccessCoin(ABSENT, VALUE2, VALUE2, DIRTY      , DIRTY      );
    CheckAccessCoin(ABSENT, VALUE2, VALUE2, DIRTY|FRESH, DIRTY|FRESH);
    CheckAccessCoin(PRUNED, ABSENT, PRUNED, NO_ENTRY   , FRESH      );
    CheckAccessCoin(PRUNED, PRUNED, PRUNED, 0          , 0          );
    CheckAccessCoin(PRUNED, PRUNED, PRUNED, FRESH      , FRESH      );
    CheckAccessCoin(PRUNED, PRUNED, PRUNED, DIRTY      , DIRTY      );
    CheckAccessCoin(PRUNED, PRUNED, PRUNED, DIRTY|FRESH, DIRTY|FRESH);
    CheckAccessCoin(PRUNED, VALUE2, VALUE2, 0          , 0          );
    CheckAccessCoin(PRUNED, VALUE2, VALUE2, FRESH      , FRESH      );
    CheckAccessCoin(PRUNED, VALUE2, VALUE2, DIRTY      , DIRTY      );
    CheckAccessCoin(PRUNED, VALUE2, VALUE2, DIRTY|FRESH, DIRTY|FRESH);
    CheckAccessCoin(VALUE1, ABSENT, VALUE1, NO_ENTRY   , 0          );
    CheckAccessCoin(VALUE1, PRUNED, PRUNED, 0          , 0          );
    CheckAccessCoin(VALUE1, PRUNED, PRUNED, FRESH      , FRESH      );
    CheckAccessCoin(VALUE1, PRUNED, PRUNED, DIRTY      , DIRTY      );
    CheckAccessCoin(VALUE1, PRUNED, PRUNED, DIRTY|FRESH, DIRTY|FRESH);
    CheckAccessCoin(VALUE1, VALUE2, VALUE2, 0          , 0          );
    CheckAccessCoin(VALUE1, VALUE2, VALUE2, FRESH      , FRESH      );
    CheckAccessCoin(VALUE1, VALUE2, VALUE2, DIRTY      , DIRTY      );
    CheckAccessCoin(VALUE1, VALUE2, VALUE2, DIRTY|FRESH, DIRTY|FRESH);
}

void CheckSpendCoins(CAmount base_value, CAmount cache_value, CAmount expected_value, char cache_flags, char expected_flags)
{
    SingleEntryCacheTest test(base_value, cache_value, cache_flags);
    test.cache.SpendCoin(OUTPOINT);
    test.cache.SelfTest();

    CAmount result_value;
    char result_flags;
    GetCoinsMapEntry(test.cache.map(), result_value, result_flags);
    BOOST_CHECK_EQUAL(result_value, expected_value);
    BOOST_CHECK_EQUAL(result_flags, expected_flags);
};

BOOST_AUTO_TEST_CASE(ccoins_spend)
{
    /* Check SpendCoin behavior, requesting a coin from a cache view layered on
     * top of a base view, spending, and then checking
     * the resulting entry in the cache after the modification.
     *
     *               Base    Cache   Result  Cache        Result
     *               Value   Value   Value   Flags        Flags
     */
    CheckSpendCoins(ABSENT, ABSENT, ABSENT, NO_ENTRY   , NO_ENTRY   );
    CheckSpendCoins(ABSENT, PRUNED, PRUNED, 0          , DIRTY      );
    CheckSpendCoins(ABSENT, PRUNED, ABSENT, FRESH      , NO_ENTRY   );
    CheckSpendCoins(ABSENT, PRUNED, PRUNED, DIRTY      , DIRTY      );
    CheckSpendCoins(ABSENT, PRUNED, ABSENT, DIRTY|FRESH, NO_ENTRY   );
    CheckSpendCoins(ABSENT, VALUE2, PRUNED, 0          , DIRTY      );
    CheckSpendCoins(ABSENT, VALUE2, ABSENT, FRESH      , NO_ENTRY   );
    CheckSpendCoins(ABSENT, VALUE2, PRUNED, DIRTY      , DIRTY      );
    CheckSpendCoins(ABSENT, VALUE2, ABSENT, DIRTY|FRESH, NO_ENTRY   );
    CheckSpendCoins(PRUNED, ABSENT, ABSENT, NO_ENTRY   , NO_ENTRY   );
    CheckSpendCoins(PRUNED, PRUNED, PRUNED, 0          , DIRTY      );
    CheckSpendCoins(PRUNED, PRUNED, ABSENT, FRESH      , NO_ENTRY   );
    CheckSpendCoins(PRUNED, PRUNED, PRUNED, DIRTY      , DIRTY      );
    CheckSpendCoins(PRUNED, PRUNED, ABSENT, DIRTY|FRESH, NO_ENTRY   );
    CheckSpendCoins(PRUNED, VALUE2, PRUNED, 0          , DIRTY      );
    CheckSpendCoins(PRUNED, VALUE2, ABSENT, FRESH      , NO_ENTRY   );
    CheckSpendCoins(PRUNED, VALUE2, PRUNED, DIRTY      , DIRTY      );
    CheckSpendCoins(PRUNED, VALUE2, ABSENT, DIRTY|FRESH, NO_ENTRY   );
    CheckSpendCoins(VALUE1, ABSENT, PRUNED, NO_ENTRY   , DIRTY      );
    CheckSpendCoins(VALUE1, PRUNED, PRUNED, 0          , DIRTY      );
    CheckSpendCoins(VALUE1, PRUNED, ABSENT, FRESH      , NO_ENTRY   );
    CheckSpendCoins(VALUE1, PRUNED, PRUNED, DIRTY      , DIRTY      );
    CheckSpendCoins(VALUE1, PRUNED, ABSENT, DIRTY|FRESH, NO_ENTRY   );
    CheckSpendCoins(VALUE1, VALUE2, PRUNED, 0          , DIRTY      );
    CheckSpendCoins(VALUE1, VALUE2, ABSENT, FRESH      , NO_ENTRY   );
    CheckSpendCoins(VALUE1, VALUE2, PRUNED, DIRTY      , DIRTY      );
    CheckSpendCoins(VALUE1, VALUE2, ABSENT, DIRTY|FRESH, NO_ENTRY   );
}

void CheckAddCoinBase(CAmount base_value, CAmount cache_value, CAmount modify_value, CAmount expected_value, char cache_flags, char expected_flags)
{
    SingleEntryCacheTest test(base_value, cache_value, cache_flags);

    CAmount result_value;
    char result_flags;
    try {
        CTxOut output;
        output.nValue = modify_value;
        test.cache.AddCoin(OUTPOINT, Coin(std::move(output), 1, false, false), false);
        test.cache.SelfTest();
        GetCoinsMapEntry(test.cache.map(), result_value, result_flags);
    } catch (std::logic_error& e) {
        result_value = FAIL;
        result_flags = NO_ENTRY;
    }

    BOOST_CHECK_EQUAL(result_value, expected_value);
    BOOST_CHECK_EQUAL(result_flags, expected_flags);
}

// Simple wrapper for CheckAddCoinBase function above that loops through
// different possible base_values, making sure each one gives the same results.
// This wrapper lets the coins_add test below be shorter and less repetitive,
// while still verifying that the CoinsViewCache::ModifyNewCoins implementation
// ignores base values.
template <typename... Args>
void CheckAddCoin(Args&&... args)
{
    for (CAmount base_value : {ABSENT, PRUNED, VALUE1})
        CheckAddCoinBase(base_value, std::forward<Args>(args)...);
}

BOOST_AUTO_TEST_CASE(ccoins_add)
{
    /* Check ModifyNewCoin behavior, requesting a new coin from a cache view,
     * writing a modification to the coin, and then checking the resulting
     * entry in the cache after the modification. Verify behavior with the
     * with the ModifyNewCoin coinbase argument set to false, and to true.
     *
     * PIVX: Remove Coinbase argument (ref: https://github.com/PIVX-Project/PIVX/pull/1775)
     *
     *           Cache   Write   Result  Cache        Result
     *           Value   Value   Value   Flags        Flags
     */
    CheckAddCoin(ABSENT, VALUE3, VALUE3, NO_ENTRY   , DIRTY|FRESH );
    CheckAddCoin(PRUNED, VALUE3, VALUE3, 0          , DIRTY|FRESH );
    CheckAddCoin(PRUNED, VALUE3, VALUE3, FRESH      , DIRTY|FRESH );
    CheckAddCoin(PRUNED, VALUE3, VALUE3, DIRTY      , DIRTY       );
    CheckAddCoin(PRUNED, VALUE3, VALUE3, DIRTY|FRESH, DIRTY|FRESH );
    CheckAddCoin(VALUE2, VALUE3, FAIL,   0          , NO_ENTRY    );
    CheckAddCoin(VALUE2, VALUE3, FAIL,   FRESH      , NO_ENTRY    );
    CheckAddCoin(VALUE2, VALUE3, FAIL,   DIRTY      , NO_ENTRY    );
    CheckAddCoin(VALUE2, VALUE3, FAIL,   DIRTY|FRESH, NO_ENTRY    );
}

void CheckWriteCoins(CAmount parent_value, CAmount child_value, CAmount expected_value, char parent_flags, char child_flags, char expected_flags)
{
    SingleEntryCacheTest test(ABSENT, parent_value, parent_flags);

    CAmount result_value;
    char result_flags;
    try {
        WriteCoinsViewEntry(test.cache, child_value, child_flags);
        test.cache.SelfTest();
        GetCoinsMapEntry(test.cache.map(), result_value, result_flags);
    } catch (std::logic_error& e) {
        result_value = FAIL;
        result_flags = NO_ENTRY;
    }

    BOOST_CHECK_EQUAL(result_value, expected_value);
    BOOST_CHECK_EQUAL(result_flags, expected_flags);
}

BOOST_AUTO_TEST_CASE(ccoins_write)
{
    /* Check BatchWrite behavior, flushing one entry from a child cache to a
     * parent cache, and checking the resulting entry in the parent cache
     * after the write.
     *
     *              Parent  Child   Result  Parent       Child        Result
     *              Value   Value   Value   Flags        Flags        Flags
     */
    CheckWriteCoins(ABSENT, ABSENT, ABSENT, NO_ENTRY   , NO_ENTRY   , NO_ENTRY   );
    CheckWriteCoins(ABSENT, PRUNED, PRUNED, NO_ENTRY   , DIRTY      , DIRTY      );
    CheckWriteCoins(ABSENT, PRUNED, ABSENT, NO_ENTRY   , DIRTY|FRESH, NO_ENTRY   );
    CheckWriteCoins(ABSENT, VALUE2, VALUE2, NO_ENTRY   , DIRTY      , DIRTY      );
    CheckWriteCoins(ABSENT, VALUE2, VALUE2, NO_ENTRY   , DIRTY|FRESH, DIRTY|FRESH);
    CheckWriteCoins(PRUNED, ABSENT, PRUNED, 0          , NO_ENTRY   , 0          );
    CheckWriteCoins(PRUNED, ABSENT, PRUNED, FRESH      , NO_ENTRY   , FRESH      );
    CheckWriteCoins(PRUNED, ABSENT, PRUNED, DIRTY      , NO_ENTRY   , DIRTY      );
    CheckWriteCoins(PRUNED, ABSENT, PRUNED, DIRTY|FRESH, NO_ENTRY   , DIRTY|FRESH);
    CheckWriteCoins(PRUNED, PRUNED, PRUNED, 0          , DIRTY      , DIRTY      );
    CheckWriteCoins(PRUNED, PRUNED, PRUNED, 0          , DIRTY|FRESH, DIRTY      );
    CheckWriteCoins(PRUNED, PRUNED, ABSENT, FRESH      , DIRTY      , NO_ENTRY   );
    CheckWriteCoins(PRUNED, PRUNED, ABSENT, FRESH      , DIRTY|FRESH, NO_ENTRY   );
    CheckWriteCoins(PRUNED, PRUNED, PRUNED, DIRTY      , DIRTY      , DIRTY      );
    CheckWriteCoins(PRUNED, PRUNED, PRUNED, DIRTY      , DIRTY|FRESH, DIRTY      );
    CheckWriteCoins(PRUNED, PRUNED, ABSENT, DIRTY|FRESH, DIRTY      , NO_ENTRY   );
    CheckWriteCoins(PRUNED, PRUNED, ABSENT, DIRTY|FRESH, DIRTY|FRESH, NO_ENTRY   );
    CheckWriteCoins(PRUNED, VALUE2, VALUE2, 0          , DIRTY      , DIRTY      );
    CheckWriteCoins(PRUNED, VALUE2, VALUE2, 0          , DIRTY|FRESH, DIRTY      );
    CheckWriteCoins(PRUNED, VALUE2, VALUE2, FRESH      , DIRTY      , DIRTY|FRESH);
    CheckWriteCoins(PRUNED, VALUE2, VALUE2, FRESH      , DIRTY|FRESH, DIRTY|FRESH);
    CheckWriteCoins(PRUNED, VALUE2, VALUE2, DIRTY      , DIRTY      , DIRTY      );
    CheckWriteCoins(PRUNED, VALUE2, VALUE2, DIRTY      , DIRTY|FRESH, DIRTY      );
    CheckWriteCoins(PRUNED, VALUE2, VALUE2, DIRTY|FRESH, DIRTY      , DIRTY|FRESH);
    CheckWriteCoins(PRUNED, VALUE2, VALUE2, DIRTY|FRESH, DIRTY|FRESH, DIRTY|FRESH);
    CheckWriteCoins(VALUE1, ABSENT, VALUE1, 0          , NO_ENTRY   , 0          );
    CheckWriteCoins(VALUE1, ABSENT, VALUE1, FRESH      , NO_ENTRY   , FRESH      );
    CheckWriteCoins(VALUE1, ABSENT, VALUE1, DIRTY      , NO_ENTRY   , DIRTY      );
    CheckWriteCoins(VALUE1, ABSENT, VALUE1, DIRTY|FRESH, NO_ENTRY   , DIRTY|FRESH);
    CheckWriteCoins(VALUE1, PRUNED, PRUNED, 0          , DIRTY      , DIRTY      );
    CheckWriteCoins(VALUE1, PRUNED, FAIL  , 0          , DIRTY|FRESH, NO_ENTRY   );
    CheckWriteCoins(VALUE1, PRUNED, ABSENT, FRESH      , DIRTY      , NO_ENTRY   );
    CheckWriteCoins(VALUE1, PRUNED, FAIL  , FRESH      , DIRTY|FRESH, NO_ENTRY   );
    CheckWriteCoins(VALUE1, PRUNED, PRUNED, DIRTY      , DIRTY      , DIRTY      );
    CheckWriteCoins(VALUE1, PRUNED, FAIL  , DIRTY      , DIRTY|FRESH, NO_ENTRY   );
    CheckWriteCoins(VALUE1, PRUNED, ABSENT, DIRTY|FRESH, DIRTY      , NO_ENTRY   );
    CheckWriteCoins(VALUE1, PRUNED, FAIL  , DIRTY|FRESH, DIRTY|FRESH, NO_ENTRY   );
    CheckWriteCoins(VALUE1, VALUE2, VALUE2, 0          , DIRTY      , DIRTY      );
    CheckWriteCoins(VALUE1, VALUE2, FAIL  , 0          , DIRTY|FRESH, NO_ENTRY   );
    CheckWriteCoins(VALUE1, VALUE2, VALUE2, FRESH      , DIRTY      , DIRTY|FRESH);
    CheckWriteCoins(VALUE1, VALUE2, FAIL  , FRESH      , DIRTY|FRESH, NO_ENTRY   );
    CheckWriteCoins(VALUE1, VALUE2, VALUE2, DIRTY      , DIRTY      , DIRTY      );
    CheckWriteCoins(VALUE1, VALUE2, FAIL  , DIRTY      , DIRTY|FRESH, NO_ENTRY   );
    CheckWriteCoins(VALUE1, VALUE2, VALUE2, DIRTY|FRESH, DIRTY      , DIRTY|FRESH);
    CheckWriteCoins(VALUE1, VALUE2, FAIL  , DIRTY|FRESH, DIRTY|FRESH, NO_ENTRY   );

    // The checks above omit cases where the child flags are not DIRTY, since
    // they would be too repetitive (the parent cache is never updated in these
    // cases). The loop below covers these cases and makes sure the parent cache
    // is always left unchanged.
    for (CAmount parent_value : {ABSENT, PRUNED, VALUE1})
        for (CAmount child_value : {ABSENT, PRUNED, VALUE2})
            for (char parent_flags : parent_value == ABSENT ? ABSENT_FLAGS : FLAGS)
                for (char child_flags : child_value == ABSENT ? ABSENT_FLAGS : CLEAN_FLAGS)
                    CheckWriteCoins(parent_value, child_value, parent_value, parent_flags, child_flags, parent_flags);
}

namespace {

typedef std::map<std::string, std::string> Rows;

class RowsDB : public CCoinsViewDB
{
public:
    RowsDB() : CCoinsViewDB(1 << 20) {} // on disk, so that it can be opened again

    //! Every row that is not a coin, as raw bytes.
    Rows ReadRows()
    {
        Rows rows;
        std::unique_ptr<CDBIterator> it(db.NewIterator());
        for (it->SeekToFirst(); it->Valid(); it->Next()) {
            CDataStream key = it->GetKey();
            StoredValue value;
            BOOST_REQUIRE(it->GetValue(value));
            const std::string strKey(key.begin(), key.end());
            if (strKey[0] != 'C') rows[strKey] = std::string(value.bytes.begin(), value.bytes.end());
        }
        return rows;
    }
};

class OpenCache : public CCoinsViewCache
{
public:
    explicit OpenCache(CCoinsView* base) : CCoinsViewCache(base) {}
    using CCoinsViewCache::AbstractPushAnchor;
    using CCoinsViewCache::saplingCache;
};

struct TestBlock
{
    uint256 id;
    SaplingMerkleTree tree;
    uint256 root;
    std::vector<uint256> marks;
};

std::string Bytes(const uint256& hash) { return std::string(hash.begin(), hash.end()); }

CTransaction Spend(const uint256& anchor, const std::vector<uint256>& marks)
{
    CMutableTransaction tx;
    tx.nVersion = CTransaction::SAPLING;
    for (const uint256& mark : marks) {
        SpendDescription spend;
        spend.anchor = anchor;
        spend.nullifier = mark;
        tx.sapData->vShieldedSpend.push_back(spend);
    }
    return CTransaction(tx);
}

//! The rows that a chain must leave behind, written down without the cache or the database code.
Rows ExpectedRows(const std::vector<TestBlock>& chain)
{
    Rows rows;
    for (const TestBlock& block : chain) {
        if (block.root != SaplingMerkleTree::empty_root()) {
            CDataStream ss(SER_DISK, CLIENT_VERSION);
            ss << block.tree;
            rows["Z" + Bytes(block.root)] = std::string(ss.begin(), ss.end());
        }
        for (const uint256& mark : block.marks) rows["S" + Bytes(mark)] = std::string(1, '\x01');
    }
    rows["z"] = Bytes(chain.back().root);
    rows["B"] = Bytes(chain.back().id);
    return rows;
}

} // namespace

// Connect and disconnect random blocks through two caches, with partial batches and
// with a database that is closed and opened again. A plain list of blocks is the judge.
BOOST_AUTO_TEST_CASE(shielded_cache_follows_the_chain)
{
    SetDataDir("coins_shielded");
    ClearDatadirCache();
    gArgs.ForceSetArg("-dbbatchsize", "1"); // each coin is a partial write

    std::unique_ptr<RowsDB> db(new RowsDB());
    std::unique_ptr<CCoinsViewCache> tip(new CCoinsViewCache(db.get()));

    std::vector<TestBlock> chain(1);
    chain[0].id = InsecureRand256();
    chain[0].root = SaplingMerkleTree::empty_root();
    std::vector<TestBlock> undone;
    std::vector<uint256> seenRoots{chain[0].root};
    std::vector<uint256> seenMarks{InsecureRand256()};
    int nRestarts = 0, nBack = 0, nAgain = 0;

    for (int i = 0; i < 400; i++) {
        CCoinsViewCache view(tip.get());
        if (chain.size() > 1 && InsecureRandRange(5) < 2) {
            // Disconnect.
            const TestBlock block = chain.back();
            chain.pop_back();
            view.SpendCoin(COutPoint(block.id, 0));
            view.SetNullifiers(Spend(chain.back().root, block.marks), false);
            view.PopAnchor(chain.back().root);
            view.SetBestBlock(chain.back().id);
            undone.push_back(block);
            nBack++;
        } else {
            // Connect: the block that was just taken back, or a new one.
            TestBlock block;
            if (!undone.empty() && InsecureRandBool()) {
                block = undone.back();
                undone.pop_back();
                nAgain++;
            } else {
                undone.clear();
                block.id = InsecureRand256();
                block.tree = chain.back().tree;
                for (int n = InsecureRandRange(3); n > 0; n--) block.tree.append(InsecureRand256());
                block.root = block.tree.root();
                seenRoots.push_back(block.root);
                // A mark that a disconnect set free may be used again, by another block.
                const uint256 old = seenMarks[InsecureRandRange(seenMarks.size())];
                if (view.HaveShieldedRequirements(Spend(chain.back().root, {old}))) block.marks.push_back(old);
                if (InsecureRandBool()) {
                    block.marks.push_back(InsecureRand256());
                    seenMarks.push_back(block.marks.back());
                }
            }
            const CTransaction tx = Spend(chain.back().root, block.marks);
            BOOST_REQUIRE(view.HaveShieldedRequirements(tx));
            view.SetNullifiers(tx, true);
            BOOST_REQUIRE(block.marks.empty() || !view.HaveShieldedRequirements(tx));
            view.AddCoin(COutPoint(block.id, 0), Coin(CTxOut(1, CScript() << OP_TRUE), chain.size(), false, false), false);
            view.PushAnchor(block.tree);
            view.SetBestBlock(block.id);
            chain.push_back(block);
        }
        // Sometimes work is thrown away, as for a block that turns out to be bad.
        if (InsecureRandRange(8) == 0) {
            CCoinsViewCache bad(&view);
            SaplingMerkleTree tree = chain.back().tree;
            tree.append(InsecureRand256());
            bad.PushAnchor(tree);
            const uint256 mark = InsecureRand256();
            bad.SetNullifiers(Spend(chain.back().root, {mark}), true);
            seenRoots.push_back(tree.root());
            seenMarks.push_back(mark);
        }
        BOOST_REQUIRE(view.Flush());

        if (InsecureRandRange(6) == 0) {
            BOOST_REQUIRE(tip->Flush());
            BOOST_REQUIRE(db->ReadRows() == ExpectedRows(chain));
            if (InsecureRandBool()) {
                tip.reset();
                db.reset();
                db.reset(new RowsDB());
                tip.reset(new CCoinsViewCache(db.get()));
                BOOST_REQUIRE(db->ReadRows() == ExpectedRows(chain));
                nRestarts++;
            }
        }

        std::set<uint256> roots{SaplingMerkleTree::empty_root()}, marks;
        for (const TestBlock& block : chain) {
            roots.insert(block.root);
            marks.insert(block.marks.begin(), block.marks.end());
        }
        BOOST_REQUIRE(tip->GetBestAnchor() == chain.back().root);
        BOOST_REQUIRE(tip->GetBestBlock() == chain.back().id);
        for (int n = 0; n < 10; n++) {
            const uint256& root = seenRoots[InsecureRandRange(seenRoots.size())];
            const uint256& mark = seenMarks[InsecureRandRange(seenMarks.size())];
            SaplingMerkleTree tree;
            BOOST_REQUIRE_EQUAL(tip->GetSaplingAnchorAt(root, tree), roots.count(root) == 1);
            if (roots.count(root)) BOOST_REQUIRE(tree.root() == root);
            BOOST_REQUIRE_EQUAL(tip->GetNullifier(mark), marks.count(mark) == 1);
            BOOST_REQUIRE_EQUAL(tip->HaveShieldedRequirements(Spend(root, {mark})), roots.count(root) && !marks.count(mark));
            BOOST_REQUIRE(!tip->HaveShieldedRequirements(Spend(InsecureRand256(), {mark})));
        }
        if (!undone.empty()) BOOST_REQUIRE(!tip->HaveCoin(COutPoint(undone.back().id, 0)));
        if (chain.size() > 1) BOOST_REQUIRE(tip->HaveCoin(COutPoint(chain.back().id, 0)));
    }
    // The random way must have met the cases that matter.
    BOOST_CHECK(nRestarts > 0);
    BOOST_CHECK(nBack > 0);
    BOOST_CHECK(nAgain > 0);

    tip.reset();
    db.reset();
    gArgs.ForceSetArg("-dbbatchsize", std::to_string(nDefaultDbBatchSize));
}

// A root of another pool must never become a root of Sapling, in no cache and in no database.
BOOST_AUTO_TEST_CASE(shielded_cache_pools_stay_apart)
{
    SetDataDir("coins_apart");
    ClearDatadirCache();
    CCoinsViewDB db(1 << 20, true);
    OpenCache cache(&db);
    SaplingMerkleTree sapling, foreign;
    sapling.append(InsecureRand256());
    foreign.append(InsecureRand256());
    cache.PushAnchor(sapling);

    const auto push = [&](const SaplingMerkleTree& tree, ShieldedCache& pool) {
        const uint256 current = pool.hashBestAnchor;
        cache.AbstractPushAnchor<SaplingMerkleTree, CAnchorsSaplingMap, CAnchorsSaplingMap::iterator, CAnchorsSaplingCacheEntry>(
                tree, current, pool.mapAnchors, pool.hashBestAnchor);
    };
    ShieldedCache other;
    push(foreign, other);
    push(foreign, other); // the same root again changes nothing
    BOOST_CHECK(other.hashBestAnchor == foreign.root());
    BOOST_CHECK_EQUAL(other.mapAnchors.size(), 1U);
    BOOST_CHECK(other.mapNullifiers.empty());

    const auto check = [&](const CCoinsViewCache& view) {
        SaplingMerkleTree tree;
        BOOST_CHECK(view.GetBestAnchor() == sapling.root());
        BOOST_CHECK(view.GetSaplingAnchorAt(sapling.root(), tree));
        BOOST_CHECK(!view.GetSaplingAnchorAt(foreign.root(), tree));
        BOOST_CHECK(!view.HaveShieldedRequirements(Spend(foreign.root(), {InsecureRand256()})));
    };
    BOOST_CHECK_EQUAL(cache.saplingCache.mapAnchors.size(), 1U);
    check(cache);
    cache.SetBestBlock(InsecureRand256());
    BOOST_REQUIRE(cache.Flush());
    check(cache);
    check(CCoinsViewCache(&db));
}

BOOST_AUTO_TEST_SUITE_END()
