// Copyright (c) 2010 Satoshi Nakamoto
// Copyright (c) 2009-2014 The Bitcoin developers
// Copyright (c) 2014-2015 The Dash developers
// Copyright (c) 2015-2022 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#include "blockfilter.h"
#include "index/blockfilterindex.h"
#include "budget/budgetmanager.h"
#include "chainparams.h"
#include "checkpoints.h"
#include "clientversion.h"
#include "consensus/merkle.h"
#include "consensus/upgrades.h"
#include "core_io.h"
#include "hash.h"
#include "kernel.h"
#include "key_io.h"
#include "llmq/quorums_chainlocks.h"
#include "masternodeman.h"
#include "merkleblock.h"
#include "policy/feerate.h"
#include "policy/policy.h"
#include "rpc/server.h"
#include "sapling/sapling_core_write.h"
#include "script/descriptor.h"
#include "shutdown.h"
#include "supplychange.h"
#include "undo.h"
#include "sync.h"
#include "txdb.h"
#include "undo.h"
#include "util/system.h"
#include "utilmoneystr.h"
#include "utilstrencodings.h"
#include "validation.h"
#include "validationinterface.h"
#ifdef ENABLE_WALLET
#include "wallet/wallet.h"
#else
class CWallet;
#endif
#include "warnings.h"

#include <stdint.h>
#include <univalue.h>
#include <algorithm>
#include <iterator>
#include <set>
#include <numeric>
#include <condition_variable>

#include <boost/thread/thread.hpp> // boost::thread::interrupt


struct CUpdatedBlock
{
    uint256 hash;
    int height;
};
static std::mutex cs_blockchange;
static std::condition_variable cond_blockchange;
static CUpdatedBlock latestblock;

extern void TxToJSON(CWallet* const pwallet, const CTransaction& tx, const CBlockIndex* tip, const CBlockIndex* blockindex, UniValue& entry);

UniValue syncwithvalidationinterfacequeue(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() > 0) {
        throw std::runtime_error(
                "syncwithvalidationinterfacequeue\n"
                "\nWaits for the validation interface queue to catch up on everything that was there when we entered this function.\n"
                "\nExamples:\n"
                + HelpExampleCli("syncwithvalidationinterfacequeue","")
                + HelpExampleRpc("syncwithvalidationinterfacequeue","")
        );
    }
    SyncWithValidationInterfaceQueue();
    return NullUniValue;
}

double GetDifficulty(const CBlockIndex* blockindex)
{
    // Floating point number that is a multiple of the minimum difficulty,
    // minimum difficulty = 1.0.
    if (blockindex == nullptr) {
        const CBlockIndex* pChainTip = GetChainTip();
        if (!pChainTip)
            return 1.0;
        else
            blockindex = pChainTip;
    }

    int nShift = (blockindex->nBits >> 24) & 0xff;

    double dDiff =
        (double)0x0000ffff / (double)(blockindex->nBits & 0x00ffffff);

    while (nShift < 29) {
        dDiff *= 256.0;
        nShift++;
    }
    while (nShift > 29) {
        dDiff /= 256.0;
        nShift--;
    }

    return dDiff;
}

static UniValue ValuePoolDesc(
        const Optional<CAmount> chainValue,
        const Optional<CAmount> valueDelta)
{
    UniValue rv(UniValue::VOBJ);
    rv.pushKV("chainValue",  ValueFromAmount(chainValue ? *chainValue : 0));
    rv.pushKV("valueDelta",  ValueFromAmount(valueDelta ? *valueDelta : 0));
    return rv;
}

int ComputeNextBlockAndDepth(const CBlockIndex* tip, const CBlockIndex* blockindex, const CBlockIndex*& next)
{
    next = tip->GetAncestor(blockindex->nHeight + 1);
    if (next && next->pprev == blockindex) {
        return tip->nHeight - blockindex->nHeight + 1;
    }
    next = nullptr;
    return blockindex == tip ? 1 : -1;
}

UniValue blockheaderToJSON(const CBlockIndex* tip, const CBlockIndex* blockindex)
{
    UniValue result(UniValue::VOBJ);
    result.pushKV("hash", blockindex->GetBlockHash().GetHex());
    const CBlockIndex* pnext;
    int confirmations = ComputeNextBlockAndDepth(tip, blockindex, pnext);
    result.pushKV("confirmations", confirmations);
    result.pushKV("height", blockindex->nHeight);
    result.pushKV("version", blockindex->nVersion);
    result.pushKV("merkleroot", blockindex->hashMerkleRoot.GetHex());
    result.pushKV("time", (int64_t)blockindex->nTime);
    result.pushKV("mediantime", (int64_t)blockindex->GetMedianTimePast());
    result.pushKV("nonce", (uint64_t)blockindex->nNonce);
    result.pushKV("bits", strprintf("%08x", blockindex->nBits));
    result.pushKV("difficulty", GetDifficulty(blockindex));
    result.pushKV("chainwork", blockindex->nChainWork.GetHex());
    result.pushKV("acc_checkpoint", blockindex->nAccumulatorCheckpoint.GetHex());
    // Sapling shield pool value
    result.pushKV("shield_pool_value", ValuePoolDesc(blockindex->nChainSaplingValue, blockindex->nSaplingValue));
    if (blockindex->pprev)
        result.pushKV("previousblockhash", blockindex->pprev->GetBlockHash().GetHex());
    if (pnext)
        result.pushKV("nextblockhash", pnext->GetBlockHash().GetHex());
    result.pushKV("chainlock", llmq::chainLocksHandler->HasChainLock(blockindex->nHeight, blockindex->GetBlockHash()));
    return result;
}

UniValue blockToJSON(const CBlock& block, const CBlockIndex* tip, const CBlockIndex* blockindex, bool txDetails = false)
{
    UniValue result(UniValue::VOBJ);
    result.pushKV("hash", block.GetHash().GetHex());
    const CBlockIndex* pnext;
    int confirmations = ComputeNextBlockAndDepth(tip, blockindex, pnext);
    result.pushKV("confirmations", confirmations);
    result.pushKV("size", (int)::GetSerializeSize(block, PROTOCOL_VERSION));
    result.pushKV("height", blockindex->nHeight);
    result.pushKV("version", block.nVersion);
    result.pushKV("merkleroot", block.hashMerkleRoot.GetHex());
    result.pushKV("acc_checkpoint", block.nAccumulatorCheckpoint.GetHex());
    result.pushKV("finalsaplingroot", block.hashFinalSaplingRoot.GetHex());
    UniValue txs(UniValue::VARR);
    for (const auto& txIn : block.vtx) {
        const CTransaction& tx = *txIn;
        if (txDetails) {
            UniValue objTx(UniValue::VOBJ);
            TxToJSON(nullptr, tx, nullptr, nullptr, objTx);
            txs.push_back(objTx);
        } else
            txs.push_back(tx.GetHash().GetHex());
    }
    result.pushKV("tx", txs);
    result.pushKV("time", block.GetBlockTime());
    result.pushKV("mediantime", (int64_t)blockindex->GetMedianTimePast());
    result.pushKV("nonce", (uint64_t)block.nNonce);
    result.pushKV("bits", strprintf("%08x", block.nBits));
    result.pushKV("difficulty", GetDifficulty(blockindex));
    result.pushKV("chainwork", blockindex->nChainWork.GetHex());

    if (blockindex->pprev)
        result.pushKV("previousblockhash", blockindex->pprev->GetBlockHash().GetHex());
    if (pnext)
        result.pushKV("nextblockhash", pnext->GetBlockHash().GetHex());

    //////////
    ////////// Coin stake data ////////////////
    /////////
    if (block.IsProofOfStake()) {
        uint256 hashProofOfStakeRet{UINT256_ZERO};
        if (blockindex->pprev && !GetStakeKernelHash(hashProofOfStakeRet, block, blockindex->pprev))
            throw JSONRPCError(RPC_INTERNAL_ERROR, "Cannot get proof of stake hash");

        std::string stakeModifier = (Params().GetConsensus().NetworkUpgradeActive(blockindex->nHeight, Consensus::UPGRADE_V3_4) ?
                                     blockindex->GetStakeModifierV2().GetHex() :
                                     strprintf("%016x", blockindex->GetStakeModifierV1()));
        result.pushKV("stakeModifier", stakeModifier);
        result.pushKV("hashProofOfStake", hashProofOfStakeRet.GetHex());
    }
    result.pushKV("chainlock", llmq::chainLocksHandler->HasChainLock(blockindex->nHeight, blockindex->GetBlockHash()));

    return result;
}

UniValue getblockcount(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 0)
        throw std::runtime_error(
            "getblockcount\n"
            "\nReturns the number of blocks in the longest block chain.\n"

            "\nResult:\n"
            "n    (numeric) The current block count\n"

            "\nExamples:\n" +
            HelpExampleCli("getblockcount", "") + HelpExampleRpc("getblockcount", ""));

    LOCK(cs_main);
    return chainActive.Height();
}

UniValue getbestblockhash(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 0)
        throw std::runtime_error(
            "getbestblockhash\n"
            "\nReturns the hash of the best (tip) block in the longest block chain.\n"

            "\nResult\n"
            "\"hex\"      (string) the block hash hex encoded\n"

            "\nExamples\n" +
            HelpExampleCli("getbestblockhash", "") + HelpExampleRpc("getbestblockhash", ""));

    LOCK(cs_main);
    return chainActive.Tip()->GetBlockHash().GetHex();
}

UniValue getbestsaplinganchor(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 0)
        throw std::runtime_error(
            "getbestsaplinganchor\n"
            "\nReturns the most recent SaplingMerkleTree root.\n"

            "\nResult\n"
            "\"hex\"      (string) the sapling anchor hex encoded\n"

            "\nExamples\n" +
            HelpExampleCli("getbestsaplinganchor", "") + HelpExampleRpc("getbestsaplinganchor", ""));

    return pcoinsTip->GetBestAnchor().ToString();
}

static std::vector<const CBlockIndex*> GetBlockRange(const UniValue& params)
{
    int32_t start, count = 1;
    if (!params[0].isNum() || !ParseInt32(params[0].getValStr(), &start) || start < 0)
        throw JSONRPCError(RPC_INVALID_PARAMETER, "Expected a non-negative integer start_height");
    if (params.size() > 1 &&
        (!params[1].isNum() || !ParseInt32(params[1].getValStr(), &count) || count < 1 || count > 1000))
        throw JSONRPCError(RPC_INVALID_PARAMETER, "Expected an integer count from 1 to 1000");

    std::vector<const CBlockIndex*> blocks;
    {
        LOCK(cs_main);
        const int tip = chainActive.Height();
        if (start > tip)
            throw JSONRPCError(RPC_INVALID_PARAMETER, "Block height out of range");
        for (int i = 0; i < count && i <= tip - start; ++i)
            blocks.push_back(chainActive[start + i]);
    }
    return blocks;
}

// The last returned block fixes the ancestry of the whole response.
static void CheckRangeIsActive(const CBlockIndex* last)
{
    LOCK(cs_main);
    if (!chainActive.Contains(last))
        throw JSONRPCError(RPC_MISC_ERROR, "The chain changed, try again");
}

static constexpr size_t MAX_COMPACT_ITEMS = 20000;

UniValue getcompactblocks(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() < 1 || request.params.size() > 2)
        throw std::runtime_error(
            "getcompactblocks start_height ( count )\n"
            "\nReturn active chain blocks for local Sapling scanning. No wallet is required.\n"
            "The node learns which blocks you request, but not which coins are yours.\n"
            "\nArguments\n"
            "1. start_height  (integer, required) First block, from 0 through the tip.\n"
            "2. count         (integer, optional, default 1) From 1 to 1000 blocks.\n"
            "\nResult\n"
            "An array in height order. Each block has height, hash, previousblockhash\n"
            "(except at genesis), time, finalsaplingroot and vtx. The vtx array contains\n"
            "only shielded transactions in block order and may be empty. Each has:\n"
            "  index    Zero-based position among all transactions in the block.\n"
            "  txid     Transaction hash.\n"
            "  spends   Array of nullifiers in hex.\n"
            "  outputs  Array of objects with cmu, ephemeralKey and ciphertext in hex.\n"
            "           ciphertext contains the first 52 bytes of encCiphertext.\n"
            "The list stops at the tip or after the complete block that brings the total\n"
            "to 20000 payments, spends and outputs or more. Continue from the next height.\n"
            "A read failure or a chain change affecting the result returns an error.\n"
            "\nExamples\n" +
            HelpExampleCli("getcompactblocks", "100 10") +
            HelpExampleRpc("getcompactblocks", "100, 10"));

    const auto blocks = GetBlockRange(request.params);
    UniValue result(UniValue::VARR);
    size_t items = 0;
    for (const auto* pindex : blocks) {
        CBlock block;
        if (!ReadBlockFromDisk(block, pindex))
            throw JSONRPCError(RPC_INTERNAL_ERROR, "Can't read block from disk");

        UniValue entry(UniValue::VOBJ);
        entry.pushKV("height", pindex->nHeight);
        entry.pushKV("hash", pindex->GetBlockHash().GetHex());
        if (pindex->pprev)
            entry.pushKV("previousblockhash", block.hashPrevBlock.GetHex());
        entry.pushKV("time", block.GetBlockTime());
        entry.pushKV("finalsaplingroot", block.hashFinalSaplingRoot.GetHex());

        UniValue vtx(UniValue::VARR);
        for (unsigned int i = 0; i < block.vtx.size(); ++i)
            items += AppendCompactSaplingTx(*block.vtx[i], i, vtx);
        entry.pushKV("vtx", vtx);
        result.push_back(entry);
        if (items >= MAX_COMPACT_ITEMS) break;
    }

    CheckRangeIsActive(blocks[result.size() - 1]);
    return result;
}

