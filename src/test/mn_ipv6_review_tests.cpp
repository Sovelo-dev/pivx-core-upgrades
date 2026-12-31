// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "activemasternode.h"
#include "bls/bls_wrapper.h"
#include "bls/key_io.h"
#include "evo/deterministicmns.h"
#include "evo/providertx.h"
#include "evo/specialtx_validation.h"
#include "net.h"
#include "netbase.h"
#include "util/system.h"

#include <boost/test/unit_test.hpp>
#include <limits>

BOOST_AUTO_TEST_SUITE(mn_ipv6_review_tests)

BOOST_FIXTURE_TEST_CASE(public_networks, BasicTestingSetup)
{
    const int mainPort = Params().GetDefaultPort();
    for (const auto& network : {CBaseChainParams::MAIN, CBaseChainParams::TESTNET}) {
        SelectParams(network);
        const int port = Params().GetDefaultPort();
        auto& consensus = const_cast<Consensus::Params&>(Params().GetConsensus());
        consensus.vUpgrades[Consensus::UPGRADE_V6_0].nActivationHeight = 1;
        auto check = [](int height, const CService& service, const std::string& reason) {
            CBlockIndex prev;
            prev.nHeight = height - 1;
            CMutableTransaction tx;
            tx.nVersion = CTransaction::TxVersion::SAPLING;
            tx.nType = CTransaction::TxType::PROUPSERV;
            ProUpServPL pl;
            pl.addr = service;
            // Leave the inputs hash empty so a valid address reaches the next check.
            SetTxPayload(tx, pl);
            CValidationState state;
            LOCK(cs_main);
            BOOST_CHECK(!CheckSpecialTx(tx, &prev, nullptr, state));
            BOOST_CHECK_EQUAL(state.GetRejectReason(), reason);
        };

        const auto ipv6 = LookupNumeric("2606:4700:4700::1111", port);
        const auto onion = LookupNumeric("pg6mmjiyjmcrsslvykfwnntlaru7p5svn6y2ymmju6nubxndf4pscryd.onion", port);
        BOOST_REQUIRE(onion.IsTor());
        for (const auto& addr : {ipv6, onion}) {
            check(std::numeric_limits<int>::max(), addr, "bad-protx-ipaddr");
        }
        consensus.vUpgrades[Consensus::UPGRADE_MN_ADDRESSES].nActivationHeight = 100;
        for (const auto& addr : {ipv6, onion}) {
            check(99, addr, "bad-protx-ipaddr");
            check(100, addr, "bad-protx-inputs-hash");
            check(100, CService(addr, port == mainPort ? mainPort + 1 : mainPort), "bad-protx-ipaddr-port");
        }
        const bool reachable = IsReachable(NET_ONION);
        SetReachable(NET_ONION, true);
        BOOST_CHECK(!CActiveDeterministicMasternodeManager::IsValidNetAddr(onion, 99));
        BOOST_CHECK(CActiveDeterministicMasternodeManager::IsValidNetAddr(onion, 100));
        BOOST_CHECK(!CActiveDeterministicMasternodeManager::IsValidNetAddr(LookupNumeric("5wyqrzbvrdsumnok.onion", port), 100));
        SetReachable(NET_ONION, false);
        BOOST_CHECK(!CActiveDeterministicMasternodeManager::IsValidNetAddr(onion, 100));
        SetReachable(NET_ONION, reachable);
        for (const auto* host : {"::1", "fe80::1", "fc00::1", "fd12::1", "2001:db8::1",
                                 "::ffff:192.168.1.1", "5wyqrzbvrdsumnok.onion"}) {
            check(100, LookupNumeric(host, port), "bad-protx-ipaddr");
        }
    }
    SelectParams(CBaseChainParams::MAIN);
}

BOOST_FIXTURE_TEST_CASE(own_address, TestingSetup)
{
    auto& consensus = const_cast<Consensus::Params&>(Params().GetConsensus());
    consensus.vUpgrades[Consensus::UPGRADE_V6_0].nActivationHeight = 1;
    consensus.vUpgrades[Consensus::UPGRADE_MN_ADDRESSES].nActivationHeight = 2;

    // Build an empty list for height one so Init stops after address discovery.
    CBlock block;
    const auto hash = block.GetHash();
    CBlockIndex tip;
    tip.pprev = chainActive.Tip();
    tip.nHeight = 1;
    tip.phashBlock = &hash;
    CValidationState state;
    BOOST_REQUIRE(deterministicMNManager->ProcessBlock(block, &tip, state, false));

    const int port = Params().GetDefaultPort();
    const auto ipv6 = LookupNumeric("2606:4700:4700::1111", port);
    const auto onion = LookupNumeric("5wyqrzbvrdsumnok.onion", port);
    const auto ipv4 = LookupNumeric("1.1.1.1", port);
    BOOST_CHECK(!CActiveDeterministicMasternodeManager::IsValidNetAddr(ipv6, 1));
    auto check = [&](const CService& expected) {
        CActiveDeterministicMasternodeManager manager;
        manager.Init(&tip);
        BOOST_CHECK_MESSAGE(manager.GetState() == manager.MASTERNODE_WAITING_FOR_PROTX, manager.GetStatus());
        BOOST_CHECK(manager.GetInfo()->service == expected);
    };
    const bool wasMasterNode = fMasterNode.exchange(true);
    BOOST_CHECK(AddLocal(ipv6, LOCAL_IF));
    check(ipv6);
    BOOST_CHECK(AddLocal(onion, LOCAL_MANUAL));
    check(ipv6);
    BOOST_CHECK(AddLocal(ipv4, LOCAL_IF));
    check(ipv4);
    RemoveLocal(ipv4);
    RemoveLocal(onion);
    RemoveLocal(ipv6);
    fMasterNode = wasMasterNode;
    SelectParams(CBaseChainParams::MAIN);
}

