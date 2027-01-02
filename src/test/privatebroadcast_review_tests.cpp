// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"
#include "consensus/validation.h"
#include "net.h"
#include "netmessagemaker.h"
#include "privatebroadcast.h"
#include "validation.h"

#include <algorithm>

#include <boost/test/unit_test.hpp>

BOOST_AUTO_TEST_SUITE(privatebroadcast_review_tests)

using Bytes = std::vector<unsigned char>;

static Bytes Frame(CSerializedNetMsg msg)
{
    CMessageHeader header(Params().MessageStart(), msg.command.c_str(), msg.data.size());
    const uint256 hash = Hash(msg.data.begin(), msg.data.end());
    memcpy(header.pchChecksum, hash.begin(), CMessageHeader::CHECKSUM_SIZE);
    Bytes bytes;
    CVectorWriter{SER_NETWORK, INIT_PROTO_VERSION, bytes, 0, header};
    bytes.insert(bytes.end(), msg.data.begin(), msg.data.end());
    return bytes;
}

static Bytes Version(const std::string& name = "/PIVX Core:6.0.0/", const Bytes& tail = {})
{
    auto msg = CNetMsgMaker(INIT_PROTO_VERSION).Make(NetMsgType::VERSION, PROTOCOL_VERSION,
            std::array<unsigned char, 76>{}, name, int32_t{1}, true);
    msg.data.insert(msg.data.end(), tail.begin(), tail.end());
    return Frame(std::move(msg));
}

