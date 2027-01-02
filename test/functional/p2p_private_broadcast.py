#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Exercise private raw transaction broadcast through a loopback SOCKS proxy."""

import logging
import queue
import socket
import struct
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from decimal import Decimal
from pathlib import Path

from tiertwo_deterministicmns import DIP3Test
from tiertwo_mn_onion import onion_service
from wallet_resendwallettransactions import P2PStoreTxInvs
from test_framework.authproxy import JSONRPCException
from test_framework.messages import (CInv, hash256, msg_getdata, msg_inv, msg_pong,
                                     msg_verack, msg_version, MY_VERSION)
from test_framework.mininode import MAGIC_BYTES, P2PInterface, mininode_lock
from test_framework.socks5 import Socks5Configuration, Socks5Server, recvall
from test_framework.test_node import ErrorMatch
from test_framework.util import (assert_equal, assert_raises_rpc_error, create_new_dmn,
                                 get_rpc_proxy, p2p_port, wait_until)


class Receivers:
    """One local listener per SOCKS request. Capture errors in the test thread."""

    def __init__(self):
        self.mode = "accept"
        self.results = queue.Queue()
        self.lock = threading.Lock()
        self.inv_count = 0
        self.ready = threading.Event()

    def destination(self, name, port):
        if self.mode == "forward":
            return "127.0.0.1", p2p_port(2)
        listener = socket.socket()
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(10)
        destination = listener.getsockname()
        with self.lock:
            action = self.mode
            if action.startswith("one_"):
                action = action[4:]
                self.mode = "accept"
        threading.Thread(target=self.handle, args=(listener, action), daemon=True).start()
        return destination

    def handle(self, listener, action):
        try:
            with listener, listener.accept()[0] as conn:
                conn.settimeout(45)
                if action != "close":
                    self.exchange(conn, action)
            self.results.put(action)
        except Exception as exc:
            self.results.put(exc)

    def exchange(self, conn, action):
        magic = MAGIC_BYTES["regtest"]

        def read(command):
            header = recvall(conn, 24)
            assert_equal(header[:4], magic)
            assert_equal(header[4:16].rstrip(b"\0"), command)
            payload = recvall(conn, struct.unpack("<I", header[16:20])[0])
            assert_equal(header[20:], hash256(payload)[:4])
            return payload

        def send(message):
            data = message.serialize()
            conn.sendall(magic + message.command.ljust(12, b"\0") +
                         struct.pack("<I", len(data)) + hash256(data)[:4] + data)

        version = read(b"version")
        assert_equal(len(version), 86)
        assert_equal(version[20:72], bytes(52))
        reply = msg_version()
        reply.nVersion = MY_VERSION
        send(reply)
        read(b"verack")
        send(msg_verack())
        assert_equal(read(b"inv"), msg_inv([self.inv]).serialize())
        if action == "drop":
            return
        if action == "hold":
            with self.lock:
                self.inv_count += 1
                if self.inv_count == 3:
                    self.nonce = struct.unpack_from("<Q", version, 72)[0]
                    self.ready.set()
        else:
            send(msg_getdata([self.inv]))
            assert_equal(read(b"tx").hex(), self.raw)
            send(msg_pong(struct.unpack("<Q", read(b"ping"))[0]))
        assert_equal(conn.recv(1), b"")

    def check(self, *expected):
        actual = []
        for _ in expected:
            result = self.results.get(timeout=5)
            if isinstance(result, Exception):
                raise result
            actual.append(result)
        assert_equal(sorted(actual), sorted(expected))


