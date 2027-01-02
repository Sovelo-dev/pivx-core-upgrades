// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.
// Based on the BlockFilterIndex design in Bitcoin Core 0.21.0 (MIT).

#include "index/blockfilterindex.h"
#include "blockfilter.h"
#include "consensus/merkle.h"
#include "undo.h"

std::unique_ptr<BlockFilterIndex> g_block_filter_index;

std::vector<unsigned char> MakeBlockFilter(const CBlockIndex* pindex, size_t& bytes)
{
    CBlock block;
    bool mutated = false;
    if (!ReadBlockFromDisk(block, pindex) || BlockMerkleRoot(block, &mutated) != block.hashMerkleRoot || mutated)
        throw std::runtime_error("Can't read block from disk");

    CBlockUndo undo;
    if (pindex->nHeight > 0 && (!UndoReadFromDisk(undo, pindex) || undo.vtxundo.size() + 1 != block.vtx.size()))
        throw std::runtime_error("Can't read undo data from disk");

    bytes += ::GetSerializeSize(block, CLIENT_VERSION) + ::GetSerializeSize(undo, CLIENT_VERSION);
    return BasicBlockFilter(block, undo).GetEncoded();
}

static BlockFilterEntry MakeEntry(const CBlockIndex* block, const BlockFilterEntry& previous)
{
    BlockFilterEntry entry;
    size_t bytes = 0;
    entry.filter = MakeBlockFilter(block, bytes);
    entry.header = BlockFilterHeader(BlockFilterHash(entry.filter), previous.header);
    return entry;
}

BlockFilterIndex::BlockFilterIndex(size_t cache, bool fMemory, bool fWipe) :
    BaseIndex("Block filter index", Path(), MakeEntry, cache, fMemory, fWipe)
{
}
