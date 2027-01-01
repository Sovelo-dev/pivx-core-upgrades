#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php .
"""The sign-in names at a proxy that answers wrongly, for two programs at once and after a kill.

- Connections that start at the same moment, the first ones of the program, share one prefix, and each has a name of its own.
- Two programs at the same proxy have different prefixes.
- A proxy that refuses the name, answers wrongly or hangs up gets no request, and the next try has a new name.
- A program with -proxyrandomize=0 sends no name, also when the proxy asks for one.
- After a kill the prefix is a new one.
- No prefix stands in a log.
"""

import os
import re
import socket
import threading

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_true, get_rpc_proxy

NAME = re.compile(rb"([0-9a-f]{16})-([0-9]+)")
GOOD = b"\x01\x00"


class Proxy:
    """Always asks for a name. Keeps the raw bytes that a connection sends."""

    def __init__(self):
        self.answer = GOOD
        self.seen = []
        self.failures = []
        self.lock = threading.Condition()
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(20)
        self.port = self.listener.getsockname()[1]
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        while True:
            conn, _ = self.listener.accept()
            threading.Thread(target=self.handle, args=(conn, self.answer), daemon=True).start()

    def handle(self, conn, answer):
        conn.settimeout(30)
        record = {"methods": None, "user": None, "password": None, "rest": b""}
        try:
            with conn, conn.makefile("rb") as stream:
                version, count = stream.read(2)
                assert_equal(version, 5)
                record["methods"] = stream.read(count)
                conn.sendall(b"\x05\x02")
                head = stream.read(2)
                if head:
                    assert_equal(head[0], 1)
                    record["user"] = stream.read(head[1])
                    record["password"] = stream.read(stream.read(1)[0])
                    conn.sendall(answer)
                    if answer == GOOD:
                        record["rest"] = stream.read(5)
                        record["rest"] += stream.read(record["rest"][4] + 2)
                        conn.sendall(b"\x05\x05\x00\x01")      # the connection is refused
                    else:
                        conn.shutdown(socket.SHUT_WR)
                        record["rest"] = stream.read()
        except ConnectionError:
            pass        # the node may close first
        except Exception as e:
            self.failures.append(repr(e))
        with self.lock:
            self.seen.append(record)
            self.lock.notify_all()

    def take(self, count):
        with self.lock:
            assert_true(self.lock.wait_for(lambda: len(self.seen) >= count, timeout=60))
            seen, self.seen = self.seen, []
        assert_equal(self.failures, [])
        assert_equal(len(seen), count)
        return seen


class ProxyNamesTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 3
        self.setup_clean_chain = True

    def setup_network(self):
        self.proxy = Proxy()
        address = "-proxy=127.0.0.1:%d" % self.proxy.port
        self.extra_args = [[address], [address, "-proxyrandomize=1"], [address, "-proxyrandomize=0"]]
        self.setup_nodes()

    def names(self, records):
        """All records have a well formed name. Returns the only prefix and the set of the counters."""
        prefixes, counters = set(), set()
        for record in records:
            assert_equal(record["methods"], b"\x00\x02")
            match = NAME.fullmatch(record["user"])
            assert_true(match)
            assert_equal(record["user"], record["password"])
            prefixes.add(match.group(1))
            counters.add(int(match.group(2)))
        assert_equal(len(prefixes), 1)
        assert_equal(len(counters), len(records))
        return prefixes.pop(), counters

    def at_once(self, node, count):
        errors = []
        barrier = threading.Barrier(count)

        def connect(i):
            try:
                rpc = get_rpc_proxy(node.url, node.index, timeout=60)
                barrier.wait(30)
                rpc.addnode("15.61.23.%d:1234" % (i + 1), "onetry")
            except Exception as e:
                errors.append(repr(e))
        threads = [threading.Thread(target=connect, args=(i,)) for i in range(count)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()
        assert_equal(errors, [])
        return self.proxy.take(count)

    def run_test(self):
        node, other, plain = self.nodes

        self.log.info("The first connections of a program, all at once")
        records = self.at_once(node, 4)
        for record in records:
            assert_true(record["rest"].startswith(b"\x05\x01\x00\x03"))
        first, used = self.names(records)

        self.log.info("Another program at the same proxy")
        second, _ = self.names(self.at_once(other, 4))
        assert_true(first != second)

        self.log.info("Wrong answers to the name")
        for answer in (b"\x01\x01", b"\x01\xff", b"\x05\x00", b"\x00\x00", b"\x01", b""):
            self.proxy.answer = answer
            node.addnode("15.61.23.23:1234", "onetry")
            records = self.proxy.take(1)
            assert_equal(records[0]["rest"], b"")
            prefix, counters = self.names(records)
            assert_equal(prefix, first)
            assert_true(not counters & used)
            used |= counters
            assert_equal(node.getconnectioncount(), 0)
        self.proxy.answer = GOOD

        self.log.info("No name without -proxyrandomize, also when the proxy asks for one")
        plain.addnode("15.61.23.23:1234", "onetry")
        assert_equal(self.proxy.take(1), [{"methods": b"\x00", "user": None, "password": None, "rest": b""}])

        self.log.info("A new prefix after a kill")
        node.process.kill()
        node.process.wait(timeout=60)
        node.running = node.rpc_connected = False
        node.process = node.rpc = None
        self.start_node(0)
        third, _ = self.names(self.at_once(node, 4))
        assert_equal(len({first, second, third}), 3)

        self.log.info("No prefix in a log")
        self.stop_nodes()
        for i, signs_in in enumerate((True, True, False)):
            with open(os.path.join(self.nodes[i].datadir, "regtest", "debug.log"), "rb") as log:
                text = log.read()
            assert_equal(b"SOCKS5 sending proxy authentication" in text, signs_in)
            for prefix in (first, second, third):
                assert_true(prefix not in text)


if __name__ == "__main__":
    ProxyNamesTest().main()
