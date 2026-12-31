// Copyright (c) 2022 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#include "test/test_pivx.h"

#include "evo/deterministicmns.h"
#include "llmq/quorums_connections.h"
#include "netbase.h"
#include "streams.h"
#include "tiertwo/masternode_meta_manager.h"

#include <boost/test/unit_test.hpp>

BOOST_AUTO_TEST_SUITE(net_quorums_tests)

std::vector<CDeterministicMNCPtr> createMNList(unsigned int size)
{
    std::vector<CDeterministicMNCPtr> mns;
    for (size_t i = 0; i < size; i++) {
        CDeterministicMN dmn(i);
        uint256 newProTxHash;
        do {
            newProTxHash = g_insecure_rand_ctx.rand256();
        } while (std::find_if(mns.begin(), mns.end(),
                [&newProTxHash](CDeterministicMNCPtr mn){ return mn->proTxHash == newProTxHash; }) != mns.end());
        dmn.proTxHash = newProTxHash;
        mns.emplace_back(std::make_shared<const CDeterministicMN>(dmn));
    }
    return mns;
}

void checkQuorumRelayMembers(const std::vector<CDeterministicMNCPtr>& list, unsigned int expectedResSize)
{
    for (size_t i = 0; i < list.size(); i++) {
        const auto& set = llmq::GetQuorumRelayMembers(list, i);
        BOOST_CHECK_MESSAGE(set.size() == expectedResSize,
                            strprintf("size %d, expected ret size %d, ret size %d ", list.size(), expectedResSize, set.size()));
        BOOST_CHECK(set.count(list[i]->proTxHash) == 0);
    }
}

BOOST_FIXTURE_TEST_CASE(get_quorum_relay_members, BasicTestingSetup)
{
    size_t list_size = 2000;    // n
    size_t relay_memb = 10;     // floor(log2(n-1))

    std::vector<CDeterministicMNCPtr> masternodes = createMNList(list_size);

    // Test quorum sizes 2000 to 2
    while (true) {
        checkQuorumRelayMembers(masternodes, relay_memb);

        masternodes.resize(--list_size);
        if (list_size == 1) break;
        // n=2 is a special case (1 relay member)
        // Otherwise relay members are 1 + max(1, floor(log2(n-1))-1)
        else if (list_size == 2 ||
                (list_size > 4 && (1 << relay_memb) >= (int)list_size)) relay_memb--;
    }
}

BOOST_FIXTURE_TEST_CASE(address_kinds, BasicTestingSetup)
{
    using namespace llmq;
    BOOST_CHECK(GetAddrKind(LookupNumeric("192.0.2.1")) == AddrKind::IPV4);
    BOOST_CHECK(GetAddrKind(LookupNumeric("2001:db8::1")) == AddrKind::IPV6);
    BOOST_CHECK(GetAddrKind(LookupNumeric("::ffff:192.0.2.1")) == AddrKind::IPV4);
    BOOST_CHECK(GetAddrKind(LookupNumeric("127.0.0.1")) == AddrKind::IPV4);
    BOOST_CHECK(GetAddrKind(LookupNumeric("::1")) == AddrKind::IPV6);
    BOOST_CHECK(GetAddrKind(LookupNumeric("5wyqrzbvrdsumnok.onion")) == AddrKind::ONION);
}

BOOST_FIXTURE_TEST_CASE(quorum_connection_direction, BasicTestingSetup)
{
    using namespace llmq;
    const std::vector<CService> addresses{LookupNumeric("127.0.0.1"), LookupNumeric("::1"),
                                          LookupNumeric("5wyqrzbvrdsumnok.onion")};
    auto list = createMNList(6);
    for (size_t mode = 0; mode <= addresses.size(); ++mode) {
        // First use each kind alone, then two members of each kind.
        for (size_t i = 0; i < list.size(); ++i) {
            auto mn = std::make_shared<CDeterministicMN>(*list[i]);
            auto state = std::make_shared<CDeterministicMNState>();
            state->addr = addresses[mode == addresses.size() ? i / 2 : mode];
            mn->pdmnState = state;
            list[i] = mn;
        }
        for (bool active : {false, true}) {
            for (size_t i = 0; i < list.size(); ++i) {
                const auto outbound = GetQuorumConnections(list, i, active);
                const auto& self = list[i]->proTxHash;
                BOOST_CHECK(!outbound.count(self));
                for (size_t j = i + 1; j < list.size(); ++j) {
                    const auto& peer = list[j]->proTxHash;
                    const auto reverse = GetQuorumConnections(list, j, active);
                    BOOST_CHECK_EQUAL(outbound.count(peer) + reverse.count(self), 1U);
                    if (active && mode == addresses.size() && i / 2 != j / 2) {
                        BOOST_CHECK(reverse.count(self));
                    } else {
                        BOOST_CHECK_EQUAL(outbound.count(peer), DeterministicOutboundConnection(self, peer) == peer);
                    }
                }
            }
        }
    }
}

BOOST_AUTO_TEST_CASE(reachable_kinds)
{
    using namespace llmq;
    const auto v4 = AddrKind::IPV4;
    const auto v6 = AddrKind::IPV6;
    const auto onion = AddrKind::ONION;
    const int64_t now = 10000;
    const std::set<AddrKind> all{v4, v6, onion};
    BOOST_CHECK(ReachableKinds(v4, {}, now, false) == all);
    BOOST_CHECK(ReachableKinds(v6, {}, now) == std::set<AddrKind>{v6});
    BOOST_CHECK(ReachableKinds(onion, {{onion, 0}, {v4, now - 61 * 60}}, now) == std::set<AddrKind>{onion});
    const std::set<AddrKind> both{v4, v6};
    BOOST_CHECK(ReachableKinds(v4, {{v6, now - 59 * 60}, {v6, 0}}, now) == both);
    BOOST_CHECK(ReachableKinds(v4, {{v6, now - 60 * 60}}, now) == both);
    BOOST_CHECK(ReachableKinds(v4, {{v6, now - 3601}}, now) == std::set<AddrKind>{v4});
    BOOST_CHECK(ReachableKinds(v6, {{v4, now}, {onion, now}}, now) == all);
}

BOOST_FIXTURE_TEST_CASE(reachable_kind_after_address_change, BasicTestingSetup)
{
    using namespace llmq;
    const int64_t now = 10000;
    CMasternodeMetaInfo peer;
    CDeterministicMNState listed;
    listed.addr = LookupNumeric("127.0.0.1");
    peer.SetLastOutboundSuccess(now - 60, GetAddrKind(listed.addr));
    listed.addr = LookupNumeric("::1");
    const auto current = GetAddrKind(listed.addr);
    BOOST_REQUIRE(current == AddrKind::IPV6);
    peer.SetLastOutboundSuccess(now - 30); // Refresh the existing IPv4 connection.
    BOOST_CHECK(!ReachableKinds(AddrKind::IPV4, {peer.GetOutboundRecord()}, now).count(current));

    peer.SetLastOutboundSuccess(now, current);
    BOOST_CHECK(ReachableKinds(AddrKind::IPV4, {peer.GetOutboundRecord()}, now).count(current));

    CDataStream cache(SER_DISK, 0);
    cache << peer;
    CMasternodeMetaInfo restored;
    cache >> restored;
    BOOST_CHECK_EQUAL(restored.GetLastOutboundSuccess(), now);
    BOOST_CHECK(!restored.GetOutboundRecord().kind);
    BOOST_CHECK(!ReachableKinds(AddrKind::IPV4, {restored.GetOutboundRecord()}, now).count(current));
}

BOOST_AUTO_TEST_SUITE_END()
