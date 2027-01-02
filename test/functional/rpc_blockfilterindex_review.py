#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Stored filters after a killed program, a rebuilt chain state, a moving chain and another branch."""

from rpc_blockfilterheader_review import BlockFilterHeaderReviewTest
from test_framework.util import assert_equal, wait_until

INDEX = ["-blockfilterindex"]


class BlockFilterIndexReviewTest(BlockFilterHeaderReviewTest):
    def set_test_params(self):
        super().set_test_params()
        self.extra_args = [INDEX, []]

    def ready(self, height):
        wait_until(lambda: self.nodes[0].getindexinfo() == {
            "basic block filter index": {"synced": True, "best_block_height": height}}, timeout=60)

    def compare(self):
        """The server with stored filters says the same as the one without."""
        node, peer = self.nodes
        right = self.answers(peer)
        self.ready(len(right) - 1)
        assert_equal(node.getblockfilters(0, 1000), peer.getblockfilters(0, 1000))
        for answer in right:
            assert_equal(node.getblockfilterheader(0, answer["height"] + 1), answer)
        assert_equal(node.getblockfilterheader(0, 2147483647), right[-1])
        return right

    def kill(self):
        node = self.nodes[0]
        node.process.kill()
        node.process.wait(timeout=60)
        node.running = node.rpc_connected = False
        node.process = node.rpc = None

    def run_test(self):
        node, peer = self.nodes
        node.generate(110)
        self.sync_blocks()
        peer.generate(1)
        self.sync_blocks()
        self.pay_and_mine(node, 10)
        self.sync_blocks()
        right = self.compare()
        self.check_arguments(node, right)
        self.check_pieces(node, right)

        self.log.info("The chain moves while others ask")
        self.disconnect_nodes(0, 1)
        self.check_moving_chain(node, right, 100)
        self.compare()

        self.log.info("The chain state is built again, the stored filters stay")
        self.restart_node(0, INDEX + ["-reindex-chainstate"])
        wait_until(lambda: node.getblockcount() == len(right) - 1, timeout=60)
        self.compare()
        self.restart_node(0, INDEX)

        self.log.info("A killed program: the filters know blocks that the saved chain does not")
        self.pay_and_mine(node, 4)
        ours = self.answers(node)
        height = len(ours) - 1
        self.ready(height)
        self.kill()
        self.start_node(0, INDEX)
        saved = node.getblockcount()
        assert saved < height
        self.ready(saved)
        assert_equal(node.getblockfilterheader(0, 5000), ours[saved])

        self.log.info("Another branch takes the place of the lost blocks")
        peer.generate(6)
        self.connect_nodes(0, 1)
        self.sync_blocks()
        theirs = self.compare()
        assert theirs[height]["header"] != ours[height]["header"]
        self.kill()
        self.start_node(0, INDEX)
        self.connect_nodes(0, 1)
        self.sync_blocks()
        self.compare()


if __name__ == '__main__':
    BlockFilterIndexReviewTest().main()
