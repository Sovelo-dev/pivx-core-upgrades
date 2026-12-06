#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Verify independent rotation and restoration for wallets with colliding display names."""
import shutil
from pathlib import Path
from urllib.parse import quote

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal


class BackupRotationTest(PivxTestFramework):
    def set_test_params(self):
        self.setup_clean_chain = True
        self.num_nodes = 1
        self.names = ["Rainy Day", "RainyDay"]
        self.extra_args = [["-wallet=" + n for n in self.names] +
                           ["-createwalletbackups=1", "-mocktime=1600000000"]]

    def run_test(self):
        node = self.nodes[0]
        chain = Path(node.datadir) / "regtest"
        backups = chain / "backups"
        originals = set()
        for name in self.names:
            wallet = node.get_wallet_rpc(quote(name))
            originals.add(wallet.getnewaddress("backup marker"))
        assert_equal(len(list(backups.iterdir())), 2)

        legacy = backups / "RainyDay.20200101T0000Z"
        legacy.write_bytes(b"old backup with ambiguous ownership")
        # Keep wall time fixed. A same-minute restart must capture the new labels.
        self.restart_node(0)
        self.stop_node(0)
        assert_equal(legacy.read_bytes(), b"old backup with ambiguous ownership")
        current = [p for p in backups.iterdir() if p != legacy]
        assert_equal(len(current), 2)

        restored = ["restored-0", "restored-1"]
        for name, backup in zip(restored, current):
            shutil.copyfile(backup, chain / "wallets" / name)
        self.start_node(0, ["-wallet=" + n for n in restored])
        addresses = set()
        for name in restored:
            [address] = node.get_wallet_rpc(name).getaddressesbylabel("backup marker")
            addresses.add(address)
        assert_equal(addresses, originals)


if __name__ == "__main__":
    BackupRotationTest().main()