class PrivateBroadcastTest(DIP3Test):
    def set_test_params(self):
        super().set_test_params()
        self.num_nodes = 3
        self.extra_args = [args + ["-nuparams=Mn_addresses:131"] for args in self.extra_args[:3]]

    def setup_nodes(self):
        logging.getLogger("TestFramework.socks5").setLevel(logging.WARNING)
        self.receivers = Receivers()
        conf = Socks5Configuration()
        conf.addr = ("127.0.0.1", 0)
        conf.auth = conf.unauth = True
        conf.destinations_factory = self.receivers.destination
        self.proxy = Socks5Server(conf)
        conf.addr = self.proxy.s.getsockname()
        self.proxy.start()
        self.ordinary = self.extra_args[1][:]
        self.extra_args[1] += ["-privatebroadcast", "-proxyrandomize=0",
                               "-onion=127.0.0.1:%d" % conf.addr[1]]
        super().setup_nodes()

    def commands(self, count=3):
        calls = [self.proxy.queue.get(timeout=5) for _ in range(count)]
        assert self.proxy.queue.empty()
        assert_equal(len({bytes(c.addr) for c in calls}), count)
        assert_equal(len({c.username for c in calls}), count)
        for c in calls:
            assert c.username and bytes(c.addr).decode() + ":" + str(c.port) in self.onions

    def check_startup(self):
        self.log.info("Check the private broadcast setting and the log for each start")
        node = self.nodes[1]
        args = [arg for arg in self.extra_args[1] if arg != "-privatebroadcast"]
        log = Path(node.datadir, "regtest", "debug.log")
        unknown = "Error: Unknown -privatebroadcast value "
        for value in ("true", "yes", "on", "2", "-1", "01"):
            node.assert_start_raises_init_error(args + ["-privatebroadcast=" + value], unknown + value)

        def check_log(options, enabled):
            offset = log.stat().st_size
            self.start_node(1, args + options)
            self.stop_node(1)
            with log.open("rb") as f:
                f.seek(offset)
                lines = f.read().splitlines()
            message = b"Private broadcast is on: sendrawtransaction uses Tor only"
            assert_equal(sum(line.endswith(message) for line in lines), int(enabled))

        check_log([], False)
        check_log(["-privatebroadcast"], True)
        check_log(["-privatebroadcast="], True)
        check_log(["-privatebroadcast=1"], True)
        check_log(["-privatebroadcast=0"], False)
        check_log(["-noprivatebroadcast"], False)

        # The last command-line value wins, even when an earlier one is invalid.
        node.assert_start_raises_init_error(self.extra_args[1] + ["-privatebroadcast=yes"], unknown + "yes")
        check_log(["-privatebroadcast=true", "-privatebroadcast=1"], True)

        # The first value in the settings file wins unless the command line overrides it.
        conf = Path(node.datadir, "pivx.conf")
        original = conf.read_bytes()
        try:
            conf.write_bytes(original + b"privatebroadcast=true\n")
            node.assert_start_raises_init_error(args, unknown + "true")
            conf.write_bytes(original + b"privatebroadcast=true\nprivatebroadcast=0\n")
            node.assert_start_raises_init_error(args, unknown + "true")
            check_log(["-privatebroadcast=0"], False)
            conf.write_bytes(original + b"privatebroadcast=1\nprivatebroadcast=true\n")
            check_log([], True)
        finally:
            conf.write_bytes(original)

    def run_test(self):
        self.disable_mocktime()
        miner, node, ordinary = self.nodes
        self.log.info("Only the private sender refuses initmasternode before checking its argument")
        assert_raises_rpc_error(-1, "initmasternode cannot be used with -privatebroadcast", node.initmasternode, "")
        assert_raises_rpc_error(-8, "Masternode key cannot be empty", ordinary.initmasternode, "")
        self.connect_nodes(2, 0)
        self.activate_spork(0, "SPORK_8_MASTERNODE_PAYMENT_ENFORCEMENT")
        assert_equal(self.set_spork(0, "SPORK_21_LEGACY_MNS_MAX_HEIGHT", 130), "success")
        wait_until(lambda: all(self.get_spork(i, "SPORK_21_LEGACY_MNS_MAX_HEIGHT") == 130 for i in range(3)))
        miner.generate(130)
        self.sync_blocks()
        self.wait_until_mnsync_completed()
        self.onions = [onion_service(i) for i in range(1, 5)]

        def register(service):
            collateral = miner.getnewaddress()
            mn = create_new_dmn(2, miner, collateral, None)
            miner.protx_register_fund(collateral, service, mn.owner, mn.operator_pk, mn.voting, mn.payee)
            miner.generate(1)
            self.sync_blocks()

        for _ in range(5):
            miner.sendtoaddress(node.getnewaddress(), 50)
        miner.generate(1)
        self.sync_blocks()
        for service in self.onions[:2]:
            register(service)
        node.syncwithvalidationinterfacequeue()
        coins = node.listunspent()
        fee = Decimal("0.001")

        def payment(coin, amount=50, cost=fee):
            unsigned = node.createrawtransaction([{"txid": coin["txid"], "vout": coin["vout"]}],
                                                 {node.getnewaddress(): amount - cost})
            signed = node.signrawtransaction(unsigned)
            assert signed["complete"]
            return signed["hex"]

        raw = payment(coins[0])
        tx = node.decoderawtransaction(raw)
        txid = tx["txid"]
        r = self.receivers
        r.raw = raw
        r.inv = CInv(1, int(txid, 16))
        assert_raises_rpc_error(-9, "Nothing was sent: Need at least three", node.sendrawtransaction, raw)
        assert self.proxy.queue.empty()
        for service in self.onions[2:] + ["127.0.0.1:12345"]:
            register(service)

        self.log.info("Local errors open no connections")
        assert_raises_rpc_error(-26, "absurdly-high-fee", node.sendrawtransaction, payment(coins[0], cost=49))
        assert_raises_rpc_error(-27, "already in block chain", node.sendrawtransaction,
                                node.getrawtransaction(coins[0]["txid"]))
        invalid = node.createrawtransaction([], {node.getnewaddress(): 1})
        assert_raises_rpc_error(-26, "vin-empty", node.sendrawtransaction, invalid)
        prev = dict(txid=txid, vout=0, scriptPubKey=tx["vout"][0]["scriptPubKey"]["hex"], amount=50-fee)
        child = node.signrawtransaction(node.createrawtransaction([dict(txid=txid, vout=0)],
                                       {node.getnewaddress(): 50-2*fee}), [prev])
        assert child["complete"]
        assert_raises_rpc_error(-25, "Missing inputs", node.sendrawtransaction, child["hex"])
        assert self.proxy.queue.empty()

        self.log.info("Receipts alone do not put the payment in the mempool")
        peer = node.add_p2p_connection(P2PStoreTxInvs())
        for mode, expected in [("accept", ["accept"]*3), ("one_close", ["close"]+["accept"]*3),
                               ("one_hold", ["hold", "accept", "accept"])]:
            r.mode = mode
            if mode == "one_hold":
                node.setmocktime(int(time.time()))
            start = time.monotonic()
            assert_equal(node.sendrawtransaction(raw), txid)
            elapsed = time.monotonic() - start
            assert elapsed < 55, elapsed
            if mode == "one_hold":
                assert elapsed >= 18
                node.setmocktime(0)
            self.commands(len(expected))
            r.check(*expected)
            assert_equal(node.getrawmempool(), [])
        for mode, code, reason, count in [("close", -9, "Nothing was sent", 4),
                                           ("drop", -25, "No receipt", 3)]:
            r.mode = mode
            assert_raises_rpc_error(code, reason, node.sendrawtransaction, raw)
            self.commands(count)
            r.check(*([mode]*count))
        peer.send_and_ping(msg_getdata([r.inv]))
        assert_equal(peer.message_count["tx"], 0)
        assert_equal(peer.tx_invs_received[r.inv.hash], 0)
        peer.send_message(msg_inv([r.inv]))
        wait_until(lambda: any(i.hash == r.inv.hash for i in peer.last_message.get("getdata", msg_getdata()).inv),
                   lock=mininode_lock)

        self.log.info("A concurrent call fails promptly and shutdown interrupts all three waits")
        r.mode = "hold"
        r.inv_count = 0
        r.ready.clear()
        with ThreadPoolExecutor(1) as executor:
            call = executor.submit(get_rpc_proxy(node.url, 1).sendrawtransaction, raw)
            assert r.ready.wait(10)
            self.log.info("An ordinary peer can complete a handshake with the same nonce")
            other = node.add_p2p_connection(P2PInterface(), send_version=False, wait_for_verack=False)
            greeting = msg_version()
            greeting.nNonce = r.nonce
            other.send_message(greeting)
            other.wait_for_verack(timeout=5)
            assert_equal(other.message_count["version"], 1)
            other.sync_with_ping(timeout=5)
            assert_raises_rpc_error(-1, "Nothing was sent: another", node.sendrawtransaction, raw)
            start = time.monotonic()
            self.stop_node(1)
            assert time.monotonic() - start < 15
            try:
                call.result(timeout=5)
            except (JSONRPCException, ConnectionError):
                pass
        r.check("hold", "hold", "hold")
        self.commands()
        self.check_startup()
        for args, reason in [(["-connect=0"], "cannot be used with -connect"),
                             (["-masternode=1", "-listen=1"], "cannot be used with -masternode"),
                             (["-onion=0"], "requires Tor"),
                             (["-maxshieldcachesize=1"], "requires -maxshieldcachesize=0")]:
            node.assert_start_raises_init_error(self.extra_args[1]+args, "-privatebroadcast "+reason,
                                                match=ErrorMatch.PARTIAL_REGEX)
        self.start_node(1, self.extra_args[1])
        self.connect_nodes(1, 0)
        self.connect_nodes(2, 1)
        self.sync_blocks()
        self.log.info("Forward all three connections to an ordinary RegTest receiver")
        r.mode = "forward"
        assert_equal(node.sendrawtransaction(raw), txid)
        self.commands()
        self.sync_mempools()
        for n in self.nodes:
            assert txid in n.getrawmempool()
        peer = node.add_p2p_connection(P2PStoreTxInvs())
        assert_equal(node.sendrawtransaction(raw), txid)
        self.commands()
        peer.sync_with_ping()
        assert_equal(peer.tx_invs_received[r.inv.hash], 0)
        assert_equal(node.sendrawtransaction(child["hex"]), node.decoderawtransaction(child["hex"])["txid"])
        self.commands()
        self.sync_mempools()
        miner.generate(1)
        self.sync_blocks()

        self.log.info("Only wallet-originated payments are repeated")
        self.disconnect_nodes(1, 0)
        self.disconnect_nodes(2, 0)
        block = miner.getblock(miner.generate(1)[0], False)
        raw2 = payment(coins[1])
        txid2 = node.sendrawtransaction(raw2)
        self.commands()
        self.sync_mempools([node, ordinary])
        wallet_id = node.sendtoaddress(node.getnewaddress(), 1)
        wait_until(lambda: peer.tx_invs_received[int(wallet_id, 16)] > 0, lock=mininode_lock)
        late = node.add_p2p_connection(P2PStoreTxInvs())
        now = int(time.time())
        node.setmocktime(now + 6*60)
        node.submitblock(block)
        node.syncwithvalidationinterfacequeue()
        assert_equal(node.getbestblockhash(), miner.getbestblockhash())
        node.setmocktime(now + 41*60)
        wait_until(lambda: late.tx_invs_received[int(wallet_id, 16)] > 0, lock=mininode_lock)
        late.sync_with_ping()
        assert_equal(late.tx_invs_received[int(txid2, 16)], 0)
        self.proxy.stop()
        self.proxy.s.close()
        assert_raises_rpc_error(-9, "Nothing was sent", node.sendrawtransaction, raw2)
        late.sync_with_ping()
        assert_equal(late.tx_invs_received[int(txid2, 16)], 0)

        node.setnetworkactive(False)
        assert_raises_rpc_error(-9, "Nothing was sent: Network is disabled", node.sendrawtransaction, raw2)

        self.log.info("Default behavior still announces directly")
        self.restart_node(1, self.ordinary)
        peer = node.add_p2p_connection(P2PStoreTxInvs())
        ordinary_id = node.sendrawtransaction(raw2)
        wait_until(lambda: peer.tx_invs_received[int(ordinary_id, 16)] > 0, lock=mininode_lock)


if __name__ == "__main__":
    PrivateBroadcastTest().main()