static constexpr size_t MAX_FILTER_READ_BYTES = 10000000;

static std::vector<std::pair<const CBlockIndex*, std::vector<unsigned char>>>
ReadBlockFilters(const std::vector<const CBlockIndex*>& blocks)
{
    std::vector<std::pair<const CBlockIndex*, std::vector<unsigned char>>> filters;
    size_t bytes = 0;
    for (const auto* block : blocks) {
        BlockFilterIndex::Entry entry;
        if (g_block_filter_index && g_block_filter_index->Read(block, entry)) {
            bytes += entry.filter.size();
            filters.emplace_back(block, std::move(entry.filter));
        } else {
            try {
                filters.emplace_back(block, MakeBlockFilter(block, bytes));
            } catch (const std::runtime_error& e) {
                throw JSONRPCError(RPC_INTERNAL_ERROR, e.what());
            }
        }
        if (bytes >= MAX_FILTER_READ_BYTES) break;
    }
    return filters;
}

UniValue getindexinfo(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size())
        throw std::runtime_error(
            "getindexinfo\n"
            "\nReturn enabled indexes. Each lists synced and best_block_height on the active chain (-1 if empty).\n");

    UniValue result(UniValue::VOBJ);
    if (g_block_filter_index) {
        LOCK(cs_main);
        const auto* tip = chainActive.Tip();
        const auto* best = tip ? chainActive.FindFork(g_block_filter_index->GetBest()) : nullptr;
        UniValue info(UniValue::VOBJ);
        info.pushKV("synced", best == tip);
        info.pushKV("best_block_height", best ? best->nHeight : -1);
        result.pushKV("basic block filter index", info);
    }
    return result;
}

UniValue getblockfilters(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() < 1 || request.params.size() > 2)
        throw std::runtime_error(
            "getblockfilters start_height ( count )\n"
            "\nReturn BIP 158 basic filters for public payments on the active chain.\n"
            "No wallet or index is required. For private payments use getcompactblocks.\n"
            "\nArguments\n"
            "1. start_height  (integer, required) First block, from 0 through the tip.\n"
            "2. count         (integer, optional, default 1) From 1 to 1000 blocks.\n"
            "\nResult\n"
            "An object with previousblockhash (omitted at height 0) and filters, an array\n"
            "in height order. Each entry has height, hash and filter (hex). The filter key\n"
            "is the last 16 bytes of the displayed block hash in reverse order.\n"
            "The list stops at the tip or after the block that brings the total size of\n"
            "data read to 10000000 bytes or more. Stored filters count by encoded size,\n"
            "other blocks by block and undo size. If fewer blocks arrive than\n"
            "requested, continue at the next height. If previousblockhash differs from\n"
            "your last hash, the chain changed. Go back several blocks and try again.\n"
            "\nSearch for whole scripts in every form of a key (ordinary address, public\n"
            "key and exchange address). Cold stakes have two forms and need both key hashes.\n"
            "A match can occur by chance. Load the block and check it.\n"
            "The node does not learn your addresses from this request. It sees which blocks\n"
            "you load and can guess addresses over time. Load blocks from different nodes.\n"
            "\nExamples\n" +
            HelpExampleCli("getblockfilters", "100 10") +
            HelpExampleRpc("getblockfilters", "100, 10"));

    const auto filters = ReadBlockFilters(GetBlockRange(request.params));
    CheckRangeIsActive(filters.back().first);
    UniValue result(UniValue::VOBJ);
    const auto* previous = filters.front().first->pprev;
    if (previous)
        result.pushKV("previousblockhash", previous->GetBlockHash().GetHex());
    UniValue list(UniValue::VARR);
    for (const auto& item : filters) {
        UniValue entry(UniValue::VOBJ);
        entry.pushKV("height", item.first->nHeight);
        entry.pushKV("hash", item.first->GetBlockHash().GetHex());
        entry.pushKV("filter", HexStr(item.second));
        list.push_back(entry);
    }
    result.pushKV("filters", list);
    return result;
}

UniValue getblockfilterheader(const JSONRPCRequest& request)
{
    const auto& params = request.params;
    if (request.fHelp || params.size() < 2 || params.size() > 3)
        throw std::runtime_error(
            "getblockfilterheader start_height count ( previous_header )\n"
            "\nReturn the BIP 157 header for a range of basic filters. No wallet or index is required.\n"
            "\nArguments\n"
            "1. start_height     (integer, required) First block, from 0 through the tip.\n"
            "2. count            (integer, required) From 1 to 1000 blocks. With -blockfilterindex,\n"
            "                    start 0 and a zero previous header allow up to 2147483647.\n"
            "                    Retry later if more than 1000 blocks are missing from the index.\n"
            "3. previous_header  (string, optional) 64 hex digits, default all zeros.\n"
            "\nResult\n"
            "An object with height and hash of the last block read and its header (hex).\n"
            "Reading stops at the tip or after the block that brings the total size of\n"
            "data read to 10000000 bytes or more, as for getblockfilters. A stored header\n"
            "can skip the indexed prefix when starting from genesis.\n"
            "\nUse getblockfilters on one server, compute the header yourself and ask\n"
            "another server for it. Compare ranges ending at the same height and hash.\n"
            "Continue at the next height with your header as previous_header. Starting\n"
            "at height 0 gives the BIP 157 sequence. Both sides may also start with\n"
            "zeros at the same later height.\n"
            "If headers differ, use binary search to find the smallest count for which\n"
            "they differ. Load the last block of that range and the transactions that\n"
            "created its spent outputs. Check which filter lacks a script.\n"
            "Equal headers only show that the servers agree on the filters. Choose\n"
            "servers run by different people.\n"
            "\nExamples\n" +
            HelpExampleCli("getblockfilterheader", "0 100") +
            HelpExampleRpc("getblockfilterheader", "0, 100"));

    uint256 header;
    if (params.size() == 3) {
        if (!params[2].isStr())
            throw JSONRPCError(RPC_INVALID_PARAMETER, "previous_header must be a string");
        header = ParseHashV(params[2], "previous_header");
    }
    std::vector<const CBlockIndex*> blocks;
    const CBlockIndex* last = nullptr;
    int32_t start, count;
    if (g_block_filter_index && header.IsNull() && params[0].isNum() &&
        ParseInt32(params[0].getValStr(), &start) && start == 0) {
        if (!params[1].isNum() || !ParseInt32(params[1].getValStr(), &count) || count < 1)
            throw JSONRPCError(RPC_INVALID_PARAMETER, "Expected an integer count from 1 to 2147483647");

        const CBlockIndex* from;
        {
            LOCK(cs_main);
            if (!chainActive.Tip()) throw JSONRPCError(RPC_INVALID_PARAMETER, "Block height out of range");
            last = chainActive[std::min(count - 1, chainActive.Height())];
            from = chainActive.FindFork(g_block_filter_index->GetBest());
            if (from && from->nHeight > last->nHeight) from = last;
        }
        BlockFilterIndex::Entry entry;
        if (from && g_block_filter_index->Read(from, entry))
            header = entry.header;
        else
            from = nullptr;
        const int height = from ? from->nHeight : -1;
        if (last->nHeight - int64_t(height) > 1000)
            throw JSONRPCError(RPC_MISC_ERROR, strprintf(
                "The block filter index is not ready for this question, it has reached height %d", height));

        // Follow the captured ancestry even if the active chain changes during the read.
        for (auto* block = last; block != from; block = block->pprev) blocks.push_back(block);
        std::reverse(blocks.begin(), blocks.end());
    } else {
        blocks = GetBlockRange(params);
    }
    for (const auto& item : ReadBlockFilters(blocks)) {
        header = BlockFilterHeader(BlockFilterHash(item.second), header);
        last = item.first;
    }
    CheckRangeIsActive(last);
    UniValue result(UniValue::VOBJ);
    result.pushKV("height", last->nHeight);
    result.pushKV("hash", last->GetBlockHash().GetHex());
    result.pushKV("header", header.GetHex());
    return result;
}

UniValue getcompactmempool(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() > 1)
        throw std::runtime_error(
            "getcompactmempool ( known )\n"
            "\nReturn pending shielded transactions for local scanning. No wallet is required.\n"
            "A pending payment can still disappear. The node sees your request and which\n"
            "transactions you already know, but not which coins are yours.\n"
            "\nArguments\n"
            "1. known  (array, optional, default []) Up to 20000 txids to omit.\n"
            "\nResult\n"
            "  height, hash   Chain tip at the time of the mempool snapshot.\n"
            "  vtx            Compact transactions as in getcompactblocks, sorted by txid.\n"
            "                 The index starts at zero in each reply.\n"
            "  complete       False if the size limit left out any matching transactions.\n"
            "                 The limit is the one of getcompactblocks, 20000 in total.\n"
            "                 Add the returned txids to known and ask again.\n"
            "\nExamples\n" +
            HelpExampleCli("getcompactmempool", "'[]'") +
            HelpExampleRpc("getcompactmempool", "[]"));

    std::set<uint256> known;
    if (request.params.size() == 1) {
        const UniValue& ids = request.params[0];
        if (!ids.isArray() || ids.size() > MAX_COMPACT_ITEMS)
            throw JSONRPCError(RPC_INVALID_PARAMETER, "Expected an array of at most 20000 known txids");
        for (const auto& id : ids.getValues()) {
            if (!id.isStr())
                throw JSONRPCError(RPC_INVALID_PARAMETER, "Expected a txid string");
            known.insert(ParseHashV(id, "txid"));
        }
    }

    int height;
    uint256 hash;
    std::vector<CTransactionRef> txs;
    {
        LOCK2(cs_main, mempool.cs);
        const CBlockIndex* tip = chainActive.Tip();
        if (!tip) throw JSONRPCError(RPC_MISC_ERROR, "No chain tip available");
        height = tip->nHeight;
        hash = tip->GetBlockHash();
        txs.reserve(mempool.mapTx.size());
        for (const auto& entry : mempool.mapTx)
            txs.push_back(entry.GetSharedTx());
    }

    txs.erase(std::remove_if(txs.begin(), txs.end(), [&](const CTransactionRef& tx) {
        return !tx->IsShieldedTx() || known.count(tx->GetHash());
    }), txs.end());
    // GetHex prints the bytes in reverse order.
    std::sort(txs.begin(), txs.end(), [](const CTransactionRef& a, const CTransactionRef& b) {
        const auto& x = a->GetHash();
        const auto& y = b->GetHash();
        return std::lexicographical_compare(std::make_reverse_iterator(x.end()), std::make_reverse_iterator(x.begin()),
                                            std::make_reverse_iterator(y.end()), std::make_reverse_iterator(y.begin()));
    });

    UniValue vtx(UniValue::VARR);
    size_t items = 0;
    for (const auto& tx : txs) {
        items += AppendCompactSaplingTx(*tx, vtx.size(), vtx);
        if (items >= MAX_COMPACT_ITEMS) break;
    }
    UniValue result(UniValue::VOBJ);
    result.pushKV("height", height);
    result.pushKV("hash", hash.GetHex());
    result.pushKV("complete", vtx.size() == txs.size());
    result.pushKV("vtx", vtx);
    return result;
}

