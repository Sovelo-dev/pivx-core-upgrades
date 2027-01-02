#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""The log line of private broadcast, sendrawtransaction and initmasternode always agree.

Each start writes the switch in another way, on the command line, in the settings file,
or in both. Then a real payment shows whether the switch is on.
"""

from decimal import Decimal
from pathlib import Path

from test_framework.mininode import mininode_lock
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, p2p_port, wait_until
from wallet_resendwallettransactions import P2PStoreTxInvs

LINE = b"Private broadcast is on: sendrawtransaction uses Tor only"
UNKNOWN = "Error: Unknown -privatebroadcast value "


class PrivateBroadcastSwitchReviewTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        # Nothing listens there. With no masternodes on the chain it is never asked.
        self.extra_args = [["-onion=127.0.0.1:1"]]

    def payment(self):
        node = self.nodes[0]
        coin = self.coins.pop()
        raw = node.createrawtransaction([{"txid": coin["txid"], "vout": coin["vout"]}],
                                        {self.address: coin["amount"] - Decimal("0.01")})
        signed = node.signrawtransaction(raw)
        assert signed["complete"]
        return signed["hex"]

    def check_running(self, enabled):
        """The payment and the command must do what the log says."""
        node = self.nodes[0]
        peer = node.add_p2p_connection(P2PStoreTxInvs())
        raw = self.payment()
        txid = node.decoderawtransaction(raw)["txid"]
        if enabled:
            assert_raises_rpc_error(-9, "Nothing was sent: Need at least three Tor masternodes",
                                    node.sendrawtransaction, raw)
            assert txid not in node.getrawmempool()
            for args in [(self.bls_key,), (self.old_key, "127.0.0.1:%d" % p2p_port(0)), ("",), (1,)]:
                assert_raises_rpc_error(-1, "initmasternode cannot be used with -privatebroadcast",
                                        node.initmasternode, *args)
            assert_raises_rpc_error(-1, "This is not a masternode", node.getmasternodestatus)
            peer.sync_with_ping()
            assert_equal(peer.tx_invs_received[int(txid, 16)], 0)
        else:
            assert_equal(node.sendrawtransaction(raw), txid)
            assert txid in node.getrawmempool()
            wait_until(lambda: peer.tx_invs_received[int(txid, 16)] > 0, lock=mininode_lock)
            assert_raises_rpc_error(-8, "Masternode key cannot be empty", node.initmasternode, "")

    def write_settings(self, general, section):
        """The file of the framework ends inside the section of the network."""
        self.conf.write_bytes(general.encode() + self.original + section.encode())

    def check(self, enabled, args=(), general="", section=""):
        self.log.info("%s: command line %s, settings file %r, section %r" %
                      ("on" if enabled else "off", list(args), general, section))
        self.write_settings(general, section)
        offset = self.debug_log.stat().st_size
        self.start_node(0, self.extra_args[0] + list(args))
        self.check_running(enabled)
        assert_equal(self.nodes[0].getbestblockhash(), self.tip)
        self.stop_node(0)
        assert_equal(self.debug_log.read_bytes()[offset:].count(LINE), int(enabled))

    def refuse(self, value, args=(), general="", section=""):
        self.write_settings(general, section)
        offset = self.debug_log.stat().st_size
        self.nodes[0].assert_start_raises_init_error(self.extra_args[0] + list(args), (UNKNOWN + value).strip())
        assert_equal(self.debug_log.read_bytes()[offset:].count(LINE), 0)

    def run_test(self):
        node = self.nodes[0]
        self.address = node.getnewaddress()
        self.coins = [c for c in node.listunspent() if c["amount"] > 1]
        assert len(self.coins) >= 20
        self.bls_key = node.generateblskeypair()["secret"]
        self.old_key = node.createmasternodekey()
        self.tip = node.getbestblockhash()
        self.conf = Path(node.datadir, "pivx.conf")
        self.debug_log = Path(node.datadir, "regtest", "debug.log")
        self.original = self.conf.read_bytes()
        self.stop_node(0)

        self.log.info("Values that look like a yes, a no or a number, and values that attack the message")
        for value in ("True", "false", "off", "1x", "+1", "0x1", "00", "1.0", "11", "1 ", " 1", " ",
                      "=1", "-0", "99999999999999999999", "%s%n%d", "1" * 5000):
            self.refuse(value, ["-privatebroadcast=" + value])

        self.log.info("Values in the settings file, where the section of the network goes before the general part")
        self.refuse("yes", general="privatebroadcast=yes\n")
        self.refuse("yes", general="privatebroadcast=1\n", section="privatebroadcast=yes\n")
        self.refuse("on", section="noprivatebroadcast=1\nprivatebroadcast=on\n")
        self.refuse("true", ["-noprivatebroadcast", "-privatebroadcast=true"], general="privatebroadcast=1\n")
        self.check(True, general="privatebroadcast = 1 # only through Tor\r\n")
        self.check(True, general="privatebroadcast=\n")
        self.check(True, general="privatebroadcast=true\n", section="privatebroadcast=1\n")
        self.check(False, general="privatebroadcast=1\n", section="noprivatebroadcast=1\n")
        # The section of another network does not count here.
        self.check(False, section="[test]\nprivatebroadcast=true\n")

        self.log.info("The command line and the settings file together, and the switch with a no")
        self.check(True, ["-privatebroadcast"], general="privatebroadcast=0\n")
        self.check(False, ["-noprivatebroadcast"], general="privatebroadcast=true\n")
        self.check(False, ["-privatebroadcast=1", "-noprivatebroadcast"])
        self.check(True, ["-noprivatebroadcast=0"])
        self.check(False, ["-privatebroadcast=1", "-privatebroadcast=0"])

        self.log.info("A node that was private can become a masternode after a start without the switch")
        self.write_settings("", "")
        self.start_node(0, self.extra_args[0])
        assert_equal(node.initmasternode(self.old_key, "127.0.0.1:%d" % p2p_port(0)), "success")
        self.stop_node(0)
        # It is one only until it stops, so the switch may be on again at the next start.
        self.check(True, ["-privatebroadcast"])


if __name__ == "__main__":
    PrivateBroadcastSwitchReviewTest().main()
