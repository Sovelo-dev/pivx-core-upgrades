#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Check pending Sapling payments across restart, mining and block invalidation."""

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error


class CompactMempoolTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.extra_args = [["-nuparams=v5_shield:2"], ["-nuparams=v5_shield:2", "-disablewallet"]]

    @staticmethod
    def compact(tx, index):
        return {
            "index": index,
            "txid": tx["txid"],
            "spends": [s["nullifier"] for s in tx["vShieldSpend"]],
            "outputs": [{"cmu": o["cmu"], "ephemeralKey": o["ephemeralKey"],
                         "ciphertext": o["encCiphertext"][:104]} for o in tx["vShieldOutput"]],
        }

    def run_test(self):
        node, peer = self.nodes
        absent = "0" * 64
        for bad in ("text", 1, {}, None, [1], [None], [{}], [False], [[]],
                    ["a" * 63], ["a" * 65], ["g" * 64], [absent] * 20001):
            assert_raises_rpc_error(-8, None, peer.getcompactmempool, bad)
        assert_raises_rpc_error(-1, "getcompactmempool", peer.getcompactmempool, [], [])

        node.generate(105)
        self.sync_blocks()
        first, second = node.getnewshieldaddress(), node.getnewshieldaddress()
        for address in (first, second):
            node.shieldsendmany("from_transparent", [{"address": address, "amount": 10}], 1, 0.05)
        node.generate(1)
        self.sync_blocks()

        deposit = node.shieldsendmany("from_transparent", [{"address": first, "amount": 2}], 1, 0.05)
        transfer = node.shieldsendmany(first, [{"address": second, "amount": 8}], 1, 0.05)
        withdrawal = node.shieldsendmany(second, [{"address": node.getnewaddress(), "amount": 9.95}], 1, 0.05)
        self.sync_mempools()
        ids = sorted([deposit, transfer, withdrawal])
        raw = {txid: node.getrawtransaction(txid, True) for txid in ids}
        expected = {"height": 106, "hash": node.getbestblockhash(), "complete": True,
                    "vtx": [self.compact(raw[txid], i) for i, txid in enumerate(ids)]}
        assert_equal(node.getcompactmempool(), peer.getcompactmempool([]), expected)
        assert_equal(peer.getcompactmempool([absent] * 20000), expected)
        assert_equal(node.getcompactmempool(ids), dict(expected, vtx=[]))
        assert_equal(peer.getcompactmempool([ids[0].upper(), ids[0], absent]),
                     dict(expected, vtx=[self.compact(raw[t], i) for i, t in enumerate(ids[1:])]))

        self.restart_node(1)
        assert_equal(peer.getcompactmempool(), expected)
        self.connect_nodes(0, 1)
        tip = node.generate(1)[0]
        self.sync_blocks()
        assert_equal(node.getcompactmempool(), peer.getcompactmempool(),
                     {"height": 107, "hash": tip, "complete": True, "vtx": []})
        block_ids = node.getblock(tip)["tx"]
        mined = [self.compact(raw[t], i) for i, t in enumerate(block_ids) if t in raw]
        assert_equal(len(mined), 3)
        assert_equal(peer.getcompactblocks(107)[0]["vtx"], mined)
        peer.invalidateblock(tip)
        assert_equal(peer.getcompactmempool(), expected)


if __name__ == '__main__':
    CompactMempoolTest().main()
