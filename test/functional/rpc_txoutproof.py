#!/usr/bin/env python3
# Copyright (c) 2015-2018 The Bitcoin Core developers
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license. See the accompanying file COPYING.
"""Check payment proofs with and without a transaction index."""

from io import BytesIO
from statistics import median
from time import perf_counter

from test_framework.authproxy import JSONRPCException
from test_framework.messages import CMerkleBlock, hash256, ser_uint256
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, set_node_times


def decode(proof):
    stream = BytesIO(bytes.fromhex(proof))
    block = CMerkleBlock()
    block.deserialize(stream)
    assert_equal(stream.read(), b"")
    return block


def parent(left, right):
    return int.from_bytes(hash256(ser_uint256(left) + ser_uint256(right)), "little")


def walk(tree):
    """Read the flags in preorder and rebuild the root from the supplied hashes."""
    flags = iter(tree.vBits)
    hashes = iter(tree.vHash)
    matches = []

    def visit(start, width):
        descend = next(flags)
        if width == 1 or not descend:
            value = next(hashes)
            if descend:
                matches.append("%064x" % value)
            return value
        half = width // 2
        left = visit(start, half)
        right = visit(start + half, half) if start + half < tree.nTransactions else left
        return parent(left, right)

    root = visit(0, 1 << (tree.nTransactions - 1).bit_length())
    assert_equal(list(hashes), [])
    assert len(list(flags)) < 8
    return root, matches


class TxOutProofTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        upgrades = ["-nuparams=v5_shield:1", "-nuparams=PIVX_v5.5:250"]
        self.extra_args = [upgrades + ["-txindex=1"], upgrades + ["-disablewallet", "-txindex=0"]]

    def check_chain(self):
        source, peer = self.nodes
        sizes = set()
        create_times, verify_times = [], []
        for height in range(source.getblockcount() + 1):
            blockhash = source.getblockhash(height)
            block = source.getblock(blockhash)
            ids = block["tx"]
            for expected in [[txid] for txid in ids] + [ids]:
                requested = expected[::-1]
                start = perf_counter()
                proof = source.gettxoutproof(requested, blockhash)
                created = perf_counter()
                result = peer.verifytxoutproof(proof)
                verified = perf_counter()
                create_times.append(created - start)
                verify_times.append(verified - created)
                sizes.add(len(proof) // 2)
                assert_equal(result, expected)
                assert_equal(source.verifytxoutproof(proof), expected)
                assert_equal(peer.gettxoutproof(requested, blockhash), proof)
                parsed = decode(proof)
                assert_equal(parsed.txn.nTransactions, len(ids))
                root, matches = walk(parsed.txn)
                assert_equal(matches, expected)
                assert_equal(root, parsed.header.hashMerkleRoot, int(block["merkleroot"], 16))
                if height:  # Genesis uses Quark.
                    assert_equal(hash256(parsed.header.serialize())[::-1].hex(), blockhash)
        self.log.info("Proof bytes %s. Median local RPC times in ms: create %.3f, verify %.3f",
                      sorted(sizes), median(create_times) * 1000, median(verify_times) * 1000)

    def check_inputs(self, blockhash, ids, proof):
        node = self.nodes[0]
        create, verify = node.gettxoutproof, node.verifytxoutproof
        first = ids[0]
        unknown = "00" * 32
        for bad in (None, first, 1, {}, [None], [1]):
            assert_raises_rpc_error(None, None, create, bad)
        assert_raises_rpc_error(-8, "Parameter 'txids' cannot be empty", create, [])
        for bad in (first, first.upper()):
            assert_raises_rpc_error(-8, "duplicated txid: " + first, create, [first, bad])
        for bad in ("", "ab", "x" * 64, first + "00"):
            assert_raises_rpc_error(-8, None, create, [bad])
            assert_raises_rpc_error(-8, None, create, ids, bad)
        assert_raises_rpc_error(-5, "Block not found", create, ids, unknown)
        assert_raises_rpc_error(-5, "Transaction not yet in block", create, [unknown])
        other = node.getblock(node.getblockhash(1))["tx"][0]
        for args in ([], [blockhash]):
            assert_raises_rpc_error(-5, "Not all transactions found in specified or retrieved block",
                                    create, [first, other], *args)
        assert_raises_rpc_error(None, "gettxoutproof", create, ids, blockhash, True)
        assert_raises_rpc_error(None, "verifytxoutproof", verify, proof, True, True)
        for bad in (1, "true"):
            assert_raises_rpc_error(None, None, verify, proof, bad)
        for bad in ("", "zz", "0"):
            assert_raises_rpc_error(-8, None, verify, bad)
        assert_equal(verify(proof, None), verify(proof, False), [first])
        for end in range(2, len(proof), 2):
            assert_raises_rpc_error(-22, "Proof decode failed", verify, proof[:end])
        assert_raises_rpc_error(-22, "Proof decode failed", verify, proof + "00")
        raw = bytes.fromhex(proof)
        for pos in range(len(raw) - 1):  # The final byte selects matches and contains padding.
            changed = bytearray(raw)
            changed[pos] ^= 1
            try:
                assert_equal(verify(changed.hex()), [])
            except JSONRPCException as exc:
                assert exc.error["code"] in (-5, -22)
        changed = decode(proof)
        changed.header.nNonce ^= 1
        assert_raises_rpc_error(-5, "Block not found in chain", verify, changed.serialize().hex())

    def check_trees(self, proof):
        verify = self.nodes[1].verifytxoutproof

        def invalid(block):
            encoded = block.serialize().hex()
            assert_equal(verify(encoded), [])
            assert_raises_rpc_error(-25, "Invalid proof", verify, encoded, True)

        block = decode(proof)
        tree = block.txn
        a, b, c = tree.vHash
        for count in (0, 33334):
            tree.nTransactions = count
            invalid(block)
        tree.nTransactions = 3
        tree.vBits += [False] * 8
        invalid(block)
        tree.vBits = tree.vBits[:8]
        tree.vHash.append(c)
        invalid(block)
        tree.vHash = [parent(a, b), c, c]
        tree.vBits = [True, False, True, True]
        invalid(block)  # Unused hash
        tree.vHash = [parent(a, b), parent(c, c)]
        tree.nTransactions = 2
        tree.vBits = [True, True, False]
        assert_equal(walk(tree), (block.header.hashMerkleRoot, ["%064x" % parent(a, b)]))
        invalid(block)
        tree.nTransactions = 3
        tree.vHash = [block.header.hashMerkleRoot]
        tree.vBits = [False]
        invalid(block)  # No matches

    def run_test(self):
        node, peer = self.nodes
        node.generate(110)
        self.sync_all()
        payment = node.sendtoaddress(node.getnewaddress(), 5)
        self.sync_all()
        for n in self.nodes:
            assert payment in n.getrawmempool()
            assert_raises_rpc_error(-5, "Transaction not yet in block", n.gettxoutproof, [payment])
        second = node.sendtoaddress(node.getnewaddress(), 7)
        blockhash = node.generate(1)[0]
        self.sync_all()
        ids = node.getblock(blockhash)["tx"]
        assert_equal(len(ids), 3)
        assert_equal(set(ids[1:]), {payment, second})
        proof = node.gettxoutproof([ids[0]], blockhash)
        assert_equal(len(proof) // 2, 215)
        self.check_inputs(blockhash, ids, proof)
        self.check_trees(node.gettxoutproof(ids, blockhash))

        # The first payment spent a mature single-output mining reward.
        spent = node.getrawtransaction(payment, True)["vin"][0]["txid"]
        old = node.getrawtransaction(spent, True)["blockhash"]
        assert_equal(node.gettxout(spent, 0), None)
        assert_equal(node.gettxoutproof([spent]), peer.gettxoutproof([spent], old))
        assert_raises_rpc_error(-5, "Transaction not yet in block", peer.gettxoutproof, [spent])
        assert_equal(peer.gettxoutproof([payment], None), node.gettxoutproof([payment], blockhash))

        private = node.shieldsendmany("from_transparent",
                                      [{"address": node.getnewshieldaddress(), "amount": 10}], 1, 0.05)
        node.generate(250 - node.getblockcount())
        self.sync_all()
        assert_equal(hash256(bytes.fromhex(node.getrawtransaction(private)))[::-1].hex(), private)
        assert_equal(peer.verifytxoutproof(node.gettxoutproof([private])), [private])
        clock = node.getblock(node.getbestblockhash())["time"] + 60
        set_node_times(self.nodes, clock)
        for depth in (140, 141):
            header = node.getblockheader(blockhash)
            assert_equal(peer.verifytxoutproof(proof, True),
                         dict(txids=[ids[0]], blockhash=blockhash, height=header["height"],
                              confirmations=depth, time=header["time"], chainlock=header["chainlock"]))
            if depth == 141:
                public = node.sendtoaddress(node.getnewaddress(), 3)
            clock = self.generate_pos(0, clock)
            self.sync_blocks()
        assert_equal(peer.verifytxoutproof(proof, True)["confirmations"], 142)
        self.check_chain()

        tip = node.getbestblockhash()
        reward, stake, txid = node.getblock(tip)["tx"]
        assert_equal(txid, public)
        receipt = node.gettxoutproof([public])
        node.invalidateblock(tip)
        assert public in node.getrawmempool()
        assert_raises_rpc_error(-5, "Transaction not yet in block", node.gettxoutproof, [public])
        assert_raises_rpc_error(-5, "Block is not in the active chain", node.gettxoutproof, [stake])
        assert_raises_rpc_error(-5, "Block is not in the active chain", node.gettxoutproof, [reward], tip)
        assert_raises_rpc_error(-5, "Block not found in chain", node.verifytxoutproof, receipt)
        node.reconsiderblock(tip)
        assert_equal(node.verifytxoutproof(receipt), [public])
        for i, n in enumerate(self.nodes):
            self.restart_node(i, self.extra_args[i] + ["-mocktime=%d" % clock])
            assert_equal(n.verifytxoutproof(receipt), [public])


if __name__ == "__main__":
    TxOutProofTest().main()
