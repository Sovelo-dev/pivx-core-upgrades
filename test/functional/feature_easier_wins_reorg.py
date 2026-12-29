#!/usr/bin/env python3
# Distributed under the MIT software license. See COPYING.
"""Late blocks across the start height: exact edges, equal work, change of chain, restart and reindex."""

from test_framework.authproxy import JSONRPCException
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, set_node_times, wait_until


class EasierWinsReorgTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        # Proof of stake starts two blocks before the new rule.
        self.extra_args = [["-nuparams=PoS:201", "-nuparams=PoS_v2:201",
                            "-nuparams=Easier_wins:203"]] * self.num_nodes

    def setup_network(self):
        self.enable_mocktime()
        self.setup_nodes()

    def work(self, node, blockhash):
        return int(node.getblockheader(blockhash)["chainwork"], 16) - self.base_work

    def make(self, node, gap, increment):
        old = node.getblockheader(node.getbestblockhash())
        # Today's rule cuts the weighted target to 256 bits. With the easy limit of
        # this network a coin can then lose, so blocks before the start height may
        # need a few seconds more. From the start height on every coin wins at once.
        last_try = gap + (100 if old["height"] + 1 < 203 else 0)
        while True:
            node.setmocktime(old["time"] + gap)
            try:
                node.generate(1)
                break
            except JSONRPCException as e:
                self.log.info("No stake at height %d after %d seconds" % (old["height"] + 1, gap))
                if e.error["code"] != -32603 or gap >= last_try:
                    raise
                gap += 1
        new =node.getblockheader(node.getbestblockhash())
        assert_equal(new["previousblockhash"], old["hash"])
        assert_equal(new["time"] - old["time"], gap)
        assert_equal(int(new["chainwork"], 16) - int(old["chainwork"], 16), increment)
        return new["hash"]

    def hand_over(self, source, target, hashes):
        for blockhash in hashes:
            target.submitblock(source.getblock(blockhash, False))
            assert_equal(self.work(target, blockhash), self.work(source, blockhash))

    def run_test(self):
        a, b = self.nodes
        base = a.getblockheader(a.getbestblockhash())
        assert_equal(base["height"], 200)
        assert_equal(base["hash"], b.getbestblockhash())
        self.base_work = 0
        self.base_work = self.work(a, base["hash"])

        self.log.info("Late blocks before the start height count in full, then 600 and 601 seconds differ")
        chain_a = [self.make(a, gap, inc) for gap, inc in [(700, 2), (60, 2), (600, 2), (601, 1)]]
        chain_b = [self.make(b, gap, inc) for gap, inc in [(60, 2), (60, 2), (700, 1), (5000, 1), (700, 1)]]
        assert_equal(self.work(a, chain_a[-1]), 7)
        assert_equal(self.work(b, chain_b[-1]), 7)
        set_node_times(self.nodes, b.getblockheader(chain_b[-1])["time"])

        self.log.info("A longer branch with the same work does not take the lead")
        self.hand_over(b, a, chain_b)
        assert_equal(a.getbestblockhash(), chain_a[-1])
        self.hand_over(a, b, chain_a)
        assert_equal(b.getbestblockhash(), chain_b[-1])

        self.log.info("One more late block makes it heavier")
        chain_b.append(self.make(b, 700, 1))
        self.hand_over(b, a, chain_b[-1:])
        assert_equal(a.getbestblockhash(), chain_b[-1])
        coins = b.gettxoutsetinfo()
        assert_equal(a.gettxoutsetinfo()["hash_serialized_2"], coins["hash_serialized_2"])
        assert_equal(a.gettxoutsetinfo()["total_amount"], coins["total_amount"])

        self.log.info("Go back over the start height and forward again, with a restart between")
        a.invalidateblock(chain_b[0])
        assert_equal(a.getbestblockhash(), chain_a[-1])
        self.restart_node(0, self.extra_args[0])
        a.setmocktime(b.getblockheader(chain_b[-1])["time"])
        assert_equal(a.getbestblockhash(), chain_a[-1])
        a.reconsiderblock(chain_b[0])
        assert_equal(a.getbestblockhash(), chain_b[-1])
        for blockhash in chain_a + chain_b:
            assert_equal(self.work(a, blockhash), self.work(b, blockhash))

        self.log.info("Reading all blocks again gives the same chain and coins")
        self.restart_node(0, self.extra_args[0] + ["-reindex"])
        wait_until(lambda: a.getbestblockhash() == chain_b[-1], timeout=120)
        for blockhash in chain_a + chain_b:
            assert_equal(self.work(a, blockhash), self.work(b, blockhash))
        assert_equal(a.gettxoutsetinfo()["hash_serialized_2"], coins["hash_serialized_2"])


if __name__ == "__main__":
    EasierWinsReorgTest().main()
