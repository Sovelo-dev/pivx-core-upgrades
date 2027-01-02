// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "unifiedaddress.h"

#include "bech32.h"
#include "chainparams.h"
#include "streams.h"
#include "test/test_pivx.h"
#include "utilstrencodings.h"

#include <boost/test/unit_test.hpp>

BOOST_FIXTURE_TEST_SUITE(unifiedaddress_tests, BasicTestingSetup)

namespace {
using Bytes = std::vector<unsigned char>;
constexpr auto M = bech32::Encoding::BECH32M;
constexpr auto PARTS_ERROR = "Wrong parts";
constexpr auto NETWORK_ERROR = "Not a unified address of this network";
constexpr auto LETTER_ERROR = "Wrong letter or checksum";

// zcash-test-vectors unified_address (MIT or Apache 2.0).
const UnifiedParts parts1{
    {0x02, ParseHex("eee19641bc6b802f353eb793f728b17a277ef0358696a24a7122bc56537b229647f3810d27ce45227c6f39")},
};
const std::string text1 = "u187vrwl4ampyxd5m6aj38n4ndkmj8v6gs97hkt23aps3sn5k89a0gk2smluexgdprcrtm56ezc5c7tjwlrnnl79tjtrxmqd42c5mpyz7g";
const UnifiedParts parts2{
    {0x00, ParseHex("7bb83570b8fae146e03c5331a020b1e0892f631d")},
    {0x02, ParseHex("d8ef8293d26de832e7193f296ba1922d90f122c6135bc231eebd91efdb03b1a8606771cd4fd6480574d43e")},
};
const std::string text2 = "u1l8xunezsvhq8fgzfl7404m450nwnd76zshscn6nfys7vyz2ywyh4cc5daaq0c7q2su5lqfh23sp7fkf3kt27ve5948mzpfdvckzaect2jtte308mkwlycj2u0eac077wu70vqcetkxf";
const UnifiedParts parts3{
    {0x00, ParseHex("cad268758c5e71493066446b98e71df9d1d6a5ca")},
    {0x02, ParseHex("9f6e0bf90a18fc0b9b83ae9f23ad4358648638482b5def8975635b66fd8a708335f9235a3186ec0f033f84")},
    {0x03, ParseHex("cecbe5e689a453a3fe10ccf7617e6c1fb382819d7fc9200a1f42092ac84a30378f8c1fb90dff71a6d5042d")},
};
const std::string text3 = "u1pg2aaph7jp8rpf6yhsza25722sg5fcn3vaca6ze27hqjw7jvvhhuxkpcg0ge9xh6drsgdkda8qjq5chpehkcpxf87rnjryjqwymdheptpvnljqqrjqzjwkc2ma6hcq666kgwfytxwac8eyex6ndgr6ezte66706e3vaqrd25dzvzkc69kw0jgywtd0cmq52q5lkw6uh7hyvzjse8ksx";
const UnifiedParts parts4{
    {0x02, ParseHex("99ae333db1074fca1a6a94bed3ea548c1db2512dfbe75af9e84c162260b4813bb6bdb4443969daa5713ff1")},
    {0x03, ParseHex("cdf7fed0d0822fd849cffb20a4d5ee701ad8141e66d81ddfabf87875117c05092240603c546b8dc187cd8c")},
    {0xFFFC, ParseHex("657b43ee8da645443814cc7329f3e9b4e54c236c29af3923101756d9fa4bd0f7d2ddaacb6b0f86a2658e0a07a05ac5b950051cd24c47a88d13d659ba2a46ca1830816d09cd7646f76f716abec5de")},
};
const std::string text4 = "u1xdrenc94696j8clxa2xnkdg8xd5t3y8s24urctyxu87vggv0u46qr4lkpnh7gqqdev9wwugt6xkv8c8du8ufhfl8nfjnzusf6cw20wpm85hlshmnmj2lkyhka9rua7qw7kr0xeajk7y2rlsuwl6z6l5l3wq3v6rrqt9e8zy7sc7pww45jznrj4xy6h9rp4kjy5xtl5upr30u4cyk58kv3t80k3p8w97k3e345h7avmjylxakx6sgyk5ss8th5kqay50ewav62eeep7tghzejaflsdstpwz55haex398jqpq27007me2";

libzcash::SaplingPaymentAddress Shield(const Bytes& bytes)
{
    CDataStream stream(bytes, SER_NETWORK, PROTOCOL_VERSION);
    libzcash::SaplingPaymentAddress addr;
    stream >> addr;
    return addr;
}

void Reject(const std::string& str, const std::string& expected)
{
    UnifiedAddress address;
    std::string error;
    BOOST_CHECK(!DecodeUnifiedAddress(str, Params(), address, error));
    BOOST_CHECK_EQUAL(error, expected);
}

std::string WithChecksum(const Bytes& mixed, const std::string& name)
{
    Bytes words;
    ConvertBits<8, 5, true>([&](unsigned char c) { words.push_back(c); }, mixed.begin(), mixed.end());
    return bech32::Encode(name, words, M);
}

// Build test inputs without applying the writer's part checks.
std::string Wrap(Bytes raw, const std::string& inner = "ptu", const std::string& outer = "ptu")
{
    const size_t size = raw.size() + 16;
    raw.insert(raw.end(), inner.begin(), inner.end());
    raw.resize(size);
    BOOST_REQUIRE(F4Jumble(raw));
    return WithChecksum(raw, outer);
}

Bytes Part(uint32_t type, const Bytes& value)
{
    CDataStream stream(SER_NETWORK, PROTOCOL_VERSION);
    WriteCompactSize(stream, type);
    stream << value;
    return Bytes(stream.begin(), stream.end());
}

Bytes Join(Bytes a, const Bytes& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
} // namespace

BOOST_AUTO_TEST_CASE(jumble)
{
    // zcash-test-vectors f4jumble (MIT or Apache 2.0).
    const std::pair<Bytes, Bytes> vectors[] = {
        {ParseHex("5d7a8f739a2d9e945b0ce152a8049e294c4d6e66b164939daffa2ef6ee6921481cdd86b3cc4318d9614fc820905d042b"),
         ParseHex("0304d029141b995da5387c125970673504d6c764d91ea6c082123770c7139ccd88ee27368cd0c0921a0444c8e5858d22")},
        {ParseHex("25c9a138f49b1a537edcf04be34a9851a7af9db6990ed83dd64af3597c04323ea51b0052ad8084a8b9da948d320dadd64f5431e61ddf658d24ae67c22c8d1309131fc00fe7f235734276d38d47f1e191e00c7a1d48af046827591e9733a97fa6b679f3dc601d008285edcbdae69ce8fc1be4aac00ff2711ebd931de518856878f7"),
         ParseHex("7508a3a146714f229db91b543e240633ed57853f6451c9db6d64c6e86af1b88b28704f608582c53c51ce7d5b8548827a971d2b98d41b7f6258655902440cd66ee11e84dbfac7d2a43696fd0468810a3d9637c3fa58e7d2d341ef250fa09b9fb71a78a41d389370138a55ea58fcde779d714a04e0d30e61dc2d8be0da61cd684509")},
    };
    for (const auto& v : vectors) {
        auto plain = v.first;
        auto mixed = v.second;
        BOOST_REQUIRE(F4Jumble(plain));
        BOOST_CHECK(plain == v.second);
        BOOST_REQUIRE(F4JumbleInv(mixed));
        BOOST_CHECK(mixed == v.first);
    }
    for (size_t n = 37; n <= 513; ++n) {
        Bytes data(n);
        for (size_t i = 0; i < n; ++i) data[i] = i & 255;
        const auto original = data;
        const bool valid = n >= 38 && n <= 512;
        BOOST_CHECK_EQUAL(F4Jumble(data), valid);
        BOOST_CHECK_EQUAL(F4JumbleInv(data), valid);
        BOOST_CHECK(data == original);
    }
}

BOOST_AUTO_TEST_CASE(zcash_vectors)
{
    const std::pair<UnifiedParts, std::string> vectors[] = {
        {parts1, text1}, {parts2, text2}, {parts3, text3}, {parts4, text4}
    };
    for (const auto& v : vectors) {
        BOOST_CHECK_EQUAL(EncodeUnifiedParts(v.first, "u"), v.second);
        UnifiedParts parsed;
        std::string error;
        BOOST_REQUIRE(DecodeUnifiedParts(v.second, "u", parsed, error));
        BOOST_CHECK(parsed == v.first);
        BOOST_CHECK_EQUAL(EncodeUnifiedParts(parsed, "u"), v.second);
    }
}

BOOST_AUTO_TEST_CASE(pivx_vectors)
{
    // Independent ZIP 316 examples for PIVX (MIT).
    const UnifiedParts script{{1, parts2.at(0)}, {2, parts2.at(2)}};
    const UnifiedParts shield{{2, parts2.at(2)}};
    const UnifiedParts key{{0, parts2.at(0)}};
    const UnifiedParts pools{{2, parts3.at(2)}, {3, parts3.at(3)}};
    const struct {
        std::string network;
        UnifiedParts parts;
        std::string text;
    } vectors[] = {
        {CBaseChainParams::MAIN, parts2,
         "ptu1cla5jt7t4x47kne28f93wah3kuundqw8gzmunl0f8r5m7d5xvqnn69v7fgzje6sq8zd3cjlk3uug9w9hr2rvq56a75kgaa4sy6dut7eczfzk9x9hd8s54x0zjp46a4gcvup32xss98a"},
        {CBaseChainParams::TESTNET, parts2,
         "ptutest1uval5dzevrh0r30uef2q9dplyeg3hfgz4nq4q87nreyaudgf4qv0esk5l2r258zfmtx0najsrrlhmwrckp75xd2vsndtnnexvs3gzu5xddsnmnnzvxl2rjdna7fafdtu7g9n6ft4gaq"},
        {CBaseChainParams::REGTEST, parts2,
         "pturegtest178dg8t9htysvehjc6f6tpc0set06cwj7aae8texp0uqawfuh64ja7f5tc4a2jtlmzgzffupnrzujwk0pzvgzu5l3mt8022s2ze7k0ds7mev75luyhad5j2a2hxpcz259n92m5r7t275"},
        {CBaseChainParams::MAIN, script,
         "ptu1fs9pea4ndfw73wnxx90shnmwc5tnjjcwtvle0ayzelgq65v5sla65l2khgdm90knc2de0ca8rfs64cxj59pacvjuag77adawsu2dneph3zark0mxjs7mmysurhl0he4k4xcp27jt6du"},
        {CBaseChainParams::MAIN, shield,
         "psu12thypjx6gsgpzu0eretn08ruf2ekfg5r4rdktq890w8grzf77g2eglrppjwzj372wl8z7zfac7hyhs9fu3u97cnzc96yzm57agxhv0yy"},
        {CBaseChainParams::TESTNET, shield,
         "psutest1h2x4vnrk7cddkqx5ztn9uvg2h5yrn6u3c2n268zvdstfkmzjepkq798yfaxtlt0cdr6l42clgq6ajjh0kzv6a0fyrz42ns29y5d9mku6"},
        {CBaseChainParams::REGTEST, shield,
         "psuregtest1l7x7t9zgx5wpmldmktvuwc04phr36z3x4kdtruushddpu5spaxec8xagn55krun94c6cv2f5d3yrke0t2nhjx9waratp0vzngca26eg6"},
        {CBaseChainParams::MAIN, key,
         "ptu1p4cqg3qfkk0tt7xlc8eyvu9plqvte4e27jkmhh8vcann8catupnr97djxrhfv4lxy59"},
        {CBaseChainParams::MAIN, pools,
         "psu1xq3a0n5ef75sztlmmk0usdsqjvyj43qn7sh3lau8z9syuqmc6yvmdhxnctlnn7u0t4kkxpw7y9ecuggjczg8tjqs077y0spthmam9tgpn8f0c8ntg2g6wu602yrukldpcnpng6yuz2md7z2dvqxes3wtptkxy0g47n5a5juuncufltmf"},
        {CBaseChainParams::MAIN, parts3,
         "ptu1tppwpzex3veyup2h87234t7klqaklhnfh6hc7rxp5atftx7phcu5ps6hlx2eugygg423newm7laqm9yf54dqk4nmjzycdr484qzn6cwe8h28e647kn7t5g32falgdznxqxx79jvl08q9k92tcfwk8rgd3k9ar740rkz79zeqljj3860u4h0e3677ptgfz4s8jewt3qjna6pewu8dzja"},
    };
    for (const auto& v : vectors) {
        const auto params = CreateChainParams(v.network);
        const auto name = v.text.substr(0, v.text.find('1'));
        UnifiedParts parsed;
        std::string error;
        BOOST_REQUIRE(DecodeUnifiedParts(v.text, name, parsed, error));
        BOOST_CHECK(parsed == v.parts);
        UnifiedAddress built;
        CTxDestination dest;
        if (parsed.count(0)) dest = CKeyID(uint160(parsed.at(0)));
        if (parsed.count(1)) dest = CScriptID(uint160(parsed.at(1)));
        if (parsed.count(2)) BOOST_REQUIRE(built.AddShield(Shield(parsed.at(2))));
        if (parsed.count(0) || parsed.count(1)) BOOST_REQUIRE(built.AddTransparent(dest));
        if (!parsed.count(3)) BOOST_CHECK_EQUAL(EncodeUnifiedAddress(built, *params), v.text);

        for (const auto& str : {v.text, ToUpper(v.text)}) {
            BOOST_CHECK(HasUnifiedName(str, *params));
            UnifiedAddress address;
            BOOST_REQUIRE(DecodeUnifiedAddress(str, *params, address, error));
            BOOST_CHECK(address.GetTransparent() == dest);
            BOOST_CHECK(address.GetShield() == built.GetShield());
            BOOST_CHECK_EQUAL(address.CountUnknown(), parsed.count(3));
            BOOST_CHECK_EQUAL(EncodeUnifiedAddress(address, *params), v.text);
        }
        auto mixed = v.text;
        mixed[0] = 'P';
        UnifiedAddress address;
        BOOST_CHECK(!DecodeUnifiedAddress(mixed, *params, address, error));
        BOOST_CHECK_EQUAL(error, LETTER_ERROR);
        if (v.network != CBaseChainParams::MAIN) Reject(v.text, NETWORK_ERROR);
    }
}

BOOST_AUTO_TEST_CASE(single_character_and_bit_changes)
{
    UnifiedParts parsed;
    std::string error;
    const std::string alphabet = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";
    for (size_t i = 2; i < text1.size(); ++i) {
        auto changed = text1;
        changed.erase(i, 1);
        BOOST_CHECK(!DecodeUnifiedParts(changed, "u", parsed, error));
        for (const char c : alphabet) {
            if (c == text1[i]) continue;
            changed = text1;
            changed[i] = c;
            BOOST_CHECK(!DecodeUnifiedParts(changed, "u", parsed, error));
        }
    }

    const auto words = bech32::Decode(text1, M).second;
    Bytes mixed;
    BOOST_REQUIRE((ConvertBits<5, 8, false>([&](unsigned char c) { mixed.push_back(c); }, words.begin(), words.end())));
    BOOST_REQUIRE_EQUAL(mixed.size(), 61U);
    for (size_t i = 0; i < mixed.size() * 8; ++i) {
        auto changed = mixed;
        changed[i / 8] ^= 1 << (i % 8);
        BOOST_CHECK(!DecodeUnifiedParts(WithChecksum(changed, "u"), "u", parsed, error));
    }
}

BOOST_AUTO_TEST_CASE(length_limits)
{
    UnifiedParts parts = parts1;
    parts[0xfffd] = Bytes(445);
    const auto str = EncodeUnifiedParts(parts, "psu");
    BOOST_REQUIRE_EQUAL(str.size(), 830U);
    UnifiedAddress address;
    std::string error;
    BOOST_REQUIRE(DecodeUnifiedAddress(str, Params(), address, error));
    BOOST_CHECK_EQUAL(address.CountUnknown(), 1U);
    BOOST_CHECK_EQUAL(EncodeUnifiedAddress(address, Params()), str);
    parts[0xfffd].push_back(0);
    BOOST_CHECK(EncodeUnifiedParts(parts, "psu").empty());

    // Same parts with 446 zero bytes, mixed separately with Python hashlib (ZIP 316).
    const auto oversized = ParseHex(
        "411b4ee754f611fe24b20146644e3f70d2ee5a8ad807ce6c24e04913d1008e8332019da4500b2e099004fa57cc453418"
        "4142c78e2d8711dbad6cee98d5aa323fdd0beaa7d2690a5e59a292e06d862e968a14c1d3aff11150360982845b2104eb"
        "be245e290140892a87b6c5e9647c10e85dbeaf7c96b2d3a88c5dfc683e5a51f1bebc349434efd8bdb64f7fbc12f08c27"
        "79cfc97e1a6d0daca917d9c4a2887ccb2071f912f10f7e0e2b45143ae72e87538fa1bd3b5fccbbddaabef1b0ca05e73d"
        "515bbb0e234dbb0bc6f47c4e9842061d9374a210c64da5145786c20c25e4b609662dc0a56d53461a284ba61dc5ae0995"
        "921868e4601f0ef0ce5c415454777b7c4dab4772c83e0cf18095a2b6eb67cb7718cb9aaac853a1c6c140d2474d0ff175"
        "d7dbdfbcf891a1a31d857f9d69c4efc8bb667164b118fdbc45d2a154e221c58dc55ce7d146f7992e268cd033fccd0e8d"
        "dab6d249711902625c22a36b25588a91e123c58bc252d45dfe81a58a684f68477b800f548651699b5dec0961d0250580"
        "838ae1391fc6ef9748cb209d14cf4d6f501f9b37e867349748e1f17dccd28cba59604d5f415e5b921cd910c759af1153"
        "274de0163d842ecf08eea038f1ede69ebd10529bef5b1be04af0300dc5bfe259e0b71accc72c74c527b654a48923d008"
        "8236109405be06afdd1abb5f415d80d9cf6564a5441b234cc35809384281b0eaba");
    BOOST_REQUIRE_EQUAL(oversized.size(), 513U);
    Reject(WithChecksum(oversized, "psu"), "Wrong length");
    for (size_t n : {0, 16, 37}) Reject(WithChecksum(Bytes(n), "psu"), "Wrong length");
    BOOST_CHECK(EncodeUnifiedParts({}, "psu").empty());
    BOOST_CHECK(EncodeUnifiedAddress(UnifiedAddress{}, Params()).empty());
}

BOOST_AUTO_TEST_CASE(names_and_encoding)
{
    Reject(text1, NETWORK_ERROR);
    Reject("ps1ra969yfhvhp73rw5ak2xvtcm9fkuqsnmad7qln79mphhdrst3lwu9vvv03yuyqlh42p42st47qd", NETWORK_ERROR);
    BOOST_CHECK(!HasUnifiedName("psu", Params()));
    BOOST_CHECK(!HasUnifiedName("ptu11q", Params()));
    BOOST_CHECK(HasUnifiedName("PTU1", Params()));
    const auto raw = Part(2, parts1.at(2));
    Reject(Wrap(raw, "psutest", "psu"), "Wrong name inside the address");
    Reject(Wrap(raw, std::string("psu") + std::string(12, 0) + "x", "psu"), "Wrong name inside the address");
    const auto str = EncodeUnifiedParts(parts1, "psu");
    auto words = bech32::Decode(str, M).second;
    BOOST_REQUIRE_EQUAL(words.size(), 98U);
    Reject(bech32::Encode("psu", words), LETTER_ERROR);
    words.back() |= 1;
    Reject(bech32::Encode("psu", words, M), LETTER_ERROR);
    words.back() ^= 1;
    words.push_back(0);
    Reject(bech32::Encode("psu", words, M), LETTER_ERROR);

    UnifiedAddress address;
    std::string error;
    BOOST_REQUIRE(DecodeUnifiedAddress(Wrap(raw), Params(), address, error));
    BOOST_CHECK_EQUAL(EncodeUnifiedAddress(address, Params()), str);
    for (uint32_t type : {0, 1}) {
        const auto wrong = EncodeUnifiedParts({{type, parts2.at(0)}}, "psu");
        BOOST_REQUIRE(!wrong.empty());
        Reject(wrong, PARTS_ERROR);
        BOOST_CHECK(!DecodeUnifiedAddress(wrong, Params(), address, error));
        BOOST_CHECK_EQUAL(EncodeUnifiedAddress(address, Params()), str);
    }
}

BOOST_AUTO_TEST_CASE(compact_sizes_and_order)
{
    const auto key = Part(0, parts2.at(0));
    const auto shield = Part(2, parts1.at(2));
    for (const auto& header : {"fd000014", "00fd1400", "fe0100000214", "00fe01000002", "0015"}) {
        Reject(Wrap(Join(ParseHex(header), parts2.at(0))), PARTS_ERROR);
    }
    Reject(Wrap(Join(key, {5})), PARTS_ERROR);
    Reject(Wrap(Join(key, {0xfd, 1})), PARTS_ERROR);
    Reject(Wrap(Join(key, key)), PARTS_ERROR);
    Reject(Wrap(Join(shield, key)), PARTS_ERROR);
    Reject(Wrap(Join(key, Part(1, parts2.at(0)))), PARTS_ERROR);
    Reject(Wrap(Join(shield, Part(4, Bytes(32)))), PARTS_ERROR);
    BOOST_CHECK(EncodeUnifiedParts({{0, Bytes(20)}, {1, Bytes(20)}}, "ptu").empty());
    BOOST_CHECK(EncodeUnifiedParts({{4, Bytes(32)}}, "ptu").empty());
    BOOST_CHECK(EncodeUnifiedParts({{0x2000001, Bytes(20)}}, "psu").empty());

    for (uint32_t type : {0, 1, 2, 3}) {
        const int len = type < 2 ? 20 : 43;
        for (int size : {len - 1, len + 1}) {
            Bytes value = type < 2 ? parts2.at(0) : parts1.at(2);
            value.resize(size);
            Reject(Wrap(Join(Part(type, value), Part(5, Bytes(20)))), PARTS_ERROR);
            BOOST_CHECK(EncodeUnifiedParts({{type, value}, {5, Bytes(20)}}, "ptu").empty());
        }
    }
}

BOOST_AUTO_TEST_CASE(unknown_parts)
{
    const auto shield = Part(2, parts1.at(2));
    for (uint32_t type = 0xe0; type <= 0xfc; ++type) {
        Reject(Wrap(Join(shield, Part(type, Bytes(4)))), "This address needs a newer version of the program");
        BOOST_CHECK(EncodeUnifiedParts({{2, parts1.at(2)}, {type, Bytes(4)}}, "psu").empty());
    }
    for (uint32_t type = 0xc0; type <= 0xdf; ++type) {
        Reject(Wrap(Part(type, Bytes(20))), PARTS_ERROR);
        BOOST_CHECK(EncodeUnifiedParts({{type, Bytes(20)}}, "psu").empty());
    }
    const UnifiedParts future{{5, Bytes(20)}, {0xbf, {}}, {0xc0, {1}}, {0xdf, {2}}, {0xfd, {}}, {0x2000000, {3}}};
    for (const auto& parts : {future, parts4}) {
        const auto str = EncodeUnifiedParts(parts, "psu");
        UnifiedAddress address;
        std::string error;
        BOOST_REQUIRE(DecodeUnifiedAddress(str, Params(), address, error));
        BOOST_CHECK_EQUAL(address.CountUnknown(), parts.size() - parts.count(2));
        BOOST_CHECK_EQUAL(EncodeUnifiedAddress(address, Params()), str);
    }
}

BOOST_AUTO_TEST_CASE(receiver_validation)
{
    UnifiedAddress address;
    BOOST_CHECK(!address.AddTransparent(CNoDestination()));
    BOOST_CHECK(!address.AddTransparent(CExchangeKeyID()));
    BOOST_REQUIRE(address.AddTransparent(CKeyID()));
    BOOST_CHECK(!address.AddTransparent(CKeyID()));
    BOOST_CHECK(!address.AddTransparent(CScriptID()));
    const auto& valid = parts1.at(2);
    auto badDiversifier = valid;
    std::fill_n(badDiversifier.begin(), 11, 0);
    badDiversifier[0] = 1;
    auto neutral = Bytes(32);
    neutral[0] = 1;
    const auto orderTwo = ParseHex("00000000fffffffffe5bfeff02a4bd5305d8a10908d83933487d9d2953a7ed73");
    const Bytes d(valid.begin(), valid.begin() + 11);
    for (const auto& bad : {badDiversifier, Join(d, neutral), Join(d, Bytes(32, 0xff)), Join(d, orderTwo)}) {
        BOOST_REQUIRE_EQUAL(bad.size(), 43U);
        BOOST_CHECK(!address.AddShield(Shield(bad)));
        BOOST_CHECK(EncodeUnifiedParts({{2, bad}}, "psu").empty());
        Reject(Wrap(Part(2, bad), "psu", "psu"), PARTS_ERROR);
    }
    BOOST_REQUIRE(address.AddShield(Shield(valid)));
    BOOST_CHECK(!address.AddShield(Shield(parts2.at(2))));
    BOOST_CHECK(address.GetShield() == Shield(valid));
}

BOOST_AUTO_TEST_SUITE_END()