UniValue getsaplingtreestate(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 1)
        throw std::runtime_error(
            "getsaplingtreestate hash_or_height\n"
            "\nReturns the Sapling note tree after an active chain block from v5_shield onward.\n"
            "\nArguments\n"
            "1. hash_or_height (string or number, required) A 64-digit hexadecimal block hash\n"
            "   or a decimal block height from 0 to the tip, as text or an integer.\n"
            "\nResult (clients must ignore unknown fields)\n"
            "{\n"
            "  \"hash\"       (string) Block hash\n"
            "  \"height\"     (numeric) Block height\n"
            "  \"time\"       (numeric) Block time in Unix seconds\n"
            "  \"finalroot\"  (string) Sapling root as shown by getblock\n"
            "  \"finalstate\" (string) Hex-encoded serialized Sapling tree (000000 if empty)\n"
            "}\n"
            "\nExamples\n" +
            HelpExampleCli("getsaplingtreestate", "3000000") +
            HelpExampleRpc("getsaplingtreestate", "3000000"));

    const UniValue& arg = request.params[0];
    const std::string& value = arg.getValStr();
    const bool byHash = arg.isStr() && value.size() == 64 && IsHex(value);
    int32_t height = 0;
    if (!byHash && ((!arg.isStr() && !arg.isNum()) ||
                    value.find_first_not_of("0123456789") != std::string::npos ||
                    !ParseInt32(value, &height)))
        throw JSONRPCError(RPC_INVALID_PARAMETER, "Expected a block hash or non-negative integer height");

    LOCK(cs_main);
    const CBlockIndex* block = byHash ? LookupBlockIndex(uint256S(value)) : chainActive[height];
    if (!block) {
        if (byHash) throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Block not found");
        throw JSONRPCError(RPC_INVALID_PARAMETER, "Block height out of range");
    }
    if (!chainActive.Contains(block))
        throw JSONRPCError(RPC_INVALID_PARAMETER, "Block is not in the active chain");
    if (!Params().GetConsensus().NetworkUpgradeActive(block->nHeight, Consensus::UPGRADE_V5_0))
        throw JSONRPCError(RPC_INVALID_PARAMETER, "Block predates v5_shield");

    SaplingMerkleTree tree;
    if (!pcoinsTip->GetSaplingAnchorAt(block->hashFinalSaplingRoot, tree))
        throw JSONRPCError(RPC_DATABASE_ERROR, "Sapling tree not found for active chain block");

    UniValue result(UniValue::VOBJ);
    result.pushKV("hash", block->GetBlockHash().GetHex());
    result.pushKV("height", block->nHeight);
    result.pushKV("time", block->GetBlockTime());
    result.pushKV("finalroot", block->hashFinalSaplingRoot.GetHex());
    result.pushKV("finalstate", EncodeHexSaplingTree(tree));
    return result;
}

UniValue getbestchainlock(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 0)
        throw std::runtime_error(
            "getbestchainlock\n"
            "\nReturns the block hash of the best chainlock. Throws an error if there is no known chainlock yet.\n"
            "\nResult:\n"
            "{\n"
            "  \"blockhash\" : \"hash\",      (string) The block hash hex encoded\n"
            "  \"height\" : n,              (numeric) The block height or index\n"
            "  \"known_block\" : true|false (boolean) True if the block is known by our node\n"
            "}\n"
            "\nExamples:\n" +
            HelpExampleCli("getbestchainlock", "") + HelpExampleRpc("getbestchainlock", ""));
    UniValue result(UniValue::VOBJ);
    llmq::CChainLockSig clsig = llmq::chainLocksHandler->GetBestChainLock();
    if (clsig.IsNull()) {
        throw JSONRPCError(RPC_INTERNAL_ERROR, "Unable to find any chainlock");
    }
    result.pushKV("blockhash", clsig.blockHash.GetHex());
    result.pushKV("height", clsig.nHeight);
    LOCK(cs_main);
    result.pushKV("known_block", mapBlockIndex.count(clsig.blockHash) > 0);
    return result;
}

void RPCNotifyBlockChange(bool fInitialDownload, const CBlockIndex* pindex)
{
    if(pindex) {
        std::lock_guard<std::mutex> lock(cs_blockchange);
        latestblock.hash = pindex->GetBlockHash();
        latestblock.height = pindex->nHeight;
    }
    cond_blockchange.notify_all();
}

UniValue waitfornewblock(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() > 1)
        throw std::runtime_error(
            "waitfornewblock ( timeout )\n"
            "\nWaits for a specific new block and returns useful info about it.\n"
            "\nReturns the current block on timeout or exit.\n"

            "\nArguments:\n"
            "1. timeout       (numeric, optional, default=0) Time in milliseconds to wait for a response. 0 indicates no timeout.\n"

            "\nResult:\n"
            "{                       (json object)\n"
            "  \"hash\": \"hash\",   (string) The blockhash\n"
            "  \"height\": n         (numeric) Block height\n"
            "}\n"

            "\nExamples:\n"
            + HelpExampleCli("waitfornewblock", "1000")
            + HelpExampleRpc("waitfornewblock", "1000")
        );
    int timeout = 0;
    if (request.params.size() > 0)
        timeout = request.params[0].get_int();

    CUpdatedBlock block;
    {
        std::unique_lock<std::mutex> lock(cs_blockchange);
        block = latestblock;
        if(timeout)
            cond_blockchange.wait_for(lock, std::chrono::milliseconds(timeout), [&block]{return latestblock.height != block.height || latestblock.hash != block.hash || !IsRPCRunning(); });
        else
            cond_blockchange.wait(lock, [&block]{return latestblock.height != block.height || latestblock.hash != block.hash || !IsRPCRunning(); });
        block = latestblock;
    }
    UniValue ret(UniValue::VOBJ);
    ret.pushKV("hash", block.hash.GetHex());
    ret.pushKV("height", block.height);
    return ret;
}

UniValue waitforblock(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() < 1 || request.params.size() > 2)
        throw std::runtime_error(
            "waitforblock blockhash ( timeout )\n"
            "\nWaits for a specific new block and returns useful info about it.\n"
            "\nReturns the current block on timeout or exit.\n"

            "\nArguments:\n"
            "1. \"blockhash\"    (string, required) Block hash to wait for.\n"
            "2. timeout          (numeric, optional, default=0) Time in milliseconds to wait for a response. 0 indicates no timeout.\n"

            "\nResult:\n"
            "{                       (json object)\n"
            "  \"hash\": \"hash\",   (string) The blockhash\n"
            "  \"height\": n         (numeric) Block height\n"
            "}\n"

            "\nExamples:\n"
            + HelpExampleCli("waitforblock", "\"0000000000079f8ef3d2c688c244eb7a4570b24c9ed7b4a8c619eb02596f8862\", 1000")
            + HelpExampleRpc("waitforblock", "\"0000000000079f8ef3d2c688c244eb7a4570b24c9ed7b4a8c619eb02596f8862\", 1000")
        );
    int timeout = 0;

    uint256 hash(ParseHashV(request.params[0], "blockhash"));

    if (request.params.size() > 1)
        timeout = request.params[1].get_int();

    CUpdatedBlock block;
    {
        std::unique_lock<std::mutex> lock(cs_blockchange);
        if(timeout)
            cond_blockchange.wait_for(lock, std::chrono::milliseconds(timeout), [&hash]{return latestblock.hash == hash || !IsRPCRunning();});
        else
            cond_blockchange.wait(lock, [&hash]{return latestblock.hash == hash || !IsRPCRunning(); });
        block = latestblock;
    }

    UniValue ret(UniValue::VOBJ);
    ret.pushKV("hash", block.hash.GetHex());
    ret.pushKV("height", block.height);
    return ret;
}

UniValue waitforblockheight(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() < 1 || request.params.size() > 2)
        throw std::runtime_error(
            "waitforblockheight height ( timeout )\n"
            "\nWaits for (at least) block height and returns the height and hash\n"
            "of the current tip.\n"
            "\nReturns the current block on timeout or exit.\n"

            "\nArguments:\n"
            "1. height           (numeric, required) Block height to wait for\n"
            "2. timeout          (numeric, optional, default=0) Time in milliseconds to wait for a response. 0 indicates no timeout.\n"

            "\nResult:\n"
            "{                       (json object)\n"
            "  \"hash\": \"hash\",   (string) The blockhash\n"
            "  \"height\": n         (int) Block height\n"
            "}\n"

            "\nExamples:\n"
            + HelpExampleCli("waitforblockheight", "\"100\", 1000")
            + HelpExampleRpc("waitforblockheight", "\"100\", 1000")
        );
    int timeout = 0;

    int height = request.params[0].get_int();

    if (request.params.size() > 1)
        timeout = request.params[1].get_int();

    CUpdatedBlock block;
    {
        std::unique_lock<std::mutex> lock(cs_blockchange);
        if(timeout)
            cond_blockchange.wait_for(lock, std::chrono::milliseconds(timeout), [&height]{return latestblock.height >= height || !IsRPCRunning();});
        else
            cond_blockchange.wait(lock, [&height]{return latestblock.height >= height || !IsRPCRunning(); });
        block = latestblock;
    }
    UniValue ret(UniValue::VOBJ);
    ret.pushKV("hash", block.hash.GetHex());
    ret.pushKV("height", block.height);
    return ret;
}

UniValue getdifficulty(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 0)
        throw std::runtime_error(
            "getdifficulty\n"
            "\nReturns the proof-of-work difficulty as a multiple of the minimum difficulty.\n"

            "\nResult:\n"
            "n.nnn       (numeric) the proof-of-work difficulty as a multiple of the minimum difficulty.\n"

            "\nExamples:\n" +
            HelpExampleCli("getdifficulty", "") + HelpExampleRpc("getdifficulty", ""));

    LOCK(cs_main);
    return GetDifficulty();
}

static std::string EntryDescriptionString()
{
    return "    \"size\" : n,             (numeric) transaction size in bytes\n"
           "    \"fee\" : n,              (numeric) transaction fee in " + CURRENCY_UNIT + "\n"
           "    \"modifiedfee\" : n,      (numeric) transaction fee with fee deltas used for mining priority\n"
           "    \"time\" : n,             (numeric) local time transaction entered pool in seconds since 1 Jan 1970 GMT\n"
           "    \"height\" : n,           (numeric) block height when transaction entered pool\n"
           "    \"descendantcount\" : n,  (numeric) number of in-mempool descendant transactions (including this one)\n"
           "    \"descendantsize\" : n,   (numeric) size of in-mempool descendants (including this one)\n"
           "    \"descendantfees\" : n,   (numeric) modified fees (see above) of in-mempool descendants (including this one)\n"
           "    \"depends\" : [           (array) unconfirmed transactions used as inputs for this transaction\n"
           "        \"transactionid\",    (string) parent transaction id\n"
           "       ... ]\n";
}

static void entryToJSON(UniValue &info, const CTxMemPoolEntry &e)
{
    AssertLockHeld(mempool.cs);

    info.pushKV("size", (int)e.GetTxSize());
    info.pushKV("fee", ValueFromAmount(e.GetFee()));
    info.pushKV("modifiedfee", ValueFromAmount(e.GetModifiedFee()));
    info.pushKV("time", e.GetTime());
    info.pushKV("height", (int)e.GetHeight());
    info.pushKV("descendantcount", e.GetCountWithDescendants());
    info.pushKV("descendantsize", e.GetSizeWithDescendants());
    info.pushKV("descendantfees", e.GetModFeesWithDescendants());
    const CTransaction& tx = e.GetTx();
    std::set<std::string> setDepends;
    for (const CTxIn& txin : tx.vin) {
        if (mempool.exists(txin.prevout.hash))
            setDepends.insert(txin.prevout.hash.ToString());
    }

    UniValue depends(UniValue::VARR);
    for (const std::string& dep : setDepends) {
        depends.push_back(dep);
    }

    info.pushKV("depends", depends);
}

UniValue mempoolToJSON(bool fVerbose = false)
{
    if (fVerbose) {
        LOCK(mempool.cs);
        UniValue o(UniValue::VOBJ);
        for (const CTxMemPoolEntry& e : mempool.mapTx) {
            const uint256& hash = e.GetTx().GetHash();
            UniValue info(UniValue::VOBJ);
            entryToJSON(info, e);
            o.pushKV(hash.ToString(), info);
        }
        return o;
    } else {
        std::vector<uint256> vtxid;
        mempool.queryHashes(vtxid);

        UniValue a(UniValue::VARR);
        for (const uint256& hash : vtxid)
            a.push_back(hash.ToString());

        return a;
    }
}

UniValue getrawmempool(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() > 1)
        throw std::runtime_error(
            "getrawmempool ( verbose )\n"
            "\nReturns all transaction ids in memory pool as a json array of string transaction ids.\n"

            "\nArguments:\n"
            "1. verbose           (boolean, optional, default=false) True for a json object, false for array of transaction ids\n"

            "\nResult: (for verbose = false):\n"
            "[                     (json array of string)\n"
            "  \"transactionid\"     (string) The transaction id\n"
            "  ,...\n"
            "]\n"

            "\nResult: (for verbose = true):\n"
            "{                           (json object)\n"
            "  \"transactionid\" : {       (json object)\n"
            + EntryDescriptionString()
            + "  }, ...\n"
            "}\n"
            "\nExamples\n" +
            HelpExampleCli("getrawmempool", "true") + HelpExampleRpc("getrawmempool", "true"));

    LOCK(cs_main);

    bool fVerbose = false;
    if (request.params.size() > 0)
        fVerbose = request.params[0].get_bool();

    return mempoolToJSON(fVerbose);
}

