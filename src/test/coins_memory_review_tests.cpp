// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "clientversion.h"
#include "coins.h"
#include "memusage.h"
#include "streams.h"
#include "txdb.h"
#include "undo.h"
#include "util/system.h"
#include "utilstrencodings.h"

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <boost/test/unit_test.hpp>

namespace {
using Bytes = std::vector<unsigned char>;

//! Height 101999 and 600 coins to a key hash. The last two bits of the first part are the marks.
const std::string OUTPUT_HEX = "835800816115944e077fe7c803cfa57f29b36bf87c1d35";
const uint32_t RECORD_HEIGHT = 101999;
const CAmount RECORD_VALUE = 600 * COIN;

std::string CodeHex(int marks)
{
    static const char* const codes[] = {"97f23c", "97f23d", "97f23e", "97f23f"};
    return codes[marks];
}

struct RawValue {
    Bytes bytes;
    template <typename Stream>
    void Serialize(Stream& s) const
    {
        for (const unsigned char c : bytes) s << c;
    }
    template <typename Stream>
    void Unserialize(Stream& s) { bytes.assign(s.begin(), s.end()); }
};

//! Reads and writes the records of coins as plain bytes, without the class Coin.
class RawCoinsDB : public CCoinsViewDB
{
    static std::pair<char, std::pair<uint256, unsigned char>> Key(const COutPoint& out)
    {
        BOOST_REQUIRE(out.n < 128);
        return {'C', {out.hash, (unsigned char)out.n}};
    }

public:
    RawCoinsDB() : CCoinsViewDB(1 << 20, false) {}
    void WriteRaw(const COutPoint& out, const Bytes& bytes) { BOOST_REQUIRE(db.Write(Key(out), RawValue{bytes})); }
    std::string ReadRaw(const COutPoint& out) const
    {
        RawValue value;
        return db.Read(Key(out), value) ? HexStr(value.bytes) : "none";
    }
};

class OpenCoinsCache : public CCoinsViewCache
{
public:
    explicit OpenCoinsCache(CCoinsView* base) : CCoinsViewCache(base) {}

    //! The bytes that the program counts for the entries, without the table.
    size_t EntryUsage() const
    {
        return memusage::DynamicUsage(cacheCoins) - memusage::MallocUsage(sizeof(void*) * cacheCoins.bucket_count());
    }
    size_t ScriptUsage() const { return cachedCoinsUsage; }
    size_t CountScriptUsage() const
    {
        size_t total = 0;
        for (const auto& item : cacheCoins) total += item.second.coin.DynamicMemoryUsage();
        return total;
    }
    //! Every entry must be found again after the table has grown or lost entries.
    bool FindsAll() const
    {
        size_t seen = 0;
        for (auto it = cacheCoins.begin(); it != cacheCoins.end(); ++it, ++seen) {
            if (cacheCoins.find(it->first) != it) return false;
        }
        return seen == cacheCoins.size();
    }
};

size_t g_largest_single = 0;

//! Remembers the largest request for one object: the entry of a map.
template <typename T>
struct LargestAllocator {
    using value_type = T;
    LargestAllocator() = default;
    template <typename U>
    LargestAllocator(const LargestAllocator<U>&) {}
    T* allocate(size_t count)
    {
        if (count == 1) g_largest_single = std::max(g_largest_single, sizeof(T));
        return std::allocator<T>{}.allocate(count);
    }
    void deallocate(T* ptr, size_t count) { std::allocator<T>{}.deallocate(ptr, count); }
    template <typename U>
    bool operator==(const LargestAllocator<U>&) const { return true; }
    template <typename U>
    bool operator!=(const LargestAllocator<U>&) const { return false; }
};

struct DiskSetup : BasicTestingSetup {
    const std::string previous{gArgs.GetArg("-datadir", "")};
    DiskSetup()
    {
        SetDataDir("coins_memory_review");
        ClearDatadirCache();
    }
    ~DiskSetup()
    {
        gArgs.ForceSetArg("-datadir", previous);
        ClearDatadirCache();
    }
};
} // namespace

BOOST_FIXTURE_TEST_SUITE(coins_memory_review_tests, DiskSetup)

