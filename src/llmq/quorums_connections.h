// Copyright (c) 2018-2019 The Dash Core developers
// Copyright (c) 2022 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef PIVX_LLMQ_QUORUMS_CONNECTIONS_H
#define PIVX_LLMQ_QUORUMS_CONNECTIONS_H

#include "consensus/params.h"
#include "quorums.h"

#include <boost/optional.hpp>

class CBlockIndex;
class CService;
class CDeterministicMN;
typedef std::shared_ptr<const CDeterministicMN> CDeterministicMNCPtr;

namespace llmq {

// Later kinds initiate connections to earlier kinds.
enum class AddrKind { IPV4, IPV6, ONION };
AddrKind GetAddrKind(const CService& addr);

constexpr int64_t OUTBOUND_WINDOW = 60 * 60;
struct OutboundRecord {
    boost::optional<AddrKind> kind;
    int64_t lastSuccess;
};
std::set<AddrKind> ReachableKinds(AddrKind own, const std::vector<OutboundRecord>& history, int64_t now, bool mnAddresses = true);
std::set<uint256> GetQuorumConnections(const std::vector<CDeterministicMNCPtr>& mns, size_t memberIndex, bool mnAddresses);

// Deterministically selects which node should initiate the mnauth process
uint256 DeterministicOutboundConnection(const uint256& proTxHash1, const uint256& proTxHash2);

// Return the outbound quorum relay members for 'forMember' (proTxHash)
std::set<uint256> GetQuorumRelayMembers(const std::vector<CDeterministicMNCPtr>& mnList, unsigned int forMemberIndex);
std::set<size_t> CalcDeterministicWatchConnections(Consensus::LLMQType llmqType, const CBlockIndex* pindexQuorum, size_t memberCount, size_t connectionCount);

void EnsureQuorumConnections(Consensus::LLMQType llmqType, const CBlockIndex* pindexQuorum, const uint256& myProTxHash);
void EnsureLatestQuorumConnections(Consensus::LLMQType llmqType, const CBlockIndex* pindexNew, const uint256& myProTxHash, std::vector<CQuorumCPtr>& lastQuorums);

void AddQuorumProbeConnections(Consensus::LLMQType llmqType, const CBlockIndex* pindexQuorum, const uint256& myProTxHash);

} // namespace llmq

#endif // PIVX_LLMQ_QUORUMS_CONNECTIONS_H
