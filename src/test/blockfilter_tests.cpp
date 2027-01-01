// Copyright (c) 2018-2020 The Bitcoin Core developers
// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "blockfilter.h"

#include "chainparams.h"
#include "chainparamsbase.h"
#include "coins.h"
#include "hash.h"
#include "script/standard.h"
#include "streams.h"
#include "test/test_pivx.h"
#include "undo.h"
#include "util/golombrice.h"
#include "utilstrencodings.h"

#include <boost/test/unit_test.hpp>

BOOST_FIXTURE_TEST_SUITE(blockfilter_tests, BasicTestingSetup)

using Element = GCSFilter::Element;
using ElementSet = GCSFilter::ElementSet;

static const GCSFilter::Params FILTER_PARAMS{0x0706050403020100ULL, 0x0f0e0d0c0b0a0908ULL, 19, 784931};
static const CKeyID ID_A{uint160(ParseHex("000102030405060708090a0b0c0d0e0f10111213"))};
static const CKeyID ID_B{uint160(ParseHex("1415161718191a1b1c1d1e1f2021222324252627"))};

static Element Bytes(const CScript& script)
{
    return Element(script.begin(), script.end());
}

static void CheckRice(uint8_t p, const std::vector<uint64_t>& values, const char* expected)
{
    Element bytes;
    CVectorWriter stream(SER_NETWORK, 0, bytes, 0);
    BitStreamWriter<CVectorWriter> writer(stream);
    for (auto x : values) GolombRiceEncode(writer, p, x);
    writer.Flush();
    BOOST_CHECK_EQUAL(HexStr(bytes), expected);

    CDataStream input(bytes, SER_NETWORK, 0);
    BitStreamReader<CDataStream> reader(input);
    for (auto x : values) BOOST_CHECK_EQUAL(GolombRiceDecode(reader, p), x);
    BOOST_CHECK(input.empty());
}

BOOST_AUTO_TEST_CASE(golomb_rice)
{
    // BIP 158 table and runs crossing the 64-bit write boundary.
    CheckRice(2, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}, "05389abc64");
    CheckRice(1, {129}, "ffffffffffffffff40");
    CheckRice(1, {259}, "ffffffffffffffffffffffffffffffffa0");
    CheckRice(0, {0, 1, 2}, "58");
    CDataStream stream(ParseHex("c0"), SER_NETWORK, 0);
    BitStreamReader<CDataStream> reader(stream);
    BOOST_CHECK_THROW(GolombRiceDecode(reader, 64), std::out_of_range);
    BOOST_CHECK_THROW(GolombRiceDecode(reader, 63), std::ios_base::failure);
    BitStreamWriter<CDataStream> writer(stream);
    BOOST_CHECK_THROW(GolombRiceEncode(writer, 64, 0), std::out_of_range);
}

static GCSFilter CheckFilter(const GCSFilter::Params& params, const ElementSet& elements)
{
    const GCSFilter filter(params, elements);
    const GCSFilter decoded(params, filter.GetEncoded());
    for (const auto* candidate : {&filter, &decoded}) {
        BOOST_CHECK_EQUAL(candidate->GetN(), elements.size());
        BOOST_CHECK(!candidate->MatchAny({}));
        BOOST_CHECK_EQUAL(candidate->MatchAny(elements), !elements.empty());
        for (const auto& element : elements) BOOST_CHECK(candidate->Match(element));
    }
    return decoded;
}

BOOST_AUTO_TEST_CASE(bip158_examples)
{
    // Published Bitcoin testnet vectors from BIP 158 (CC0-1.0).
    const auto first = BasicFilterParams(uint256S("000000000933ea01ad0ee984209779baaec3ced90fa3f408719526f8d77f4943"));
    const auto second = BasicFilterParams(uint256S("000000006f27ddfe1dd680044a34548f41bed47eba9e6f0b310da21423bc5f33"));
    BOOST_CHECK_EQUAL(HexStr(CheckFilter(first, {
        ParseHex("4104678afdb0fe5548271967f1a67130b7105cd6a828e03909a67962e0ea1f61deb649f6bc3f4cef38c4f35504e51ec112de5c384df7ba0b8d578a4c702b6bf11d5fac")
    }).GetEncoded()), "019dfca8");
    BOOST_CHECK_EQUAL(HexStr(CheckFilter(second, {
        ParseHex("76a914f2c25ac3d59f3d674b1d1d0a25c27339aaac0ba688ac"),
        ParseHex("001446c29eabe8208a33aa1023c741fa79aa92e881ff"),
        ParseHex("002027a5000c7917f785d8fc6e5a55adfca8717ecb973ebb7743849ff956d896a7ed")
    }).GetEncoded()), "0385acb4f0fe889ef0");
}