static Bytes operator+(Bytes a, const Bytes& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// Everything that the node says after its own version message.
static Bytes Feed(PrivateConversation& talk, const Bytes& bytes)
{
    Bytes replies;
    for (size_t pos = 0; pos < bytes.size() && !talk.Failed() && !talk.Confirmed();) {
        const size_t used = talk.Receive(reinterpret_cast<const char*>(&bytes[pos]), bytes.size() - pos);
        BOOST_REQUIRE(used || talk.Failed());
        pos += used;
        replies = replies + talk.TakeOutput();
    }
    return replies;
}

static bool Contains(const Bytes& bytes, const Bytes& part)
{
    return std::search(bytes.begin(), bytes.end(), part.begin(), part.end()) != bytes.end();
}

struct TalkSetup : public TestingSetup {
    CNetMsgMaker maker{PROTOCOL_VERSION};
    const CTransactionRef tx{MakeTransactionRef(CMutableTransaction{})};
    const Bytes verack{Frame(maker.Make(NetMsgType::VERACK))};
    const Bytes getdata{Frame(maker.Make(NetMsgType::GETDATA, std::vector<CInv>{{MSG_TX, tx->GetHash()}}))};
    const Bytes payment{Frame(maker.Make(NetMsgType::TX, *tx))};
};

BOOST_FIXTURE_TEST_CASE(wrong_order_gives_no_payment, TalkSetup)
{
    const Bytes version = Version();
    const Bytes verackWithData = Frame(maker.Make(NetMsgType::VERACK, uint8_t{0}));
    for (const Bytes& bad : {getdata, verack, version + getdata, version + version, version + verackWithData,
                             version + verack + verack, version + verack + version}) {
        PrivateConversation talk(tx);
        talk.TakeOutput();
        BOOST_CHECK(!Contains(Feed(talk, bad), payment));
        BOOST_CHECK(talk.Failed());
        // Nothing wakes a talk that has ended.
        BOOST_CHECK_EQUAL(talk.Receive(reinterpret_cast<const char*>(version.data()), version.size()), 0U);
        BOOST_CHECK(talk.TakeOutput().empty());
    }

    // The payment goes out once, also when it is asked for twice. A pong before it confirms nothing.
    PrivateConversation talk(tx);
    talk.TakeOutput();
    Feed(talk, version + verack + Frame(maker.Make(NetMsgType::PONG, uint64_t{0})));
    BOOST_CHECK(talk.WaitingForRequest());
    BOOST_CHECK(Contains(Feed(talk, getdata), payment));
    BOOST_CHECK(Feed(talk, getdata).empty());
    BOOST_CHECK(talk.Failed());
}

BOOST_FIXTURE_TEST_CASE(version_of_a_masternode, TalkSetup)
{
    // A node of today adds the 32 bytes of its masternode challenge.
    PrivateConversation talk(tx);
    talk.TakeOutput();
    BOOST_CHECK(Feed(talk, Version(std::string(MAX_SUBVERSION_LENGTH, 'x'), Bytes(32, 7))) == verack);

    PrivateConversation tooLong(tx);
    tooLong.TakeOutput();
    BOOST_CHECK(Feed(tooLong, Version(std::string(MAX_SUBVERSION_LENGTH + 1, 'x'))).empty());
    BOOST_CHECK(tooLong.Failed());
}

BOOST_FIXTURE_TEST_CASE(bytes_are_counted_over_all_messages, TalkSetup)
{
    const Bytes version = Version();
    for (const size_t extra : {0, 1}) {
        PrivateConversation talk(tx);
        talk.TakeOutput();
        Feed(talk, version);
        size_t total = version.size();
        const Bytes ping = Frame(maker.Make(NetMsgType::PING, uint64_t{1}));
        while (total + 1000 < 100000) {
            BOOST_REQUIRE(Feed(talk, ping).empty());
            BOOST_REQUIRE(!talk.Failed());
            total += ping.size();
        }
        CSerializedNetMsg last;
        last.command = "other";
        last.data.resize(100000 - total - CMessageHeader::HEADER_SIZE + extra);
        Feed(talk, Frame(std::move(last)));
        BOOST_CHECK_EQUAL(talk.Failed(), extra == 1);
        // Not one byte more.
        const char more = 0;
        BOOST_CHECK_EQUAL(talk.Receive(&more, 1), 0U);
        BOOST_CHECK(talk.Failed());
    }
}

BOOST_FIXTURE_TEST_CASE(no_damaged_bit_gives_the_payment, TalkSetup)
{
    const Bytes good = Version() + verack + getdata;
    {
        PrivateConversation talk(tx);
        talk.TakeOutput();
        BOOST_REQUIRE(Contains(Feed(talk, good), payment));
    }
    for (size_t bit = 0; bit < good.size() * 8; ++bit) {
        Bytes bad = good;
        bad[bit / 8] ^= 1 << (bit % 8);
        PrivateConversation talk(tx);
        talk.TakeOutput();
        BOOST_CHECK_MESSAGE(!Contains(Feed(talk, bad), payment), "bit " << bit);
        BOOST_CHECK(!talk.Confirmed());
    }
}

BOOST_FIXTURE_TEST_CASE(a_look_changes_nothing, TestChain100Setup)
{
    LOCK(cs_main);
    const CScript script = CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG;
    const COutPoint coin(coinbaseTxns[0].GetHash(), 0);
    auto pay = [&](const CAmount& value, bool valid) {
        CMutableTransaction mtx;
        mtx.vin.emplace_back(coin);
        mtx.vout.emplace_back(value, script);
        Bytes signature;
        BOOST_REQUIRE(coinbaseKey.Sign(SignatureHash(script, mtx, 0, SIGHASH_ALL, 0, SIGVERSION_BASE), signature));
        signature.push_back(SIGHASH_ALL);
        mtx.vin[0].scriptSig << signature;
        if (!valid) mtx.vout[0].nValue -= 1;
        return MakeTransactionRef(mtx);
    };
    auto accept = [&](const CTransactionRef& ref, bool look, std::string& reason) EXCLUSIVE_LOCKS_REQUIRED(cs_main) {
        CValidationState state;
        const bool res = AcceptToMemoryPool(mempool, state, ref, false, nullptr, false, false, false, look);
        reason = state.GetRejectReason();
        return res;
    };
    std::string look, real;
    FlushStateToDisk();
    BOOST_REQUIRE(!pcoinsTip->HaveCoinInCache(coin));

    // A wrong signature gets the same answer from the look as from the real way.
    const auto wrong = pay(11 * CENT, false);
    BOOST_CHECK(!accept(wrong, true, look));
    BOOST_CHECK(!pcoinsTip->HaveCoinInCache(coin));
    BOOST_CHECK(!accept(wrong, false, real));
    BOOST_CHECK(!look.empty());
    BOOST_CHECK_EQUAL(look, real);

    // Two looks at payments of the same coin do not disturb each other, nor the real one after them.
    const auto first = pay(11 * CENT, true), second = pay(12 * CENT, true);
    BOOST_CHECK(accept(first, true, look));
    BOOST_CHECK(accept(second, true, look));
    BOOST_CHECK(accept(first, true, look));
    BOOST_CHECK_EQUAL(mempool.size(), 0U);
    BOOST_CHECK(accept(second, false, real));
    BOOST_CHECK_EQUAL(mempool.size(), 1U);

    // The look sees a payment that already waits, and leaves it and its coin alone.
    BOOST_CHECK(!accept(first, true, look));
    BOOST_CHECK_EQUAL(look, "txn-mempool-conflict");
    BOOST_CHECK(mempool.exists(second->GetHash()));
    BOOST_CHECK_EQUAL(mempool.size(), 1U);
    mempool.clear();
}

BOOST_AUTO_TEST_SUITE_END()
