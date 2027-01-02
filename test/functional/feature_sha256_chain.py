#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Compare the hashes of a chain with those of Python, also after a restart and a reindex."""

import hashlib
from pathlib import Path

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, wait_until


def sha256d(data):
    return hashlib.sha256(hashlib.sha256(data).digest()).digest()


def merkle_root(hashes):
    while len(hashes) > 1:
        if len(hashes) % 2:
            hashes.append(hashes[-1])
        hashes = [sha256d(hashes[i] + hashes[i + 1]) for i in range(0, len(hashes), 2)]
    return hashes[0]


class SHA256ChainTest(PivxTestFramework):
    def set_test_params(self):
        self.setup_clean_chain = True
        self.num_nodes = 1
        self.extra_args = [["-txindex=1"]]

    def check_chain(self):
        node = self.nodes[0]
        compared = 0
        for height in range(1, node.getblockcount() + 1):
            block_hash = node.getblockhash(height)
            block = node.getblock(block_hash)
            header = bytes.fromhex(node.getblockheader(block_hash, False))
            if block["version"] >= 4:
                # Older blocks have a hash of another kind.
                assert_equal(sha256d(header)[::-1].hex(), block_hash)
                compared += 1
            hashes = []
            for txid in block["tx"]:
                raw = bytes.fromhex(node.getrawtransaction(txid))
                assert_equal(sha256d(raw)[::-1].hex(), txid)
                hashes.append(sha256d(raw))
            assert_equal(merkle_root(hashes)[::-1].hex(), block["merkleroot"])
            assert_equal(header[36:68][::-1].hex(), block["merkleroot"])
        assert compared > 0

    def check_log(self, starts):
        log = Path(self.nodes[0].datadir) / "regtest/debug.log"
        names = [line.split("Using the ")[1] for line in log.read_text(encoding="utf-8").splitlines()
                 if "SHA256 implementation" in line]
        assert_equal(len(names), starts)
        assert_equal(len(set(names)), 1)

    def run_test(self):
        node = self.nodes[0]
        node.generate(110)
        for count in (1, 2, 6):
            for _ in range(count):
                node.sendtoaddress(node.getnewaddress(), 1)
            node.generate(1)
            assert_equal(len(node.getblock(node.getbestblockhash())["tx"]), count + 1)
        tip = node.getbestblockhash()
        self.check_chain()
        self.check_log(1)

        self.log.info("Start again and read all blocks from the disk")
        self.restart_node(0, self.extra_args[0] + ["-checkblocks=0"])
        assert_equal(self.nodes[0].getbestblockhash(), tip)
        self.check_log(2)

        self.log.info("Build the index again from the blocks")
        self.restart_node(0, self.extra_args[0] + ["-reindex"])
        wait_until(lambda: self.nodes[0].getbestblockhash() == tip, timeout=60)
        self.check_chain()
        self.check_log(3)


if __name__ == "__main__":
    SHA256ChainTest().main()