UniValue getblockhash(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 1)
        throw std::runtime_error(
            "getblockhash height\n"
            "\nReturns hash of block in best-block-chain at height provided.\n"

            "\nArguments:\n"
            "1. height        (numeric, required) The height index\n"

            "\nResult:\n"
            "\"hash\"         (string) The block hash\n"

            "\nExamples:\n" +
            HelpExampleCli("getblockhash", "1000") + HelpExampleRpc("getblockhash", "1000"));

    LOCK(cs_main);

    int nHeight = request.params[0].get_int();
    if (nHeight < 0 || nHeight > chainActive.Height())
        throw JSONRPCError(RPC_INVALID_PARAMETER, "Block height out of range");

    CBlockIndex* pblockindex = chainActive[nHeight];
    return pblockindex->GetBlockHash().GetHex();
}

UniValue getblock(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() < 1 || request.params.size() > 2)
        throw std::runtime_error(
            "getblock \"blockhash\" ( verbosity )\n"
            "\nIf verbosity is 0, returns a string that is serialized, hex-encoded data for block 'hash'.\n"
            "If verbosity is 1, returns an Object with information about block <hash>.\n"
            "If verbosity is 2, returns an Object with information about block <hash> and information about each transaction.\n"

            "\nArguments:\n"
            "1. \"blockhash\"            (string, required) The block hash\n"
            "2. verbosity              (numeric, optional, default=1) 0 for hex encoded data, 1 for a json object, and 2 for json object with transaction data\n"

            "\nResult (for verbosity = 0):\n"
            "\"data\"             (string) A string that is serialized, hex-encoded data for block 'hash'.\n"

            "\nResult (for verbosity = 1):\n"
            "{\n"
            "  \"hash\" : \"hash\",     (string) the block hash (same as provided)\n"
            "  \"confirmations\" : n,   (numeric) The number of confirmations, or -1 if the block is not on the main chain\n"
            "  \"size\" : n,            (numeric) The block size\n"
            "  \"height\" : n,          (numeric) The block height or index\n"
            "  \"version\" : n,         (numeric) The block version\n"
            "  \"merkleroot\" : \"xxxx\", (string) The merkle root\n"
            "  \"finalsaplingroot\" : \"xxxx\", (string) The root of the Sapling commitment tree after applying this block\n"
            "  \"tx\" : [               (array of string) The transaction ids\n"
            "     \"transactionid\"     (string) The transaction id\n"
            "     ,...\n"
            "  ],\n"
            "  \"time\" : ttt,          (numeric) The block time in seconds since epoch (Jan 1 1970 GMT)\n"
            "  \"mediantime\" : ttt,    (numeric) The median block time in seconds since epoch (Jan 1 1970 GMT)\n"
            "  \"nonce\" : n,           (numeric) The nonce\n"
            "  \"bits\" : \"1d00ffff\", (string) The bits\n"
            "  \"difficulty\" : x.xxx,  (numeric) The difficulty\n"
            "  \"previousblockhash\" : \"hash\",  (string) The hash of the previous block\n"
            "  \"nextblockhash\" : \"hash\"       (string) The hash of the next block\n"
            "  \"stakeModifier\" : \"xxx\",       (string) Proof of Stake modifier\n"
            "  \"hashProofOfStake\" : \"hash\",   (string) Proof of Stake hash\n"
            "  }\n"
            "}\n"

            "\nResult (for verbosity = 2):\n"
            "{\n"
            "  ...,                     Same output as verbosity = 1.\n"
            "  \"tx\" : [               (array of Objects) The transactions in the format of the getrawtransaction RPC. Different from verbosity = 1 \"tx\" result.\n"
            "         ,...\n"
            "  ],\n"
            "  ,...                     Same output as verbosity = 1.\n"
            "}\n"

            "\nExamples:\n" +
            HelpExampleCli("getblock", "\"00000000000fd08c2fb661d2fcb0d49abb3a91e5f27082ce64feed3b4dede2e2\"") +
            HelpExampleRpc("getblock", "\"00000000000fd08c2fb661d2fcb0d49abb3a91e5f27082ce64feed3b4dede2e2\""));

    LOCK(cs_main);

    uint256 hash(ParseHashV(request.params[0], "blockhash"));

    int verbosity = 1;
    if (!request.params[1].isNull()) {
        if(request.params[1].isNum())
            verbosity = request.params[1].get_int();
        else
            verbosity = request.params[1].get_bool() ? 1 : 0;
    }

    CBlockIndex* pblockindex = LookupBlockIndex(hash);
    if (pblockindex == nullptr)
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Block not found");

    CBlock block;
    if (!ReadBlockFromDisk(block, pblockindex))
        throw JSONRPCError(RPC_INTERNAL_ERROR, "Can't read block from disk");

    if (verbosity <= 0) {
        CDataStream ssBlock(SER_NETWORK, PROTOCOL_VERSION);
        ssBlock << block;
        std::string strHex = HexStr(ssBlock);
        return strHex;
    }

    return blockToJSON(block, chainActive.Tip(), pblockindex, verbosity >= 2);
}

UniValue getblockheader(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() < 1 || request.params.size() > 2)
        throw std::runtime_error(
            "getblockheader \"blockhash\" ( verbose )\n"
            "\nIf verbose is false, returns a string that is serialized, hex-encoded data for block 'hash' header.\n"
            "If verbose is true, returns an Object with information about block <hash> header.\n"

            "\nArguments:\n"
            "1. \"blockhash\"     (string, required) The block hash\n"
            "2. verbose           (boolean, optional, default=true) True for a json object, false for the hex encoded data\n"

            "\nResult (for verbose = true):\n"
            "{\n"
            "  \"version\" : n,         (numeric) The block version\n"
            "  \"previousblockhash\" : \"hash\",  (string) The hash of the previous block\n"
            "  \"merkleroot\" : \"xxxx\", (string) The merkle root\n"
            "  \"time\" : ttt,          (numeric) The block time in seconds since epoch (Jan 1 1970 GMT)\n"
            "  \"mediantime\" : ttt,    (numeric) The median block time in seconds since epoch (Jan 1 1970 GMT)\n"
            "  \"nonce\" : n,           (numeric) The nonce\n"
            "  \"bits\" : \"1d00ffff\", (string) The bits\n"
            "  \"shield_pool_value\":   (object) Block shield pool value\n"
            "  {\n"
            "     \"chainValue\":        (numeric) Total value held by the Sapling circuit up to and including this block\n"
            "     \"valueDelta\":        (numeric) Change in value held by the Sapling circuit over this block\n"
            "  }\n"
            "}"
            "}\n"

            "\nResult (for verbose=false):\n"
            "\"data\"             (string) A string that is serialized, hex-encoded data for block 'hash' header.\n"

            "\nExamples:\n" +
            HelpExampleCli("getblockheader", "\"00000000000fd08c2fb661d2fcb0d49abb3a91e5f27082ce64feed3b4dede2e2\"") +
            HelpExampleRpc("getblockheader", "\"00000000000fd08c2fb661d2fcb0d49abb3a91e5f27082ce64feed3b4dede2e2\""));


    uint256 hash(ParseHashV(request.params[0], "blockhash"));

    bool fVerbose = true;
    if (request.params.size() > 1)
        fVerbose = request.params[1].get_bool();

    LOCK(cs_main);

    CBlockIndex* pblockindex = LookupBlockIndex(hash);
    if (pblockindex == nullptr)
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Block not found");

    if (!fVerbose) {
        CDataStream ssBlock(SER_NETWORK, PROTOCOL_VERSION);
        ssBlock << pblockindex->GetBlockHeader();
        std::string strHex = HexStr(ssBlock);
        return strHex;
    }

    return blockheaderToJSON(chainActive.Tip(), pblockindex);
}

UniValue getsupplyinfo(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() > 1)
        throw std::runtime_error(
            "getsupplyinfo ( force_update )\n"
            "\nIf force_update=false (default if no argument is given): return the last cached money supply"
            "\n(sum of spendable transaction outputs) and the height of the chain when it was last updated"
            "\n(it is updated periodically, whenever the chainstate is flushed)."
            "\n"
            "\nIf force_update=true: Flush the chainstate to disk and return the money supply updated to"
            "\nthe current chain height.\n"

            "\nArguments:\n"
            "1. force_update       (boolean, optional, default=false) flush chainstate to disk and update cache\n"

            "\nResult:\n"
            "{\n"
            "  \"updateheight\" : n,       (numeric) The chain height when the transparent supply was updated\n"
            "  \"transparentsupply\" : n   (numeric) The sum of all spendable transaction outputs at height updateheight\n"
            "  \"shieldsupply\": n         (numeric) Chain tip shield pool value\n"
            "  \"totalsupply\": n          (numeric) The sum of transparentsupply and shieldsupply\n"
            "}\n"

            "\nExamples:\n" +
            HelpExampleCli("getsupplyinfo", "") + HelpExampleCli("getsupplyinfo", "true") +
            HelpExampleRpc("getsupplyinfo", ""));

    const bool fForceUpdate = request.params.size() > 0 ? request.params[0].get_bool() : false;

    if (fForceUpdate) {
        // Flush state to disk (which updates the cached supply)
        FlushStateToDisk();
    }

    UniValue ret(UniValue::VOBJ);
    const CAmount tSupply = MoneySupply.Get();
    ret.pushKV("updateheight", MoneySupply.GetCacheHeight());
    ret.pushKV("transparentsupply", ValueFromAmount(tSupply));
    Optional<CAmount> shieldedPoolValue = WITH_LOCK(cs_main, return (chainActive.Tip() ? chainActive.Tip()->nChainSaplingValue : nullopt); );
    ret.pushKV("shieldsupply", ValuePoolDesc(shieldedPoolValue, nullopt)["chainValue"]);
    const CAmount totalSupply = tSupply + (shieldedPoolValue ? *shieldedPoolValue : 0);
    ret.pushKV("totalsupply", ValueFromAmount(totalSupply));

    return ret;
}

static constexpr int MAX_SUPPLY_CHANGE_BLOCKS = 43200;

UniValue getsupplychange(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() > 2)
        throw std::runtime_error(
            "getsupplychange ( blocks end_height )\n"
            "\nCount coins made and burned over consecutive blocks since Sapling.\n"
            "Recipients are inferred from amounts. The totals do not depend on that inference.\n"
            "Coins sent to an address without a key still count as coins.\n"
            "\nArguments:\n"
            "1. blocks      (numeric, optional) 1 to 43200. Default or null: up to 1440 blocks (about a day).\n"
            "2. end_height  (numeric, optional) Last block to include. Defaults to the tip.\n"
            "\nResult (amounts in PIV):\n"
            "  start_height, end_height, end_hash, start_time, end_time, blocks: inclusive range and block times in seconds since epoch\n"
            "  stakers, masternodes, treasury: estimated rewards (stakers includes miners)\n"
            "  created: new coins before burns\n"
            "  fees: fees burned in staked blocks\n"
            "  dataoutputs: value in unspendable outputs\n"
            "  burned: fees plus dataoutputs\n"
            "  pool_in, pool_out: sums of net shielded inflows and outflows per transaction\n"
            "  totalchange: created minus burned\n"
            "  shieldchange: pool_in minus pool_out\n"
            "  transparentchange: totalchange minus shieldchange\n"
            "\nExamples:\n" +
            HelpExampleCli("getsupplychange", "") + HelpExampleRpc("getsupplychange", "1440, 5000000"));

    std::vector<const CBlockIndex*> range;
    {
        LOCK(cs_main);
        const auto& consensus = Params().GetConsensus();
        const int minimum = std::max(1, consensus.vUpgrades[Consensus::UPGRADE_V5_0].nActivationHeight);
        int32_t end = chainActive.Height();
        if (request.params.size() == 2 &&
            (!request.params[1].isNum() || !ParseInt32(request.params[1].getValStr(), &end) ||
             end < 0 || end > chainActive.Height()))
            throw JSONRPCError(RPC_INVALID_PARAMETER, "Expected an integer end_height between zero and the tip");

        int32_t count = 1440;
        if (request.params.size() == 0 || request.params[0].isNull()) {
            count = std::min<int32_t>(count, std::max(0, end - minimum) + 1);
        } else if (!request.params[0].isNum() || !ParseInt32(request.params[0].getValStr(), &count) ||
                   count < 1 || count > MAX_SUPPLY_CHANGE_BLOCKS) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "Expected an integer blocks from 1 to 43200");
        }
        const int first = end - count + 1;
        if (first < 1 || !consensus.NetworkUpgradeActive(first, Consensus::UPGRADE_V5_0))
            throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("First available height is %d", minimum));
        for (int i = 0; i < count; ++i) range.push_back(chainActive[first + i]);
    }

    SupplyChange sums;
    for (const auto* index : range) {
        CBlock block;
        CBlockUndo undo;
        if (!ReadBlockFromDisk(block, index) || !UndoReadFromDisk(undo, index))
            throw JSONRPCError(RPC_INTERNAL_ERROR, "Can't read block or undo data from disk");
        if (!AddSupplyChange(block, undo, index->nHeight, sums))
            throw JSONRPCError(RPC_INTERNAL_ERROR, "Inconsistent block or undo data, or pool limit exceeded");
        if (ShutdownRequested())
            throw JSONRPCError(RPC_CLIENT_NOT_CONNECTED, "Shutting down");
    }

    const auto* last = range.back();
    {
        LOCK(cs_main);
        if (!chainActive.Contains(last))
            throw JSONRPCError(RPC_MISC_ERROR, "The chain changed, try again");
    }
    UniValue result(UniValue::VOBJ);
    result.pushKV("start_height", range.front()->nHeight);
    result.pushKV("end_height", last->nHeight);
    result.pushKV("end_hash", last->GetBlockHash().GetHex());
    result.pushKV("start_time", range.front()->GetBlockTime());
    result.pushKV("end_time", last->GetBlockTime());
    result.pushKV("blocks", static_cast<int>(range.size()));
    result.pushKV("stakers", ValueFromAmount(sums.stakers));
    result.pushKV("masternodes", ValueFromAmount(sums.masternodes));
    result.pushKV("treasury", ValueFromAmount(sums.treasury));
    result.pushKV("created", ValueFromAmount(sums.created));
    result.pushKV("fees", ValueFromAmount(sums.fees));
    result.pushKV("dataoutputs", ValueFromAmount(sums.dataoutputs));
    result.pushKV("burned", ValueFromAmount(sums.Burned()));
    result.pushKV("pool_in", ValueFromAmount(sums.pool_in));
    result.pushKV("pool_out", ValueFromAmount(sums.pool_out));
    result.pushKV("totalchange", ValueFromAmount(sums.TotalChange()));
    result.pushKV("shieldchange", ValueFromAmount(sums.ShieldChange()));
    result.pushKV("transparentchange", ValueFromAmount(sums.TransparentChange()));
    return result;
}

