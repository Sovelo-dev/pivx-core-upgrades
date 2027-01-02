// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"
#include "consensus/validation.h"
#include "crypto/common.h"
#include "masternodeman.h"
#include "netbase.h"
#include "netmessagemaker.h"
#include "privatebroadcast.h"
#include "random.h"
#include "utilstrencodings.h"
#include "utiltime.h"

#include <boost/test/unit_test.hpp>

BOOST_AUTO_TEST_SUITE(privatebroadcast_tests)

using Bytes = std::vector<unsigned char>;

static Bytes Frame(CSerializedNetMsg msg)
{
    CMessageHeader header(Params().MessageStart(), msg.command.c_str(), msg.data.size());
    memcpy(header.pchChecksum, Hash(msg.data.begin(), msg.data.end()).begin(), 4);
    Bytes bytes;
    CVectorWriter{SER_NETWORK, INIT_PROTO_VERSION, bytes, 0, header};
    bytes.insert(bytes.end(), msg.data.begin(), msg.data.end());
    return bytes;
}

static Bytes Version(int version = PROTOCOL_VERSION, bool relay = true)
{
    return Frame(CNetMsgMaker(INIT_PROTO_VERSION).Make("version", version, std::array<unsigned char, 76>{},
                                                       std::string{}, int32_t{1}, relay));
}

static Bytes Feed(PrivateConversation& talk, const Bytes& bytes, bool single = false)
{
    Bytes replies;
    for (size_t i = 0; i < bytes.size() && !talk.Failed() && !talk.Confirmed();) {
        auto n = talk.Receive(reinterpret_cast<const char*>(&bytes[i]), single ? 1 : bytes.size() - i);
        BOOST_REQUIRE(n || talk.Failed());
        i += n;
        auto reply = talk.TakeOutput();
        replies.insert(replies.end(), reply.begin(), reply.end());
    }
    return replies;
}

BOOST_FIXTURE_TEST_CASE(minimal_version, TestingSetup)
{
    const auto previous = GetMockTime();
    SetMockTime(1700000004);
    PrivateConversation talk(MakeTransactionRef());
    SetMockTime(previous);
    auto bytes = talk.TakeOutput();
    BOOST_REQUIRE_EQUAL(bytes.size(), 110U);
    Bytes version(4);
    WriteLE32(version.data(), PROTOCOL_VERSION);
    BOOST_CHECK_EQUAL(HexStr(Bytes(bytes.begin() + 24, bytes.begin() + 96)),
                      HexStr(version) + "000000000000000000f1536500000000" + std::string(104, '0'));
    BOOST_CHECK_EQUAL(HexStr(Bytes(bytes.end() - 6, bytes.end())), "000000000000");
}

BOOST_FIXTURE_TEST_CASE(conversation, TestingSetup)
{
    CNetMsgMaker maker(PROTOCOL_VERSION);
    const auto tx = MakeTransactionRef(CMutableTransaction{});
    const std::vector<CInv> inv{{MSG_TX, tx->GetHash()}};
    for (bool single : {false, true}) {
        PrivateConversation talk(tx);
        BOOST_REQUIRE_EQUAL(talk.TakeOutput().size(), 110U);
        BOOST_CHECK(Feed(talk, Version(), single) == Frame(maker.Make("verack")));
        for (const auto& cmd : {"sendaddrv2", "getsporks", "getaddr"})
            BOOST_CHECK(Feed(talk, Frame(maker.Make(cmd)), single).empty());
        BOOST_CHECK(Feed(talk, Frame(maker.Make("verack")), single) == Frame(maker.Make("inv", inv)));
        BOOST_CHECK(Feed(talk, Frame(maker.Make("ping", uint64_t{1})), single).empty());
        BOOST_CHECK(Feed(talk, Frame(maker.Make("inv", inv)), single).empty());
        auto reply = Feed(talk, Frame(maker.Make("getdata", inv)), single);
        auto expected = Frame(maker.Make("tx", *tx));
        BOOST_REQUIRE_EQUAL(reply.size(), expected.size() + 32);
        uint64_t nonce = ReadLE64(&reply[reply.size() - 8]);
        auto ping = Frame(maker.Make("ping", nonce));
        expected.insert(expected.end(), ping.begin(), ping.end());
        BOOST_CHECK(reply == expected);
        BOOST_CHECK(Feed(talk, Frame(maker.Make("pong", nonce + 1)), single).empty());
        BOOST_CHECK(!talk.Confirmed());
        BOOST_CHECK(Feed(talk, Frame(maker.Make("pong", nonce)), single).empty());
        BOOST_CHECK(talk.Confirmed());
    }
}

