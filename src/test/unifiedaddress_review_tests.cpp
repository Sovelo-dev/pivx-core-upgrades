// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

// Hostile input for the unified addresses of ZIP 316.

#include "unifiedaddress.h"

#include "bech32.h"
#include "chainparams.h"
#include "crypto/sha256.h"
#include "key_io.h"
#include "sapling/key_io_sapling.h"
#include "streams.h"
#include "test/test_pivx.h"
#include "utilstrencodings.h"

#include <set>

#include <boost/test/unit_test.hpp>

BOOST_FIXTURE_TEST_SUITE(unifiedaddress_review_tests, BasicTestingSetup)

namespace {
using Bytes = std::vector<unsigned char>;
constexpr auto M = bech32::Encoding::BECH32M;

// A Sapling receiver from zcash-test-vectors, unified_address (MIT or Apache 2.0).
const std::string goodDiversifier = "eee19641bc6b802f353eb7";
const std::string goodKey = "93f728b17a277ef0358696a24a7122bc56537b229647f3810d27ce45227c6f39";

// Mixes and wraps raw bytes without any check of the writer.
std::string Wrap(Bytes raw, const std::string& name)
{
    const size_t size = raw.size() + 16;
    raw.insert(raw.end(), name.begin(), name.end());
    raw.resize(size);
    BOOST_REQUIRE(F4Jumble(raw));
    Bytes words;
    ConvertBits<8, 5, true>([&](unsigned char c) { words.push_back(c); }, raw.begin(), raw.end());
    return bech32::Encode(name, words, M);
}

Bytes Part(uint32_t type, const Bytes& value)
{
    CDataStream stream(SER_NETWORK, PROTOCOL_VERSION);
    WriteCompactSize(stream, type);
    stream << value;
    return Bytes(stream.begin(), stream.end());
}

libzcash::SaplingPaymentAddress Shield(const Bytes& bytes)
{
    CDataStream stream(bytes, SER_NETWORK, PROTOCOL_VERSION);
    libzcash::SaplingPaymentAddress addr;
    stream >> addr;
    return addr;
}
} // namespace

// The digest comes from a separate Python program (hashlib, from our notes on ZIP 316). It covers every
// allowed length, so also each number of blocks of G, and not only the way there and back.
BOOST_AUTO_TEST_CASE(mixing_of_every_length)
{
    CSHA256 hasher;
    for (size_t n = 38; n <= 512; ++n) {
        Bytes data(n);
        for (size_t i = 0; i < n; ++i) data[i] = (i * 7 + n) & 255;
        BOOST_REQUIRE(F4Jumble(data));
        hasher.Write(data.data(), data.size());
    }
    Bytes digest(CSHA256::OUTPUT_SIZE);
    hasher.Finalize(digest.data());
    BOOST_CHECK_EQUAL(HexStr(digest), "45c4520afe762cb39aa274b6014172adaad374454b541fcbdf5e28c0374c9496");
}

// Keys that look nearly right: the neutral point in its other spellings, points of small order,
// and a good point with a small part added. That last kind is found only by a full check of the group.
BOOST_AUTO_TEST_CASE(shield_keys_outside_the_group)
{
    BOOST_REQUIRE(UnifiedAddress().AddShield(Shield(ParseHex(goodDiversifier + goodKey))));
    for (const std::string key : {
             "0100000000000000000000000000000000000000000000000000000000000080", // neutral, other sign
             "02000000fffffffffe5bfeff02a4bd5305d8a10908d83933487d9d2953a7ed73", // neutral, too large by the modulus
             "02000000fffffffffe5bfeff02a4bd5305d8a10908d83933487d9d2953a7edf3", // both
             "00000000fffffffffe5bfeff02a4bd5305d8a10908d83933487d9d2953a7edf3", // order two, other sign
             "0000000000000000000000000000000000000000000000000000000000000000", // order four
             "0000000000000000000000000000000000000000000000000000000000000080",
             "6e08d74e84d8810fc9d5675db8329b97ae8426e7719046b13a56cfe3302b7eba", // the good key plus order two
             "e60181cc4b26ae75293bf616ce1b406c15bf875e7fe4cabee460036162b6ab32", // the good key plus order four
         }) {
        const Bytes bad = ParseHex(goodDiversifier + key);
        BOOST_REQUIRE_EQUAL(bad.size(), 43U);
        UnifiedAddress address;
        BOOST_CHECK_MESSAGE(!address.AddShield(Shield(bad)), key);
        BOOST_CHECK(!address.GetShield());
        BOOST_CHECK(EncodeUnifiedParts({{2, bad}}, "psu").empty());
        std::string error;
        BOOST_CHECK_MESSAGE(!DecodeUnifiedAddress(Wrap(Part(2, bad), "psu"), Params(), address, error), key);
        BOOST_CHECK_EQUAL(error, "Wrong parts");
    }
}