struct CCoinsStats
{
    int nHeight{0};
    uint256 hashBlock{UINT256_ZERO};
    uint64_t nTransactions{0};
    uint64_t nTransactionOutputs{0};
    uint256 hashSerialized{UINT256_ZERO};
    uint64_t nDiskSize{0};
    CAmount nTotalAmount{0};
};

static void ApplyStats(CCoinsStats &stats, CHashWriter& ss, const uint256& hash, const std::map<uint32_t, Coin>& outputs)
{
    assert(!outputs.empty());
    ss << hash;
    const Coin& coin = outputs.begin()->second;
    ss << VARINT(coin.nHeight * 4 + (coin.fCoinBase ? 2u : 0u) + (coin.fCoinStake ? 1u : 0u));
    stats.nTransactions++;
    for (const auto& output : outputs) {
        ss << VARINT(output.first + 1);
        ss << output.second.out.scriptPubKey;
        ss << VARINT_MODE(output.second.out.nValue, VarIntMode::NONNEGATIVE_SIGNED);
        stats.nTransactionOutputs++;
        stats.nTotalAmount += output.second.out.nValue;
    }
    ss << VARINT(0u);
}

//! Calculate statistics about the unspent transaction output set
static bool GetUTXOStats(CCoinsView *view, CCoinsStats &stats)
{
    std::unique_ptr<CCoinsViewCursor> pcursor(view->Cursor());
    assert(pcursor);

    CHashWriter ss(SER_GETHASH, PROTOCOL_VERSION);
    stats.hashBlock = pcursor->GetBestBlock();
    {
        LOCK(cs_main);
        stats.nHeight = LookupBlockIndex(stats.hashBlock)->nHeight;
    }
    ss << stats.hashBlock;
    uint256 prevkey;
    std::map<uint32_t, Coin> outputs;
    while (pcursor->Valid()) {
        boost::this_thread::interruption_point();
        COutPoint key;
        Coin coin;
        if (pcursor->GetKey(key) && pcursor->GetValue(coin)) {
            if (!outputs.empty() && key.hash != prevkey) {
                ApplyStats(stats, ss, prevkey, outputs);
                outputs.clear();
            }
            prevkey = key.hash;
            outputs[key.n] = std::move(coin);
        } else {
            return error("%s: unable to read value", __func__);
        }
        pcursor->Next();
    }
    if (!outputs.empty()) {
        ApplyStats(stats, ss, prevkey, outputs);
    }
    stats.hashSerialized = ss.GetHash();
    stats.nDiskSize = view->EstimateSize();
    return true;
}

UniValue gettxoutsetinfo(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 0)
        throw std::runtime_error(
            "gettxoutsetinfo\n"
            "\nReturns statistics about the unspent transaction output set.\n"
            "Note this call may take some time.\n"

            "\nResult:\n"
            "{\n"
            "  \"height\":n,     (numeric) The current block height (index)\n"
            "  \"bestblock\": \"hex\",   (string) the best block hash hex\n"
            "  \"transactions\": n,      (numeric) The number of transactions\n"
            "  \"txouts\": n,            (numeric) The number of output transactions\n"
            "  \"hash_serialized_2\": \"hash\",   (string) The serialized hash\n"
            "  \"disk_size\": n,         (numeric) The estimated size of the chainstate on disk\n"
            "  \"total_amount\": x.xxx          (numeric) The total amount\n"
            "}\n"

            "\nExamples:\n" +
            HelpExampleCli("gettxoutsetinfo", "") + HelpExampleRpc("gettxoutsetinfo", ""));

    UniValue ret(UniValue::VOBJ);

    CCoinsStats stats;
    FlushStateToDisk();
    if (GetUTXOStats(pcoinsTip.get(), stats)) {
        ret.pushKV("height", (int64_t)stats.nHeight);
        ret.pushKV("bestblock", stats.hashBlock.GetHex());
        ret.pushKV("transactions", (int64_t)stats.nTransactions);
        ret.pushKV("txouts", (int64_t)stats.nTransactionOutputs);
        ret.pushKV("hash_serialized_2", stats.hashSerialized.GetHex());
        ret.pushKV("total_amount", ValueFromAmount(stats.nTotalAmount));
        ret.pushKV("disk_size", stats.nDiskSize);
    }
    return ret;
}

UniValue gettxout(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() < 2 || request.params.size() > 3)
        throw std::runtime_error(
            "gettxout \"txid\" n ( include_mempool )\n"
            "\nReturns details about an unspent transaction output.\n"

            "\nArguments:\n"
            "1. \"txid\"       (string, required) The transaction id\n"
            "2. n              (numeric, required) vout value\n"
            "3. include_mempool  (boolean, optional) Whether to included the mem pool\n"

            "\nResult:\n"
            "{\n"
            "  \"bestblock\" : \"hash\",    (string) the block hash\n"
            "  \"confirmations\" : n,       (numeric) The number of confirmations\n"
            "  \"value\" : x.xxx,           (numeric) The transaction value in PIV\n"
            "  \"scriptPubKey\" : {         (json object)\n"
            "     \"asm\" : \"code\",       (string) \n"
            "     \"hex\" : \"hex\",        (string) \n"
            "     \"reqSigs\" : n,          (numeric) Number of required signatures\n"
            "     \"type\" : \"pubkeyhash\", (string) The type, eg pubkeyhash\n"
            "     \"addresses\" : [          (array of string) array of pivx addresses\n"
            "     \"pivxaddress\"            (string) pivx address\n"
            "        ,...\n"
            "     ]\n"
            "  },\n"
            "  \"coinbase\" : true|false   (boolean) Coinbase or not\n"
            "}\n"

            "\nExamples:\n"
            "\nGet unspent transactions\n" +
            HelpExampleCli("listunspent", "") +
            "\nView the details\n" +
            HelpExampleCli("gettxout", "\"txid\" 1") +
            "\nAs a json rpc call\n" +
            HelpExampleRpc("gettxout", "\"txid\", 1"));

    LOCK(cs_main);

    UniValue ret(UniValue::VOBJ);
    uint256 hash(ParseHashV(request.params[0], "txid"));
    int n = request.params[1].get_int();
    COutPoint out(hash, n);
    bool fMempool = true;
    if (request.params.size() > 2)
        fMempool = request.params[2].get_bool();

    Coin coin;
    if (fMempool) {
        LOCK(mempool.cs);
        CCoinsViewMemPool view(pcoinsTip.get(), mempool);
        if (!view.GetCoin(out, coin) || mempool.isSpent(out)) {// TODO: filtering spent coins should be done by the CCoinsViewMemPool
            return NullUniValue;
        }
    } else {
        if (!pcoinsTip->GetCoin(out, coin)) {
            return NullUniValue;
        }
    }

    CBlockIndex* pindex = LookupBlockIndex(pcoinsTip->GetBestBlock());
    assert(pindex != nullptr);
    ret.pushKV("bestblock", pindex->GetBlockHash().GetHex());
    if (coin.nHeight == MEMPOOL_HEIGHT) {
        ret.pushKV("confirmations", 0);
    } else {
        ret.pushKV("confirmations", (int64_t)(pindex->nHeight - coin.nHeight + 1));
    }
    ret.pushKV("value", ValueFromAmount(coin.out.nValue));
    UniValue o(UniValue::VOBJ);
    ScriptPubKeyToUniv(coin.out.scriptPubKey, o, true);
    ret.pushKV("scriptPubKey", o);
    ret.pushKV("coinbase", (bool)coin.fCoinBase);

    return ret;
}

static const std::string PROOF_HELP =
    "\nThe proof contains the block header and hashes on the path from each payment to the header.\n"
    "It contains no payment data, amount or receiver. Compare the IDs from verifytxoutproof with\n"
    "the payment you expect. A proof for another payment can also be valid.\n"
    "The proof alone cannot show that the block is in the chain. verifytxoutproof checks this\n"
    "node's active chain. Without a node, get the block hash from a trusted source.\n"
    "A block can be replaced. Wait for confirmations or for chainlock to be true.\n";

static UniValue gettxoutproof(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() < 1 || request.params.size() > 2)
        throw std::runtime_error(
            "gettxoutproof [\"txid\",...] ( \"blockhash\" )\n"
            "\nProve that transactions appear in one active block.\n"
            "\nArguments:\n"
            "1. txids        (array of strings, required) Distinct transaction IDs.\n"
            "2. blockhash    (string, optional) Block to search. If omitted, the first ID must\n"
            "                be indexed or have an unspent output.\n"
            "\nResult:\n"
            "\"proof\"         (string) Hex-encoded Merkle proof.\n" + PROOF_HELP);

    const auto& ids = request.params[0].get_array();
    if (ids.empty())
        throw JSONRPCError(RPC_INVALID_PARAMETER, "Parameter 'txids' cannot be empty");

    std::set<uint256> txids;
    uint256 first;
    for (const auto& id : ids.getValues()) {
        const uint256 txid = ParseHashV(id, "txid");
        if (txids.empty()) first = txid;
        if (!txids.insert(txid).second)
            throw JSONRPCError(RPC_INVALID_PARAMETER, "Invalid parameter, duplicated txid: " + txid.GetHex());
    }

    CBlock block;
    {
        LOCK(cs_main);
        const CBlockIndex* index;
        if (!request.params[1].isNull()) {
            index = LookupBlockIndex(ParseHashV(request.params[1], "blockhash"));
            if (!index)
                throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Block not found");
        } else {
            CTransactionRef tx;
            uint256 hashBlock;
            if (!GetTransaction(first, tx, hashBlock, true) || hashBlock.IsNull())
                throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Transaction not yet in block");
            index = LookupBlockIndex(hashBlock);
            if (!index)
                throw JSONRPCError(RPC_INTERNAL_ERROR, "Transaction index corrupt");
        }
        if (!chainActive.Contains(index))
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Block is not in the active chain");
        if (!ReadBlockFromDisk(block, index) || block.vtx.empty() || block.vtx.size() != index->nTx)
            throw JSONRPCError(RPC_INTERNAL_ERROR, "Can't read block from disk");
    }

    CMerkleBlock proof(block, txids);
    std::vector<uint256> matches;
    if (proof.txn.ExtractMatches(matches) != proof.header.hashMerkleRoot)
        throw JSONRPCError(RPC_INTERNAL_ERROR, "Can't read block from disk");
    if (matches.size() != txids.size())
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Not all transactions found in specified or retrieved block");

    CDataStream stream(SER_NETWORK, PROTOCOL_VERSION);
    stream << proof;
    return HexStr(stream);
}

