// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#include "test/test_pivx.h"

#include "clientversion.h"
#include "llmq/quorums_connections.h"
#include "netbase.h"
#include "streams.h"
#include "tiertwo/masternode_meta_manager.h"

#include <boost/test/unit_test.hpp>

#include <limits>

using namespace llmq;

BOOST_FIXTURE_TEST_SUITE(masternode_meta_kind_tests, BasicTestingSetup)

static const int64_t NOW = 1800000000;

static std::set<AddrKind> ReachableFromIPv4(CMasternodeMetaMan& man, const uint256& hash)
{
    return ReachableKinds(AddrKind::IPV4, {man.GetMetaInfo(hash)->GetOutboundRecord()}, NOW);
}

BOOST_AUTO_TEST_CASE(restart_of_the_whole_cache)
{
    const std::set<AddrKind> onlyOwn{AddrKind::IPV4};
    const std::set<AddrKind> both{AddrKind::IPV4, AddrKind::IPV6};
    const uint256 hash = uint256S("41");

    CMasternodeMetaMan man;
    man.GetMetaInfo(hash)->SetLastOutboundAttempt(NOW - 20);
    man.GetMetaInfo(hash)->SetLastOutboundSuccess(NOW - 10, AddrKind::IPV6);
    BOOST_CHECK(ReachableFromIPv4(man, hash) == both);

    // The file holds what it always held: no byte for the kind.
    CDataStream file(SER_DISK, CLIENT_VERSION);
    file << man;
    CDataStream old(SER_DISK, CLIENT_VERSION);
    old << std::string("CMasternodeMetaMan-Version-2");
    WriteCompactSize(old, 1);
    old << hash << int64_t(NOW - 20) << int64_t(NOW - 10);
    BOOST_CHECK_EQUAL(file.str(), old.str());

    // A file of an older program loads. The time is there, the kind is not.
    CMasternodeMetaMan restarted;
    old >> restarted;
    BOOST_CHECK_EQUAL(restarted.GetMetaInfo(hash)->GetLastOutboundAttempt(), NOW - 20);
    BOOST_CHECK_EQUAL(restarted.GetMetaInfo(hash)->GetLastOutboundSuccess(), NOW - 10);
    BOOST_CHECK(ReachableFromIPv4(restarted, hash) == onlyOwn);

    // A renewal of the time alone must not invent a kind.
    restarted.GetMetaInfo(hash)->SetLastOutboundSuccess(NOW);
    BOOST_CHECK(ReachableFromIPv4(restarted, hash) == onlyOwn);
    restarted.GetMetaInfo(hash)->SetLastOutboundSuccess(NOW, AddrKind::IPV6);
    BOOST_CHECK(ReachableFromIPv4(restarted, hash) == both);
}

BOOST_AUTO_TEST_CASE(failed_attempt_forgets_the_kind)
{
    const std::set<AddrKind> onlyOwn{AddrKind::IPV4};
    const uint256 hash = uint256S("42");
    CMasternodeMetaMan man;
    man.GetMetaInfo(hash)->SetLastOutboundSuccess(NOW, AddrKind::ONION);
    man.GetMetaInfo(hash)->SetLastOutboundSuccess(0);
    BOOST_CHECK(ReachableFromIPv4(man, hash) == onlyOwn);
    // A later time without a new authentication does not bring it back.
    man.GetMetaInfo(hash)->SetLastOutboundSuccess(NOW);
    BOOST_CHECK(ReachableFromIPv4(man, hash) == onlyOwn);
}

BOOST_AUTO_TEST_CASE(hostile_times_and_copies)
{
    const std::set<AddrKind> onlyOwn{AddrKind::IPV4};
    // Times that only a damaged file can hold.
    for (const int64_t t : {std::numeric_limits<int64_t>::min(), int64_t(-1), int64_t(0)}) {
        BOOST_CHECK(ReachableKinds(AddrKind::IPV4, {{AddrKind::IPV6, t}}, NOW) == onlyOwn);
        // Near the start of the clock the window reaches below zero.
        BOOST_CHECK(ReachableKinds(AddrKind::IPV4, {{AddrKind::IPV6, t}}, 10) == onlyOwn);
    }

    // One member that was reached opens only its own kind.
    const std::set<AddrKind> withOnion{AddrKind::IPV4, AddrKind::ONION};
    CMasternodeMetaInfo info(uint256S("43"));
    info.SetLastOutboundSuccess(NOW, AddrKind::ONION);
    const CMasternodeMetaInfo copy(info);
    BOOST_CHECK(copy.GetProTxHash() == info.GetProTxHash());
    BOOST_CHECK(ReachableKinds(AddrKind::IPV4, {copy.GetOutboundRecord(), {boost::none, NOW}}, NOW) == withOnion);
}

BOOST_AUTO_TEST_SUITE_END()
