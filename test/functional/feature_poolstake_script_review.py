#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Test that the script of a pool stake changes nothing on the chain yet.

Node 0 takes nonstandard payments into its waiting list, node 1 has the usual rules.
1. The waiting list of node 1 refuses to make and to spend such an output.
2. Blocks with such an output count for both nodes. The wallet that has both keys does not count the coin.
3. A block that uses the staking branch is refused by both nodes. The owner branch is good.
4. A step back on the chain, a restart and a reindex give the same answers.
"""

from test_framework.blocktools import create_block, create_coinbase
from test_framework.messages import COIN, COutPoint, CTransaction, CTxIn, CTxOut, FromHex, ToHex
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, hex_str_to_bytes, wait_until


class PoolStakeScriptReviewTest(PivxTestFramework):

    def set_test_params(self):
        self.setup_clean_chain = True
        self.num_nodes = 2
        self.extra_args = [["-acceptnonstdtxn=1"], ["-acceptnonstdtxn=0"]]

    def key_hash(self, address):
        return self.nodes[0].validateaddress(address)["scriptPubKey"][6:46]

    def block_with(self, tx):
        """A block on the tip that holds tx."""
        node = self.nodes[0]
        tip = node.getblockheader(node.getbestblockhash())
        coinbase = create_coinbase(tip["height"] + 1)
        coinbase.vout[0].nValue = COIN
        coinbase.rehash()
        block = create_block(int(tip["hash"], 16), coinbase, tip["time"] + 1)
        block.vtx.append(tx)
        block.hashMerkleRoot = block.calc_merkle_root()
        block.solve()
        return block

    def pool_coin(self, n):
        return self.nodes[n].gettxout(self.pool_txid, 0, False)

    def check_unspent(self):
        for n in range(2):
            coin = self.pool_coin(n)
            assert_equal(coin["scriptPubKey"]["type"], "poolstake")
            assert_equal(coin["scriptPubKey"]["hex"], self.script)
        assert_equal([u for u in self.nodes[0].listunspent(0) if u["txid"] == self.pool_txid], [])

    def refuse_staking_branch(self):
        """The staking branch in a block is refused by both nodes."""
        tip = self.nodes[0].getbestblockhash()
        raw = self.block_with(self.staking).serialize().hex()
        for node in self.nodes:
            assert node.submitblock(raw) is not None
            assert_equal(node.getbestblockhash(), tip)

    def run_test(self):
        usual_error = "scriptpubkey"
        self.nodes[0].generate(110)
        self.sync_blocks()

        self.log.info("Make the output")
        staker = self.nodes[0].getnewaddress()
        owner = self.nodes[0].getnewaddress()
        self.script = "76a97b63d314" + self.key_hash(staker) + "6714" + self.key_hash(owner) + "6888ac"
        coin = self.nodes[0].listunspent()[0]
        value = int(coin["amount"] * COIN) - COIN // 100
        tx = CTransaction()
        tx.vin.append(CTxIn(COutPoint(int(coin["txid"], 16), coin["vout"])))
        tx.vout.append(CTxOut(value, hex_str_to_bytes(self.script)))
        signed = self.nodes[0].signrawtransaction(ToHex(tx))
        assert_equal(signed["complete"], True)
        assert_raises_rpc_error(-26, usual_error, self.nodes[1].sendrawtransaction, signed["hex"])
        self.pool_txid = self.nodes[0].sendrawtransaction(signed["hex"])
        self.nodes[0].generate(1)
        self.sync_blocks()
        self.check_unspent()

        self.log.info("The owner branch can be signed, the waiting list with the usual rules refuses it")
        spend = CTransaction()
        spend.vin.append(CTxIn(COutPoint(int(self.pool_txid, 16), 0)))
        spend.vout.append(CTxOut(value - COIN // 100,
                                 hex_str_to_bytes("76a914" + self.key_hash(owner) + "88ac")))
        signed = self.nodes[0].signrawtransaction(ToHex(spend))
        assert_equal(signed["complete"], True)
        assert_raises_rpc_error(-26, "bad-txns-nonstandard-inputs", self.nodes[1].sendrawtransaction, signed["hex"])
        owning = FromHex(CTransaction(), signed["hex"])
        owning.rehash()

        self.log.info("The staking branch is refused in the waiting list and in a block")
        sig = bytearray(owning.vin[0].scriptSig)
        selector = sig[0] + 2
        assert_equal((sig[selector - 1], sig[selector]), (1, 0))
        sig[selector] = 0x51
        self.staking = FromHex(CTransaction(), signed["hex"])
        self.staking.vin[0].scriptSig = bytes(sig)
        self.staking.rehash()
        assert_raises_rpc_error(-26, "Opcode missing or not understood",
                                self.nodes[0].sendrawtransaction, ToHex(self.staking))
        self.refuse_staking_branch()
        self.check_unspent()

        self.log.info("The owner branch in a block is good for both nodes")
        block = self.block_with(owning)
        raw = block.serialize().hex()
        for node in self.nodes:
            assert node.submitblock(raw) in (None, "duplicate")
            assert_equal(node.getbestblockhash(), block.hash)
        assert_equal([self.pool_coin(0), self.pool_coin(1)], [None, None])

        self.log.info("One block back: the output is there again, with the same answers")
        for node in self.nodes:
            node.invalidateblock(block.hash)
        self.check_unspent()
        self.refuse_staking_branch()
        for node in self.nodes:
            node.reconsiderblock(block.hash)
            assert_equal(node.getbestblockhash(), block.hash)
        assert_equal([self.pool_coin(0), self.pool_coin(1)], [None, None])

        self.log.info("A restart and a reindex end at the same tip")
        self.restart_node(0)
        self.restart_node(1, extra_args=self.extra_args[1] + ["-reindex"])
        for node in self.nodes:
            wait_until(lambda: node.getbestblockhash() == block.hash, timeout=60)
        assert_equal([self.pool_coin(0), self.pool_coin(1)], [None, None])
        for node in self.nodes:
            node.invalidateblock(block.hash)
        self.check_unspent()


if __name__ == '__main__':
    PoolStakeScriptReviewTest().main()
