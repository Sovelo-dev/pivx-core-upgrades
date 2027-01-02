// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#ifndef PIVX_TEST_FILTERCHAIN_H
#define PIVX_TEST_FILTERCHAIN_H

#include "test/test_pivx.h"

#include "arith_uint256.h"
#include "chainparams.h"
#include "coins.h"
#include "consensus/merkle.h"
#include "hash.h"
#include "rpc/protocol.h"
#include "rpc/server.h"
#include "streams.h"
#include "undo.h"
#include "validation.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <thread>

#include <boost/test/unit_test.hpp>

namespace {
UniValue Ask(int height, int count = 1000, const char* method = "getblockfilters")
{
    JSONRPCRequest request;
    request.strMethod = method;
    request.fHelp = false;
    request.params = UniValue(UniValue::VARR);
    request.params.push_back(height);
    request.params.push_back(count);
    try {
        return tableRPC[request.strMethod]->actor(request);
    } catch (const UniValue& error) {
        return error;
    }
}

// As in compactblocks_review_tests, install disk records without connecting blocks.
struct FilterChain : RegTestingSetup {
    CBlockIndex* genesis = WITH_LOCK(cs_main, return chainActive[0]);
    std::deque<uint256> hashes;
    std::deque<CBlockIndex> indexes;
    FlatFilePos data{1, 0}, rev{1, 8};

    ~FilterChain() { WITH_LOCK(cs_main, chainActive.SetTip(genesis)); }

    CBlockIndex* Add(CBlockIndex* prev, size_t bytes = 0, size_t coins = 1, bool damaged = false)
    {
        CBlockUndo undo;
        if (coins) {
            undo.vtxundo.resize(1);
            CScript script(OP_TRUE);
            if (coins > 1) script.resize(10000);
            undo.vtxundo.front().vprevout.resize(coins, Coin(CTxOut(1, script), 1, false, false));
        }

        CBlock block;
        block.hashPrevBlock = prev->GetBlockHash();
        block.nTime = prev->nTime + 60;
        block.nBits = UintToArith256(Params().GetConsensus().powLimit).GetCompact();
        CMutableTransaction reward, payment;
        reward.vout.emplace_back(1, CScript() << int64_t(indexes.size() + 1));
        payment.vin.resize(coins ? coins : 1);
        payment.vout.emplace_back(1, CScript(OP_RETURN));
        auto& padding = payment.vout.front().scriptPubKey;
        if (bytes) padding.resize(70000);
        block.vtx = {MakeTransactionRef(reward), MakeTransactionRef(payment)};
        const size_t undoSize = GetSerializeSize(undo, CLIENT_VERSION);
        if (bytes) {
            // Keep the same CompactSize width while padding this ignored output.
            padding.resize(padding.size() + bytes - GetSerializeSize(block, CLIENT_VERSION) - undoSize);
            block.vtx.back() = MakeTransactionRef(payment);
            BOOST_REQUIRE_EQUAL(GetSerializeSize(block, CLIENT_VERSION) + undoSize, bytes);
        }
        block.hashMerkleRoot = BlockMerkleRoot(block);
        if (damaged) {
            payment.vout.front().nValue++;
            block.vtx.back() = MakeTransactionRef(payment);
        }
        while (UintToArith256(block.GetHash()) > UintToArith256(Params().GetConsensus().powLimit)) ++block.nNonce;

        FlatFilePos pos = data;
        BOOST_REQUIRE(WriteBlockToDisk(block, pos));
        data.nPos = pos.nPos + GetSerializeSize(block, CLIENT_VERSION);
        CAutoFile file(OpenUndoFile(rev), SER_DISK, CLIENT_VERSION);
        BOOST_REQUIRE(!file.IsNull());
        CHashWriter writer(SER_GETHASH, PROTOCOL_VERSION);
        writer << block.hashPrevBlock << undo;
        file << undo << writer.GetHash();

        hashes.push_back(block.GetHash());
        indexes.emplace_back(block);
        auto& index = indexes.back();
        index.phashBlock = &hashes.back();
        index.pprev = prev;
        index.nHeight = prev->nHeight + 1;
        LOCK(cs_main);
        index.nFile = pos.nFile;
        index.nDataPos = pos.nPos;
        index.nUndoPos = rev.nPos;
        index.nStatus |= BLOCK_HAVE_DATA | BLOCK_HAVE_UNDO;
        rev.nPos += undoSize + 32;
        return &index;
    }
};
}

#endif // PIVX_TEST_FILTERCHAIN_H