BOOST_AUTO_TEST_CASE(filter_headers)
{
    // Published Bitcoin testnet examples from BIP 158 (CC0-1.0).
    const GCSFilter first(FILTER_PARAMS, ParseHex("019dfca8"));
    BOOST_CHECK_EQUAL(BlockFilterHeader(first, uint256{}).GetHex(),
                      "21584579b7eb08997773e5aeff3a7f932700042d0ed2a6129012b7d7ae81b750");
    const GCSFilter next(FILTER_PARAMS, ParseHex("016cf7a0"));
    const auto prev = uint256S("186afd11ef2b5e7e3504f2e8cbf8df28a1fd251fe53d60dff8b1467d1b386cf0");
    BOOST_CHECK_EQUAL(BlockFilterHeader(next, prev).GetHex(),
                      "8d63aadf5ab7257cb6d2316a57b16f517bff1c6388f124ec4c04af1212729d2a");

    // PIVX mainnet genesis.
    const GCSFilter genesis(FILTER_PARAMS, ParseHex("01139780"));
    BOOST_CHECK_EQUAL(BlockFilterHeader(genesis, uint256{}).GetHex(),
                      "12b717bd7d67093b493c1abb3b0d098e3df5dd3c244694be2f85c6d9b42e1556");
}

BOOST_AUTO_TEST_CASE(public_scripts)
{
    const auto stake = Bytes(GetScriptForStakeDelegation(ID_A, ID_B));
    const auto exchange = Bytes(GetScriptForDestination(CExchangeKeyID(ID_A)));
    BOOST_CHECK_EQUAL(stake.size(), 51U);
    BOOST_CHECK_EQUAL(exchange.size(), 26U);
    const auto empty = CheckFilter(FILTER_PARAMS, {});
    BOOST_CHECK_EQUAL(HexStr(empty.GetEncoded()), "00");
    BOOST_CHECK(!empty.Match(stake));
    BOOST_CHECK(!empty.MatchAny({stake}));
    const auto single = CheckFilter(FILTER_PARAMS, {stake});
    BOOST_CHECK_EQUAL(HexStr(single.GetEncoded()), "0132e920");
    BOOST_CHECK(single.Match(ParseHex("5300199186"))); // Known false positive.
    const auto pair = CheckFilter(FILTER_PARAMS, {exchange, Bytes(GetScriptForDestination(ID_A))});
    BOOST_CHECK_EQUAL(HexStr(pair.GetEncoded()), "026a8181a33b");
}

static void CheckEncoding(const Element& bytes, size_t size, const char* prefix, const char* digest)
{
    BOOST_REQUIRE_EQUAL(bytes.size(), size);
    BOOST_CHECK_EQUAL(HexStr(Element(bytes.begin(), bytes.begin() + 8)), prefix);
    BOOST_CHECK_EQUAL(Hash(bytes.begin(), bytes.end()).GetHex(), digest);
}

BOOST_AUTO_TEST_CASE(mixed_scripts)
{
    ElementSet scripts, other;
    for (int i = 0; i < 100; ++i) {
        const CKeyID x{uint160(Element(20, i))};
        const CKeyID y{uint160(Element(20, i + 100))};
        switch (i % 4) {
        case 0: scripts.insert(Bytes(GetScriptForDestination(x))); break;
        case 1: scripts.insert(Bytes(GetScriptForDestination(CScriptID(x)))); break;
        case 2: scripts.insert(Bytes(GetScriptForDestination(CExchangeKeyID(x)))); break;
        case 3: scripts.insert(Bytes(GetScriptForStakeDelegation(x, y))); break;
        }
        other.insert(Bytes(GetScriptForStakeDelegationLOF(x, y)));
    }
    const auto filter = CheckFilter(FILTER_PARAMS, scripts);
    CheckEncoding(filter.GetEncoded(), 265, "643d43748db9d6db",
                  "3a91386ab3cffaaa1360835c7fc0b785cf68b68cc9b1bab55dc4e9ccf5da473c");
    for (const auto& script : other) BOOST_CHECK(!filter.Match(script));
    BOOST_CHECK(!filter.MatchAny(other));
    other.insert(*scripts.rbegin());
    BOOST_CHECK(filter.MatchAny(other));
}