static UniValue verifytxoutproof(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() < 1 || request.params.size() > 2)
        throw std::runtime_error(
            "verifytxoutproof \"proof\" ( verbose )\n"
            "\nCheck a Merkle proof against the active chain.\n"
            "\nArguments:\n"
            "1. proof      (string, required) Hex result of gettxoutproof.\n"
            "2. verbose    (boolean, optional, default=false) Include block details.\n"
            "\nResult:\n"
            "[\"txid\",...]   Transaction IDs in block order, or [] for an invalid tree.\n"
            "With verbose=true, returns an object with txids, blockhash, height, confirmations,\n"
            "time (Unix seconds) and chainlock, or an error if no IDs match.\n" + PROOF_HELP);

    const bool verbose = !request.params[1].isNull() && request.params[1].get_bool();
    CDataStream stream(ParseHexV(request.params[0], "proof"), SER_NETWORK, PROTOCOL_VERSION);
    CMerkleBlock proof;
    try {
        stream >> proof;
    } catch (const std::exception&) {
        throw JSONRPCError(RPC_DESERIALIZATION_ERROR, "Proof decode failed");
    }
    if (!stream.empty())
        throw JSONRPCError(RPC_DESERIALIZATION_ERROR, "Proof decode failed");

    const auto invalid = [verbose]() {
        if (verbose) throw JSONRPCError(RPC_VERIFY_ERROR, "Invalid proof");
        return UniValue(UniValue::VARR);
    };
    std::vector<uint256> matches;
    const uint256 root = proof.txn.ExtractMatches(matches);
    if (root.IsNull() || root != proof.header.hashMerkleRoot)
        return invalid();

    const uint256 hash = proof.header.GetHash();
    LOCK(cs_main);
    const CBlockIndex* index = LookupBlockIndex(hash);
    if (!index || !chainActive.Contains(index) || !index->nTx)
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Block not found in chain");
    if (index->nTx != proof.txn.GetNumTransactions() || matches.empty())
        return invalid();

    UniValue ids(UniValue::VARR);
    for (const auto& id : matches) ids.push_back(id.GetHex());
    if (!verbose) return ids;

    UniValue result(UniValue::VOBJ);
    result.pushKV("txids", ids);
    result.pushKV("blockhash", hash.GetHex());
    result.pushKV("height", index->nHeight);
    result.pushKV("confirmations", chainActive.Height() - index->nHeight + 1);
    result.pushKV("time", index->GetBlockTime());
    result.pushKV("chainlock", llmq::chainLocksHandler->HasChainLock(index->nHeight, hash));
    return result;
}

UniValue verifychain(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() > 1)
        throw std::runtime_error(
            "verifychain ( nblocks )\n"
            "\nVerifies blockchain database.\n"

            "\nArguments:\n"
            "1. nblocks    (numeric, optional, default=288, 0=all) The number of blocks to check.\n"

            "\nResult:\n"
            "true|false       (boolean) Verified or not\n"

            "\nExamples:\n" +
            HelpExampleCli("verifychain", "") + HelpExampleRpc("verifychain", ""));

    LOCK(cs_main);

    int nCheckLevel = gArgs.GetArg("-checklevel", DEFAULT_CHECKLEVEL);
    int nCheckDepth = gArgs.GetArg("-checkblocks", DEFAULT_CHECKBLOCKS);
    if (request.params.size() > 0)
        nCheckDepth = request.params[0].get_int();

    return CVerifyDB().VerifyDB(pcoinsTip.get(), nCheckLevel, nCheckDepth);
}

/** Implementation of IsSuperMajority with better feedback */
static UniValue SoftForkMajorityDesc(int version, const CBlockIndex* pindex, const Consensus::Params& consensusParams)
{
    UniValue rv(UniValue::VOBJ);
    Consensus::UpgradeIndex idx;
    switch(version) {
    case 1:
    case 2:
    case 3:
        idx = Consensus::BASE_NETWORK;
        break;
    case 4:
        idx = Consensus::UPGRADE_ZC;
        break;
    case 5:
        idx = Consensus::UPGRADE_BIP65;
        break;
    case 6:
        idx = Consensus::UPGRADE_V3_4;
        break;
    case 7:
        idx = Consensus::UPGRADE_V4_0;
        break;
    default:
        rv.pushKV("status", false);
        return rv;
    }
    rv.pushKV("status", pindex && consensusParams.NetworkUpgradeActive(pindex->nHeight, idx));
    return rv;
}

static UniValue SoftForkDesc(const std::string &name, int version, const CBlockIndex* pindex)
{
    const Consensus::Params& consensus = Params().GetConsensus();
    UniValue rv(UniValue::VOBJ);
    rv.pushKV("id", name);
    rv.pushKV("version", version);
    rv.pushKV("reject", SoftForkMajorityDesc(version, pindex, consensus));
    return rv;
}

static UniValue NetworkUpgradeDesc(const Consensus::Params& consensusParams, Consensus::UpgradeIndex idx, int height)
{
    UniValue rv(UniValue::VOBJ);
    auto upgrade = NetworkUpgradeInfo[idx];
    rv.pushKV("activationheight", consensusParams.vUpgrades[idx].nActivationHeight);
    switch (NetworkUpgradeState(height, consensusParams, idx)) {
        case UPGRADE_DISABLED: rv.pushKV("status", "disabled"); break;
        case UPGRADE_PENDING: rv.pushKV("status", "pending"); break;
        case UPGRADE_ACTIVE: rv.pushKV("status", "active"); break;
    }
    rv.pushKV("info", upgrade.strInfo);
    return rv;
}

void NetworkUpgradeDescPushBack(
        UniValue& networkUpgrades,
        const Consensus::Params& consensusParams,
        Consensus::UpgradeIndex idx,
        int height)
{
    // Network upgrades with an activation height of NO_ACTIVATION_HEIGHT are
    // hidden. This is used when network upgrade implementations are merged
    // without specifying the activation height.
    if (consensusParams.vUpgrades[idx].nActivationHeight != Consensus::NetworkUpgrade::NO_ACTIVATION_HEIGHT) {
        std::string name = NetworkUpgradeInfo[idx].strName;
        std::replace(name.begin(), name.end(), '_', ' '); // Beautify the name
        networkUpgrades.pushKV(name, NetworkUpgradeDesc(consensusParams, idx, height));
    }
}

UniValue getblockchaininfo(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 0)
        throw std::runtime_error(
            "getblockchaininfo\n"
            "Returns an object containing various state info regarding block chain processing.\n"

            "\nResult:\n"
            "{\n"
            "  \"chain\": \"xxxx\",        (string) current network name (main, test, regtest)\n"
            "  \"blocks\": xxxxxx,         (numeric) the current number of blocks processed in the server\n"
            "  \"headers\": xxxxxx,        (numeric) the current number of headers we have validated\n"
            "  \"bestblockhash\": \"...\", (string) the hash of the currently best block\n"
            "  \"difficulty\": xxxxxx,     (numeric) the current difficulty\n"
            "  \"verificationprogress\": xxxx, (numeric) estimate of verification progress [0..1]\n"
            "  \"chainwork\": \"xxxx\"     (string) total amount of work in active chain, in hexadecimal\n"
            "  \"shield_pool_value\": {  (object) Chain tip shield pool value\n"
            "    \"chainValue\":        (numeric) Total value held by the Sapling circuit up to and including the chain tip\n"
            "    \"valueDelta\":        (numeric) Change in value held by the Sapling circuit over the chain tip block\n"
            "  },\n"
            "  \"initial_block_downloading\": true|false, (boolean) whether the node is in initial block downloading state or not\n"
            "  \"softforks\": [            (array) status of softforks in progress\n"
            "     {\n"
            "        \"id\": \"xxxx\",        (string) name of softfork\n"
            "        \"version\": xx,         (numeric) block version\n"
            "        \"reject\": {           (object) progress toward rejecting pre-softfork blocks\n"
            "           \"status\": xx,       (boolean) true if threshold reached\n"
            "        },\n"
            "     }, ...\n"
            "  ],\n"
            "  \"upgrades\": {                (object) status of network upgrades\n"
            "     \"name\" : {                (string) name of upgrade\n"
            "        \"activationheight\": xxxxxx,  (numeric) block height of activation\n"
            "        \"status\": \"xxxx\",      (string) status of upgrade\n"
            "        \"info\": \"xxxx\",        (string) additional information about upgrade\n"
            "     }, ...\n"
            "}\n"
            "  \"warnings\" : \"...\",         (string) any network and blockchain warnings.\n"

            "\nExamples:\n" +
            HelpExampleCli("getblockchaininfo", "") + HelpExampleRpc("getblockchaininfo", ""));

    LOCK(cs_main);

    const Consensus::Params& consensusParams = Params().GetConsensus();
    const CBlockIndex* pChainTip = chainActive.Tip();
    int nTipHeight = pChainTip ? pChainTip->nHeight : -1;

    UniValue obj(UniValue::VOBJ);
    obj.pushKV("chain", Params().NetworkIDString());
    obj.pushKV("blocks", nTipHeight);
    obj.pushKV("headers", pindexBestHeader ? pindexBestHeader->nHeight : -1);
    obj.pushKV("bestblockhash", pChainTip ? pChainTip->GetBlockHash().GetHex() : "");
    obj.pushKV("difficulty", (double)GetDifficulty());
    obj.pushKV("verificationprogress", Checkpoints::GuessVerificationProgress(pChainTip));
    obj.pushKV("chainwork", pChainTip ? pChainTip->nChainWork.GetHex() : "");
    // Sapling shield pool value
    obj.pushKV("shield_pool_value", pChainTip ? ValuePoolDesc(pChainTip->nChainSaplingValue, pChainTip->nSaplingValue) : 0);
    obj.pushKV("initial_block_downloading", IsInitialBlockDownload());
    UniValue softforks(UniValue::VARR);
    softforks.push_back(SoftForkDesc("bip65", 5, pChainTip));
    obj.pushKV("softforks",             softforks);
    UniValue upgrades(UniValue::VOBJ);
    for (int i = Consensus::BASE_NETWORK + 1; i < (int) Consensus::MAX_NETWORK_UPGRADES; i++) {
        NetworkUpgradeDescPushBack(upgrades, consensusParams, Consensus::UpgradeIndex(i), nTipHeight);
    }
    obj.pushKV("upgrades", upgrades);
    obj.pushKV("warnings", GetWarnings("statusbar"));
    return obj;
}

/** Comparison function for sorting the getchaintips heads.  */
struct CompareBlocksByHeight {
    bool operator()(const CBlockIndex* a, const CBlockIndex* b) const
    {
        /* Make sure that unequal blocks with the same height do not compare
           equal. Use the pointers themselves to make a distinction. */

        if (a->nHeight != b->nHeight)
            return (a->nHeight > b->nHeight);

        return a < b;
    }
};

UniValue getchaintips(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 0)
        throw std::runtime_error(
            "getchaintips\n"
            "Return information about all known tips in the block tree,"
            " including the main chain as well as orphaned branches.\n"

            "\nResult:\n"
            "[\n"
            "  {\n"
            "    \"height\": xxxx,         (numeric) height of the chain tip\n"
            "    \"hash\": \"xxxx\",         (string) block hash of the tip\n"
            "    \"branchlen\": 0          (numeric) zero for main chain\n"
            "    \"status\": \"active\"      (string) \"active\" for the main chain\n"
            "  },\n"
            "  {\n"
            "    \"height\": n,            (numeric) height of the chain tip\n"
            "    \"hash\": \"hash\",       (string) block hash of the tip\n"
            "    \"branchlen\": n,         (numeric) length of branch connecting the tip to the main chain\n"
            "    \"status\": \"xxxx\"      (string) status of the chain (active, valid-fork, valid-headers, headers-only, invalid)\n"
            "  }\n"
            "  ,...\n"
            "]\n"

            "Possible values for status:\n"
            "1.  \"invalid\"               This branch contains at least one invalid block\n"
            "2.  \"headers-only\"          Not all blocks for this branch are available, but the headers are valid\n"
            "3.  \"valid-headers\"         All blocks are available for this branch, but they were never fully validated\n"
            "4.  \"valid-fork\"            This branch is not part of the active chain, but is fully validated\n"
            "5.  \"active\"                This is the tip of the active main chain, which is certainly valid\n"

            "\nExamples:\n" +
            HelpExampleCli("getchaintips", "") + HelpExampleRpc("getchaintips", ""));

    LOCK(cs_main);

    /* Build up a list of chain tips.  We start with the list of all
       known blocks, and successively remove blocks that appear as pprev
       of another block.  */
    std::set<const CBlockIndex*, CompareBlocksByHeight> setTips;
    for (const std::pair<const uint256, CBlockIndex*> & item : mapBlockIndex)
        setTips.insert(item.second);
    for (const std::pair<const uint256, CBlockIndex*> & item : mapBlockIndex) {
        const CBlockIndex* pprev = item.second->pprev;
        if (pprev)
            setTips.erase(pprev);
    }

    // Always report the currently active tip.
    setTips.insert(chainActive.Tip());

    /* Construct the output array.  */
    UniValue res(UniValue::VARR);
    for (const CBlockIndex* block : setTips) {
        UniValue obj(UniValue::VOBJ);
        obj.pushKV("height", block->nHeight);
        obj.pushKV("hash", block->phashBlock->GetHex());

        const int branchLen = block->nHeight - chainActive.FindFork(block)->nHeight;
        obj.pushKV("branchlen", branchLen);

        std::string status;
        if (chainActive.Contains(block)) {
            // This block is part of the currently active chain.
            status = "active";
        } else if (block->nStatus & BLOCK_FAILED_MASK) {
            // This block or one of its ancestors is invalid.
            status = "invalid";
        } else if (block->nChainTx == 0) {
            // This block cannot be connected because full block data for it or one of its parents is missing.
            status = "headers-only";
        } else if (block->IsValid(BLOCK_VALID_SCRIPTS)) {
            // This block is fully validated, but no longer part of the active chain. It was probably the active block once, but was reorganized.
            status = "valid-fork";
        } else if (block->IsValid(BLOCK_VALID_TREE)) {
            // The headers for this block are valid, but it has not been validated. It was probably never part of the most-work chain.
            status = "valid-headers";
        } else {
            // No clue.
            status = "unknown";
        }
        obj.pushKV("status", status);

        res.push_back(obj);
    }

    return res;
}

