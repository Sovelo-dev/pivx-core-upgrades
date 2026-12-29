#!/usr/bin/env python3
# Distributed under the MIT software license. See COPYING.
"""A shorter chain of normal blocks outweighs a longer chain of late blocks."""

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, set_node_times


def tip(node):
    return node.getblockheader(node.getbestblockhash())


def work(header):
    return int(header["chainwork"], 16)


class EasierWinsTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.extra_args = [["-nuparams=PoS:201", "-nuparams=PoS_v2:201",
                            "-nuparams=Easier_wins:201"]] * self.num_nodes

    def setup_network(self):
        self.enable_mocktime()
        self.setup_nodes()

    def branch(self, node, count, gap, increment):
        prev = tip(node)
        for _ in range(count):
            node.setmocktime(prev["time"] + gap)
            node.generate(1)
            current = tip(node)
            assert_equal(current["time"] - prev["time"], gap)
            assert_equal(current["bits"], prev["bits"])
            assert_equal(work(current) - work(prev), increment)
            prev = current
        return prev

    def run_test(self):
        a, b = self.nodes
        base = tip(a)
        assert_equal(base["height"], 200)
        assert_equal(base["hash"], tip(b)["hash"])
        normal = self.branch(a, 3, 60, 2)
        late = self.branch(b, 5, 700, 1)
        assert_equal(work(normal) - work(base), 6)
        assert_equal(work(late) - work(base), 5)

        # Rebuilding the index on startup must keep the same work.
        self.restart_node(1, self.extra_args[1])
        assert_equal(work(tip(b)), work(late))
        set_node_times(self.nodes, late["time"])
        self.connect_nodes(1, 0)
        self.sync_blocks()
        for node in self.nodes:
            assert_equal(node.getbestblockhash(), normal["hash"])


if __name__ == "__main__":
    EasierWinsTest().main()
