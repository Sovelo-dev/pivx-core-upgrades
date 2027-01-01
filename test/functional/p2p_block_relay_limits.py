#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Check block relay only connections at the connection limits, after a restart and in a chain change."""

import logging
import socket
import time

from test_framework.mininode import P2PInterface
from test_framework.socks5 import Socks5Configuration, Socks5Server, logger as socks_logger
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, p2p_port, wait_until


class BlockRelayLimitsTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2

    def setup_network(self):
        socks_logger.setLevel(logging.WARNING)
        conf = Socks5Configuration()
        conf.addr = ('127.0.0.1', 0)
        conf.unauth = True
        self.open_factory = lambda addr, port: ('127.0.0.1', p2p_port(0))
        conf.destinations_factory = self.open_factory
        self.proxy = Socks5Server(conf)
        conf.addr = self.proxy.s.getsockname()
        self.proxy.start()
        self.client_args = ['-listen', '-proxy=%s:%d' % conf.addr]
        self.extra_args = [['-listen', '-connect=0'], self.client_args + ['-maxconnections=19']]
        self.setup_nodes()

    def run_test(self):
        try:
            self.check_limits()
        finally:
            self.proxy.stop()

    def outgoing(self):
        return [p for p in self.nodes[1].getpeerinfo() if not p['inbound'] and 'pong' in p['bytesrecv_per_msg']]

    def wait_for_slots(self):
        for first in range(11, 127):
            self.nodes[1].addpeeraddress(f"{first}.7.1.1", 51476)
        wait_until(lambda: len(self.outgoing()) == 18, timeout=240)
        assert_equal(sum(p['block_relay_only'] for p in self.outgoing()), 2)

    def assert_refused(self):
        """The node closes a new incoming connection at once."""
        with socket.create_connection(('127.0.0.1', p2p_port(1)), timeout=10) as conn:
            try:
                assert_equal(conn.recv(1), b'')
            except ConnectionResetError:
                pass

    def check_limits(self):
        source, client = self.nodes
        source.generate(5)
        self.wait_for_slots()

        self.log.info("With 19 places one is left for an incoming connection")
        peer = client.add_p2p_connection(P2PInterface())
        self.assert_refused()
        assert peer.is_connected
        incoming = [p for p in client.getpeerinfo() if p['inbound']]
        assert_equal(len(incoming), 1)
        assert not incoming[0]['block_relay_only']
        client.disconnect_p2ps()

        self.log.info("After a restart with 18 places the slots fill again and none is left")
        self.restart_node(1, self.client_args + ['-maxconnections=18'])
        self.wait_for_slots()
        self.assert_refused()
        self.sync_blocks()

        self.log.info("A longer chain arrives over the two connections alone")
        self.proxy.conf.destinations_factory = lambda addr, port: None
        for info in self.outgoing():
            if not info['block_relay_only']:
                client.disconnectnode(info['addr'])
        wait_until(lambda: len(client.getpeerinfo()) == 2)
        old_tip = client.getbestblockhash()
        height = source.getblockcount()
        source.invalidateblock(source.getblockhash(height - 1))
        source.generate(4)
        assert old_tip != source.getbestblockhash()
        self.sync_blocks()
        assert_equal(client.getbestblockhash(), source.getbestblockhash())
        assert_equal(client.getblockcount(), height + 2)
        assert_equal([p['block_relay_only'] for p in client.getpeerinfo()], [True, True])

        self.log.info("With -connect no such connection opens")
        self.proxy.conf.destinations_factory = self.open_factory
        self.restart_node(1, ['-listen', '-connect=127.0.0.1:%d' % p2p_port(0)])
        wait_until(lambda: len(self.outgoing()) == 1)
        time.sleep(5)
        info = client.getpeerinfo()
        assert_equal(len(info), 1)
        assert not info[0]['block_relay_only']
        assert info[0]['relaytxes']


if __name__ == '__main__':
    BlockRelayLimitsTest().main()
