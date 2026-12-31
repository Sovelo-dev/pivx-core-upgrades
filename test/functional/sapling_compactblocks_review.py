#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php .
"""Read the fields of getcompactblocks out of the raw blocks, without the JSON of the node.

The node that is asked has no wallet. It starts before the shield upgrade and goes
through changes of the chain, a restart and a reindex.
"""

from decimal import Decimal
from io import BytesIO

from test_framework.messages import deser_compact_size, hash256
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, wait_until

START = 110
UPGRADE = ['-nuparams=v5_shield:%d' % START]


def read_tx(stream):
    """Return the id, the nullifiers and the short outputs of the next payment."""
    begin = stream.tell()

    def text(size):
        part = stream.read(size)
        assert_equal(len(part), size)
        return part

    def number():
        return text(32)[::-1].hex()

    version = int.from_bytes(text(2), "little")
    kind = int.from_bytes(text(2), "little")
    assert_equal(kind, 0)
    for _ in range(deser_compact_size(stream)):
        text(36)
        text(deser_compact_size(stream))
        text(4)
    for _ in range(deser_compact_size(stream)):
        text(8)
        text(deser_compact_size(stream))
    text(4)
    spends, outputs = [], []
    if version >= 3 and text(1) == b'\x01':
        text(8)
        for _ in range(deser_compact_size(stream)):
            text(64)
            spends.append(number())
            text(32 + 192 + 64)
        for _ in range(deser_compact_size(stream)):
            text(32)
            cmu, key = number(), number()
            outputs.append({"cmu": cmu, "ephemeralKey": key, "ciphertext": text(580)[:52].hex()})
            text(80 + 192)
        text(64)
    end = stream.tell()
    stream.seek(begin)
    return hash256(stream.read(end - begin))[::-1].hex(), spends, outputs


class CompactBlocksReviewTest(PivxTestFramework):

    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.extra_args = [UPGRADE, UPGRADE + ['-disablewallet']]

    def expected(self, height):
        node = self.nodes[1]
        block_hash = node.getblockhash(height)
        raw = bytes.fromhex(node.getblock(block_hash, False))
        version = int.from_bytes(raw[:4], "little")
        assert version < 4 or version > 6
        entry = {
            "height": height,
            "hash": block_hash,
            "previousblockhash": raw[4:36][::-1].hex(),
            "time": int.from_bytes(raw[68:72], "little"),
            "finalsaplingroot": raw[80:112][::-1].hex() if version >= 8 else "0" * 64,
            "vtx": [],
        }
        stream = BytesIO(raw)
        stream.seek(112 if version >= 8 else 80)
        for index in range(deser_compact_size(stream)):
            txid, spends, outputs = read_tx(stream)
            if spends or outputs:
                entry["vtx"].append({"index": index, "txid": txid, "spends": spends, "outputs": outputs})
        assert_equal(stream.read(), b'')
        return entry

    def scan(self):
        """Ask in one piece, block by block and in pieces of seven."""
        node = self.nodes[1]
        tip = node.getblockcount()
        blocks = [self.expected(height) for height in range(1, tip + 1)]
        assert_equal(node.getcompactblocks(1, 1000), blocks)
        assert_equal([node.getcompactblocks(height)[0] for height in range(1, tip + 1)], blocks)
        pieces = []
        while len(pieces) < tip:
            pieces += node.getcompactblocks(start_height=len(pieces) + 1, count=7)
        assert_equal(pieces, blocks)
        return blocks

    def check_refused(self):
        node = self.nodes[1]
        tip = node.getblockcount()
        for bad in (-2147483649, 4294967296, 18446744073709551617, 1e30, 0.5, "", "0x1", [1], {"count": 1}, False):
            assert_raises_rpc_error(-8, "start_height", node.getcompactblocks, bad)
            assert_raises_rpc_error(-8, "count", node.getcompactblocks, 1, bad)
        for start in (tip + 1, 2147483647):
            assert_raises_rpc_error(-8, "out of range", node.getcompactblocks, start, 1000)
        assert_raises_rpc_error(-8, "start_height", node.getcompactblocks, count=5)
        assert_raises_rpc_error(-8, "Unknown named parameter", node.getcompactblocks, start_height=1, size=5)
        assert_equal([entry["height"] for entry in node.getcompactblocks(tip, 1000)], [tip])

    def give(self, hashes):
        for block_hash in hashes:
            self.nodes[1].submitblock(self.nodes[0].getblock(block_hash, False))
        assert_equal(self.nodes[1].getbestblockhash(), hashes[-1])

    def run_test(self):
        maker, asked = self.nodes
        maker.generate(115)
        self.sync_blocks()
        assert all(not entry["vtx"] for entry in self.scan())
        self.check_refused()
        self.disconnect_nodes(1, 0)

        self.log.info("Payments into the pool, inside and out of it")
        shield = [maker.getnewshieldaddress() for _ in range(3)]
        maker.shieldsendmany("from_transparent", [{"address": a, "amount": Decimal('10')} for a in shield], 1, 0.1)
        old = maker.generate(1)
        maker.shieldsendmany(shield[0], [{"address": shield[1], "amount": Decimal('3')}], 1, 0.1)
        maker.shieldsendmany(shield[2], [{"address": maker.getnewaddress(), "amount": Decimal('4')}], 1, 0.1)
        old += maker.generate(2)
        self.give(old)
        first = self.scan()
        assert_equal([len(entry["vtx"]) for entry in first[-3:]], [1, 2, 0])
        assert_equal(len(first[-3]["vtx"][0]["outputs"]), 3)
        assert_equal([len(tx["spends"]) for tx in first[-2]["vtx"]], [1, 1])

        self.log.info("Another branch and back")
        maker.invalidateblock(old[1])
        maker.setmocktime(maker.getblockheader(old[0])["time"] + 120)
        new = maker.generate(3)
        maker.setmocktime(0)
        assert not set(old) & set(new)
        self.give(new)
        second = self.scan()
        assert_equal(second[:-3], first[:-2])
        asked.invalidateblock(new[0])
        assert_equal(asked.getbestblockhash(), old[-1])
        assert_equal(self.scan(), first)
        asked.reconsiderblock(new[0])
        assert_equal(asked.getbestblockhash(), new[-1])
        assert_equal(self.scan(), second)

        self.log.info("Restart and all blocks again from the disk")
        self.restart_node(1, self.extra_args[1])
        assert_equal(self.scan(), second)
        self.restart_node(1, self.extra_args[1] + ['-reindex'])
        wait_until(lambda: asked.getbestblockhash() == new[-1], timeout=120)
        assert_equal(self.scan(), second)


if __name__ == '__main__':
    CompactBlocksReviewTest().main()
