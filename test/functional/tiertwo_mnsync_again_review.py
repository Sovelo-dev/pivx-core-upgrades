#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""When a regtest node repeats a sync question, and when it must not.

The only peer is silent and the clock of the node stands still, so the test
alone decides when ten seconds are over. The speed of the machine does not matter.
"""

import struct
import time

from test_framework.mininode import P2PInterface
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, wait_until

LOOKS = 12          # a node looks about every five real seconds
HEADER = 24         # bytes in front of each message
SIZES = {"dseg": HEADER + 41, "mnget": HEADER + 4, "mnvs": HEADER + 32}
LIST, WINNERS, BUDGET, PROPOSALS, FINISHED = 2, 3, 4, 10, 999


class RawMessage:
    def __init__(self, command, data):
        self.command = command
        self.data = data

    def serialize(self):
        return self.data

    def __repr__(self):
        return "%s(%s)" % (self.command, self.data.hex())


def count_message(item, count=0):
    return RawMessage(b"ssc", struct.pack("<ii", item, count))


def end_of_sporks():
    # number -1, value 0, time 0, no signature, message version 1
    return RawMessage(b"spork", struct.pack("<iqqBi", -1, 0, 0, 0, 1))


class SilentPeer(P2PInterface):
    def __init__(self, now):
        super().__init__()
        self.now = now

    def peer_connect(self, *args, **kwargs):
        create_conn = super().peer_connect(*args, **kwargs)
        self.on_connection_send_msg.nTime = self.now
        return create_conn


class MasternodeSyncAgainReviewTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.setup_clean_chain = True
        self.enable_mocktime()

    def phase(self):
        return self.nodes[0].mnsync("status")["RequestedMasternodeAssets"]

    def wait_phase(self, phase):
        wait_until(lambda: self.phase() == phase, timeout=60)

    def asked(self, question):
        peer, = self.nodes[0].getpeerinfo()
        sent = peer["bytessent_per_msg"].get(question, 0)
        assert_equal(sent % SIZES[question], 0)
        return sent // SIZES[question]

    def answers(self, question):
        with open(self.nodes[0].datadir + "/regtest/debug.log", encoding="utf-8", errors="replace") as log:
            return sum("%s message updated peer sync state" % question in line for line in log)

    def forward(self, seconds):
        self.mocktime += seconds
        self.nodes[0].setmocktime(self.mocktime)

    def stays(self, question, times):
        time.sleep(LOOKS)
        assert_equal(self.asked(question), times)

    def one_repeat(self, question, times):
        """The question went out so many times. It comes once more after ten seconds, not earlier."""
        wait_until(lambda: self.asked(question) == times, timeout=60)
        self.stays(question, times)
        self.forward(9)
        self.stays(question, times)
        self.forward(1)
        wait_until(lambda: self.asked(question) == times + 1, timeout=60)
        self.stays(question, times + 1)

    def run_test(self):
        node = self.nodes[0]
        self.mocktime = self.generate_pow(0, self.mocktime)
        peer = node.add_p2p_connection(SilentPeer(self.mocktime))
        peer.send_and_ping(end_of_sporks())
        self.wait_phase(LIST)

        self.log.info("The question for the list is repeated after ten seconds, and again after ten more")
        self.one_repeat("dseg", 1)
        self.one_repeat("dseg", 2)

        self.log.info("Answers to questions that were not asked change nothing")
        for item in (WINNERS, BUDGET, PROPOSALS, 11, FINISHED, 0, -1, 2**31 - 1):
            peer.send_and_ping(count_message(item, -1))
        assert_equal(self.phase(), LIST)
        assert_equal(self.answers("mnget") + self.answers("mnvs"), 0)

        self.log.info("The answer to a repeat counts at once")
        peer.send_and_ping(count_message(LIST))
        assert_equal(self.phase(), WINNERS)
        assert_equal(self.answers("dseg"), 1)

        self.log.info("A new connection is asked at once, without a wait for the old one")
        wait_until(lambda: self.asked("mnget") == 1, timeout=60)
        node.disconnect_p2ps()
        wait_until(lambda: len(node.getpeerinfo()) == 0, timeout=60)
        peer = node.add_p2p_connection(SilentPeer(self.mocktime))
        self.one_repeat("mnget", 1)
        peer.send_and_ping(count_message(WINNERS))
        assert_equal(self.phase(), BUDGET)
        assert_equal(self.answers("mnget"), 1)

        self.one_repeat("mnvs", 1)
        peer.send_and_ping(count_message(PROPOSALS))
        assert_equal(self.phase(), FINISHED)
        assert_equal(self.answers("mnvs"), 1)

        self.log.info("No question is repeated after its answer")
        self.forward(601)
        self.stays("mnget", 2)
        self.stays("mnvs", 2)
        assert_equal(self.asked("dseg"), 0)

        self.log.info("After a reset the same peer is asked again and can answer again")
        assert_equal(node.mnsync("reset"), "success")
        peer.send_and_ping(end_of_sporks())
        self.wait_phase(LIST)
        for question, item, times, following in (("dseg", LIST, 1, WINNERS),
                                                 ("mnget", WINNERS, 3, BUDGET),
                                                 ("mnvs", PROPOSALS, 3, FINISHED)):
            wait_until(lambda: self.asked(question) == times, timeout=60)
            peer.send_and_ping(count_message(item))
            assert_equal(self.phase(), following)
            assert_equal(self.answers(question), 2)
        assert_equal(len(node.getpeerinfo()), 1)


if __name__ == '__main__':
    MasternodeSyncAgainReviewTest().main()
