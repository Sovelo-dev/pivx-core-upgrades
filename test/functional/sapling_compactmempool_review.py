#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Ask for waiting private payments while the chain changes to another branch.

One payment is spent away on the other branch and disappears. The other one goes from
the block back to the waiting list, and is still there after a restart.
"""

from decimal import Decimal

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, wait_until


class CompactMempoolReviewTest(PivxTestFramework):

    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.extra_args = [['-nuparams=v5_shield:2']] * 2

    def ids(self, known=None):
        answer = self.nodes[0].getcompactmempool(known=known or [])
        assert_equal(answer["complete"], True)
        assert_equal(answer["hash"], self.nodes[0].getbestblockhash())
        assert_equal(answer["height"], self.nodes[0].getblockcount())
        assert_equal([tx["index"] for tx in answer["vtx"]], list(range(len(answer["vtx"]))))
        return [tx["txid"] for tx in answer["vtx"]]

    def run_test(self):
        node, other = self.nodes
        node.generate(110)
        self.sync_blocks()
        self.disconnect_nodes(0, 1)
        assert_raises_rpc_error(-8, "Unknown named parameter", node.getcompactmempool, seen=[])

        address = node.getnewshieldaddress()
        lost, kept = [node.shieldsendmany("from_transparent", [{"address": address, "amount": Decimal(n)}], 1, 0.1)
                      for n in (3, 4)]
        plain = node.sendtoaddress(node.getnewaddress(), 1)
        assert_equal(set(node.getrawmempool()), {lost, kept, plain})
        assert_equal(self.ids(), sorted([lost, kept]))
        assert_equal(self.ids([lost, plain]), [kept])

        self.log.info("The other branch spends the coin of one payment")
        coin = node.getrawtransaction(lost, True)["vin"][0]
        spent = {(c["txid"], c["vout"]) for c in node.getrawtransaction(kept, True)["vin"]}
        assert (coin["txid"], coin["vout"]) not in spent
        value = node.gettxout(coin["txid"], coin["vout"], False)["value"]
        raw = node.createrawtransaction([{"txid": coin["txid"], "vout": coin["vout"]}],
                                        {node.getnewaddress(): value - Decimal('0.1')})
        rival = other.sendrawtransaction(node.signrawtransaction(raw)["hex"], True)
        node.generate(1)
        assert_equal(self.ids(), [])
        branch = other.generate(3)
        assert rival in other.getblock(branch[0])["tx"]

        self.log.info("After the change one payment waits again, the other one is gone")
        self.connect_nodes(0, 1)
        wait_until(lambda: node.getbestblockhash() == branch[-1], timeout=60)
        assert_equal(self.ids(), [kept])
        assert_equal(self.ids([lost, kept]), [])
        self.restart_node(0, self.extra_args[0])
        wait_until(lambda: self.ids() == [kept], timeout=60)

        block = node.generate(1)[0]
        assert_equal(self.ids(), [])
        assert_equal([tx["txid"] for tx in node.getcompactblocks(node.getblockcount())[0]["vtx"]], [kept])
        assert kept in node.getblock(block)["tx"]


if __name__ == '__main__':
    CompactMempoolReviewTest().main()
