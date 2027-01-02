#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Check optional filter storage against full blocks across restarts and a fork."""

from pathlib import Path
from shutil import rmtree
from time import perf_counter

from rpc_blockfilters import BlockFiltersTest, expected, page
from test_framework.blockfilter import filter_header
from test_framework.util import assert_equal, assert_raises_rpc_error, wait_until


class BlockFilterIndexTest(BlockFiltersTest):
    def set_test_params(self):
        super().set_test_params()
        self.extra_args[1].append("-blockfilterindex")

    def ready(self):
        peer = self.nodes[1]
        wait_until(lambda: peer.getindexinfo() == {
            "basic block filter index": {"synced": True, "best_block_height": peer.getblockcount()}})

    def compare(self, records):
        self.ready()
        self.check_pages(records)
        entries = [r[0] for r in records]
        for count, entry in enumerate(entries, 1):
            answer = dict(height=count - 1, hash=entry["hash"], header=filter_header(entries[:count]))
            for node in self.nodes:
                assert_equal(node.getblockfilterheader(0, count), answer)
        self.tip_answer = answer
        assert_equal(self.nodes[1].getblockfilterheader(0, 5000), answer)

    def run_test(self):
        node, peer = self.nodes
        folder = Path(peer.datadir) / "regtest"
        index = folder / "indexes" / "blockfilter"
        assert_equal(node.getindexinfo(), {})
        assert not (Path(node.datadir) / "regtest" / "indexes" / "blockfilter").exists()
        assert_raises_rpc_error(-1, "getindexinfo", peer.getindexinfo, 1)
        self.payments()
        assert_equal(node.getblockcount(), 262)
        records = [expected(node, h) for h in range(263)]
        self.compare(records)
        for server in self.nodes:
            start = perf_counter()
            result = server.getblockfilters(1, 250)
            self.log.info("250 blocks on node %d took %.3f ms", server.index, 1000 * (perf_counter() - start))
            assert_equal(result, page(records, 1, 250))
        for bad in (0, -1, 1.5, "1", 2147483648):
            assert_raises_rpc_error(-8, "Expected", peer.getblockfilterheader, 0, bad)
        assert_raises_rpc_error(-8, "Expected", peer.getblockfilterheader, 1, 1001)
        assert_raises_rpc_error(-8, "Expected", peer.getblockfilterheader, 0, 1001, "1" * 64)
        assert_raises_rpc_error(-8, "Expected", node.getblockfilterheader, 0, 5000)
        assert_equal(peer.getblockfilterheader(0, 2147483647, "0" * 64), self.tip_answer)

        txindex = "-txindex=0"

        def args(*options):
            return ["-disablewallet", txindex, "-mocktime=%d" % self.clock, *options]

        self.restart_node(1, args("-blockfilterindex=1"))
        self.ready()
        assert_equal(peer.getconnectioncount(), 0)
        files = [folder / "blocks" / name for name in ("blk00000.dat", "rev00000.dat")]
        moved = []
        try:
            for path in files:
                path.rename(path.with_suffix(".saved"))
                moved.append(path)
            self.compare(records)
            assert_raises_rpc_error(-32603, "Can't read block from disk", peer.getcompactblocks, 1)
        finally:
            for path in moved:
                path.with_suffix(".saved").rename(path)

        self.restart_node(1, args())
        assert_equal(peer.getindexinfo(), {})
        self.check_pages(records)
        assert_equal(peer.getblockfilterheader(0, 1000), self.tip_answer)
        assert_raises_rpc_error(-8, "Expected", peer.getblockfilterheader, 0, 5000)
        for _ in range(12):
            self.clock = self.generate_pos(0, self.clock)
        enabled = "-blockfilterindex=basic"
        resume = "Block filter index goes on after height "
        with peer.assert_debug_log([resume + "262"]):
            self.restart_node(1, args(enabled))
        self.connect_nodes(1, 0)
        self.sync_blocks()
        records.extend(expected(node, h) for h in range(263, 275))
        self.compare(records)

        self.stop_node(1)
        rmtree(index)
        with peer.assert_debug_log([resume + "-1"]):
            self.start_node(1, args(enabled))
        self.compare(records)
        txindex = "-txindex=1"  # a rebuild can change this setting too
        with peer.assert_debug_log(["Wiping LevelDB in " + str(index)]):
            self.restart_node(1, args(enabled, "-reindex"))
            wait_until(lambda: peer.getbestblockhash() == node.getbestblockhash())
        self.compare(records)

        node.invalidateblock(records[-3][0]["hash"])
        for _ in range(5):
            self.clock = self.generate_pos(0, self.clock)
        self.connect_nodes(1, 0)
        self.sync_blocks()
        records = records[:-3] + [expected(node, h) for h in range(272, 277)]
        self.compare(records)
        self.restart_node(1, args(enabled))
        self.compare(records)

        self.restart_node(1, args("-blockfilterindex=0"))
        assert_equal(peer.getindexinfo(), {})
        self.stop_node(1)
        peer.assert_start_raises_init_error(args("-blockfilterindex=2"), "Error: Unknown -blockfilterindex value 2")
        (index / "CURRENT").write_text("invalid\n", encoding="ascii")
        peer.assert_start_raises_init_error(args(enabled),
            "Error: The block filter index in %s cannot be opened. Delete this folder and start again" % index)


if __name__ == '__main__':
    BlockFilterIndexTest().main()