UniValue mempoolInfoToJSON()
{
    UniValue ret(UniValue::VOBJ);
    ret.pushKV("loaded", mempool.IsLoaded());
    ret.pushKV("size", (int64_t) mempool.size());
    ret.pushKV("bytes", (int64_t) mempool.GetTotalTxSize());
    ret.pushKV("usage", (int64_t) mempool.DynamicMemoryUsage());
    size_t maxmempool = gArgs.GetArg("-maxmempool", DEFAULT_MAX_MEMPOOL_SIZE) * 1000000;
    ret.pushKV("mempoolminfee", ValueFromAmount(std::max(mempool.GetMinFee(maxmempool), ::minRelayTxFee).GetFeePerK()));
    ret.pushKV("minrelaytxfee", ValueFromAmount(::minRelayTxFee.GetFeePerK()));

    return ret;
}

UniValue getmempoolinfo(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 0)
        throw std::runtime_error(
            "getmempoolinfo\n"
            "\nReturns details on the active state of the TX memory pool.\n"

            "\nResult:\n"
            "{\n"
            "  \"loaded\": true|false         (boolean) True if the mempool is fully loaded\n"
            "  \"size\": xxxxx                (numeric) Current tx count\n"
            "  \"bytes\": xxxxx               (numeric) Sum of all tx sizes\n"
            "  \"usage\": xxxxx               (numeric) Total memory usage for the mempool\n"
            "  \"maxmempool\": xxxxx,         (numeric) Maximum memory usage for the mempool\n"
            "  \"mempoolminfee\": xxxxx       (numeric) Minimum fee rate in " + CURRENCY_UNIT + "/kB for tx to be accepted. Is the maximum of minrelaytxfee and minimum mempool fee\n"
            "  \"minrelaytxfee\": xxxxx       (numeric) Current minimum relay fee for transactions\n"
            "}\n"

            "\nExamples:\n" +
            HelpExampleCli("getmempoolinfo", "") + HelpExampleRpc("getmempoolinfo", ""));

    return mempoolInfoToJSON();
}

UniValue invalidateblock(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 1)
        throw std::runtime_error(
            "invalidateblock \"blockhash\"\n"
            "\nPermanently marks a block as invalid, as if it violated a consensus rule. Note: it might take up to some minutes and after calling it's recommended to run recover transactions. \n"

            "\nArguments:\n"
            "1. blockhash   (string, required) the hash of the block to mark as invalid\n"

            "\nExamples:\n" +
            HelpExampleCli("invalidateblock", "\"blockhash\"") + HelpExampleRpc("invalidateblock", "\"blockhash\""));

    uint256 hash(ParseHashV(request.params[0], "blockhash"));
    CValidationState state;

    {
        LOCK(cs_main);
        if (mapBlockIndex.count(hash) == 0)
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Block not found");

        CBlockIndex* pblockindex = mapBlockIndex[hash];
#ifdef ENABLE_WALLET
        // Rebuild wallet witnesses before disconnecting the block if needed.
        std::string errString = "";
        for (auto* pwallet : vpwallets) {
            //Do we need to recreate the witnesscache or is the current one enough?
            if (pwallet->GetSaplingScriptPubKeyMan()->nWitnessCacheSize <= (chainActive.Height() - pblockindex->nHeight + 1)) {
                if (!pwallet->GetSaplingScriptPubKeyMan()->BuildWitnessChain(pblockindex, Params().GetConsensus(), errString)) {
                    throw JSONRPCError(RPC_DATABASE_ERROR, errString);
                }
            }
        }
#endif
        InvalidateBlock(state, Params(), pblockindex);
    }

    if (state.IsValid()) {
        ActivateBestChain(state);
        int nHeight = WITH_LOCK(cs_main, return chainActive.Height(); );
        g_budgetman.SetBestHeight(nHeight);
        mnodeman.SetBestHeight(nHeight);
    }

    if (!state.IsValid()) {
        throw JSONRPCError(RPC_DATABASE_ERROR, state.GetRejectReason());
    }

    return NullUniValue;
}

UniValue reconsiderblock(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 1)
        throw std::runtime_error(
            "reconsiderblock \"blockhash\"\n"
            "\nRemoves invalidity status of a block and its descendants, reconsider them for activation.\n"
            "This can be used to undo the effects of invalidateblock.\n"

            "\nArguments:\n"
            "1. blockhash   (string, required) the hash of the block to reconsider\n"

            "\nExamples:\n" +
            HelpExampleCli("reconsiderblock", "\"blockhash\"") + HelpExampleRpc("reconsiderblock", "\"blockhash\""));

    uint256 hash(ParseHashV(request.params[0], "blockhash"));
    CValidationState state;

    {
        LOCK(cs_main);
        if (mapBlockIndex.count(hash) == 0)
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Block not found");

        CBlockIndex* pblockindex = mapBlockIndex[hash];
        ReconsiderBlock(state, pblockindex);
    }

    if (state.IsValid()) {
        ActivateBestChain(state);
        int nHeight = WITH_LOCK(cs_main, return chainActive.Height(); );
        g_budgetman.SetBestHeight(nHeight);
        mnodeman.SetBestHeight(nHeight);
    }

    if (!state.IsValid()) {
        throw JSONRPCError(RPC_DATABASE_ERROR, state.GetRejectReason());
    }

    return NullUniValue;
}

void validaterange(const UniValue& params, int& heightStart, int& heightEnd, int minHeightStart = 1)
{
    if (params.size() < 2) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "Not enough parameters in validaterange");
    }

    int nBestHeight;
    {
        LOCK(cs_main);
        nBestHeight = chainActive.Height();
    }

    heightStart = params[0].get_int();
    if (heightStart > nBestHeight) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("Invalid starting block (%d). Out of range.", heightStart));
    }

    const int range = params[1].get_int();
    if (range < 1) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "Invalid block range. Must be strictly positive.");
    }

    const int64_t last = static_cast<int64_t>(heightStart) + range - 1;
    if (last > nBestHeight) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("Invalid ending block (%d). Out of range.", last));
    }
    heightEnd = static_cast<int>(last);

    if (heightStart < minHeightStart && heightEnd >= minHeightStart) {
        heightStart = minHeightStart;
    }
}

static UniValue BlockIndexStats(const CBlockIndex* pindex, int heightStart);

static const std::string BLOCK_INDEX_STATS_RESULT =
    "\nResult:\n"
    "{\n"
    "  \"Starting block\": n    (numeric) First counted block height\n"
    "  \"Ending block\": n      (numeric) Last counted block height\n"
    "  \"txcount\": n           (numeric) Transactions excluding coinbase and coinstake\n"
    "  \"txcount_all\": n       (numeric) Transactions including coinbase and coinstake\n"
    "  \"txbytes\": n           (numeric) Serialized bytes of transactions used for fee calculation\n"
    "  \"ttlfee\": \"amount\"     (string) Total fees in PIV, excluding Zerocoin transactions\n"
    "  \"feeperkb\": \"amount\"   (string) Average fee in PIV per 1,000 serialized bytes\n"
    "}\n";

UniValue getblockindexstats(const JSONRPCRequest& request) {
    if (request.fHelp || request.params.size() != 2)
        throw std::runtime_error(
                "getblockindexstats height range\n"
                "\nReturns aggregated BlockIndex data for blocks "
                "\n[height, height+1, height+2, ..., height+range-1]\n"

                "\nArguments:\n"
                "1. height             (numeric, required) block height where the search starts.\n"
                "2. range              (numeric, required) number of blocks to include.\n" +
                BLOCK_INDEX_STATS_RESULT +

                "\nExamples:\n" +
                HelpExampleCli("getblockindexstats", "1200000 1000") +
                HelpExampleRpc("getblockindexstats", "1200000, 1000"));

    int heightStart, heightEnd;
    validaterange(request.params, heightStart, heightEnd);
    const CBlockIndex* pindex = WITH_LOCK(cs_main, return chainActive[heightEnd]);
    if (!pindex)
        throw JSONRPCError(RPC_INVALID_PARAMETER, "invalid block height");
    return BlockIndexStats(pindex, heightStart);
}

static UniValue BlockIndexStats(const CBlockIndex* pindex, int heightStart)
{
    UniValue ret(UniValue::VOBJ);
    ret.pushKV("Starting block", heightStart);
    ret.pushKV("Ending block", pindex->nHeight);

    CAmount nFees = 0;
    int64_t nBytes = 0;
    int64_t nTxCount = 0;
    int64_t nTxCount_all = 0;

    while (pindex && pindex->nHeight >= heightStart) {
        CBlock block;
        if (!ReadBlockFromDisk(block, pindex)) {
            throw JSONRPCError(RPC_DATABASE_ERROR, "failed to read block from disk");
        }

        const int ntx = block.vtx.size();
        const int firstTxIndex = block.IsProofOfStake() ? 2 : 1;
        nTxCount_all += ntx;
        nTxCount = nTxCount + ntx - firstTxIndex;

        // loop through each tx in block and save size and fee (except for coinbase/coinstake)
        for (int idx = firstTxIndex; idx < ntx; idx++) {
            const CTransaction& tx = *(block.vtx[idx]);

            // zerocoin txes have fixed fee, don't count them here.
            if (tx.ContainsZerocoins())
                continue;

            // Transaction size
            nBytes += GetSerializeSize(tx, CLIENT_VERSION);

            // Transparent inputs
            CAmount nValueIn = tx.GetShieldedValueIn();
            for (unsigned int j = 0; j < tx.vin.size(); j++) {
                COutPoint prevout = tx.vin[j].prevout;
                CTransactionRef txPrev;
                uint256 hashBlock;
                if(!GetTransaction(prevout.hash, txPrev, hashBlock, true))
                    throw JSONRPCError(RPC_DATABASE_ERROR, "failed to read tx from disk");
                nValueIn += txPrev->vout[prevout.n].nValue;
            }
            nFees += nValueIn - tx.GetValueOut();
        }
        pindex = pindex->pprev;
    }

    // get fee rate
    CFeeRate nFeeRate = CFeeRate(nFees, nBytes);

    // return UniValue object
    ret.pushKV("txcount", (int64_t)nTxCount);
    ret.pushKV("txcount_all", (int64_t)nTxCount_all);
    ret.pushKV("txbytes", (int64_t)nBytes);
    ret.pushKV("ttlfee", FormatMoney(nFees));
    ret.pushKV("feeperkb", FormatMoney(nFeeRate.GetFeePerK()));

    return ret;
}

UniValue getfeeinfo(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 1)
        throw std::runtime_error(
            "getfeeinfo blocks\n"
            "\nReturns details of transaction fees over the last n blocks.\n"

            "\nArguments:\n"
            "1. blocks     (int, required) number of blocks ending at the current tip (1 to the current height)\n" +
            BLOCK_INDEX_STATS_RESULT +

            "\nExamples:\n" +
            HelpExampleCli("getfeeinfo", "5") + HelpExampleRpc("getfeeinfo", "5"));

    const int nBlocks = request.params[0].get_int();
    const CBlockIndex* tip = WITH_LOCK(cs_main, return chainActive.Tip());
    if (!tip || nBlocks < 1 || nBlocks > tip->nHeight)
        throw JSONRPCError(RPC_INVALID_PARAMETER, "Block count must be between 1 and the current height.");
    return BlockIndexStats(tip, tip->nHeight - nBlocks + 1);
}