// Records written by hand are read, spent, restored from undo bytes and
// written again. The database is opened anew between these parts.
BOOST_AUTO_TEST_CASE(records_keep_their_bytes)
{
    const uint256 txid = uint256S("77");
    {
        RawCoinsDB db;
        for (int marks = 0; marks < 4; ++marks) {
            db.WriteRaw(COutPoint(txid, marks), ParseHex(CodeHex(marks) + OUTPUT_HEX));
        }
    }
    std::vector<std::string> undos;
    {
        RawCoinsDB db;
        CCoinsViewCache cache(&db);
        for (int marks = 0; marks < 4; ++marks) {
            Coin coin;
            cache.SpendCoin(COutPoint(txid, marks), &coin);
            BOOST_CHECK_EQUAL(coin.nHeight, RECORD_HEIGHT);
            BOOST_CHECK_EQUAL(coin.out.nValue, RECORD_VALUE);
            BOOST_CHECK_EQUAL(coin.out.scriptPubKey.size(), 25U);
            BOOST_CHECK_EQUAL(coin.IsCoinBase(), (marks & 2) != 0);
            BOOST_CHECK_EQUAL(coin.IsCoinStake(), (marks & 1) != 0);
            CDataStream stream(SER_DISK, CLIENT_VERSION);
            stream << Using<TxInUndoFormatter>(coin);
            undos.push_back(HexStr(stream));
            BOOST_CHECK_EQUAL(undos.back(), CodeHex(marks) + "00" + OUTPUT_HEX);
        }
        cache.SetBestBlock(uint256S("a1"));
        BOOST_REQUIRE(cache.Flush());
    }
    {
        RawCoinsDB db;
        CCoinsViewCache cache(&db);
        for (int marks = 0; marks < 4; ++marks) {
            const COutPoint out(txid, marks);
            BOOST_CHECK_EQUAL(db.ReadRaw(out), "none");
            BOOST_CHECK(!cache.HaveCoin(out));
            Coin coin;
            CDataStream stream(ParseHex(undos[marks]), SER_DISK, CLIENT_VERSION);
            stream >> Using<TxInUndoFormatter>(coin);
            BOOST_CHECK(stream.empty());
            cache.AddCoin(out, std::move(coin), false);
        }
        cache.SetBestBlock(uint256S("a2"));
        BOOST_REQUIRE(cache.Flush());
    }
    RawCoinsDB db;
    for (int marks = 0; marks < 4; ++marks) {
        BOOST_CHECK_EQUAL(db.ReadRaw(COutPoint(txid, marks)), CodeHex(marks) + OUTPUT_HEX);
    }
}

// A record that is cut off at any byte, or whose height does not fit, is no coin.
BOOST_AUTO_TEST_CASE(damaged_records_are_refused)
{
    const COutPoint out(uint256S("78"), 5);
    const Bytes whole = ParseHex(CodeHex(3) + OUTPUT_HEX);
    RawCoinsDB db;
    for (size_t size = 0; size < whole.size(); ++size) {
        db.WriteRaw(out, Bytes(whole.begin(), whole.begin() + size));
        Coin coin;
        BOOST_CHECK_MESSAGE(!db.GetCoin(out, coin), "read a coin from " << size << " bytes");
        CCoinsViewCache cache(&db);
        BOOST_CHECK(cache.AccessCoin(out).IsSpent());
        BOOST_CHECK_EQUAL(cache.GetCacheSize(), 0U);
    }
    db.WriteRaw(out, ParseHex("fffffffffffffffe7f" + OUTPUT_HEX));
    Coin coin;
    BOOST_CHECK(!db.GetCoin(out, coin));
    db.WriteRaw(out, whole);
    BOOST_CHECK(db.GetCoin(out, coin));
}

