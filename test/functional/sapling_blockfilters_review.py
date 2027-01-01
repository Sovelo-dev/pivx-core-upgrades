#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php .
"""Block filters with every form of a spent coin, damaged files and real changes of the chain.

The scripts of the spent coins come from a walk over all blocks, not from a transaction index.
"""

from concurrent.futures import ThreadPoolExecutor
from decimal import Decimal
from pathlib import Path

from test_framework.authproxy import JSONRPCException
from test_framework.blockfilter import basic_filter, matches
from test_framework.messages import COIN, CTransaction, CTxOut, FromHex
from test_framework.script import CScript, OP_CHECKSIG, OP_RETURN
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, get_rpc_proxy, wait_until

MAGIC = bytes.fromhex("a1cf7eac")
# On the main network coins of an exchange address can be spent since PIVX_v5.6.
START = ['-nuparams=v5_shield:110', '-nuparams=PIVX_v5.6:115']


class BlockFiltersReviewTest(PivxTestFramework):

    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.extra_args = [START, START + ['-disablewallet', '-txindex=0']]

    def walk(self):
        """Make all filters of the active chain from the blocks alone."""
        node = self.nodes[1]
        coins, blocks, self.spent = {}, [], []
        for height in range(node.getblockcount() + 1):
            block = node.getblock(node.getblockhash(height), 2)
            outputs, spent = set(), set()
            for tx in block["tx"]:
                for out in tx["vout"]:
                    script = bytes.fromhex(out["scriptPubKey"]["hex"])
                    outputs.add(script)
                    coins[(tx["txid"], out["n"])] = script
                for vin in tx["vin"]:
                    if height and "txid" in vin:
                        spent.add(coins[(vin["txid"], vin["vout"])])
            self.spent.append(spent)
            blocks.append({"height": height, "hash": block["hash"],
                           "filter": basic_filter(block["hash"], outputs, spent)})
        return blocks

    def scan(self):
        """Go on after the last block as a wallet does."""
        node = self.nodes[1]
        blocks = self.walk()
        assert_equal(node.getblockfilters(0, 1000), {"filters": blocks})
        got = []
        while len(got) < len(blocks):
            answer = node.getblockfilters(start_height=len(got), count=9)
            assert_equal(answer.get("previousblockhash"), got[-1]["hash"] if got else None)
            got += answer["filters"]
        assert_equal(got, blocks)
        return blocks

    def give(self, hashes):
        for block_hash in hashes:
            self.nodes[1].submitblock(self.nodes[0].getblock(block_hash, False))
        assert_equal(self.nodes[1].getbestblockhash(), hashes[-1])

    def send(self, inputs, outputs):
        """Pay raw scripts out of the given coins."""
        node = self.nodes[0]
        tx = FromHex(CTransaction(), node.createrawtransaction(inputs, {}))
        tx.vout = [CTxOut(int(amount * COIN), CScript(script)) for amount, script in outputs]
        signed = node.signrawtransaction(tx.serialize().hex())
        assert signed["complete"], signed
        return node.sendrawtransaction(signed["hex"], True)

    def script(self, address):
        return bytes.fromhex(self.nodes[0].validateaddress(address)["scriptPubKey"])

    def every_form(self):
        """Pay six forms of a script, then spend them all where no output names them again."""
        maker = self.nodes[0]
        plain, exchange, owner = maker.getnewaddress(), maker.getnewexchangeaddress(), maker.getnewaddress()
        key = bytes.fromhex(maker.validateaddress(maker.getnewaddress())["pubkey"])
        multi = maker.addmultisigaddress(1, [maker.getnewaddress(), maker.getnewaddress()])
        cold = maker.delegatestake(maker.getnewstakingaddress(), Decimal('5'), owner)["txid"]
        paid = [maker.sendtoaddress(address, Decimal('5')) for address in (plain, exchange, multi)] + [cold]
        blocks = maker.generate(1)

        coins, scripts = [], []
        for txid in paid:
            out = [o for o in maker.getrawtransaction(txid, True, blocks[0])["vout"] if o["value"] == 5]
            assert_equal(len(out), 1)
            coins.append({"txid": txid, "vout": out[0]["n"]})
            scripts.append(bytes.fromhex(out[0]["scriptPubKey"]["hex"]))
        assert_equal(sorted(len(s) for s in scripts), [23, 25, 26, 51])

        # A public key and a second plain coin are made and spent inside one block.
        inside = self.script(maker.getnewaddress())
        public = bytes(CScript([key, OP_CHECKSIG]))
        middle = self.send(coins, [(Decimal('10'), public), (Decimal('9.9'), inside)])
        # Nothing but data goes out: only the spent coins can put a script of this payment into the filter.
        self.send([{"txid": middle, "vout": n} for n in (0, 1)],
                  [(Decimal('0'), bytes(CScript([OP_RETURN, b'end'])))])
        blocks += maker.generate(1)
        return blocks, scripts, [public, inside]

    def records(self, path):
        """The place of the undo data of each block above 0, in the order of their connection."""
        raw, pos, found = path.read_bytes(), 0, []
        while raw[pos:pos + 4] == MAGIC:
            size = int.from_bytes(raw[pos + 4:pos + 8], "little")
            found.append((pos + 8, size))
            pos += 8 + size + 32
        return found

    def check_damage(self, blocks):
        node = self.nodes[1]
        folder = Path(node.datadir) / "regtest" / "blocks"
        undo, data = folder / "rev00000.dat", folder / "blk00000.dat"
        tip = len(blocks) - 1
        places = self.records(undo)
        assert_equal(len(places), tip)

        def refused(bad, kind):
            for start, count in ((bad, 1), (bad - 1, 2), (bad - 3, 1000), (0, 1000)):
                assert_raises_rpc_error(-32603, "Can't read %s from disk" % kind,
                                        node.getblockfilters, start, count)
            assert_equal(node.getblockfilters(0, bad)["filters"], blocks[:bad])
            assert_equal(node.getblockfilters(bad + 1, 1000)["filters"], blocks[bad + 1:])

        def flip(path, pos):
            with open(path, "r+b") as file:
                file.seek(pos)
                old = file.read(1)
                file.seek(pos)
                file.write(bytes([old[0] ^ 1]))

        # One changed bit in the undo data, in their check sum and in the last payment of a block.
        bad = 40
        pos, size = places[bad - 1]
        for place in (pos + size - 1, pos + size, pos + size + 31):
            flip(undo, place)
            refused(bad, "undo data")
            flip(undo, place)
        raw = bytes.fromhex(node.getblock(blocks[bad]["hash"], False))
        place = data.read_bytes().index(raw) + len(raw) - 1
        flip(data, place)
        refused(bad, "block")
        # The same after a new start: an old block is not looked at then.
        self.restart_node(1, self.extra_args[1] + ['-checkblocks=5'])
        refused(bad, "block")
        flip(data, place)

        # A file that ends in the middle of a record.
        whole = undo.read_bytes()
        bad = tip - 1
        with open(undo, "r+b") as file:
            file.truncate(places[bad - 1][0] + 1)
        assert_equal(node.getblockfilters(0, bad)["filters"], blocks[:bad])
        for height in (bad, tip):
            assert_raises_rpc_error(-32603, "Can't read undo data from disk", node.getblockfilters, height)
        with open(undo, "r+b") as file:
            file.write(whole)
        assert_equal(node.getblockfilters(0, 1000)["filters"], blocks)

    def check_moving_chain(self, first, second, low, high):
        """Ask while the node really disconnects and connects blocks."""
        node = self.nodes[1]
        done = False
        seen = set()

        def ask(number):
            proxy = get_rpc_proxy(node.url, 1, timeout=120, coveragedir=node.coverage_dir)
            answers = []
            while not done:
                try:
                    answers.append(proxy.getblockfilters(1, 1000)["filters"])
                except JSONRPCException as error:
                    assert_equal((error.error["code"], error.error["message"]), (-1, "The chain changed, try again"))
            return answers

        with ThreadPoolExecutor(3) as pool:
            jobs = [pool.submit(ask, i) for i in range(3)]
            try:
                for _ in range(15):
                    node.invalidateblock(low)
                    assert_equal(node.getbestblockhash(), high)
                    node.reconsiderblock(low)
            finally:
                done = True
            for job in jobs:
                for answer in job.result():
                    assert answer in (first[1:len(answer) + 1], second[1:len(answer) + 1])
                    seen.add(answer[-1]["hash"])
        self.log.info("Answers ended at %d different blocks", len(seen))
        assert seen

    def run_test(self):
        maker, asked = self.nodes
        maker.generate(125)
        self.sync_blocks()
        self.disconnect_nodes(1, 0)

        self.log.info("Every form of a spent coin")
        old, scripts, inside = self.every_form()
        self.give(old)
        blocks = self.scan()
        assert_equal(self.spent[-1], set(scripts + inside))
        last = blocks[-1]
        for script in scripts + inside:
            assert matches(last["hash"], last["filter"], script)
        for script in scripts:
            assert matches(blocks[-2]["hash"], blocks[-2]["filter"], script)

        self.log.info("Payments into the pool, inside and out of it")
        shield = maker.getnewshieldaddress()
        maker.shieldsendmany("from_transparent", [{"address": shield, "amount": Decimal('30')}], 1, 0.1)
        old += maker.generate(1)
        maker.shieldsendmany(shield, [{"address": maker.getnewshieldaddress(), "amount": Decimal('3')}], 1, 0.1)
        old += maker.generate(1)
        out = maker.getnewaddress()
        maker.shieldsendmany("from_shield", [{"address": out, "amount": Decimal('4')}], 1, 0.1)
        old += maker.generate(1)
        self.give(old[2:])
        first = self.scan()
        assert self.spent[-3] and not self.spent[-2]
        assert matches(first[-1]["hash"], first[-1]["filter"], self.script(out))

        self.log.info("Another branch, asked while the chain moves")
        maker.invalidateblock(old[1])
        maker.setmocktime(maker.getblockheader(old[0])["time"] + 120)
        new = maker.generate(6)
        maker.setmocktime(0)
        assert not set(old) & set(new)
        self.give(new)
        second = self.scan()
        assert_equal(second[:-6], first[:-4])
        self.check_moving_chain(first, second, new[0], old[-1])
        assert_equal(self.scan(), second)
        asked.invalidateblock(new[0])
        assert_equal(self.scan(), first)
        asked.reconsiderblock(new[0])

        self.log.info("All blocks again from the disk, then damaged files")
        self.restart_node(1, self.extra_args[1] + ['-reindex'])
        wait_until(lambda: asked.getbestblockhash() == new[-1], timeout=120)
        assert_equal(self.scan(), second)
        # After the reindex the undo file also holds the first branch. A fresh copy has one record for each block.
        self.stop_node(1)
        folder = Path(asked.datadir) / "regtest"
        folder.rename(folder.with_name("regtest_before"))
        self.start_node(1, self.extra_args[1])
        self.connect_nodes(1, 0)
        self.sync_blocks()
        self.disconnect_nodes(1, 0)
        self.check_damage(self.scan())


if __name__ == '__main__':
    BlockFiltersReviewTest().main()
