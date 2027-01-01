// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#include "test/test_pivx.h"

#include "arith_uint256.h"
#include "blockfilter.h"
#include "chainparams.h"
#include "clientversion.h"
#include "coins.h"
#include "crypto/siphash.h"
#include "keystore.h"
#include "script/sign.h"
#include "script/standard.h"
#include "streams.h"
#include "undo.h"
#include "validation.h"

#include <boost/test/unit_test.hpp>

using Element = GCSFilter::Element;
using ElementSet = GCSFilter::ElementSet;

BOOST_AUTO_TEST_SUITE(blockfilter_review_tests)

// The number of an element, worked out with 256-bit numbers.
static uint64_t PlainNumber(const GCSFilter::Params& params, uint64_t n, const Element& element)
{
    const uint64_t hash = CSipHasher(params.m_siphash_k0, params.m_siphash_k1).Write(element.data(), element.size()).Finalize();
    const arith_uint256 product = arith_uint256(hash) * arith_uint256(n) * arith_uint256(params.m_M);
    return (product >> 64).GetLow64();
}

// The same filter, made in the plainest way: a row of single bits.
static Element PlainFilter(const GCSFilter::Params& params, const ElementSet& elements)
{
    std::multiset<uint64_t> numbers;
    for (const auto& element : elements) numbers.insert(PlainNumber(params, elements.size(), element));

    std::vector<bool> bits;
    uint64_t last = 0;
    for (const uint64_t number : numbers) {
        const uint64_t distance = number - last;
        last = number;
        bits.insert(bits.end(), distance >> params.m_P, true);
        bits.push_back(false);
        for (int bit = params.m_P - 1; bit >= 0; --bit) bits.push_back((distance >> bit) & 1);
    }

    CDataStream size(SER_NETWORK, 0);
    WriteCompactSize(size, elements.size());
    Element bytes(size.begin(), size.end());
    const size_t start = bytes.size();
    bytes.resize(start + (bits.size() + 7) / 8);
    for (size_t i = 0; i < bits.size(); ++i) {
        if (bits[i]) bytes[start + i / 8] |= 0x80 >> (i % 8);
    }
    return bytes;
}

static ElementSet RandomElements(FastRandomContext& rng, size_t count)
{
    ElementSet elements;
    while (elements.size() < count) elements.insert(rng.randbytes(rng.randrange(60)));
    return elements;
}

BOOST_FIXTURE_TEST_CASE(same_bytes_as_a_plain_encoder, BasicTestingSetup)
{
    FastRandomContext rng(true);
    // The largest M with thousands of elements uses all four products of the multiplication.
    const std::vector<std::pair<uint8_t, uint32_t>> kinds{{19, 784931}, {0, 1}, {0, 3}, {1, 2}, {31, 0xffffffff}, {32, 0xffffffff}, {63, 0xffffffff}};
    for (const auto& kind : kinds) {
        for (const size_t count : {0, 1, 2, 7, 252, 253, 3000}) {
            const GCSFilter::Params params{rng.rand64(), rng.rand64(), kind.first, kind.second};
            const ElementSet elements = RandomElements(rng, count);
            const GCSFilter made(params, elements);
            BOOST_REQUIRE(made.GetEncoded() == PlainFilter(params, elements));
            const GCSFilter read(params, made.GetEncoded());
            BOOST_CHECK_EQUAL(read.GetN(), count);

            // One element and a set give the answer that the plain numbers give, also where it is wrong.
            std::set<uint64_t> numbers;
            for (const auto& element : elements) numbers.insert(PlainNumber(params, count, element));
            const ElementSet strangers = RandomElements(rng, 50);
            bool any = false;
            for (const auto& element : strangers) {
                const bool expected = count > 0 && numbers.count(PlainNumber(params, count, element));
                BOOST_CHECK_EQUAL(read.Match(element), expected);
                any |= expected;
            }
            BOOST_CHECK_EQUAL(read.MatchAny(strangers), any);
        }
    }
}

BOOST_FIXTURE_TEST_CASE(hostile_bytes, BasicTestingSetup)
{
    FastRandomContext rng(true);
    const GCSFilter::Params params{1, 2, BASIC_FILTER_P, BASIC_FILTER_M};
    const ElementSet elements = RandomElements(rng, 40);
    const Element good = GCSFilter(params, elements).GetEncoded();

    // Every cut and every longer row is refused.
    for (size_t size = 0; size < good.size(); ++size) {
        BOOST_CHECK_THROW(GCSFilter(params, Element(good.begin(), good.begin() + size)), std::ios_base::failure);
    }
    Element longer = good;
    longer.push_back(0);
    BOOST_CHECK_THROW(GCSFilter(params, longer), std::ios_base::failure);

    // Any other bytes are refused with this one error, or they can be asked without an error.
    const ElementSet asked = RandomElements(rng, 20);
    const auto tryBytes = [&](const Element& bytes) {
        try {
            const GCSFilter filter(params, bytes);
            bool any = false;
            for (const auto& element : asked) any |= filter.Match(element);
            BOOST_CHECK_EQUAL(filter.MatchAny(asked), any);
            return true;
        } catch (const std::ios_base::failure&) {
            return false;
        }
    };
    int taken = 0;
    for (size_t bit = 0; bit < good.size() * 8; ++bit) {
        Element changed = good;
        changed[bit / 8] ^= 1 << (bit % 8);
        taken += tryBytes(changed);
    }
    BOOST_CHECK(taken > 0);
    for (int i = 0; i < 20000; ++i) {
        Element bytes = rng.randbytes(rng.randrange(24));
        if (!bytes.empty()) bytes[0] %= 8;
        tryBytes(bytes);
    }
    // A long row of ones, and the largest count with few numbers behind it.
    Element ones(1000000, 0xff);
    ones[0] = 1;
    BOOST_CHECK(!tryBytes(ones));
    Element many(100000, 0);
    many[0] = 0xfe;
    many[4] = 0x02;
    BOOST_CHECK(!tryBytes(many));
}

