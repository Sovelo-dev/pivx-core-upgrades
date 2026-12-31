// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "bls/bls_wrapper.h"
#include "evo/deterministicmns.h"
#include "evo/providertx.h"
#include "evo/specialtx_validation.h"
#include "hash.h"
#include "key_io.h"
#include "netbase.h"
#include "streams.h"

#include <boost/test/unit_test.hpp>

// The signatures of the registration forms must cover the whole service address.
BOOST_AUTO_TEST_SUITE(mn_onion_review_tests)

// Read a service in the BIP 155 form, as it stands in a registration form.
static CService FromBIP155(uint8_t network, size_t size, uint8_t fill, uint16_t port)
{
    CDataStream s(SER_NETWORK, PROTOCOL_VERSION | ADDRV2_FORMAT);
    s << network;
    s << std::vector<uint8_t>(size, fill);
    s << static_cast<uint8_t>(port >> 8) << static_cast<uint8_t>(port & 0xff);
    CService service;
    s >> service;
    BOOST_REQUIRE(s.empty());
    BOOST_REQUIRE_EQUAL(service.GetPort(), port);
    return service;
}

static CMutableTransaction SpecialTx(int16_t type)
{
    CMutableTransaction tx;
    tx.nVersion = CTransaction::TxVersion::SAPLING;
    tx.nType = type;
    tx.vin.emplace_back(COutPoint(uint256S("01"), 0));
    return tx;
}

static CKeyID NewKeyID()
{
    CKey key;
    key.MakeNewKey(true);
    return key.GetPubKey().GetID();
}

static ProRegPL Registration(const CService& service, const CBLSPublicKey& operatorKey)
{
    ProRegPL pl;
    pl.collateralOutpoint = COutPoint(UINT256_ZERO, 0);
    pl.addr = service;
    pl.keyIDOwner = NewKeyID();
    pl.keyIDVoting = pl.keyIDOwner;
    pl.pubKeyOperator = operatorKey;
    pl.scriptPayout = GetScriptForDestination(NewKeyID());
    return pl;
}

// The text that the owner of the collateral signs.
BOOST_FIXTURE_TEST_CASE(collateral_text_covers_the_service, BasicTestingSetup)
{
    const int port = Params().GetDefaultPort();
    CBLSSecretKey key;
    key.MakeNewKey();
    auto pl = Registration(LookupNumeric("1.1.1.1", port), key.GetPublicKey());

    auto text = [&pl](const CService& service) {
        pl.addr = service;
        return pl.MakeSignString();
    };
    // IPv4 and IPv6: the text of today, byte for byte.
    for (const auto* host : {"1.1.1.1", "2606:4700:4700::1111"}) {
        const std::string signText = text(LookupNumeric(host, port));
        const std::string hash = ::SerializeHash(pl, SER_GETHASH, PROTOCOL_VERSION).ToString();
        BOOST_CHECK_EQUAL(signText.substr(signText.rfind('|') + 1), hash);
    }
    BOOST_CHECK(text(LookupNumeric("1.1.1.1", port)) != text(FromBIP155(1, 4, 2, port)));

    const auto one = FromBIP155(4, 32, 1, port);
    const auto two = FromBIP155(4, 32, 2, port);
    BOOST_REQUIRE(one.IsTor() && two.IsTor() && one != two);
    BOOST_CHECK_MESSAGE(text(one) != text(two), "one text for two onion services");
    BOOST_CHECK_MESSAGE(text(one) != text(CService(CNetAddr(), port)), "the onion service is signed as an empty one");
}

