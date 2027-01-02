#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Retry a missed masternode winners request on the same regtest connection."""

import time
from pathlib import Path

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, wait_until


def phase(node):
    return node.mnsync("status")["RequestedMasternodeAssets"]


class MasternodeSyncAgainTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.disable_mocktime()

    def run_test(self):
        first, second = self.nodes
        peer_id = first.getpeerinfo()[0]["id"]
        log = Path(first.datadir) / "regtest" / "debug.log"

        def request_bytes():
            peer, = first.getpeerinfo()
            assert_equal(peer["id"], peer_id)
            return peer["bytessent_per_msg"].get("mnget", 0)

        def check_answer():
            assert_equal(log.read_text(encoding="utf-8").count("mnget message updated peer sync state"), 1)
            assert_equal(request_bytes(), 2 * initial_bytes)

        # The second node is not ready yet, so the first winners request stays open.
        second.setmocktime(int(time.time()) + 3 * 60 * 60)
        first.generate(5)
        wait_until(lambda: phase(first) == 3)
        wait_until(lambda: request_bytes() > 0, timeout=60)
        # Hold the first clock, so that the test alone decides when ten seconds are over.
        now = int(time.time())
        first.setmocktime(now)
        time.sleep(2)  # the second node reads the question
        assert_equal(phase(first), 3)
        initial_bytes = request_bytes()

        second.setmocktime(0)
        wait_until(lambda: second.mnsync("status")["IsBlockchainSynced"], timeout=60)
        first.setmocktime(now + 10)
        try:
            wait_until(lambda: [phase(node) for node in self.nodes] == [999, 999], timeout=60)
        except AssertionError:
            self.log.error("Sync phases after 60 seconds: %s", [phase(node) for node in self.nodes])
            raise

        check_answer()
        first.setmocktime(0)
        time.sleep(60)
        check_answer()


if __name__ == '__main__':
    MasternodeSyncAgainTest().main()