BOOST_AUTO_TEST_CASE(range_larger_than_32_bits)
{
    ElementSet scripts;
    for (int i = 0; i < 12000; ++i) scripts.insert({0x52, 0x02, uint8_t(i >> 8), uint8_t(i)});
    const auto filter = CheckFilter(FILTER_PARAMS, scripts);
    CheckEncoding(filter.GetEncoded(), 31586, "fde02e48d13aa2a6",
                  "e2d5423a89cac9125286f807694aa92d30150118c440e27557c65d4313bc245c");
}

BOOST_AUTO_TEST_CASE(genesis_filters)
{
    const auto genesis = [](const std::string& chain) {
        const auto params = CreateChainParams(chain);
        return HexStr(BasicBlockFilter(params->GenesisBlock(), CBlockUndo{}).GetEncoded());
    };
    BOOST_CHECK_EQUAL(genesis(CBaseChainParams::MAIN), "01139780");
    BOOST_CHECK_EQUAL(genesis(CBaseChainParams::TESTNET), "016264b0");
    BOOST_CHECK_EQUAL(genesis(CBaseChainParams::REGTEST), "018f1a30");
}

BOOST_AUTO_TEST_CASE(outputs_and_spent_coins)
{
    const auto ordinary = GetScriptForDestination(ID_A);
    const auto exchange = GetScriptForDestination(CExchangeKeyID(ID_A));
    const auto stake = GetScriptForStakeDelegation(ID_A, ID_B);
    const auto spent = GetScriptForDestination(CScriptID(ID_A));
    CBlock block;
    CMutableTransaction tx;
    tx.vout.emplace_back(0, CScript());
    tx.vout.emplace_back(1, ordinary);
    tx.vout.emplace_back(2, ordinary);
    tx.vout.emplace_back(3, exchange);
    tx.vout.emplace_back(0, CScript() << OP_RETURN);
    tx.vout.emplace_back(0, CScript() << OP_RETURN << ParseHex("abcd"));
    block.vtx.push_back(MakeTransactionRef(tx));
    tx.vout.clear();
    tx.vout.emplace_back(4, stake);
    block.vtx.push_back(MakeTransactionRef(tx));

    CBlockUndo undo;
    undo.vtxundo.resize(2);
    undo.vtxundo[0].vprevout.emplace_back(CTxOut(5, ordinary), 1, false, false);
    undo.vtxundo[0].vprevout.emplace_back(CTxOut(0, CScript()), 1, false, false);
    undo.vtxundo[1].vprevout.emplace_back(CTxOut(6, spent), 1, false, false);

    const auto params = BasicFilterParams(block.GetHash());
    const auto expected = CheckFilter(params, {Bytes(ordinary), Bytes(exchange), Bytes(stake), Bytes(spent)});
    BOOST_CHECK(BasicBlockFilter(block, undo).GetEncoded() == expected.GetEncoded());

    // Only new outputs exclude OP_RETURN. Check undo scripts independently.
    const CScript data = CScript() << OP_RETURN;
    undo.vtxundo[1].vprevout.emplace_back(CTxOut(0, data), 1, false, false);
    block.vtx.clear();
    const auto spent_only = CheckFilter(params, {Bytes(ordinary), Bytes(spent), Bytes(data)});
    BOOST_CHECK(BasicBlockFilter(block, undo).GetEncoded() == spent_only.GetEncoded());
}

BOOST_AUTO_TEST_CASE(invalid_encoding)
{
    auto params = FILTER_PARAMS;
    params.m_M = 0;
    BOOST_CHECK_THROW(GCSFilter(params, ElementSet{}), std::invalid_argument);
    params = FILTER_PARAMS;
    params.m_P = 64;
    BOOST_CHECK_THROW(GCSFilter(params, ParseHex("00")), std::invalid_argument);
    for (const char* hex : {"", "0132e9", "0132e92000", "0232e920", "0000",
                            "fd010032e920", "fe01000002", "01ffffff", "01c00000"}) {
        BOOST_CHECK_THROW(GCSFilter(FILTER_PARAMS, ParseHex(hex)), std::ios_base::failure);
    }
}

BOOST_AUTO_TEST_SUITE_END()
