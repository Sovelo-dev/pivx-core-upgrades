#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Blocks of an exact size from the helper of feature_block.py, and the default wait for equal mempools.

The helper must return the wanted size or stop with a message, also when
signatures have unlucky lengths and where the length prefix of a script grows.
Blocks at the size limit then go through a restart and a change of the chain.
"""

import copy
from unittest.mock import patch

from feature_block import FullBlockTest
from test_framework.key import ECKey
from test_framework.messages import MAX_BLOCK_BASE_SIZE
from test_framework.util import assert_equal, assert_greater_than


class FakeTime:
    """A clock that moves only when somebody sleeps."""
    def __init__(self):
        self.now = 0

    def time(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


class FakeNode:
    """A node that knows one payment from a given second on."""
    def __init__(self, clock, arrival):
        self.clock = clock
        self.arrival = arrival

    def getrawmempool(self):
        return ["payment"] if self.clock.now >= self.arrival else []

    def getpeerinfo(self):
        return [{}]

    def syncwithvalidationinterfacequeue(self):
        pass


def failure(function, *args):
    """The message with which a helper stops, or None when it does not stop."""
    try:
        function(*args)
    except AssertionError as e:
        return str(e)
    return None


class BlockSizeReviewTest(FullBlockTest):
    def wait_for_payment(self, arrival):
        clock = FakeTime()
        with patch("test_framework.test_framework.time", clock):
            self.sync_mempools([FakeNode(clock, 0), FakeNode(clock, arrival)])
        return clock.now

    def check_mempool_wait(self):
        self.log.info("A late payment is waited for, a lost one still ends the test")
        assert_equal(self.wait_for_payment(0), 0)
        assert_equal(self.wait_for_payment(170), 170)
        message = failure(self.wait_for_payment, 10**9) or ""
        assert message.startswith("Mempool sync timed out after 180s"), message

    def sized_copy(self, template, spend, size):
        block = self.create_sized_block(copy.deepcopy(template), spend, size)
        assert_equal(len(block.serialize()), size)
        # the coinbase, the payment that is split, and one payment for each part
        assert_equal(len(block.vtx), 2 + size // 150000 + 1)
        return block

    def check_helper(self, template, spend):
        self.log.info("Exact sizes where the length prefixes of the script grow")
        block = self.sized_copy(template, spend, 100000)
        # The block without the last script and without the five bytes of its length.
        fixed = 100000 - len(block.vtx[-1].vout[0].scriptPubKey) - 5
        sizes = {fixed + edge + more for edge in (76, 251, 256, 65533, 65536) for more in range(-3, 16)}
        given_up = []
        for size in sorted(sizes):
            message = failure(self.sized_copy, template, spend, size)
            if message is not None:
                assert message.startswith("Expected %d bytes after 100 attempts" % size), message
                given_up.append(size)
        # At 251, 65533 and 65536 three bytes come at once. Some sizes there need a rare
        # short signature, at most two at each of them: which ones depends on the length of
        # the first signature in the block. The helper may stop there, but nowhere else.
        self.log.info("%d of %d sizes were given up with the message" % (len(given_up), len(sizes)))
        places = [size - fixed for size in given_up]
        assert all(250 <= place <= 260 or 65535 <= place <= 65550 for place in places), places
        assert_greater_than(7, len(given_up))

        self.log.info("A size that is too small for the payments is refused")
        message = failure(self.sized_copy, template, spend, 200) or ""
        assert message.startswith("Expected 200 bytes after 100 attempts"), message

        self.log.info("Signatures that are long and short in turn do not trap the helper")
        sign = self.coinbase_key.sign_ecdsa
        calls = 0

        def unlucky(msg):
            nonlocal calls
            calls += 1
            while True:
                sig = sign(msg)
                if calls > 41 or len(sig) == (70 if calls % 2 else 71):
                    return sig

        with patch.object(self.coinbase_key, "sign_ecdsa", unlucky):
            self.sized_copy(template, spend, 100000)
        assert_greater_than(calls, 41)

    def limit_block(self, number, spend, size):
        height = self.block_heights[self.tip.sha256] + 1
        block = self.create_sized_block(self.next_block(number), spend, size)
        self.block_heights[block.sha256] = height
        return block

    def run_test(self):
        self.check_mempool_wait()

        node = self.nodes[0]
        self.reconnect_p2p()
        self.genesis_hash = int(node.getbestblockhash(), 16)
        self.block_heights = {self.genesis_hash: 0}
        self.coinbase_key = ECKey()
        self.coinbase_key.generate()
        self.coinbase_pubkey = self.coinbase_key.get_pubkey().get_bytes()
        self.tip = None
        self.blocks = {}
        self.spendable_outputs = []
        blocks = []
        for i in range(100):
            blocks.append(self.next_block(i))
            self.save_spendable_output()
        self.send_blocks(blocks)
        out = [self.get_spendable_output() for _ in range(2)]

        self.check_helper(self.next_block("template"), out[0])

        self.log.info("One byte too many is refused, the limit itself is taken")
        self.move_tip(99)
        over = self.limit_block("over", out[0], MAX_BLOCK_BASE_SIZE + 1)
        self.send_blocks([over], False, "bad-blk-length", reconnect=True)
        assert_equal(node.getbestblockhash(), blocks[-1].hash)
        self.move_tip(99)
        first = self.limit_block("first", out[0], MAX_BLOCK_BASE_SIZE)
        self.send_blocks([first])
        assert_equal(node.getblock(first.hash)["size"], MAX_BLOCK_BASE_SIZE)

        self.log.info("The full block is still the tip after a restart")
        self.restart_node(0)
        assert_equal(node.getbestblockhash(), first.hash)
        self.reconnect_p2p()

        self.log.info("Two other full blocks replace it")
        self.move_tip(99)
        second = self.limit_block("second", out[0], MAX_BLOCK_BASE_SIZE)
        self.send_blocks([second], False)
        assert_equal(node.getbestblockhash(), first.hash)
        third = self.limit_block("third", out[1], MAX_BLOCK_BASE_SIZE)
        self.send_blocks([third])
        assert_equal(node.getblockcount(), 102)
        assert_equal(node.getblock(third.hash)["previousblockhash"], second.hash)


if __name__ == '__main__':
    BlockSizeReviewTest().main()
