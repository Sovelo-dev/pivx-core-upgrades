// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "clientversion.h"
#include "coins.h"
#include "streams.h"

#include <chrono>
#include <memory>
#include <unordered_map>
#include <utility>

#include <boost/test/unit_test.hpp>

namespace {
struct AllocationBytes {
    size_t entries{0};
    size_t table{0};
};

// Keep the same counters when the map rebinds its allocator to internal types.
template <typename T>
struct CountingAllocator {
    using value_type = T;
    AllocationBytes* bytes;

    explicit CountingAllocator(AllocationBytes& totals) : bytes(&totals) {}
    template <typename U>
    CountingAllocator(const CountingAllocator<U>& other) : bytes(other.bytes) {}

    T* allocate(size_t count)
    {
        T* ptr = std::allocator<T>{}.allocate(count);
        (count == 1 ? bytes->entries : bytes->table) += count * sizeof(T);
        return ptr;
    }

    void deallocate(T* ptr, size_t count)
    {
        std::allocator<T>{}.deallocate(ptr, count);
    }

    template <typename U>
    bool operator==(const CountingAllocator<U>& other) const { return bytes == other.bytes; }
    template <typename U>
    bool operator!=(const CountingAllocator<U>& other) const { return !(*this == other); }
};

CTxOut SampleOutput()
{
    CScript script;
    script.assign(25, OP_1);
    return CTxOut(100, script);
}
} // namespace

BOOST_FIXTURE_TEST_SUITE(coins_memory_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(coin_layout)
{
    if (sizeof(void*) == 8) {
        BOOST_CHECK_EQUAL(sizeof(CTxOut), 40U);
        BOOST_CHECK_EQUAL(sizeof(Coin), 48U);
        BOOST_CHECK_EQUAL(sizeof(CCoinsCacheEntry), 56U);
    }
    BOOST_CHECK(noexcept(std::declval<const SaltedOutpointHasher&>()(std::declval<const COutPoint&>())));
}

BOOST_AUTO_TEST_CASE(map_allocations)
{
    using Allocator = CountingAllocator<CCoinsMap::value_type>;
    using Map = std::unordered_map<CCoinsMap::key_type, CCoinsMap::mapped_type,
                                   CCoinsMap::hasher, CCoinsMap::key_equal, Allocator>;
    AllocationBytes bytes;
    Map coins{Allocator(bytes)};
    constexpr unsigned int count = 100000;
    coins.reserve(count);
    const auto output = SampleOutput();
    BOOST_REQUIRE_EQUAL(output.scriptPubKey.size(), 25U);
    for (unsigned int i = 0; i < count; ++i) {
        coins.emplace(COutPoint(uint256(), i), Coin(output, 1, false, false));
    }
    BOOST_REQUIRE_EQUAL(coins.size(), count);
    BOOST_TEST_MESSAGE("Bytes per coin for entries: " << double(bytes.entries) / count
                       << ", for the table: " << double(bytes.table) / count);
    BOOST_CHECK_GT(bytes.entries, 0U);
    BOOST_CHECK_GT(bytes.table, 0U);
    if (sizeof(void*) == 8) BOOST_CHECK_LE(bytes.entries, 112U * count);
}

BOOST_AUTO_TEST_CASE(output_equality_and_reset)
{
    const auto output = SampleOutput();
    CTxOut other;
    other.nValue = output.nValue;
    other.scriptPubKey = output.scriptPubKey;
    BOOST_CHECK(other == output);
    ++other.nValue;
    BOOST_CHECK(other != output);
    other.nValue = output.nValue;
    other.scriptPubKey << OP_2;
    BOOST_CHECK(other != output);
    other.SetNull();
    BOOST_CHECK(other.IsNull());
    other = output;
    other.SetEmpty();
    BOOST_CHECK(other.IsEmpty());
}

BOOST_AUTO_TEST_CASE(coin_round_trip)
{
    for (int height : {0, 1, 5700000}) {
        for (bool base : {false, true}) {
            for (bool stake : {false, true}) {
                CDataStream stream(SER_DISK, CLIENT_VERSION);
                stream << Coin(SampleOutput(), height, base, stake);
                Coin decoded;
                stream >> decoded;
                BOOST_CHECK(stream.empty());
                BOOST_CHECK(decoded.out == SampleOutput());
                BOOST_CHECK_EQUAL(decoded.nHeight, static_cast<uint32_t>(height));
                BOOST_CHECK_EQUAL(decoded.IsCoinBase(), base);
                BOOST_CHECK_EQUAL(decoded.IsCoinStake(), stake);
            }
        }
    }
}

BOOST_AUTO_TEST_CASE(cache_timing)
{
    CCoinsView base;
    CCoinsViewCache parent(&base);
    CCoinsViewCache cache(&parent);
    constexpr unsigned int count = 200000;
    const auto output = SampleOutput();
    const auto start = std::chrono::steady_clock::now();
    for (unsigned int i = 0; i < count; ++i) {
        cache.AddCoin(COutPoint(uint256(), i), Coin(output, 1, false, false), false);
    }
    BOOST_REQUIRE(cache.Flush());
    BOOST_REQUIRE_EQUAL(parent.GetCacheSize(), count);
    for (unsigned int i = 0; i < count; ++i) {
        cache.SpendCoin(COutPoint(uint256(), i));
    }
    BOOST_REQUIRE(cache.Flush());
    const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
    BOOST_TEST_MESSAGE("Add, flush, spend and flush " << count << " coins: "
                       << elapsed.count() << " ms");
    BOOST_CHECK_EQUAL(parent.GetCacheSize(), 0U);
}

BOOST_AUTO_TEST_SUITE_END()