// What the reader takes has one spelling only. Nothing throws, and a refusal changes nothing.
BOOST_AUTO_TEST_CASE(random_parts)
{
    SeedInsecureRand(SeedRand::ZEROS);
    const Bytes shield = ParseHex(goodDiversifier + goodKey);
    const uint32_t types[] = {0, 1, 2, 3, 4, 5, 0xbf, 0xc0, 0xdf, 0xe0, 0xfc, 0xfd, 0xffff, 0x10000, 0x2000000, 0x2000001};
    size_t good = 0, refused = 0;
    for (int round = 0; round < 20000; ++round) {
        Bytes raw;
        const size_t count = 1 + InsecureRandRange(3);
        for (size_t i = 0; i < count; ++i) {
            const uint32_t type = types[InsecureRandRange(16)];
            const Bytes value = type == 2 ? shield : InsecureRandBytes(type < 2 ? 20 : type == 3 ? 43 : InsecureRandRange(40));
            const Bytes part = Part(type, value);
            raw.insert(raw.end(), part.begin(), part.end());
        }
        // Half of them get a broken byte, a cut end or something behind the end.
        switch (InsecureRandRange(6)) {
        case 0: raw[InsecureRandRange(raw.size())] = InsecureRandBits(8); break;
        case 1: raw.resize(InsecureRandRange(raw.size())); break;
        case 2: raw.push_back(InsecureRandBits(8)); break;
        }
        if (raw.size() < 22) raw.resize(22, 0xff);
        const std::string str = Wrap(raw, "ptu");
        const UnifiedParts before{{7, {7}}};
        UnifiedParts parts = before;
        std::string error = "old";
        bool ok = false;
        BOOST_REQUIRE_NO_THROW(ok = DecodeUnifiedParts(str, "ptu", parts, error));
        if (ok) {
            ++good;
            BOOST_REQUIRE(error.empty());
            BOOST_REQUIRE_EQUAL(EncodeUnifiedParts(parts, "ptu"), str);
        } else {
            ++refused;
            BOOST_REQUIRE(parts == before);
            BOOST_REQUIRE(!error.empty() && error != "old");
        }
    }
    BOOST_CHECK_GT(good, 1000U);
    BOOST_CHECK_GT(refused, 1000U);

    // An empty part at the very end is complete.
    UnifiedParts parts;
    std::string error;
    Bytes raw = Part(2, shield);
    raw.insert(raw.end(), {0x05, 0x00});
    BOOST_REQUIRE(DecodeUnifiedParts(Wrap(raw, "psu"), "psu", parts, error));
    BOOST_CHECK(parts.at(5).empty());
}

