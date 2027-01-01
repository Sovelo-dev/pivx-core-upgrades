// Copyright (c) 2015-2020 The Zcash developers
// Copyright (c) 2020 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#ifndef PIVX_SAPLING_SAPLING_CORE_WRITE_H
#define PIVX_SAPLING_SAPLING_CORE_WRITE_H

#include "primitives/transaction.h"
#include "sapling/incrementalmerkletree.h"
#include <string>
#include <univalue.h>

std::string EncodeHexSaplingTree(const SaplingMerkleTree& tree);

// Format Sapling tx information in json.
void TxSaplingToJSON(const CTransaction& tx, UniValue& entry);

// Return zero for an unlisted transaction. Otherwise append it and count one payment plus its spends and outputs.
size_t AppendCompactSaplingTx(const CTransaction& tx, unsigned int index, UniValue& vtx);

#endif // PIVX_SAPLING_SAPLING_CORE_WRITE_H
