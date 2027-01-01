#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Check outbound slot allocation and block relay with all full relay links closed."""

import logging
import time

from rpc_spork import PIVX_RPCSporkTest
from tiertwo_mn_onion import onion_service
from test_framework.socks5 import Socks5Configuration, Socks5Server, logger as socks_logger
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, p2p_port, wait_until


class BlockRelayOnlyTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 5

    def setup_network(self):
        socks_logger.setLevel(logging.WARNING)
        conf = Socks5Configuration()
        conf.addr = ('127.0.0.1', 0)
        conf.unauth = True
        conf.destinations_factory = lambda addr, port: ('127.0.0.1', p2p_port(1))
        self.proxy = Socks5Server(conf)
        conf.addr = self.proxy.s.getsockname()
        self.proxy.start()
        self.extra_args = [['-listen', '-proxy=%s:%d' % conf.addr] for _ in range(5)]
        # Use the existing regtest spork issuer configuration.
        self.extra_args[1] = ['-listen', '-connect=0'] + PIVX_RPCSporkTest().extra_args[0]
        self.extra_args[2].append('-maxconnections=17')
        self.extra_args[3].append('-maxconnections=16')
        self.extra_args[4].append('-onlynet=onion')
        self.setup_nodes()

    def run_test(self):
        try:
            self.check_relay()
        finally:
            self.proxy.stop()

    def check_relay(self):
        client, source, observer, limited, onion = self.nodes
        source.generate(1)
        for group in range(16):
            for tag in range(1, 6):
                onion.addpeeraddress(onion_service(16 * group + tag).split(':')[0], 51476)
        for node in (client, observer, limited):
            for first in range(11, 127):
                node.addpeeraddress(f"{first}.7.1.1", 51476)

        # Count peers after the first pong, so a short-lived feeler does not affect the totals.
        def connected(node):
            return [p for p in node.getpeerinfo() if 'pong' in p['bytesrecv_per_msg']]

        slots = [(client, 2), (observer, 1), (limited, 0), (onion, 2)]
        for node, extra in slots:
            wait_until(lambda: len(connected(node)) == 16 + extra, timeout=240)

        def check_slots():
            for node, extra in slots:
                peers = connected(node)
                assert_equal(len(peers), 16 + extra)
                assert_equal(len({p['addr'] for p in peers}), len(peers))
                assert_equal(sum(p['block_relay_only'] for p in peers), extra)
                for peer in peers:
                    assert not peer['inbound']
                    assert_equal(peer['relaytxes'], not peer['block_relay_only'])
            incoming = connected(source)
            assert_equal(len(incoming), 69)
            assert all(p['inbound'] and not p['block_relay_only'] for p in incoming)
            assert_equal(sum(not p['relaytxes'] for p in incoming), 5)

        wait_until(lambda: len(connected(source)) == 69)
        check_slots()
        time.sleep(3)
        check_slots()
        self.sync_blocks()
        wait_until(lambda: client.mnsync("status")["RequestedMasternodeAssets"] == 999, timeout=120)
        source.generate(210 - source.getblockcount())
        self.sync_blocks()
        assert_equal(client.getblockcount(), 210)
        wait_until(lambda: all('ssc' in p['bytessent_per_msg'] for p in connected(client)
                               if not p['block_relay_only']))
        client.mnsync("reset")
        time.sleep(10)
        forbidden = {'getaddr', 'addr', 'addrv2', 'getsporks', 'dseg', 'mnget', 'mnvs', 'ssc'}
        check_slots()
        self.proxy.conf.destinations_factory = lambda addr, port: None
        for peer in connected(client):
            sent = peer['bytessent_per_msg']
            if peer['block_relay_only']:
                assert forbidden.isdisjoint(sent), sent
            else:
                assert 'getaddr' in sent and 'ssc' in sent, sent
                client.disconnectnode(peer['addr'])

        wait_until(lambda: len(client.getpeerinfo()) == 2)
        assert all(p['block_relay_only'] for p in client.getpeerinfo())
        source.generate(1)
        self.sync_blocks()
        spork = "SPORK_8_MASTERNODE_PAYMENT_ENFORCEMENT"
        assert not self.is_spork_active(0, spork)
        assert_equal(self.activate_spork(1, spork), "success")
        wait_until(lambda: self.is_spork_active(0, spork))

        txid = source.sendtoaddress(observer.getnewaddress(), 1)
        wait_until(lambda: txid in observer.getrawmempool())
        time.sleep(5)
        assert txid not in client.getrawmempool()
        block = source.generate(1)[0]
        self.sync_blocks()
        assert txid in client.getblock(block)['tx']
        assert_equal(len(connected(client)), 2)


if __name__ == '__main__':
    BlockRelayOnlyTest().main()
