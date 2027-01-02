#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license. See the accompanying file COPYING.
"""Payment proofs: inner hashes sold as payments, random changes, a payment that
moves to another block, and a damaged block file."""

from itertools import combinations
import os
import random
import struct

from test_framework.authproxy import JSONRPCException
from test_framework.messages import hash256
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error


def header_size(raw):
    version = struct.unpack("<i", raw[:4])[0]
    return 112 if 3 < version < 7 or version >= 8 else 80


def levels(ids):
    """All rows of the merkle tree, the payments first. Hashes as they are on disk."""
    rows = [[bytes.fromhex(txid)[::-1] for txid in ids]]
    while len(rows[-1]) > 1:
        row = rows[-1]
        rows.append([hash256(row[i] + row[min(i + 1, len(row) - 1)]) for i in range(0, len(row), 2)])
    return rows


def full_tree(leaves, count=None):
    """A partial tree that names every leaf."""
    bits = []

    def visit(start, width):
        bits.append(True)
        if width > 1:
            half = width // 2
            visit(start, half)
            if start + half < len(leaves):
                visit(start + half, half)

    visit(0, 1 << (len(leaves) - 1).bit_length() if len(leaves) > 1 else 1)
    flags = bytearray((len(bits) + 7) // 8)
    for i in range(len(bits)):
        flags[i // 8] |= 1 << (i % 8)
    return (struct.pack("<I", count or len(leaves)) + bytes([len(leaves)]) + b"".join(leaves)
            + bytes([len(flags)]) + flags)


class TxOutProofReviewTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.extra_args = [["-txindex=1"], ["-txindex=0"]]

    def refused(self, proof):
        for node in self.nodes:
            assert_equal(node.verifytxoutproof(proof.hex()), [])
            assert_raises_rpc_error(-25, "Invalid proof", node.verifytxoutproof, proof.hex(), True)

    def check_subsets(self, blockhash, ids):
        node, peer = self.nodes
        for size in range(1, len(ids) + 1):
            for chosen in combinations(ids, size):
                proof = node.gettxoutproof(list(chosen[::-1]), blockhash)
                assert_equal(peer.verifytxoutproof(proof), list(chosen))

    def check_inner_hashes(self, header, ids):
        """Each row of the tree has the right root, but only the lowest one holds payments."""
        rows = levels(ids)
        assert_equal(rows[-1][0], header[36:68])
        assert_equal([len(row) for row in rows], [7, 4, 2, 1])
        assert_equal(self.nodes[1].verifytxoutproof((header + full_tree(rows[0])).hex()), ids)
        for row in rows[1:]:
            self.refused(header + full_tree(row))
            # The right number of payments does not help: then the tree has another form.
            self.refused(header + full_tree(row, len(ids)))
        # The last payment named twice gives the same root.
        doubled = rows[0] + [rows[0][-1]]
        assert_equal(levels([leaf[::-1].hex() for leaf in doubled])[-1], rows[-1])
        self.refused(header + full_tree(doubled))
        self.refused(header + full_tree(doubled, len(ids)))

    def check_random_changes(self, proof, ids):
        rng = random.Random(85)
        raw = bytes.fromhex(proof)
        answers = 0
        for _ in range(3000):
            changed = bytearray(raw)
            for _ in range(rng.randint(1, 4)):
                # Half of the changes go to the counts and the bits.
                pos = rng.choice([rng.randrange(len(raw)),
                                  rng.choice([header_size(raw) + i for i in range(5)] + [len(raw) - 1, len(raw) - 2])])
                changed[pos] = rng.randrange(256)
            try:
                result = self.nodes[1].verifytxoutproof(changed.hex())
                assert set(result) <= set(ids), result
                answers += 1
            except JSONRPCException as exc:
                assert exc.error["code"] in (-5, -22), exc.error
        assert answers > 0
        # A promise of very many hashes is no reason to take memory for them.
        size = header_size(raw)
        for count in (b"\xfe\xff\xff\xff\x01", b"\xff" * 9):
            assert_raises_rpc_error(-22, "Proof decode failed", self.nodes[1].verifytxoutproof,
                                    (raw[:size + 4] + count + raw[size + 5:]).hex())

    def check_moved_payment(self):
        """The same payment stands in two blocks of the same height. The longer chain wins."""
        node, peer = self.nodes
        txid = node.sendtoaddress(node.getnewaddress(), 4)
        self.sync_all()
        self.disconnect_nodes(0, 1)
        self.disconnect_nodes(1, 0)
        lost = node.generate(1)[0]
        kept = peer.generate(2)[0]
        assert lost != kept
        assert txid in node.getblock(lost)["tx"]
        assert txid in peer.getblock(kept)["tx"]
        old = node.gettxoutproof([txid])
        new = peer.gettxoutproof([txid])
        assert_equal(node.verifytxoutproof(old, True)["blockhash"], lost)
        assert_raises_rpc_error(-5, "Block not found in chain", peer.verifytxoutproof, old)
        assert_raises_rpc_error(-5, "Block not found in chain", node.verifytxoutproof, new)
        self.connect_nodes(0, 1)
        self.sync_blocks()

        def moved():
            for n in self.nodes:
                assert_raises_rpc_error(-5, "Block not found in chain", n.verifytxoutproof, old)
                assert_raises_rpc_error(-5, "Block not found in chain", n.verifytxoutproof, old, True)
                assert_equal(n.gettxoutproof([txid]), new)
                answer = n.verifytxoutproof(new, True)
                assert_equal((answer["txids"], answer["blockhash"]), ([txid], kept))
                assert_equal(answer["confirmations"], n.getblock(kept)["confirmations"])
            assert_raises_rpc_error(-5, "Block is not in the active chain", node.gettxoutproof, [txid], lost)

        moved()
        self.restart_node(0, self.extra_args[0])
        self.restart_node(1, self.extra_args[1])
        moved()
        self.connect_nodes(0, 1)

    def check_damaged_file(self, blockhash, ids, proof):
        """One changed byte in a payment on disk: no proof for any payment of this block."""
        node, peer = self.nodes
        raw = bytes.fromhex(node.getrawtransaction(ids[3]))
        self.stop_node(0)
        path = os.path.join(node.datadir, "regtest", "blocks", "blk00000.dat")
        with open(path, "r+b") as f:
            data = f.read()
            assert_equal(data.count(raw), 1)
            pos = data.index(raw) + 5  # first byte of the spent payment's id
            f.seek(pos)
            f.write(bytes([data[pos] ^ 1]))
        self.start_node(0, self.extra_args[0])
        for txid in ids:
            assert_raises_rpc_error(-32603, "Can't read block from disk", node.gettxoutproof, [txid], blockhash)
        assert_raises_rpc_error(-32603, "Can't read block from disk", node.gettxoutproof, [ids[1]])
        assert_raises_rpc_error(None, None, node.gettxoutproof, [ids[3]])
        # Checking needs no block file, and the other node still makes the proof.
        assert_equal(node.verifytxoutproof(proof), ids)
        assert_equal(peer.gettxoutproof(ids, blockhash), proof)

    def run_test(self):
        node, peer = self.nodes
        node.generate(110)
        self.sync_all()
        for amount in range(1, 7):
            node.sendtoaddress(node.getnewaddress(), amount)
        blockhash = node.generate(1)[0]
        self.sync_all()
        ids = node.getblock(blockhash)["tx"]
        assert_equal(len(ids), 7)
        proof = node.gettxoutproof(ids, blockhash)
        raw = bytes.fromhex(proof)
        self.check_subsets(blockhash, ids)
        self.check_inner_hashes(raw[:header_size(raw)], ids)
        self.check_random_changes(proof, ids)
        self.check_moved_payment()
        node.generate(20)  # a start looks only at the newest blocks
        self.sync_blocks()
        self.check_damaged_file(blockhash, ids, proof)


if __name__ == '__main__':
    TxOutProofReviewTest().main()