// Random work on two caches over the database gives the same coins as a plain
// map. The tables grow, shrink and are emptied on the way.
BOOST_AUTO_TEST_CASE(caches_follow_a_plain_map)
{
    std::map<COutPoint, Coin> model;
    RawCoinsDB db;
    OpenCoinsCache parent(&db);
    OpenCoinsCache child(&parent);
    const uint256 txids[] = {uint256S("01"), uint256S("02"), uint256S("03")};
    for (unsigned int round = 0; round < 24; ++round) {
        // Some rounds mostly add, others mostly spend.
        const unsigned int adds = round % 4 == 3 ? 10 : 70;
        for (unsigned int i = 0; i < 4000; ++i) {
            const COutPoint out(txids[InsecureRandRange(3)], InsecureRandRange(6000));
            const auto known = model.find(out);
            if (InsecureRandRange(100) < adds) {
                if (known != model.end()) continue;
                CScript script;
                script.assign(InsecureRandBool() ? 25 : 60, OP_1);
                const Coin coin(CTxOut(1 + InsecureRandRange(1000000), script), InsecureRandRange(5700000),
                                InsecureRandBool(), InsecureRandBool());
                model.emplace(out, coin);
                child.AddCoin(out, Coin(coin), false);
            } else {
                Coin spent;
                child.SpendCoin(out, &spent);
                BOOST_REQUIRE_EQUAL(spent.IsSpent(), known == model.end());
                if (known == model.end()) continue;
                BOOST_REQUIRE(spent.out == known->second.out);
                model.erase(known);
            }
        }
        BOOST_REQUIRE(child.FindsAll());
        BOOST_REQUIRE_EQUAL(child.ScriptUsage(), child.CountScriptUsage());
        if (round % 2) {
            child.SetBestBlock(uint256S("b1"));
            BOOST_REQUIRE(child.Flush());
            BOOST_REQUIRE(parent.FindsAll());
            BOOST_REQUIRE_EQUAL(parent.ScriptUsage(), parent.CountScriptUsage());
        }
        if (round % 6 == 5) BOOST_REQUIRE(parent.Flush());
        size_t found = 0;
        for (const uint256& txid : txids) {
            for (unsigned int n = 0; n < 6000; ++n) {
                const COutPoint out(txid, n);
                const Coin& coin = child.AccessCoin(out);
                if (coin.IsSpent()) continue;
                ++found;
                const auto it = model.find(out);
                BOOST_REQUIRE(it != model.end());
                BOOST_REQUIRE(coin.out == it->second.out);
                BOOST_REQUIRE_EQUAL(coin.nHeight, it->second.nHeight);
                BOOST_REQUIRE_EQUAL(coin.IsCoinBase(), it->second.IsCoinBase());
                BOOST_REQUIRE_EQUAL(coin.IsCoinStake(), it->second.IsCoinStake());
            }
        }
        BOOST_REQUIRE_EQUAL(found, model.size());
    }
}

// The limit of the cache works with an estimate. It must not be below the real need.
BOOST_AUTO_TEST_CASE(estimate_covers_the_entry)
{
    using Map = std::unordered_map<CCoinsMap::key_type, CCoinsMap::mapped_type, CCoinsMap::hasher,
                                   CCoinsMap::key_equal, LargestAllocator<CCoinsMap::value_type>>;
    g_largest_single = 0;
    {
        Map map;
        map[COutPoint(uint256S("01"), 1)];
    }
    BOOST_REQUIRE_GT(g_largest_single, sizeof(CCoinsMap::value_type));
    BOOST_TEST_MESSAGE("Bytes of one entry: " << g_largest_single);

    CCoinsView base;
    OpenCoinsCache cache(&base);
    CScript script;
    script.assign(25, OP_1);
    for (unsigned int n = 0; n < 1000; ++n) {
        cache.AddCoin(COutPoint(uint256S("01"), n), Coin(CTxOut(1, script), 1, false, false), false);
    }
    BOOST_CHECK_EQUAL(cache.ScriptUsage(), 0U);
    BOOST_CHECK_GE(cache.EntryUsage(), 1000 * memusage::MallocUsage(g_largest_single));
    if (sizeof(void*) == 8) {
        BOOST_CHECK_EQUAL(cache.EntryUsage(), 1000U * 128U);
#ifdef __GLIBCXX__
        // One pointer and the value, and no stored hash.
        BOOST_CHECK_EQUAL(g_largest_single, sizeof(void*) + sizeof(CCoinsMap::value_type));
#endif
    }
}

BOOST_AUTO_TEST_SUITE_END()