BOOST_FIXTURE_TEST_CASE(refusals, TestingSetup)
{
    CNetMsgMaker maker(PROTOCOL_VERSION);
    const auto tx = MakeTransactionRef(CMutableTransaction{});
    auto magic = Version(), checksum = Version();
    magic[0] ^= 1;
    checksum[20] ^= 1;
    auto oversized = Frame(maker.Make("other"));
    WriteLE32(&oversized[16], 100001);
    for (const auto& bad : {magic, checksum, oversized, Version(ActiveProtocol() - 1),
                            Version(PROTOCOL_VERSION, false), Frame(maker.Make("version", PROTOCOL_VERSION))}) {
        PrivateConversation talk(tx);
        talk.TakeOutput();
        BOOST_CHECK(Feed(talk, bad).empty());
        BOOST_CHECK(talk.Failed());
    }
    CInv target(MSG_TX, tx->GetHash());
    for (const auto& request : std::vector<std::vector<CInv>>{{}, {target, target},
            {{MSG_TX, GetRandHash()}}, {{MSG_BLOCK, tx->GetHash()}}}) {
        PrivateConversation talk(tx);
        talk.TakeOutput();
        Feed(talk, Version());
        Feed(talk, Frame(maker.Make("verack")));
        BOOST_REQUIRE(talk.WaitingForRequest());
        BOOST_CHECK(Feed(talk, Frame(maker.Make("getdata", request))).empty());
        BOOST_CHECK(talk.Failed());
    }
}

BOOST_FIXTURE_TEST_CASE(receivers, TestChain100Setup)
{
    CMasternodeMan manager;
    CNetAddr onion;
    BOOST_REQUIRE(onion.SetSpecial("pg6mmjiyjmcrsslvykfwnntlaru7p5svn6y2ymmju6nubxndf4pscryd.onion"));
    CService service(onion, 12345);
    auto add = [&](CService addr, int protocol, bool enabled) {
        CMasternode mn;
        mn.vin = CTxIn(COutPoint(GetRandHash(), 0));
        mn.addr = addr;
        mn.protocolVersion = protocol;
        mn.lastPing = CMasternodePing(mn.vin, chainActive.Tip()->GetBlockHash(), GetTime());
        mn.sigTime = mn.lastPing.sigTime - (enabled ? 8001 : 0);
        BOOST_REQUIRE(manager.Add(mn));
    };
    add(LookupNumeric("127.0.0.1:12345", 12345), PROTOCOL_VERSION, true);
    add(service, PROTOCOL_VERSION, true);
    add(service, PROTOCOL_VERSION, true);
    add(CService(onion, 12346), 70925, true);
    add(CService(onion, 12347), PROTOCOL_VERSION, false);
    BOOST_CHECK(manager.GetTorAddresses() == std::vector<CService>{service});
    bool reachable = IsReachable(NET_ONION);
    SetReachable(NET_ONION, true);
    BOOST_CHECK(AddLocal(service, LOCAL_MANUAL));
    BOOST_CHECK(manager.GetTorAddresses().empty());
    RemoveLocal(service);
    SetReachable(NET_ONION, reachable);
}

BOOST_FIXTURE_TEST_CASE(validation_only, TestChain100Setup)
{
    LOCK(cs_main);
    CMutableTransaction tx;
    const COutPoint coin(coinbaseTxns[0].GetHash(), 0);
    const CScript script = CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG;
    tx.vin.emplace_back(coin);
    tx.vout.emplace_back(11 * CENT, script);
    Bytes signature;
    BOOST_REQUIRE(coinbaseKey.Sign(SignatureHash(script, tx, 0, SIGHASH_ALL, 0, SIGVERSION_BASE), signature));
    signature.push_back(SIGHASH_ALL);
    tx.vin[0].scriptSig << signature;
    FlushStateToDisk();
    BOOST_REQUIRE(!pcoinsTip->HaveCoinInCache(coin));
    CValidationState state;
    BOOST_REQUIRE(AcceptToMemoryPool(mempool, state, MakeTransactionRef(tx), false, nullptr, false, false, false, true));
    BOOST_CHECK_EQUAL(mempool.size(), 0U);
    BOOST_CHECK(!pcoinsTip->HaveCoinInCache(coin));
}

BOOST_AUTO_TEST_SUITE_END()
