// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#ifndef PIVX_INDEX_BLOCKFILTERINDEX_H
#define PIVX_INDEX_BLOCKFILTERINDEX_H

#include "index/base.h"

std::vector<unsigned char> MakeBlockFilter(const CBlockIndex* pindex, size_t& bytes);

struct BlockFilterEntry {
    uint256 hash;
    uint256 header;
    std::vector<unsigned char> filter;
    SERIALIZE_METHODS(BlockFilterEntry, obj) { READWRITE(obj.hash, obj.header, obj.filter); }
};

class BlockFilterIndex final : public BaseIndex<BlockFilterEntry>
{
public:
    using Entry = BlockFilterEntry;
    static fs::path Path() { return GetDataDir() / "indexes" / "blockfilter"; }
    BlockFilterIndex(size_t cache, bool fMemory = false, bool fWipe = false);
};

extern std::unique_ptr<BlockFilterIndex> g_block_filter_index;

#endif // PIVX_INDEX_BLOCKFILTERINDEX_H
