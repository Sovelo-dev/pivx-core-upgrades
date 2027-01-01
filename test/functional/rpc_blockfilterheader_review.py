#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""One filter header for a range: hostile arguments, two branches, changes of the chain while reading, a reindex."""

from hashlib import sha256
from threading import Event, Thread

from test_framework.authproxy import JSONRPCException
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, get_rpc_proxy

ZERO = "00" * 32


def double_sha(data):
    return sha256(sha256(data).digest()).digest()


def headers(filters, previous=ZERO):
    """All headers of a row, worked out from the filters alone."""
    row = []
    for entry in filters:
        filter_hash = double_sha(bytes.fromhex(entry["filter"]))
        previous = double_sha(filter_hash + bytes.fromhex(previous)[::-1])[::-1].hex()
        row.append(previous)
    return row


class BlockFilterHeaderReviewTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True

    def answers(self, node):
        """The only right answer for each last block of a range from height 0."""
        filters = node.getblockfilters(0, 1000)["filters"]
        return [{"height": f["height"], "hash": f["hash"], "header": h}
                for f, h in zip(filters, headers(filters))]

    def pay_and_mine(self, node, blocks):
        for _ in range(blocks):
            node.sendtoaddress(node.getnewaddress(), 1)
            node.generate(1)

    def check_arguments(self, node, right):
        ask = node.getblockfilterheader
        tip = len(right) - 1
        good = right[9]["header"]
        for bad in ("0x" + good[2:], " " + good[1:], good[:-1] + " ", good[:-1] + "\0",
                    good + "00", good[:-2], "-" + good[1:], "é" * 32):
            assert_raises_rpc_error(-8, "previous_header", ask, 10, 5, bad)
        # A wrong previous_header is named before a wrong range.
        assert_raises_rpc_error(-8, "previous_header", ask, tip + 1, 0, "00")
        assert_raises_rpc_error(-8, "out of range", ask, 2147483647, 1000, good)
        for bad in (2147483648, -2147483649, 2**64, 2**64 + 1):
            assert_raises_rpc_error(-8, "Expected", ask, bad, 1)
            assert_raises_rpc_error(-8, "Expected", ask, 0, bad)

        # Large letters and zeros written out are the same numbers.
        assert_equal(ask(10, 5, good.upper()), right[14])
        assert_equal(ask(0, 1000, ZERO), right[tip])
        assert_equal(ask(tip, 1000, right[tip - 1]["header"]), right[tip])
        # Each half byte of previous_header counts.
        seen = {ask(10, 1, good)["header"]}
        for i in range(64):
            other = good[:i] + "%x" % (int(good[i], 16) ^ 1) + good[i + 1:]
            seen.add(ask(10, 1, other)["header"])
        assert_equal(len(seen), 65)

    def check_pieces(self, node, right):
        for size in (1, 7, 50):
            header = ZERO
            height = 0
            while height < len(right):
                answer = node.getblockfilterheader(height, size, header)
                assert_equal(answer, right[min(height + size, len(right)) - 1])
                header = answer["header"]
                height = answer["height"] + 1

    def check_moving_chain(self, node, right, fork):
        """Every answer belongs to one chain, also while blocks are taken off and put back."""
        stop = Event()
        answers, errors, broken = [], [], []

        def ask():
            try:
                proxy = get_rpc_proxy(node.url, 0, timeout=60, coveragedir=node.coverage_dir)
                while not stop.is_set():
                    try:
                        answers.append(proxy.getblockfilterheader(0, 1000))
                    except JSONRPCException as e:
                        errors.append(e.error)
            except Exception as e:
                broken.append(repr(e))

        thread = Thread(target=ask)
        thread.start()
        try:
            for _ in range(200):
                if broken or (len(answers) >= 20 and len(errors) >= 5):
                    break
                node.invalidateblock(right[fork]["hash"])
                assert_equal(node.getblockcount(), fork - 1)
                node.reconsiderblock(right[fork]["hash"])
                assert_equal(node.getblockcount(), len(right) - 1)
        finally:
            stop.set()
            thread.join()
        assert_equal(broken, [])
        assert answers
        for answer in answers:
            assert answer["height"] >= fork - 1
            assert_equal(answer, right[answer["height"]])
        for error in errors:
            assert_equal((error["code"], error["message"]), (-1, "The chain changed, try again"))
        self.log.info("%d answers, %d refusals, %d different tips", len(answers), len(errors),
                      len({a["height"] for a in answers}))

    def run_test(self):
        node, peer = self.nodes
        node.generate(110)
        self.sync_blocks()
        peer.generate(1)
        self.sync_blocks()
        self.pay_and_mine(node, 10)
        self.sync_blocks()
        common = node.getblockcount()
        assert_equal(common, 121)

        right = self.answers(node)
        assert_equal(self.answers(peer), right)
        self.check_arguments(node, right)
        self.check_pieces(peer, right)

        self.log.info("Two branches of the same height")
        self.disconnect_nodes(0, 1)
        self.pay_and_mine(node, 4)
        peer.generate(4)
        ours, theirs = self.answers(node), self.answers(peer)
        assert_equal(ours[:common + 1], theirs[:common + 1])
        for height in range(common + 1, common + 5):
            a = node.getblockfilterheader(0, height + 1)
            b = peer.getblockfilterheader(0, height + 1)
            assert_equal((a, b), (ours[height], theirs[height]))
            assert a["hash"] != b["hash"]
            assert a["header"] != b["header"]
        half = node.getblockfilterheader(0, common + 3)

        self.log.info("The longer branch wins, a header of the old branch does not fit on it")
        peer.generate(2)
        self.connect_nodes(0, 1)
        self.sync_blocks()
        right = self.answers(peer)
        assert_equal(self.answers(node), right)
        assert_equal(node.getblockfilterheader(0, 1000), right[-1])
        mixed = node.getblockfilterheader(half["height"] + 1, 1000, half["header"])
        assert_equal(mixed["hash"], right[-1]["hash"])
        assert mixed["header"] != right[-1]["header"]

        self.log.info("The chain changes while the filters are read")
        self.disconnect_nodes(0, 1)
        self.check_moving_chain(node, right, 100)

        self.log.info("A restart and a reindex give the same numbers")
        for flags in ([], ["-reindex"]):
            self.restart_node(0, flags)
            assert_equal(node.getblockcount(), len(right) - 1)
            assert_equal(node.getblockfilterheader(0, 1000), right[-1])
            self.check_pieces(node, right)


if __name__ == '__main__':
    BlockFilterHeaderReviewTest().main()
