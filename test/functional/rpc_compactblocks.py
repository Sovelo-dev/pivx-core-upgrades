#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Compare compact Sapling scans with active chain blocks and verbose transactions."""

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error


class CompactBlocksTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.extra_args = [["-nuparams=v5_shield:2"], ["-nuparams=v5_shield:2", "-disablewallet"]]

    def expected_block(self, height):
        node = self.nodes[0]
        block = node.getblock(node.getblockhash(height))
        fields = ("height", "hash", "previousblockhash", "time", "finalsaplingroot")
        result = {key: block[key] for key in fields if key in block}
        result["vtx"] = []
        for index, txid in enumerate(block["tx"]):
            tx = node.getrawtransaction(txid, True, block["hash"])
            if "vShieldSpend" not in tx and "vShieldOutput" not in tx:
                continue
            result["vtx"].append({
                "index": index,
                "txid": tx["txid"],
                "spends": [s["nullifier"] for s in tx["vShieldSpend"]],
                "outputs": [{"cmu": o["cmu"], "ephemeralKey": o["ephemeralKey"],
                             "ciphertext": o["encCiphertext"][:104]} for o in tx["vShieldOutput"]],
            })
        return result

    def check_scan(self):
        node, peer = self.nodes
        expected = [self.expected_block(h) for h in range(105, node.getblockcount() + 1)]
        # Comparing the nested lists also checks every nullifier and output in order.
        assert_equal(node.getcompactblocks(105, 1000), peer.getcompactblocks(105, 1000), expected)
        assert_equal(node.getcompactblocks(106, 2), expected[1:3])
        return expected

    def run_test(self):
        node, peer = self.nodes
        node.generate(105)
        self.sync_blocks()
        genesis = self.expected_block(0)
        assert_equal(node.getcompactblocks(0), peer.getcompactblocks(0), [genesis])
        assert_equal(genesis["vtx"], [])
        for bad in (-1, 1.5, "1", "1x", True, None, [], {}, 2147483648):
            assert_raises_rpc_error(-8, "Expected", node.getcompactblocks, bad)
            assert_raises_rpc_error(-8, "Expected", node.getcompactblocks, 0, bad)
        for count in (0, 1001):
            assert_raises_rpc_error(-8, "Expected", node.getcompactblocks, 0, count)
        assert_raises_rpc_error(-8, "out of range", node.getcompactblocks, 106)
        assert_raises_rpc_error(-1, "getcompactblocks", node.getcompactblocks)
        assert_raises_rpc_error(-1, "getcompactblocks", node.getcompactblocks, 1, 2, 3)

        first = node.getnewshieldaddress()
        second = node.getnewshieldaddress()
        ordinary = node.sendtoaddress(node.getnewaddress(), 1)
        node.prioritisetransaction(ordinary, 100000000)
        deposit = node.shieldsendmany("from_transparent", [{"address": first, "amount": 10}], 1, 0.05)
        node.shieldsendmany("from_transparent", [{"address": second, "amount": 2}], 1, 0.05)
        node.generate(1)
        transfer = node.shieldsendmany(first, [{"address": second, "amount": 8}], 1, 0.05)
        node.generate(1)
        withdrawal = node.shieldsendmany(second, [{"address": node.getnewaddress(), "amount": 9.95}], 1, 0.05)
        node.generate(1)
        self.sync_blocks()

        scan = self.check_scan()
        assert_equal(scan[0]["vtx"], [])
        deposits = scan[1]["vtx"]
        assert_equal(len(deposits), 2)
        assert deposit in [tx["txid"] for tx in deposits]
        assert_equal(node.getblock(scan[1]["hash"])["tx"][1], ordinary)
        assert_equal([tx["index"] for tx in deposits], [2, 3])
        assert_equal(scan[2]["vtx"][0]["txid"], transfer)
        assert_equal(len(scan[2]["vtx"][0]["outputs"]), 2)
        assert_equal(scan[3]["vtx"][0]["txid"], withdrawal)
        assert_equal(len(scan[3]["vtx"][0]["spends"]), 2)
        assert_equal(scan[3]["vtx"][0]["outputs"], [])

        self.restart_node(1)
        assert_equal(peer.getcompactblocks(105, 4), scan)
        # Replace the withdrawal block while the peer still has the old tip.
        node.invalidateblock(scan[-1]["hash"])
        node.prioritisetransaction(withdrawal, -100000000)
        node.generate(2)
        self.connect_nodes(0, 1)
        self.sync_blocks()
        replacement = self.check_scan()
        assert_equal(replacement[:3], scan[:3])
        assert replacement[3]["hash"] != scan[3]["hash"]
        assert_equal(replacement[3]["vtx"], [])


if __name__ == '__main__':
    CompactBlocksTest().main()
