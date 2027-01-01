#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php.
"""
Test that a masternode with an ordinary connection to the miner gets new blocks
while its connection to another masternode is a quorum connection.

 1) A new quorum connection takes the place of the ordinary one and is not used for
    blocks at first. With an ordinary connection to the miner the masternode gets them.
 2) An ordinary connection to the miner is not touched when the quorum connection
    opens, and blocks that are mined around this moment arrive.
"""

import time

from test_framework.test_framework import PivxDMNTestFramework
from test_framework.util import (
    assert_equal,
    wait_until,
)


class QuorumBlockRelayTest(PivxDMNTestFramework):

    def set_test_params(self):
        self.set_base_test_params()
        self.extra_args = [["-nuparams=v5_shield:1", "-nuparams=v6_evo:101", "-disabledkg"]] * self.num_nodes
        self.extra_args[0].append("-sporkkey=932HEevBSujW2ud7RfB1YF91AFygbBRQj3de3LyaCRqNzKKgWXi")

    def isolate(self, node):
        node.setnetworkactive(False)
        wait_until(lambda: len(node.getpeerinfo()) == 0, timeout=30)
        node.setnetworkactive(True)

    def peers_of(self, node, idx):
        return [p for p in node.getpeerinfo() if "testnode%d" % idx in p["subver"]]

    def open_quorum_connection(self, mn_from, mn_to):
        node = self.nodes[mn_from.idx]
        assert node.mnconnect("quorum_members_conn", [mn_to.proTx], 1, node.getbestblockhash())

    def wait_for_quorum_connection(self, mn, other):
        # exactly one connection between the two, and it is the authenticated one
        def connected():
            peers = self.peers_of(self.nodes[mn.idx], other.idx)
            return len(peers) == 1 and peers[0].get("verif_mn_proreg_tx_hash") == other.proTx
        wait_until(connected, timeout=120)

    def run_test(self):
        self.miner = self.nodes[self.minerPos]
        self.setup_test()

        self.log.info("1) The only neighbour becomes a quorum connection..")
        first, last = self.mns[0], self.mns[1]
        last_node = self.nodes[last.idx]
        self.isolate(last_node)
        self.connect_nodes(first.idx, last.idx)
        # the ordinary connection carries blocks
        self.miner.generate(1)
        self.sync_blocks()

        self.open_quorum_connection(first, last)
        self.wait_for_quorum_connection(first, last)
        self.wait_for_quorum_connection(last, first)
        assert_equal(len(last_node.getpeerinfo()), 1)
        old_tip = last_node.getbestblockhash()
        self.miner.generate(1)
        self.sync_blocks([n for n in self.nodes if n is not last_node])
        time.sleep(10)
        assert_equal(last_node.getbestblockhash(), old_tip)

        self.log.info("An ordinary connection to the miner brings the block..")
        self.connect_nodes(last.idx, self.minerPos)
        self.sync_blocks()
        assert last_node.getbestblockhash() != old_tip

        self.log.info("2) The same change with a connection to the miner in place..")
        first, last = self.mns[2], self.mns[3]
        last_node = self.nodes[last.idx]
        self.isolate(last_node)
        self.connect_nodes(first.idx, last.idx)
        self.connect_nodes(last.idx, self.minerPos)
        miner_peer = [p["id"] for p in self.peers_of(last_node, self.minerPos)]
        assert_equal(len(miner_peer), 1)

        self.open_quorum_connection(first, last)
        # mine while the connection is replaced
        for _ in range(5):
            self.miner.generate(1)
            time.sleep(0.2)
        self.sync_blocks()
        self.wait_for_quorum_connection(first, last)
        self.wait_for_quorum_connection(last, first)
        self.miner.generate(1)
        self.sync_blocks()
        # it is still the same ordinary connection
        peers = self.peers_of(last_node, self.minerPos)
        assert_equal([p["id"] for p in peers], miner_peer)
        assert_equal(peers[0]["masternode"], False)


if __name__ == '__main__':
    QuorumBlockRelayTest().main()