// Reads the undo data of a block from the disk, as a later caller has to do it.
static CBlockUndo ReadUndo(const CBlockIndex* index)
{
    CBlockUndo undo;
    const FlatFilePos pos = WITH_LOCK(cs_main, return index->GetUndoPos());
    BOOST_REQUIRE(!pos.IsNull());
    CAutoFile file(OpenUndoFile(pos, true), SER_DISK, CLIENT_VERSION);
    BOOST_REQUIRE(!file.IsNull());
    file >> undo;
    return undo;
}

BOOST_FIXTURE_TEST_CASE(blocks_of_a_chain, TestChain100Setup)
{
    const auto bytes = [](const CScript& script) { return Element(script.begin(), script.end()); };
    const auto tip = [] { return WITH_LOCK(cs_main, return chainActive.Tip()); };
    const auto filterOf = [](const CBlockIndex* index) {
        CBlock block;
        BOOST_REQUIRE(ReadBlockFromDisk(block, index));
        return BasicBlockFilter(block, ReadUndo(index));
    };

    CBasicKeyStore keystore;
    keystore.AddKey(coinbaseKey);
    const CScript coinbase = coinbaseTxns[0].vout[0].scriptPubKey;
    const CScript address = GetScriptForDestination(coinbaseKey.GetPubKey().GetID());
    const CScript other = GetScriptForDestination(CScriptID(uint160(Element(20, 7))));
    const CScript miner = CScript() << OP_TRUE;
    const CScript data = CScript() << OP_RETURN << Element(8, 9);

    CMutableTransaction pay;
    pay.vin.emplace_back(coinbaseTxns[0].GetHash(), 0);
    pay.vout.emplace_back(10 * COIN, address);
    pay.vout.emplace_back(10 * COIN, other);
    pay.vout.emplace_back(0, data);
    BOOST_REQUIRE(SignSignature(keystore, coinbaseTxns[0], pay, 0, SIGHASH_ALL));
    CreateAndProcessBlock({pay}, miner);
    CBlockIndex* const first = tip();
    BOOST_REQUIRE_EQUAL(first->nHeight, 101);

    // The spent coin was paid to a bare key: it goes through the compressed form of the disk.
    const auto check = [&](const CBlockIndex* index, const ElementSet& scripts) {
        const GCSFilter filter = filterOf(index);
        BOOST_CHECK(filter.GetEncoded() == PlainFilter(BasicFilterParams(index->GetBlockHash()), scripts));
        for (const auto& script : scripts) BOOST_CHECK(filter.Match(script));
    };
    check(first, {bytes(miner), bytes(coinbase), bytes(address), bytes(other)});

    // The address only spends here. No output of the block names it.
    CMutableTransaction spend;
    spend.vin.emplace_back(pay.GetHash(), 0);
    spend.vout.emplace_back(9 * COIN, other);
    BOOST_REQUIRE(SignSignature(keystore, CTransaction(pay), spend, 0, SIGHASH_ALL));
    CreateAndProcessBlock({spend}, miner);
    CBlockIndex* const second = tip();
    BOOST_REQUIRE(second->pprev == first);
    const ElementSet spentHere{bytes(miner), bytes(address), bytes(other)};
    check(second, spentHere);
    const Element before = filterOf(second).GetEncoded();

    // The block goes, and the same payment comes in another block: same scripts, other keys.
    CValidationState state;
    WITH_LOCK(cs_main, BOOST_REQUIRE(InvalidateBlock(state, Params(), second)););
    BOOST_REQUIRE(tip() == first);
    CreateAndProcessBlock({spend}, CScript() << OP_TRUE << OP_TRUE);
    CBlockIndex* const instead = tip();
    BOOST_REQUIRE(instead->pprev == first && instead != second);
    check(instead, {bytes(CScript() << OP_TRUE << OP_TRUE), bytes(address), bytes(other)});

    // A block that left the chain still gives the filter that it gave before.
    BOOST_CHECK(filterOf(second).GetEncoded() == before);
}

BOOST_AUTO_TEST_SUITE_END()
