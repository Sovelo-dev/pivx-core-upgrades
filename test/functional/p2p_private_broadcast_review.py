#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Private broadcast with hostile receivers, a block that is taken back, and a restart."""

from decimal import Decimal
import struct
import time

from p2p_private_broadcast import PrivateBroadcastTest
from tiertwo_mn_onion import onion_service
from wallet_resendwallettransactions import P2PStoreTxInvs
from test_framework.messages import (CInv, hash256, msg_getdata, msg_inv, msg_ping,
                                     msg_verack, msg_version, MY_VERSION)
from test_framework.mininode import MAGIC_BYTES
from test_framework.socks5 import recvall
from test_framework.util import (assert_equal, assert_raises_rpc_error, create_new_dmn, wait_until)


def frame(message):
    data = message.serialize()
    return (MAGIC_BYTES["regtest"] + message.command.ljust(12, b"\0") +
            struct.pack("<I", len(data)) + hash256(data)[:4] + data)


def read(conn, command):
    header = recvall(conn, 24)
    assert_equal(header[4:16].rstrip(b"\0"), command)
    return recvall(conn, struct.unpack("<I", header[16:20])[0])


def until_closed(conn):
    """Return what still comes before the node closes the connection."""
    rest = b""
    try:
        while True:
            data = conn.recv(4096)
            if not data:
                return rest
            rest += data
    except ConnectionError:
        return rest


class PrivateBroadcastReviewTest(PrivateBroadcastTest):

    def setup_nodes(self):
        super().setup_nodes()
        polite = self.receivers.exchange

        def exchange(conn, action):
            if action in ("flood", "trickle", "early", "other", "pair"):
                self.hostile(conn, action)
            else:
                polite(conn, action)

        self.receivers.exchange = exchange

    def hostile(self, conn, action):
        inv = self.receivers.inv
        conn.settimeout(90)
        read(conn, b"version")
        version = msg_version()
        version.nVersion = MY_VERSION
        if action == "trickle":
            # One byte every half second, for ever.
            try:
                for byte in frame(version) * 4:
                    conn.sendall(bytes([byte]))
                    time.sleep(0.5)
            except ConnectionError:
                return
            raise AssertionError("the node waits for ever")
        conn.sendall(frame(version))
        read(conn, b"verack")
        if action == "flood":
            sent = 0
            try:
                while sent < 50 * 1000 * 1000:
                    conn.sendall(frame(msg_ping(1)) * 100)
                    sent += 3200
            except ConnectionError:
                return
            raise AssertionError("the node reads for ever")
        if action == "early":
            conn.sendall(frame(msg_getdata([inv])))
        else:
            conn.sendall(frame(msg_verack()))
            assert_equal(read(conn, b"inv"), msg_inv([inv]).serialize())
            other = CInv(1, inv.hash ^ 1)
            conn.sendall(frame(msg_getdata([other] if action == "other" else [inv, other])))
        assert_equal(until_closed(conn), b"")

    def send_to(self, mode, actions):
        self.receivers.mode = mode
        start = time.monotonic()
        assert_equal(self.nodes[1].sendrawtransaction(self.receivers.raw), self.txid)
        elapsed = time.monotonic() - start
        self.commands(len(actions))
        self.receivers.check(*actions)
        return elapsed

    def check_silent(self, peer):
        peer.sync_with_ping()
        assert_equal(peer.tx_invs_received[int(self.txid, 16)], 0)

    def run_test(self):
        self.disable_mocktime()
        miner, node, _ = self.nodes
        self.connect_nodes(2, 0)
        assert_equal(self.set_spork(0, "SPORK_21_LEGACY_MNS_MAX_HEIGHT", 130), "success")
        wait_until(lambda: all(self.get_spork(i, "SPORK_21_LEGACY_MNS_MAX_HEIGHT") == 130 for i in range(3)))
        miner.generate(130)
        self.sync_blocks()
        self.wait_until_mnsync_completed()
        self.onions = [onion_service(i) for i in range(1, 5)]
        miner.sendtoaddress(node.getnewaddress(), 50)
        miner.generate(1)
        for service in self.onions:
            collateral = miner.getnewaddress()
            mn = create_new_dmn(2, miner, collateral, None)
            miner.protx_register_fund(collateral, service, mn.owner, mn.operator_pk, mn.voting, mn.payee)
            miner.generate(1)
        self.sync_blocks()
        node.syncwithvalidationinterfacequeue()

        coin = node.listunspent()[0]

        def payment(fee):
            raw = node.createrawtransaction([{"txid": coin["txid"], "vout": coin["vout"]}],
                                            {node.getnewaddress(): 50 - Decimal(fee)})
            signed = node.signrawtransaction(raw)
            assert signed["complete"]
            return signed["hex"]

        r = self.receivers
        r.raw = payment("0.001")
        rival = payment("0.002")
        self.txid = node.decoderawtransaction(r.raw)["txid"]
        r.inv = CInv(1, int(self.txid, 16))
        peer = node.add_p2p_connection(P2PStoreTxInvs())

        self.log.info("A receiver that floods, or asks too early, is replaced by the next one")
        for action in ("flood", "early"):
            assert self.send_to("one_" + action, [action] + ["accept"] * 3) < 55

        self.log.info("A receiver that sends one byte after the other is left after a minute")
        elapsed = self.send_to("one_trickle", ["trickle"] + ["accept"] * 3)
        assert 55 < elapsed < 150, elapsed

        self.log.info("A wrong request gets no payment and no second announcement")
        for action in ("other", "pair"):
            r.mode = action
            assert_raises_rpc_error(-25, "No receipt", node.sendrawtransaction, r.raw)
            self.commands()
            r.check(*[action] * 3)
        assert_equal(node.getrawmempool(), [])
        self.check_silent(peer)

        self.log.info("The payment gets into a block, and the block is taken back")
        r.mode = "forward"
        assert_equal(node.sendrawtransaction(r.raw), self.txid)
        self.commands()
        self.sync_mempools()
        assert_raises_rpc_error(-26, "txn-mempool-conflict", node.sendrawtransaction, rival)
        block = miner.generate(1)[0]
        self.sync_blocks()
        assert_raises_rpc_error(-27, "already in block chain", node.sendrawtransaction, r.raw)
        assert self.proxy.queue.empty()
        node.invalidateblock(block)
        assert_equal(node.getrawmempool(), [self.txid])
        late = node.add_p2p_connection(P2PStoreTxInvs())
        self.send_to("accept", ["accept"] * 3)
        self.check_silent(late)

        self.log.info("After a restart the waiting payment still goes out only through Tor")
        self.restart_node(1, self.extra_args[1])
        wait_until(lambda: node.getrawmempool() == [self.txid], timeout=30)
        late = node.add_p2p_connection(P2PStoreTxInvs())
        self.send_to("accept", ["accept"] * 3)
        self.check_silent(late)
        node.reconsiderblock(block)
        assert_equal(node.getbestblockhash(), block)
        assert_raises_rpc_error(-27, "already in block chain", node.sendrawtransaction, r.raw)
        assert self.proxy.queue.empty()
        self.check_silent(late)


if __name__ == "__main__":
    PrivateBroadcastReviewTest().main()