// The signature of the operator, checked against a registered masternode of the main network.
BOOST_FIXTURE_TEST_CASE(operator_signature_covers_the_service, TestingSetup)
{
    auto& consensus = const_cast<Consensus::Params&>(Params().GetConsensus());
    consensus.vUpgrades[Consensus::UPGRADE_V6_0].nActivationHeight = 1;
    consensus.vUpgrades[Consensus::UPGRADE_MN_ADDRESSES].nActivationHeight = 2;
    const int port = Params().GetDefaultPort();
    CBLSSecretKey key;
    key.MakeNewKey();

    auto regTx = SpecialTx(CTransaction::TxType::PROREG);
    SetTxPayload(regTx, Registration(LookupNumeric("1.1.1.1", port), key.GetPublicKey()));
    CBlock block;
    block.vtx.emplace_back(MakeTransactionRef(CMutableTransaction()));
    block.vtx.emplace_back(MakeTransactionRef(regTx));
    const auto blockHash = block.GetHash();
    CBlockIndex tip;
    tip.pprev = chainActive.Tip();
    tip.nHeight = 1;
    tip.phashBlock = &blockHash;
    CValidationState blockState;
    {
        LOCK(cs_main);
        BOOST_REQUIRE(deterministicMNManager->ProcessBlock(block, &tip, blockState, false));
    }
    BOOST_REQUIRE_EQUAL(deterministicMNManager->GetListForBlock(&tip).GetAllMNsCount(), 1U);

    // Sign one service with the given form of the hash, then send another one.
    auto check = [&](const CService& isSigned, const CService& isSent, int hashVersion, const std::string& reason) {
        auto tx = SpecialTx(CTransaction::TxType::PROUPSERV);
        ProUpServPL pl;
        pl.proTxHash = regTx.GetHash();
        pl.addr = isSigned;
        pl.inputsHash = CalcTxInputsHash(CTransaction(tx));
        pl.sig = key.Sign(::SerializeHash(pl, SER_GETHASH, hashVersion));
        pl.addr = isSent;
        SetTxPayload(tx, pl);
        CValidationState state;
        LOCK(cs_main);
        BOOST_CHECK_EQUAL(CheckSpecialTx(CTransaction(tx), &tip, nullptr, state), reason.empty());
        BOOST_CHECK_MESSAGE(state.GetRejectReason() == reason, strprintf("signed %s, sent %s: '%s', wanted '%s'",
                            isSigned.ToString(), isSent.ToString(), state.GetRejectReason(), reason));
    };

    const int v1 = PROTOCOL_VERSION;
    const int v2 = PROTOCOL_VERSION | ADDRV2_FORMAT;
    const auto ipv4 = FromBIP155(1, 4, 2, port);
    BOOST_REQUIRE(ipv4.IsIPv4());
    const auto ipv6 = LookupNumeric("2606:4700:4700::1111", port);
    const auto one = FromBIP155(4, 32, 1, port);
    const auto two = FromBIP155(4, 32, 2, port);

    // IPv4 and IPv6 keep the hash that they have.
    for (const auto& service : {ipv4, ipv6}) {
        check(service, service, v1, "");
        check(service, service, v2, "bad-protx-sig");
        check(service, FromBIP155(1, 4, 3, port), v1, "bad-protx-sig");
        check(service, one, v1, "bad-protx-sig");
    }
    // An onion service is signed in the form that holds all of it.
    check(one, one, v2, "");
    check(one, two, v2, "bad-protx-sig");
    check(one, ipv4, v2, "bad-protx-sig");
    // The old form writes it as zeros, so it must not count.
    check(one, one, v1, "bad-protx-sig");
    check(one, two, v1, "bad-protx-sig");

    // A right signature does not help before the start height, or without one. IPv4 does not care.
    for (const int start : {3, static_cast<int>(Consensus::NetworkUpgrade::NO_ACTIVATION_HEIGHT)}) {
        consensus.vUpgrades[Consensus::UPGRADE_MN_ADDRESSES].nActivationHeight = start;
        check(one, one, v2, "bad-protx-ipaddr");
        check(one, one, v1, "bad-protx-ipaddr");
        check(ipv6, ipv6, v1, "bad-protx-ipaddr");
        check(ipv4, ipv4, v1, "");
    }
    consensus.vUpgrades[Consensus::UPGRADE_MN_ADDRESSES].nActivationHeight = 2;
    check(one, one, v2, "");

    // Other networks of BIP 155 stay refused, whatever is signed.
    for (const auto& service : {FromBIP155(3, 10, 1, port), FromBIP155(5, 32, 1, port),
                                FromBIP155(6, 16, 0xfc, port), FromBIP155(7, 32, 1, port)}) {
        check(service, service, v2, "bad-protx-ipaddr");
    }
    // A wrong length does not even read.
    for (const size_t size : {0, 10, 31, 33, 35}) {
        CDataStream s(SER_NETWORK, v2);
        s << uint8_t{4} << std::vector<uint8_t>(size, 1) << uint8_t{0} << uint8_t{1};
        CService service;
        BOOST_CHECK_THROW(s >> service, std::ios_base::failure);
    }
    SelectParams(CBaseChainParams::MAIN);
}

BOOST_AUTO_TEST_SUITE_END()