//! Search for a given set of pubkey scripts
bool FindScriptPubKey(std::atomic<int>& scan_progress, const std::atomic<bool>& should_abort, int64_t& count, CCoinsViewCursor* cursor, const std::set<CScript>& needles, std::map<COutPoint, Coin>& out_results) {
    scan_progress = 0;
    count = 0;
    while (cursor->Valid()) {
        COutPoint key;
        Coin coin;
        if (!cursor->GetKey(key) || !cursor->GetValue(coin)) return false;
        if (++count % 8192 == 0) {
            boost::this_thread::interruption_point();
            if (should_abort) {
                // allow to abort the scan via the abort reference
                return false;
            }
        }
        if (count % 256 == 0) {
            // update progress reference every 256 item
            uint32_t high = 0x100 * *key.hash.begin() + *(key.hash.begin() + 1);
            scan_progress = (int)(high * 100.0 / 65536.0 + 0.5);
        }
        if (needles.count(coin.out.scriptPubKey)) {
            out_results.emplace(key, coin);
        }
        cursor->Next();
    }
    scan_progress = 100;
    return true;
}

/** RAII object to prevent concurrency issue when scanning the txout set */
static std::mutex g_utxosetscan;
static std::atomic<int> g_scan_progress;
static std::atomic<bool> g_scan_in_progress;
static std::atomic<bool> g_should_abort_scan;
class CoinsViewScanReserver
{
private:
    bool m_could_reserve;
public:
    explicit CoinsViewScanReserver() : m_could_reserve(false) {}

    bool reserve() {
        assert (!m_could_reserve);
        std::lock_guard<std::mutex> lock(g_utxosetscan);
        if (g_scan_in_progress) {
            return false;
        }
        g_scan_in_progress = true;
        m_could_reserve = true;
        return true;
    }

    ~CoinsViewScanReserver() {
        if (m_could_reserve) {
            std::lock_guard<std::mutex> lock(g_utxosetscan);
            g_scan_in_progress = false;
        }
    }
};

UniValue scantxoutset(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() < 1 || request.params.size() > 2)
        throw std::runtime_error(
            "scantxoutset <action> ( <scanobjects> )\n"
            "\nEXPERIMENTAL warning: this call may be removed or changed in future releases.\n"
            "\nScans the unspent transaction output set for entries that match certain output descriptors.\n"
            "Examples of output descriptors are:\n"
            "    addr(<address>)                      Outputs whose scriptPubKey corresponds to the specified address (does not include P2PK)\n"
            "    raw(<hex script>)                    Outputs whose scriptPubKey equals the specified hex scripts\n"
            "    combo(<pubkey>)                      P2PK and P2PKH outputs for the given pubkey\n"
            "    pkh(<pubkey>)                        P2PKH outputs for the given pubkey\n"
            "    sh(multi(<n>,<pubkey>,<pubkey>,...)) P2SH-multisig outputs for the given threshold and pubkeys\n"
            "\nIn the above, <pubkey> either refers to a fixed public key in hexadecimal notation, or to an DRKV/DRKP optionally followed by one\n"
            "or more path elements separated by \"/\", and optionally ending in \"/*\" (unhardened), or \"/*'\" or \"/*h\" (hardened) to specify all\n"
            "unhardened or hardened child keys.\n"
            "In the latter case, a range needs to be specified by below if different from 1000.\n"
            "For more information on output descriptors, see the documentation in the doc/descriptors.md file.\n"
            "\nArguments:\n"
            "1. \"action\"                       (string, required) The action to execute\n"
            "                                      \"start\" for starting a scan\n"
            "                                      \"abort\" for aborting the current scan (returns true when abort was successful)\n"
            "                                      \"status\" for progress report (in %) of the current scan\n"
            "2. \"scanobjects\"                  (array, required) Array of scan objects\n"
            "    [                             Every scan object is either a string descriptor or an object:\n"
            "        \"descriptor\",             (string, optional) An output descriptor\n"
            "        {                         (object, optional) An object with output descriptor and metadata\n"
            "          \"desc\": \"descriptor\",   (string, required) An output descriptor\n"
            "          \"range\": n,             (numeric, optional) Up to what child index HD chains should be explored (default: 1000)\n"
            "        },\n"
            "        ...\n"
            "    ]\n"
            "\nResult:\n"
            "{\n"
            "  \"unspents\": [\n"
            "    {\n"
            "    \"txid\" : \"transactionid\",     (string) The transaction id\n"
            "    \"vout\": n,                    (numeric) the vout value\n"
            "    \"scriptPubKey\" : \"script\",    (string) the script key\n"
            "    \"amount\" : x.xxx,             (numeric) The total amount in " + CURRENCY_UNIT + " of the unspent output\n"
            "    \"height\" : n,                 (numeric) Height of the unspent transaction output\n"
            "   }\n"
            "   ,...], \n"
            " \"total_amount\" : x.xxx,          (numeric) The total amount of all found unspent outputs in " + CURRENCY_UNIT + "\n"
            "]\n"
        );

    RPCTypeCheck(request.params, {UniValue::VSTR, UniValue::VARR});

    UniValue result(UniValue::VOBJ);
    if (request.params[0].get_str() == "status") {
        CoinsViewScanReserver reserver;
        if (reserver.reserve()) {
            // no scan in progress
            return NullUniValue;
        }
        result.pushKV("progress", g_scan_progress);
        return result;
    } else if (request.params[0].get_str() == "abort") {
        CoinsViewScanReserver reserver;
        if (reserver.reserve()) {
            // reserve was possible which means no scan was running
            return false;
        }
        // set the abort flag
        g_should_abort_scan = true;
        return true;
    } else if (request.params[0].get_str() == "start") {
        CoinsViewScanReserver reserver;
        if (!reserver.reserve()) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "Scan already in progress, use action \"abort\" or \"status\"");
        }
        std::set<CScript> needles;
        CAmount total_in = 0;

        // loop through the scan objects
        for (const UniValue& scanobject : request.params[1].get_array().getValues()) {
            std::string desc_str;
            int range = 1000;
            if (scanobject.isStr()) {
                desc_str = scanobject.get_str();
            } else if (scanobject.isObject()) {
                UniValue desc_uni = find_value(scanobject, "desc");
                if (desc_uni.isNull()) throw JSONRPCError(RPC_INVALID_PARAMETER, "Descriptor needs to be provided in scan object");
                desc_str = desc_uni.get_str();
                UniValue range_uni = find_value(scanobject, "range");
                if (!range_uni.isNull()) {
                    range = range_uni.get_int();
                    if (range < 0 || range > 1000000) throw JSONRPCError(RPC_INVALID_PARAMETER, "range out of range");
                }
            } else {
                throw JSONRPCError(RPC_INVALID_PARAMETER, "Scan object needs to be either a string or an object");
            }

            FlatSigningProvider provider;
            auto desc = Parse(desc_str, provider);
            if (!desc) {
                throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, strprintf("Invalid descriptor '%s'", desc_str));
            }
            if (!desc->IsRange()) range = 0;
            for (int i = 0; i <= range; ++i) {
                std::vector<CScript> scripts;
                if (!desc->Expand(i, provider, scripts, provider)) {
                    throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, strprintf("Cannot derive script without private keys: '%s'", desc_str));
                }
                needles.insert(scripts.begin(), scripts.end());
            }
        }

        // Scan the unspent transaction output set for inputs
        UniValue unspents(UniValue::VARR);
        std::vector<CTxOut> input_txos;
        std::map<COutPoint, Coin> coins;
        g_should_abort_scan = false;
        g_scan_progress = 0;
        int64_t count = 0;
        std::unique_ptr<CCoinsViewCursor> pcursor;
        {
            LOCK(cs_main);
            FlushStateToDisk();
            pcursor = std::unique_ptr<CCoinsViewCursor>(pcoinsdbview->Cursor());
            assert(pcursor);
        }
        bool res = FindScriptPubKey(g_scan_progress, g_should_abort_scan, count, pcursor.get(), needles, coins);
        result.pushKV("success", res);
        result.pushKV("searched_items", count);

        for (const auto& it : coins) {
            const COutPoint& outpoint = it.first;
            const Coin& coin = it.second;
            const CTxOut& txo = coin.out;
            input_txos.push_back(txo);
            total_in += txo.nValue;

            UniValue unspent(UniValue::VOBJ);
            unspent.pushKV("txid", outpoint.hash.GetHex());
            unspent.pushKV("vout", (int32_t)outpoint.n);
            unspent.pushKV("scriptPubKey", HexStr(txo.scriptPubKey));
            unspent.pushKV("amount", ValueFromAmount(txo.nValue));
            unspent.pushKV("height", (int32_t)coin.nHeight);

            unspents.push_back(unspent);
        }
        result.pushKV("unspents", unspents);
        result.pushKV("total_amount", ValueFromAmount(total_in));
    } else {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "Invalid command");
    }
    return result;
}

// clang-format off
static const CRPCCommand commands[] =
{ //  category              name                      actor (function)         okSafe argNames
  //  --------------------- ------------------------  -----------------------  ------ --------
    { "blockchain",         "getbestblockhash",       &getbestblockhash,       true,  {} },
    { "blockchain",         "getbestsaplinganchor",   &getbestsaplinganchor,   true,  {} },
    { "blockchain",         "getsaplingtreestate",    &getsaplingtreestate,    true,  {"hash_or_height"} },
    { "blockchain",         "getcompactblocks",       &getcompactblocks,       true,  {"start_height","count"} },
    { "blockchain",         "getindexinfo",           &getindexinfo,           true,  {} },
    { "blockchain",         "getblockfilters",        &getblockfilters,        true,  {"start_height","count"} },
    { "blockchain",         "getblockfilterheader",   &getblockfilterheader,   true,  {"start_height","count","previous_header"} },
    { "blockchain",         "getcompactmempool",      &getcompactmempool,      true,  {"known"} },
    { "blockchain",         "getblock",               &getblock,               true,  {"blockhash","verbose|verbosity"} },
    { "blockchain",         "getblockchaininfo",      &getblockchaininfo,      true,  {} },
    { "blockchain",         "getbestchainlock",       &getbestchainlock,       true,  {} },
    { "blockchain",         "getblockcount",          &getblockcount,          true,  {} },
    { "blockchain",         "getblockhash",           &getblockhash,           true,  {"height"} },
    { "blockchain",         "getblockheader",         &getblockheader,         false, {"blockhash","verbose"} },
    { "blockchain",         "getblockindexstats",     &getblockindexstats,     true,  {"height","range"} },
    { "blockchain",         "getchaintips",           &getchaintips,           true,  {} },
    { "blockchain",         "getdifficulty",          &getdifficulty,          true,  {} },
    { "blockchain",         "getfeeinfo",             &getfeeinfo,             true,  {"blocks"} },
    { "blockchain",         "getmempoolinfo",         &getmempoolinfo,         true,  {} },
    { "blockchain",         "getrawmempool",          &getrawmempool,          true,  {"verbose"} },
    { "blockchain",         "getsupplyinfo",          &getsupplyinfo,          true,  {"force_update"} },
    { "blockchain",         "getsupplychange",        &getsupplychange,        true,  {"blocks","end_height"} },
    { "blockchain",         "gettxout",               &gettxout,               true,  {"txid","n","include_mempool"} },
    { "blockchain",         "gettxoutproof",          &gettxoutproof,          true,  {"txids","blockhash"} },
    { "blockchain",         "verifytxoutproof",       &verifytxoutproof,       true,  {"proof","verbose"} },
    { "blockchain",         "gettxoutsetinfo",        &gettxoutsetinfo,        true,  {} },
    { "blockchain",         "scantxoutset",           &scantxoutset,           true,  {"action", "scanobjects"} },
    { "blockchain",         "verifychain",            &verifychain,            true,  {"nblocks"} },

    /* Not shown in help */
    { "hidden",             "invalidateblock",        &invalidateblock,        true,  {"blockhash"} },
    { "hidden",             "reconsiderblock",        &reconsiderblock,        true,  {"blockhash"} },
    { "hidden",             "waitforblock",           &waitforblock,           true,  {"blockhash","timeout"} },
    { "hidden",             "waitforblockheight",     &waitforblockheight,     true,  {"height","timeout"} },
    { "hidden",             "waitfornewblock",        &waitfornewblock,        true,  {"timeout"} },
    { "hidden",             "syncwithvalidationinterfacequeue", &syncwithvalidationinterfacequeue, true,  {} },
};
// clang-format on

void RegisterBlockchainRPCCommands(CRPCTable &tableRPC)
{
    for (unsigned int vcidx = 0; vcidx < ARRAYLEN(commands); vcidx++)
        tableRPC.appendCommand(commands[vcidx].name, &commands[vcidx]);
}
