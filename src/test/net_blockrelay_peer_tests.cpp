// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "test/test_pivx.h"

#include "bloom.h"
#include "chainparams.h"
#include "net.h"
#include "net_processing.h"
#include "netmessagemaker.h"
#include "validation.h"

#include <chrono>
#include <future>
#include <thread>

#include <boost/test/unit_test.hpp>

namespace {

CAddress TestAddress(uint32_t ip)
{
    in_addr addr{};
    addr.s_addr = htonl(ip);
    return CAddress(CService(CNetAddr(addr), Params().GetDefaultPort()), NODE_NETWORK, GetTime());
}

void QueueMessage(CNode& peer, const CSerializedNetMsg& payload)
{
    LOCK(peer.cs_vProcessMsg);
    peer.vProcessMsg.emplace_back(Params().MessageStart(), SER_NETWORK, PROTOCOL_VERSION);
    auto& msg = peer.vProcessMsg.back();
    msg.hdr = CMessageHeader(Params().MessageStart(), payload.command.c_str(), payload.data.size());
    msg.in_data = true;
    if (!payload.data.empty()) {
        msg.readData(reinterpret_cast<const char*>(payload.data.data()), payload.data.size());
    }
    memcpy(msg.hdr.pchChecksum, msg.GetMessageHash().begin(), CMessageHeader::CHECKSUM_SIZE);
    peer.nProcessQueueSize += CMessageHeader::HEADER_SIZE + payload.data.size();
}

} // namespace

struct BlockRelayPeerSetup : public TestingSetup
{
    std::atomic<bool> interrupt{false};
    CNetMsgMaker maker{PROTOCOL_VERSION};

    BlockRelayPeerSetup()
    {
        CConnman::Options options;
        options.nSendBufferMaxSize = 1000000;
        connman->Init(options);
    }

    void Receive(CNode& peer, const CSerializedNetMsg& payload)
    {
        QueueMessage(peer, payload);
        peerLogic->ProcessMessages(&peer, interrupt);
    }

    void Handshake(CNode& peer)
    {
        peerLogic->InitializeNode(&peer);
        Receive(peer, CNetMsgMaker(INIT_PROTO_VERSION).Make(NetMsgType::VERSION, PROTOCOL_VERSION, uint64_t(NODE_NETWORK),
                          GetTime(), CAddress(), CAddress(), uint64_t{42}, std::string(), 0, true));
        Receive(peer, maker.Make(NetMsgType::VERACK));
        BOOST_REQUIRE(peer.fSuccessfullyConnected);
    }

    int Points(const CNode& peer)
    {
        CNodeStateStats state;
        BOOST_REQUIRE(GetNodeStateStats(peer.GetId(), state));
        return state.nMisbehavior;
    }

    uint64_t Sent(CNode& peer, const std::string& command)
    {
        CNodeStats stats;
        peer.copyStats(stats, {});
        const auto it = stats.mapSendBytesPerMsgCmd.find(command);
        return it == stats.mapSendBytesPerMsgCmd.end() ? 0 : it->second;
    }
};

BOOST_FIXTURE_TEST_SUITE(net_blockrelay_peer_tests, BlockRelayPeerSetup)