BOOST_AUTO_TEST_CASE(strange_texts)
{
    const std::string good = EncodeUnifiedParts({{2, ParseHex(goodDiversifier + goodKey)}}, "psu");
    UnifiedAddress address;
    std::string error;
    BOOST_REQUIRE(DecodeUnifiedAddress(good, Params(), address, error));
    for (const std::string& str : {
             std::string(), std::string("1"), std::string("psu1"), std::string("PSU1"), std::string("psu1qqqqqq"),
             " " + good, good + " ", good + "\n", good + std::string(1, '\0'), std::string(1, '\0') + good,
             good.substr(0, 20) + std::string(1, '\0') + good.substr(20), good + "\xff", good + good,
             "psu1" + good, good + "1", "psu1" + std::string(5000000, 'q'), std::string(5000000, '1'),
             std::string(5000000, 'p')}) {
        BOOST_REQUIRE_NO_THROW(BOOST_CHECK(!DecodeUnifiedAddress(str, Params(), address, error)));
        BOOST_CHECK(!error.empty());
        BOOST_CHECK_EQUAL(EncodeUnifiedAddress(address, Params()), good);
    }
    // Names that a caller must not use.
    for (const std::string& name : {std::string(), std::string("PSU"), std::string("p u"), std::string(17, 'p'), std::string("p\0u", 3)}) {
        BOOST_CHECK(EncodeUnifiedParts({{2, ParseHex(goodDiversifier + goodKey)}}, name).empty());
        UnifiedParts parts;
        BOOST_CHECK(!DecodeUnifiedParts(good, name, parts, error));
    }
}

// The commands of today must not take the new text for one of their own addresses.
BOOST_AUTO_TEST_CASE(old_readers_refuse_the_new_text)
{
    const Bytes shield = ParseHex(goodDiversifier + goodKey);
    for (const std::string& network : {CBaseChainParams::MAIN, CBaseChainParams::TESTNET, CBaseChainParams::REGTEST}) {
        SelectParams(network);
        std::set<std::string> names;
        for (int type = 0; type < CChainParams::MAX_BECH32_TYPES; ++type) {
            const auto& name = Params().Bech32HRP(static_cast<CChainParams::Bech32Type>(type));
            BOOST_CHECK(!name.empty() && name.size() < 30);
            BOOST_CHECK_MESSAGE(names.insert(name).second, name);
        }
        UnifiedAddress address;
        BOOST_REQUIRE(address.AddShield(Shield(shield)));
        std::vector<std::string> texts{EncodeUnifiedAddress(address, Params())};
        BOOST_REQUIRE(address.AddTransparent(CKeyID(uint160(Bytes(20, 9)))));
        texts.push_back(EncodeUnifiedAddress(address, Params()));
        // The 43 bytes of a ps address under the new name, with the old checksum.
        Bytes words;
        ConvertBits<8, 5, true>([&](unsigned char c) { words.push_back(c); }, shield.begin(), shield.end());
        texts.push_back(bech32::Encode(Params().Bech32HRP(CChainParams::UNIFIED_SHIELD_ADDRESS), words));
        for (const auto& str : texts) {
            BOOST_REQUIRE(!str.empty());
            BOOST_CHECK(!KeyIO::IsValidPaymentAddressString(str));
            BOOST_CHECK(!IsValidDestinationString(str, false));
            BOOST_CHECK(!IsValidDestinationString(str, true));
            bool staking = false, exchange = false;
            BOOST_CHECK(!IsValidDestination(DecodeDestination(str, staking, exchange)));
            BOOST_CHECK(!IsValidViewingKey(KeyIO::DecodeViewingKey(str)));
            BOOST_CHECK(!IsValidSpendingKey(KeyIO::DecodeSpendingKey(str)));
        }
        // And the address of today is what it was.
        const std::string old = KeyIO::EncodePaymentAddress(Shield(shield));
        BOOST_CHECK_EQUAL(old, bech32::Encode(Params().Bech32HRP(CChainParams::SAPLING_PAYMENT_ADDRESS), words));
        BOOST_CHECK(KeyIO::IsValidPaymentAddressString(old));
    }
    SelectParams(CBaseChainParams::MAIN);
}

BOOST_AUTO_TEST_SUITE_END()
