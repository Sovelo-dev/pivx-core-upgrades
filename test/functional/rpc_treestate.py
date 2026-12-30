#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Check Sapling tree snapshots across a restart and a change of chain."""

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_is_hex_string, assert_raises_rpc_error


class TreeStateTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.extra_args = [["-nuparams=v5_shield:2"] for _ in range(self.num_nodes)]

    def snapshot(self, height):
        node = self.nodes[0]
        block_hash = node.getblockhash(height)
        block = node.getblock(block_hash)
        state = node.getsaplingtreestate(block_hash)
        assert_equal(state, node.getsaplingtreestate(height), node.getsaplingtreestate(str(height)))
        assert_equal(state["hash"], block_hash)
        assert_equal(state["height"], height)
        assert_equal(state["time"], block["time"])
        assert_equal(state["finalroot"], block["finalsaplingroot"])
        assert_is_hex_string(state["finalstate"])
        return state

    def run_test(self):
        node, peer = self.nodes
        node.generate(105)
        empty = self.snapshot(2)
        assert_equal(empty["finalstate"], "000000")

        for bad in (-1, "-1", "", "abc", " 2", "2x", "2.0", 2.5, True, [], {}, "2147483648"):
            assert_raises_rpc_error(-8, "Expected", node.getsaplingtreestate, bad)
        for height in (106, "106"):
            assert_raises_rpc_error(-8, "out of range", node.getsaplingtreestate, height)
        for early in (0, "1", node.getblockhash(1)):
            assert_raises_rpc_error(-8, "predates", node.getsaplingtreestate, early)
        assert_raises_rpc_error(-5, "Block not found", node.getsaplingtreestate, "2".zfill(64))

        recipient = [{"address": node.getnewshieldaddress(), "amount": 10}]
        node.shieldsendmany("from_transparent", recipient, 1, 0.05)
        node.generate(1)
        self.sync_blocks()
        first = self.snapshot(106)
        assert first["finalstate"] != empty["finalstate"]
        assert first["finalroot"] != empty["finalroot"]

        self.stop_node(1)
        node.generate(1)
        unchanged = self.snapshot(107)
        for field in ("finalroot", "finalstate"):
            assert_equal(unchanged[field], first[field])
        node.shieldsendmany("from_transparent", recipient, 1, 0.05)
        node.generate(1)
        second = self.snapshot(108)
        assert second["finalstate"] != first["finalstate"]
        assert second["finalroot"] != first["finalroot"]

        self.restart_node(0, self.extra_args[0] + ["-disablewallet"])
        assert_equal(self.snapshot(2), empty)
        assert_equal(self.snapshot(106), first)
        assert_equal(self.snapshot(108), second)

        self.start_node(1)
        peer.generate(3)
        self.connect_nodes(0, 1)
        self.sync_blocks()
        # The first displaced block shares a root with the winning branch.
        for old in (unchanged, second):
            assert_raises_rpc_error(-8, "not in the active chain", node.getsaplingtreestate, old["hash"])
            current = self.snapshot(old["height"])
            assert_equal(current["hash"], peer.getblockhash(old["height"]))
            for field in ("finalroot", "finalstate"):
                assert_equal(current[field], first[field])
        assert_equal(self.snapshot(106), first)


if __name__ == '__main__':
    TreeStateTest().main()