static CTransactionRef Registration(const CService& service, const CBLSPublicKey& operatorKey)
{
    CKey owner;
    owner.MakeNewKey(true);
    ProRegPL pl;
    pl.collateralOutpoint = COutPoint(UINT256_ZERO, 0);
    pl.addr = service;
    pl.keyIDOwner = owner.GetPubKey().GetID();
    pl.keyIDVoting = pl.keyIDOwner;
    pl.pubKeyOperator = operatorKey;
    CMutableTransaction tx;
    tx.nVersion = CTransaction::TxVersion::SAPLING;
    tx.nType = CTransaction::TxType::PROREG;
    SetTxPayload(tx, pl);
    return MakeTransactionRef(tx);
}

// The list of the main network with registrations in the block of height one.
BOOST_FIXTURE_TEST_CASE(registered_ipv6_on_main, TestingSetup)
{
    auto& consensus = const_cast<Consensus::Params&>(Params().GetConsensus());
    consensus.vUpgrades[Consensus::UPGRADE_V6_0].nActivationHeight = 1;
    auto& start = consensus.vUpgrades[Consensus::UPGRADE_MN_ADDRESSES].nActivationHeight;
    start = 2;

    const int port = Params().GetDefaultPort();
    // Reserved global space: routable for the program, but nobody has it.
    const auto registered = LookupNumeric("4000::1", port);
    const auto sameAddress = LookupNumeric("4000:0:0:0:0:0:0:1", port);
    const auto otherIPv6 = LookupNumeric("4000::2", port);
    const auto ipv4 = LookupNumeric("1.1.1.1", port);
    CBLSSecretKey key, key2;
    key.MakeNewKey();
    key2.MakeNewKey();

    CBlock block;
    block.vtx.emplace_back(MakeTransactionRef(CMutableTransaction()));
    block.vtx.emplace_back(Registration(registered, key.GetPublicKey()));

    // Two registrations with one IPv6 address in the same block.
    {
        CBlock twice(block);
        twice.nNonce = 7;
        twice.vtx.emplace_back(Registration(sameAddress, key2.GetPublicKey()));
        const auto hash = twice.GetHash();
        CBlockIndex index;
        index.pprev = chainActive.Tip();
        index.nHeight = 1;
        index.phashBlock = &hash;
        CValidationState state;
        BOOST_CHECK(!deterministicMNManager->ProcessBlock(twice, &index, state, true));
        BOOST_CHECK_EQUAL(state.GetRejectReason(), "bad-protx-dup-IP-address");
    }

    const auto hash = block.GetHash();
    CBlockIndex tip;
    tip.pprev = chainActive.Tip();
    tip.nHeight = 1;
    tip.phashBlock = &hash;
    CValidationState state;
    BOOST_REQUIRE(deterministicMNManager->ProcessBlock(block, &tip, state, false));
    BOOST_REQUIRE_EQUAL(deterministicMNManager->GetListForBlock(&tip).GetAllMNsCount(), 1U);

    const bool wasMasterNode = fMasterNode.exchange(true);
    auto check = [&](const std::string& expected, bool taken) {
        CActiveDeterministicMasternodeManager manager;
        BOOST_REQUIRE(manager.SetOperatorKey(bls::EncodeSecret(Params(), key)));
        manager.Init(&tip);
        BOOST_CHECK(!manager.IsReady());
        BOOST_CHECK_MESSAGE(manager.GetStatus().find(expected) != std::string::npos, manager.GetStatus());
        BOOST_CHECK_MESSAGE((manager.GetInfo()->service == registered) == taken,
                            expected + ", wanted " + (taken ? "own" : "foreign") + ": " + manager.GetInfo()->service.ToString());
    };

    // Not the owner of the address: IPv4 only, then with a different IPv6 address.
    BOOST_REQUIRE(AddLocal(ipv4, LOCAL_IF));
    check("does not match", false);
    BOOST_REQUIRE(AddLocal(otherIPv6, LOCAL_IF));
    check("does not match", false);

    // The owner takes it, although IPv4 is preferred. Then only the connection fails.
    BOOST_REQUIRE(AddLocal(registered, LOCAL_IF));
    check("connectivity check failed", true);

    // The owner does not take it when IPv6 is switched off, or before the start height.
    SetReachable(NET_IPV6, false);
    check("does not match", false);
    SetReachable(NET_IPV6, true);
    start = 3;
    check("does not match", false);
    start = Consensus::NetworkUpgrade::NO_ACTIVATION_HEIGHT;
    check("does not match", false);

    // IPv6 alone, without a start height: refused. The refused address stays in the
    // info as it did before this step, but the state is an error.
    RemoveLocal(ipv4);
    RemoveLocal(otherIPv6);
    check("Can't detect valid external address", true);
    RemoveLocal(registered);
    check("Can't detect valid external address", false);

    fMasterNode = wasMasterNode;
    SelectParams(CBaseChainParams::MAIN);
}

BOOST_AUTO_TEST_SUITE_END()
