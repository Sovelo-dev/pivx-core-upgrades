// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "test/test_pivx.h"
#include "net.h"
#include "net_processing.h"
#include "netmessagemaker.h"
#include "txmempool.h"

#include <boost/test/unit_test.hpp>

BOOST_FIXTURE_TEST_SUITE(net_blockrelay_tests, TestingSetup)

BOOST_AUTO_TEST_CASE(outbound_relay)
{
    CConnman::Options options;
    options.nSendBufferMaxSize = 1000000;
    connman->Init(options);
    auto test_address = [](uint32_t ip) {
        in_addr addr{};
        addr.s_addr = htonl(ip);
        return CAddress(CService(CNetAddr(addr), Params().GetDefaultPort()), NODE_NETWORK, GetTime());
    };
    const CAddress remote = test_address(0x0b070101);
    CNetMsgMaker maker(PROTOCOL_VERSION);
    std::atomic<bool> interrupt{false};
    // Use separate IDs from the peers in DoS_tests.
    NodeId id = 7100;
    enum class Scenario { Normal, QuietTx, QuietInv };
    for (auto scenario : {Scenario::Normal, Scenario::QuietTx, Scenario::QuietInv}) {
        ++id;
        const bool quiet = scenario != Scenario::Normal;
        CNode peer(id, NODE_NETWORK, 0, INVALID_SOCKET, remote, 0, 0);
        peer.m_block_relay_only = quiet;
        peerLogic->InitializeNode(&peer);
        BOOST_REQUIRE_EQUAL(peer.vSendMsg.size(), 2U);
        BOOST_REQUIRE(!peer.vSendMsg.back().empty());
        BOOST_CHECK_EQUAL(peer.vSendMsg.back().back(), quiet ? 0 : 1);

        auto receive = [&](CSerializedNetMsg payload) {
            peer.vProcessMsg.emplace_back(Params().MessageStart(), SER_NETWORK, PROTOCOL_VERSION);
            auto& msg = peer.vProcessMsg.back();
            msg.hdr = CMessageHeader(Params().MessageStart(), payload.command.c_str(), payload.data.size());
            msg.in_data = true;
            if (!payload.data.empty()) {
                msg.readData(reinterpret_cast<const char*>(payload.data.data()), payload.data.size());
            }
            memcpy(msg.hdr.pchChecksum, msg.GetMessageHash().begin(), CMessageHeader::CHECKSUM_SIZE);
            peer.nProcessQueueSize += CMessageHeader::HEADER_SIZE + payload.data.size();
            peerLogic->ProcessMessages(&peer, interrupt);
            BOOST_REQUIRE(peer.vProcessMsg.empty());
        };

        receive(CNetMsgMaker(INIT_PROTO_VERSION).Make(NetMsgType::VERSION, PROTOCOL_VERSION, uint64_t(NODE_NETWORK),
                           GetTime(), CAddress(), remote, uint64_t{42}, std::string(), 0, true));
        receive(maker.Make(NetMsgType::VERACK));
        BOOST_REQUIRE(peer.fSuccessfullyConnected);
        BOOST_CHECK_EQUAL(peer.fRelayTxes, !quiet);
        BOOST_CHECK_EQUAL(peer.fGetAddr, !quiet);

        if (quiet) {
            const CAddress other = test_address(0x0c070101);
            FastRandomContext rng;
            peer.PushAddress(other, rng);
            BOOST_CHECK(peer.vAddrToSend.empty());
            for (int type : {MSG_BLOCK, MSG_SPORK, MSG_CLSIG, MSG_TX, MSG_MASTERNODE_PING}) {
                peer.PushInventory(CInv(type, uint256()));
            }
            BOOST_CHECK(peer.setInventoryTxToSend.empty());
            BOOST_CHECK_EQUAL(peer.vInventoryBlockToSend.size(), 1U);
            BOOST_REQUIRE_EQUAL(peer.vInventoryTierTwoToSend.size(), 2U);
            BOOST_CHECK_EQUAL(peer.vInventoryTierTwoToSend[0].type, MSG_SPORK);
            BOOST_CHECK_EQUAL(peer.vInventoryTierTwoToSend[1].type, MSG_CLSIG);

            CMutableTransaction tx;
            tx.vin.resize(1);
            tx.vout.emplace_back(10000, CScript() << OP_TRUE);
            mempool.addUnchecked(tx.GetHash(), TestMemPoolEntryHelper().FromTx(tx));
            const CInv payment(MSG_TX, tx.GetHash());
            const size_t sent = peer.nSendSize;
            receive(maker.Make(NetMsgType::ADDR, std::vector<CAddress>{other}));
            receive(maker.Make(NetMsgType::GETADDR));
            receive(maker.Make(NetMsgType::MEMPOOL));
            receive(maker.Make(NetMsgType::FILTERLOAD, CBloomFilter(10, 0.01, 0, BLOOM_UPDATE_ALL)));
            receive(maker.Make(NetMsgType::GETDATA, std::vector<CInv>{payment}));
            receive(maker.Make(NetMsgType::INV, std::vector<CInv>{CInv(MSG_MASTERNODE_PING, tx.GetHash())}));
            BOOST_CHECK(connman->GetAddresses(0, 0, {}).empty());
            BOOST_CHECK(!peer.fSendMempool);
            BOOST_CHECK(!peer.fRelayTxes);
            BOOST_CHECK(peer.mapAskFor.empty());
            BOOST_CHECK_EQUAL(peer.nSendSize, sent);
            BOOST_CHECK(!peer.fDisconnect);
            // A mixed request should report only the missing spork.
            const CInv missing(MSG_SPORK, uint256());
            receive(maker.Make(NetMsgType::GETDATA, std::vector<CInv>{payment, missing}));
            const auto expected = maker.Make(NetMsgType::NOTFOUND, std::vector<CInv>{missing});
            BOOST_CHECK_EQUAL(peer.nSendSize, sent + CMessageHeader::HEADER_SIZE + expected.data.size());
            BOOST_CHECK(peer.vSendMsg.back() == expected.data);
            receive(maker.Make(NetMsgType::PING, uint64_t{123}));
            CNodeStats stats;
            peer.copyStats(stats, {});
            BOOST_CHECK(stats.mapSendBytesPerMsgCmd.count(NetMsgType::NOTFOUND));
            BOOST_CHECK_EQUAL(stats.mapSendBytesPerMsgCmd[NetMsgType::PONG], CMessageHeader::HEADER_SIZE + 8U);
            if (scenario == Scenario::QuietTx) {
                receive(maker.Make(NetMsgType::TX, tx));
            } else {
                receive(maker.Make(NetMsgType::INV, std::vector<CInv>{payment}));
            }
            BOOST_CHECK(peer.fDisconnect);
            mempool.clear();
        }
        CNodeStateStats state;
        BOOST_REQUIRE(GetNodeStateStats(id, state));
        BOOST_CHECK_EQUAL(state.nMisbehavior, 0);
        bool update_time = quiet;
        peerLogic->FinalizeNode(id, update_time);
        BOOST_CHECK_EQUAL(update_time, !quiet);
    }
}

BOOST_AUTO_TEST_SUITE_END()
