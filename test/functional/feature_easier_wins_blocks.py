#!/usr/bin/env python3
# Distributed under the MIT software license. See COPYING.
"""Signed late blocks with a changed difficulty field, and two rivals for one place."""

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, set_node_times

START = 255
NORMAL_BITS = 0x207fffff


class EasierWinsBlocksTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.extra_args = [["-nuparams=Easier_wins:%d" % START, "-whitelist=127.0.0.1"]] * self.num_nodes
        self.enable_mocktime()

    def header(self, n=0):
        return self.nodes[n].getblockheader(self.nodes[n].getbestblockhash())

    def work(self, n=0):
        return int(self.header(n)["chainwork"], 16)

    def make(self, gap):
        """A signed block on the tip of node 0, not yet handed in. Its time is a multiple of 16."""
        time = self.header()["time"] + gap
        self.mocktime = max(self.mocktime, time)
        set_node_times(self.nodes, self.mocktime)
        inputs = self.get_prevouts(0, self.nodes[0].listunspent(100))
        return self.stake_next_block(0, inputs, time)

    def submit(self, block):
        return self.nodes[0].submitblock(block.serialize().hex())

    def run_test(self):
        node = self.nodes[0]
        for _ in range(50):
            self.mocktime = self.generate_pow(0, self.mocktime)
        while node.getblockcount() < START - 1:
            self.mocktime = self.generate_pos(0, self.mocktime)
        self.sync_blocks()

        self.log.info("A late block that states another difficulty is refused, also with a good signature")
        block = self.make(700)
        parent = self.header()
        assert block.nTime - parent["time"] > 600
        assert_equal(block.nBits, NORMAL_BITS)
        # The eased limit, a harder one that would count more, and values that are no limit.
        for bits in (0x2100ffff, 0x207ffffe, 0x1f7fffff, 0x1b0347cd, 0x20ffffff, 0x23010000, 0):
            block.nBits = bits
            block.rehash()
            block.re_sign_block()
            answer = self.submit(block)
            self.log.info("bits %08x: %s" % (bits, answer))
            assert answer is not None
            assert_equal(node.getbestblockhash(), parent["hash"])
            assert block.hash not in [t["hash"] for t in node.getchaintips()]

        self.log.info("The same block with the normal difficulty is accepted and counts half")
        block.nBits = NORMAL_BITS
        block.rehash()
        block.re_sign_block()
        before = self.work()
        assert_equal(self.submit(block), None)
        assert_equal(node.getbestblockhash(), block.hash)
        assert_equal(self.work() - before, 1)

        self.log.info("Of two rivals for one place the one in time wins, also when it comes second")
        before = self.work()
        in_time = self.make(300)
        late = self.make(1000)
        assert_equal(in_time.hashPrevBlock, late.hashPrevBlock)
        assert_equal(self.submit(late), None)
        assert_equal(self.work() - before, 1)
        self.submit(in_time)
        assert_equal(node.getbestblockhash(), in_time.hash)
        assert_equal(self.work() - before, 2)
        self.sync_blocks()
        assert_equal(self.nodes[1].getbestblockhash(), in_time.hash)

        self.log.info("After a restart the choice and the work are the same")
        self.restart_node(0, self.extra_args[0] + ["-mocktime=%d" % self.mocktime])
        assert_equal(node.getbestblockhash(), in_time.hash)
        assert_equal(self.work() - before, 2)
        assert_equal(self.work(0), self.work(1))


if __name__ == "__main__":
    EasierWinsBlocksTest().main()
