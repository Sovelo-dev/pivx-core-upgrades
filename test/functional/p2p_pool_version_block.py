#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php.
"""Blocks with a version 4 payment are refused, and the chain goes on."""

from test_framework.authproxy import JSONRPCException
from test_framework.blocktools import create_block, create_coinbase, create_transaction
from test_framework.messages import COIN, CTransaction, ser_compact_size
from test_framework.mininode import P2PDataStore
from test_framework.script import CScript, OP_TRUE
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error


class OldLayout(CTransaction):
    def serialize_without_witness(self):
        # Omit the branch and the empty part count.
        return super().serialize_without_witness()[:-5]


class PoolVersionBlockTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.setup_clean_chain = True
        self.extra_args = [["-whitelist=127.0.0.1"]]

    def connect(self):
        self.nodes[0].add_p2p_connection(P2PDataStore())
        self.nodes[0].p2p.wait_for_verack()

    def block_with(self, txs):
        node = self.nodes[0]
        best = node.getblock(node.getbestblockhash())
        self.offset += 1
        block = create_block(int(best["hash"], 16), create_coinbase(best["height"] + 1), best["time"] + self.offset)
        block.vtx.extend(txs)
        block.hashMerkleRoot = block.calc_merkle_root()
        block.rehash()
        block.solve()
        return block

    def run_test(self):
        node = self.nodes[0]
        self.offset = 0
        self.connect()
        first = self.block_with([])
        node.p2p.send_blocks_and_test([first], node, success=True)
        node.generate(100)
        tip = node.getbestblockhash()

        spend = create_transaction(first.vtx[0], 0, b"", 50 * COIN, CScript([OP_TRUE]))
        after = create_transaction(spend, 0, b"", 50 * COIN, CScript([OP_TRUE]))

        full = CTransaction(spend)
        full.nVersion = 4
        full.nPoolBranch = 0x32564950
        data = b"\x01" + bytes(820) + b"\x03" + bytes(40)
        data += ser_compact_size(4992) + bytes(4992 + 64 + 64)
        full.vPoolParts = [(4, 0, data)]
        full.rehash()
        empty = CTransaction(spend)
        empty.nVersion = 4
        empty.rehash()
        old = OldLayout(spend)
        old.nVersion = 4
        old.rehash()

        self.log.info("Blocks with version 4 in the new layout")
        bad = [self.block_with([full]), self.block_with([empty])]
        for block in bad:
            node.p2p.send_blocks_and_test([block], node, success=False, reject_reason="bad-tx-version-too-high")
        self.log.info("Blocks with version 4 in the old layout, last and in the middle")
        bad += [self.block_with([old]), self.block_with([old, after])]
        for block in bad[2:]:
            node.p2p.send_blocks_and_test([block], node, success=False)
        for block in bad:
            try:
                assert node.submitblock(block.serialize().hex()) is not None
            except JSONRPCException as e:
                assert "Block decode failed" in e.error["message"]
            assert_equal(node.getbestblockhash(), tip)
        assert_raises_rpc_error(None, None, node.sendrawtransaction, full.serialize().hex())
        assert_raises_rpc_error(None, None, node.sendrawtransaction, old.serialize().hex())

        self.log.info("The same after a restart")
        self.restart_node(0, self.extra_args[0])
        assert_equal(node.getbestblockhash(), tip)
        self.connect()
        for block in bad:
            node.p2p.send_blocks_and_test([block], node, success=False)

        self.log.info("A good block at the same height still counts")
        good = self.block_with([spend, after])
        node.p2p.send_blocks_and_test([good], node, success=True)

        self.log.info("Going back and forward again")
        node.invalidateblock(good.hash)
        assert_equal(node.getbestblockhash(), tip)
        node.reconsiderblock(good.hash)
        assert_equal(node.getbestblockhash(), good.hash)
        assert_equal(node.getblockcount(), 102)


if __name__ == '__main__':
    PoolVersionBlockTest().main()
