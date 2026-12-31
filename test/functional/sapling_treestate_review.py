#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php .
"""Read the text of getsaplingtreestate without the code of the node.

The number of notes and the newest notes in the text must be those of the blocks.
A node that is asked for every block all the time must stay equal to a node that
is never asked: over changes of the chain, a restart and a reindex.
"""

from decimal import Decimal
from io import BytesIO

from test_framework.messages import deser_compact_size
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, wait_until

START = 110
UPGRADE = ['-nuparams=v5_shield:%d' % START]


def read_tree(text):
    """Return the number of notes and the last one or two of them."""
    stream = BytesIO(bytes.fromhex(text))

    def optional():
        flag = stream.read(1)
        assert flag in (b'\x00', b'\x01')
        if flag == b'\x00':
            return None
        node = stream.read(32)
        assert_equal(len(node), 32)
        return node[::-1].hex()

    left, right = optional(), optional()
    parents = [optional() for _ in range(deser_compact_size(stream))]
    assert_equal(stream.read(), b'')
    assert len(parents) < 32
    last = [note for note in (left, right) if note is not None]
    size = len(last) + sum(2 << i for i, node in enumerate(parents) if node is not None)
    return size, last


class SaplingTreeStateReviewTest(PivxTestFramework):

    def set_test_params(self):
        self.num_nodes = 3
        self.setup_clean_chain = True
        # maker of the blocks, node that is asked, node that is never asked
        self.extra_args = [UPGRADE] * 3

    def pay(self, count):
        maker = self.nodes[0]
        for _ in range(count):
            maker.shieldsendmany("from_transparent", [{"address": self.z_addr, "amount": Decimal('10')}], 1, 0.05)

    def ask_all(self):
        """Ask for every block, compare with the notes in the blocks, return all answers."""
        node = self.nodes[1]
        notes, answers = [], []
        for height in range(START, node.getblockcount() + 1):
            block = node.getblock(node.getblockhash(height), 2)
            for tx in block["tx"]:
                notes += [out["cmu"] for out in tx.get("vShieldOutput", [])]
            state = node.getsaplingtreestate(height)
            assert_equal(state, node.getsaplingtreestate(block["hash"]))
            assert_equal(state["hash"], block["hash"])
            assert_equal(state["finalroot"], block["finalsaplingroot"])
            size, last = read_tree(state["finalstate"])
            assert_equal(size, len(notes))
            assert_equal(last, notes[len(notes) - len(last):])
            assert_equal(len(last), 0 if not notes else 2 - len(notes) % 2)
            answers.append(state)
        assert_equal(answers[-1]["finalroot"], node.getbestsaplinganchor())
        return answers

    def give(self, hashes):
        """Hand blocks of the maker to the two other nodes."""
        for block_hash in hashes:
            raw = self.nodes[0].getblock(block_hash, False)
            for node in self.nodes[1:]:
                node.submitblock(raw)

    def same_state(self):
        asked, quiet = self.nodes[1], self.nodes[2]
        assert_equal(asked.getbestblockhash(), quiet.getbestblockhash())
        assert_equal(asked.getbestsaplinganchor(), quiet.getbestsaplinganchor())
        ours, theirs = asked.gettxoutsetinfo(), quiet.gettxoutsetinfo()
        for key in ("height", "bestblock", "txouts", "hash_serialized_2", "total_amount"):
            assert_equal(ours[key], theirs[key])

    def check_refused(self):
        node = self.nodes[1]
        tip = node.getbestblockhash()
        for bad in (None, "0x" + tip, tip[:-1], tip + "0", tip[:-1] + "g", "+110", "-0", "110 ", "110\x00", "1e2",
                    "0x6e", "١١٠", 1e30, -2147483649, 4294967406, "18446744073709551726", False, [110],
                    {"height": 110}):
            assert_raises_rpc_error(-8, "Expected", node.getsaplingtreestate, bad)
        for height in (2147483647, node.getblockcount() + 1):
            assert_raises_rpc_error(-8, "out of range", node.getsaplingtreestate, height)
        assert_raises_rpc_error(-8, "predates", node.getsaplingtreestate, START - 1)
        for unknown in ("0" * 64, "f" * 64):
            assert_raises_rpc_error(-5, "Block not found", node.getsaplingtreestate, unknown)
        assert_raises_rpc_error(-1, "getsaplingtreestate", node.getsaplingtreestate)
        assert_raises_rpc_error(-1, "getsaplingtreestate", node.getsaplingtreestate, START, START)
        assert_equal(node.getsaplingtreestate(tip.upper()), node.getsaplingtreestate(hash_or_height=tip))

    def run_test(self):
        maker, asked = self.nodes[0], self.nodes[1]
        maker.generate(115)
        self.sync_all()
        self.z_addr = maker.getnewshieldaddress()
        assert_equal({state["finalstate"] for state in self.ask_all()}, {"000000"})
        self.check_refused()
        self.disconnect_nodes(1, 0)
        self.disconnect_nodes(2, 1)

        self.log.info("Blocks with three payments, with none and with one")
        self.pay(3)
        old = maker.generate(2)
        self.pay(1)
        old += maker.generate(1)
        self.give(old)
        first = self.ask_all()
        assert_equal(first[-1]["hash"], old[-1])

        self.log.info("Another branch: refused while it is shorter, right when it wins")
        maker.invalidateblock(old[0])
        maker.setmocktime(maker.getblockheader(maker.getbestblockhash())["time"] + 120)
        new = maker.generate(1)
        self.pay(2)
        new += maker.generate(3)
        maker.setmocktime(0)
        assert not set(old) & set(new)
        self.give(new[:1])
        assert_equal(asked.getbestblockhash(), old[-1])
        assert_raises_rpc_error(-8, "not in the active chain", asked.getsaplingtreestate, new[0])
        assert_equal(self.ask_all(), first)
        self.give(new[1:])
        assert_equal(asked.getbestblockhash(), new[-1])
        for block_hash in old:
            assert_raises_rpc_error(-8, "not in the active chain", asked.getsaplingtreestate, block_hash)
        second = self.ask_all()

        self.log.info("Back to the old branch and forward again, with all trees in the cache")
        asked.invalidateblock(new[0])
        assert_equal(asked.getbestblockhash(), old[-1])
        assert_equal(self.ask_all(), first)
        asked.reconsiderblock(new[0])
        assert_equal(asked.getbestblockhash(), new[-1])
        assert_equal(self.ask_all(), second)
        self.same_state()

        self.log.info("Restart, then a payment out of the pool")
        self.restart_node(1, UPGRADE)
        assert_equal(self.ask_all(), second)
        spend = maker.shieldsendmany(self.z_addr, [{"address": maker.getnewaddress(), "amount": Decimal('5')}], 1, 0.05)
        block = maker.generate(1)
        assert spend in maker.getblock(block[0])["tx"]
        self.give(block)
        assert_equal(asked.getbestblockhash(), block[0])
        third = self.ask_all()
        assert_equal(third[:-1], second)
        self.same_state()

        self.log.info("All blocks again from the disk")
        self.restart_node(1, UPGRADE + ['-reindex', '-disablewallet'])  # the command needs no wallet
        wait_until(lambda: asked.getbestblockhash() == block[0], timeout=120)
        assert_equal(self.ask_all(), third)
        self.same_state()


if __name__ == '__main__':
    SaplingTreeStateReviewTest().main()