// Reading the numbers of a peer must not wait for a message of this peer that
// is still being handled.
BOOST_AUTO_TEST_CASE(peer_stats_while_a_message_waits)
{
    CNode peer(7200, ServiceFlags(NODE_NETWORK | NODE_BLOOM), 0, INVALID_SOCKET, TestAddress(0x0b080101), 0, 0, "", true);
    Handshake(peer);
    const CBloomFilter* const filter = peer.pfilter.get();
    QueueMessage(peer, maker.Make(NetMsgType::FILTERLOAD, std::vector<unsigned char>(MAX_BLOOM_FILTER_SIZE + 1),
                                  (unsigned int)1, (unsigned int)0, (unsigned char)BLOOM_UPDATE_NONE));

    std::future<void> message;
    std::future<void> stats;
    bool copied;
    {
        LOCK(cs_main);
        message = std::async(std::launch::async, [&] { peerLogic->ProcessMessages(&peer, interrupt); });
        while (WITH_LOCK(peer.cs_vProcessMsg, return !peer.vProcessMsg.empty();)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        // Give the message thread time to start.
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        stats = std::async(std::launch::async, [&] {
            CNodeStats copy;
            peer.copyStats(copy, {});
        });
        copied = stats.wait_for(std::chrono::seconds(30)) == std::future_status::ready;
    }
    message.get();
    stats.get();
    BOOST_CHECK(copied);

    // The filter is still refused as before.
    BOOST_CHECK_EQUAL(Points(peer), 100);
    BOOST_CHECK(peer.fDisconnect);
    BOOST_CHECK(peer.pfilter.get() == filter);
    connman->ClearBanned();
    bool update_time = false;
    peerLogic->FinalizeNode(peer.GetId(), update_time);
}

BOOST_AUTO_TEST_CASE(quiet_peer_mixed_requests)
{
    CNode peer(7201, ServiceFlags(NODE_NETWORK | NODE_BLOOM), 0, INVALID_SOCKET, TestAddress(0x0b090101), 0, 0);
    peer.m_block_relay_only = true;
    Handshake(peer);
    const CBloomFilter* const filter = peer.pfilter.get();
    const uint256 genesis = Params().GenesisBlock().GetHash();
    const uint256 unknown = uint256S("0x71");

    // Old, unknown and unwanted types cost nothing and get no answer.
    size_t sent = peer.nSendSize;
    Receive(peer, maker.Make(NetMsgType::INV, std::vector<CInv>{CInv(MSG_TXLOCK_REQUEST, unknown), CInv(MSG_TXLOCK_VOTE, unknown),
                                 CInv(MSG_FILTERED_BLOCK, unknown), CInv(9999, unknown), CInv(-1, unknown)}));
    Receive(peer, maker.Make(NetMsgType::GETDATA, std::vector<CInv>{CInv(MSG_FILTERED_BLOCK, genesis), CInv(9999, genesis)}));
    Receive(peer, maker.Make(NetMsgType::FILTERCLEAR));
    Receive(peer, maker.Make(NetMsgType::FILTERADD, std::vector<unsigned char>(MAX_SCRIPT_ELEMENT_SIZE + 1)));
    Receive(peer, maker.Make(NetMsgType::FILTERLOAD));
    Receive(peer, maker.Make(NetMsgType::QSENDRECSIGS, true));
    Receive(peer, maker.Make(NetMsgType::MNAUTH));
    BOOST_CHECK_EQUAL(peer.nSendSize, sent);
    BOOST_CHECK(peer.mapAskFor.empty());
    BOOST_CHECK(peer.pfilter.get() == filter);
    BOOST_CHECK(!peer.fRelayTxes);
    BOOST_CHECK(!peer.m_wants_recsigs);
    BOOST_CHECK(!peer.fDisconnect);
    BOOST_CHECK_EQUAL(Points(peer), 0);

    // Blocks go both ways.
    Receive(peer, maker.Make(NetMsgType::GETDATA, std::vector<CInv>{CInv(MSG_BLOCK, genesis)}));
    BOOST_CHECK(Sent(peer, NetMsgType::BLOCK) > 0);
    Receive(peer, maker.Make(NetMsgType::INV, std::vector<CInv>{CInv(MSG_BLOCK, unknown)}));
    const uint64_t asked = Sent(peer, NetMsgType::GETDATA);
    BOOST_CHECK(asked > 0);

    // A payment behind a block still ends the connection, and nothing more is asked.
    Receive(peer, maker.Make(NetMsgType::INV, std::vector<CInv>{CInv(MSG_BLOCK, uint256S("0x72")), CInv(MSG_TX, unknown)}));
    BOOST_CHECK(peer.fDisconnect);
    BOOST_CHECK_EQUAL(Sent(peer, NetMsgType::GETDATA), asked);
    BOOST_CHECK_EQUAL(Points(peer), 0);
    bool update_time = true;
    peerLogic->FinalizeNode(peer.GetId(), update_time);
    BOOST_CHECK(!update_time);
}

BOOST_AUTO_TEST_SUITE_END()
