#!/usr/bin/env python3
# Copyright (c) 2015-2018 The Dash Core developers
# Copyright (c) 2023 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.

from test_framework.test_framework import PivxDMNTestFramework
from test_framework.util import assert_equal, wait_until
from test_framework.messages import hash256, ser_string
from statistics import median
import time

'''
Check quorum based Chainlocks
'''


class ChainLocksTest(PivxDMNTestFramework):

    def set_test_params(self):
        self.set_base_test_params()
        self.extra_args = [["-nuparams=v5_shield:1", "-nuparams=PIVX_v5.5:130", "-nuparams=v6_evo:130", "-debug=llmq", "-debug=dkg", "-debug=net"]] * self.num_nodes
        self.extra_args[0].append("-sporkkey=932HEevBSujW2ud7RfB1YF91AFygbBRQj3de3LyaCRqNzKKgWXi")

    def run_test(self):
        miner = self.nodes[self.minerPos]

        # initialize and start masternodes
        self.setup_test()
        assert_equal(len(self.mns), 6)

        # Mine a LLMQ final commitment regularly with 3 signers
        self.log.info("DKG Session Started")
        (qfc, badmembers) = self.mine_quorum()
        assert_equal(171, miner.getblockcount())
        self.check_final_commitment(qfc, valid=[1, 1, 1], signers=[1, 1, 1])
        self.fixed_quorum = miner.getblockhash(160)
        # Keep this fully populated quorum for all partition heights.
        # Omit future DKG commitments, without changing ChainLock signing.
        for member in self.mns:
            self.nodes[member.idx].quorumdkgsimerror("commit-omit", 1)

        # in order to avoid sync issues signing sessions quorum selection looks for quorums mined at most at chaintip - 8 blocks.
        # let's round it and mine 10 blocks
        miner.generate(10)
        self.sync_all()

        # mine single block, wait for chainlock
        self.nodes[0].generate(1)
        self.wait_for_chainlock_tip_all_nodes()
        self.log.info("Chainlock successfully generated")
        # mine many blocks, wait for chainlock
        self.nodes[0].generate(20)
        self.wait_for_chainlock_tip_all_nodes()
        self.log.info("Chainlocks successfully generated again!")
        # assert that all blocks up until the tip are chainlocked
        for h in range(1, self.nodes[0].getblockcount()):
            block = self.nodes[0].getblock(self.nodes[0].getblockhash(h))
            assert block['chainlock']

        # Isolate node, mine on another, and reconnect
        self.nodes[0].setnetworkactive(False)
        node0_tip = self.nodes[0].getbestblockhash()
        self.nodes[1].generate(5)
        self.wait_for_chainlock_tip(self.nodes[1])
        assert self.nodes[0].getbestblockhash() == node0_tip
        self.nodes[0].setnetworkactive(True)
        self.connect_nodes(0, 1)
        self.nodes[1].generate(1)
        self.wait_for_chainlock(self.nodes[0], self.nodes[1].getbestblockhash())

        # Isolate node, mine on both parts of the network, and reconnect
        self.nodes[0].setnetworkactive(False)
        self.nodes[0].generate(5)
        self.nodes[1].generate(1)
        good_tip = self.nodes[1].getbestblockhash()
        self.wait_for_chainlock_tip(self.nodes[1])
        assert not self.nodes[0].getblock(self.nodes[0].getbestblockhash())["chainlock"]
        self.nodes[0].setnetworkactive(True)
        self.connect_nodes(0, 1)
        self.nodes[1].generate(1)
        self.wait_for_chainlock(self.nodes[0], self.nodes[1].getbestblockhash())
        self.wait_for_same_tip()
        assert self.nodes[0].getblock(self.nodes[0].getbestblockhash())["previousblockhash"] == good_tip
        assert self.nodes[1].getblock(self.nodes[1].getbestblockhash())["previousblockhash"] == good_tip

        # Keep node connected and let it try to reorg the chain
        good_tip = self.nodes[0].getbestblockhash()
        # Restart it so that it forgets all the chainlocks from the past
        self.stop_node(0)
        self.start_node(0, extra_args=self.extra_args[0])
        self.connect_nodes(0, 1)
        self.nodes[0].invalidateblock(self.nodes[0].getbestblockhash())
        # Now try to reorg the chain
        self.nodes[0].generate(2)
        time.sleep(2)
        assert self.nodes[1].getbestblockhash() == good_tip
        self.nodes[0].generate(2)
        time.sleep(2)
        assert self.nodes[1].getbestblockhash() == good_tip

        # Now let the node which is on the wrong chain reorg back to the locked chain
        self.nodes[0].reconsiderblock(good_tip)
        assert self.nodes[0].getbestblockhash() != good_tip
        self.nodes[1].generate(1)
        self.wait_for_chainlock(self.nodes[0], self.nodes[1].getbestblockhash())
        self.wait_for_same_tip()
        assert self.nodes[0].getbestblockhash() == self.nodes[1].getbestblockhash()

        self.sync_blocks()
        self.require_final(self.nodes, miner.getbestblockhash())
        samples = []
        for _ in range(20):
            started = time.monotonic()
            block = miner.generate(1)[0]
            self.require_final(self.nodes, block)
            samples.append(time.monotonic() - started)
        self.log.info("20 ChainLocks across eight nodes, median %.3fs, worst %.3fs",
                      median(samples), max(samples))
        # Invalidate 20 locked blocks on one node and wait until the ChainLock restores them.
        node = self.nodes[self.controllerPos]
        locked_tip = node.getbestblockhash()
        node.invalidateblock(node.getblockhash(node.getblockcount() - 19))
        wait_until(lambda: node.getbestblockhash() == locked_tip, timeout=30)
        self.log.info("The ChainLock restored 20 invalidated blocks")
        for scenario in ("stalled", "majority", "split"):
            self.partition(miner, scenario)

    @staticmethod
    def require_final(nodes, target):
        def locked():
            return all(n.getbestblockhash() == target and n.getblock(target)["chainlock"] for n in nodes)
        wait_until(locked, timeout=30)

    def partition(self, miner, scenario):
        parent = miner.getbestblockhash()
        height = miner.getblockcount() + 1

        def signing_quorum(node, at_height):
            # The selection RPC uses the current tip. Recheck at each
            # actual signing height, including the competing block.
            assert_equal(node.listquorums()["llmq_test"], [self.fixed_quorum])
            request = hash256(ser_string(b"clsig") + at_height.to_bytes(4, "little"))[::-1].hex()
            assert_equal(node.quorumselectquorum(100, request)["quorumHash"], self.fixed_quorum)

        signing_quorum(miner, height)
        selected = self.fixed_quorum
        group = self.get_quorum_members(selected)
        assert_equal(len(group), 3)
        valid = {m["proTxHash"] for m in miner.getquoruminfo(100, selected)["members"] if m["valid"]}
        assert_equal(valid, {m.proTx for m in group})
        self.wait_for_mn_connections(group)
        # Even if a second quorum is selected at a later height, at most
        # one masternode anywhere is online during the two negative cases.
        live = 2 if scenario == "majority" else 1
        keep = {m.idx for m in group[:live]}
        offline = [self.nodes[m.idx] for m in self.mns if m.idx not in keep]
        online = [n for n in self.nodes if n not in offline]
        rival = self.nodes[group[-1].idx]
        assert_equal(len(offline), 6 - live)
        assert_equal(len(online), 2 + live)
        for n in offline:
            assert_equal(n.setnetworkactive(False), False)
        wait_until(lambda: all(not n.getpeerinfo() for n in offline), timeout=15)
        started = time.monotonic()
        other = None
        if scenario != "stalled":
            other = rival.generate(1)[0]
            assert_equal(rival.getblock(other)["previousblockhash"], parent)
            assert_equal(rival.getblockcount(), height)
            signing_quorum(rival, height)
        branch = []
        for _ in range(5 if scenario == "stalled" else 1):
            tip = miner.generate(1)[0]
            assert_equal(miner.getblockcount(), height + len(branch))
            signing_quorum(miner, miner.getblockcount())
            branch.append(tip)
            wait_until(lambda: all(n.getbestblockhash() == tip for n in online), timeout=15)
        assert_equal(miner.getblock(branch[0])["previousblockhash"], parent)
        assert_equal(branch[0] != other, True)
        if live == 2:
            self.require_final(online, tip)
            assert_equal(rival.getblock(other)["chainlock"], False)
        else:
            deadline = time.monotonic() + 15
            while True:
                # Five of all six possible signers must remain isolated on every poll.
                assert_equal(sum(self.nodes[m.idx] in online for m in self.mns), 1)
                for node in offline:
                    assert_equal(node.getpeerinfo(), [])
                    held = other if node is rival and other else parent
                    assert_equal(node.getbestblockhash(), held)
                    if held != parent:
                        assert_equal(node.getblock(held)["chainlock"], False)
                for node in online:
                    assert_equal(node.getbestblockhash(), tip)
                    for h in branch:
                        assert_equal(node.getblock(h)["chainlock"], False)
                if time.monotonic() >= deadline:
                    break
                time.sleep(0.5)

        recovery = time.monotonic()
        # Heal the split in stages. Otherwise the third signer could
        # legitimately see and lock the rival first.
        split = scenario == "split"
        returning = [n for n in offline if not split or n is not rival]
        if split:
            # The second signer returns first, alone. A signer sends its signature
            # share to each member only once, so its link to the first signer must
            # be up before it can see the contested block.
            assert_equal(self.nodes[group[1].idx].setnetworkactive(True), True)
            self.wait_for_mn_connections(group[:2])
        for n in returning:
            assert_equal(n.setnetworkactive(True), True)
        self.wait_for_mn_connections(group[:2] if split else group)
        for n in returning:
            self.connect_nodes(n.index, self.controllerPos)
        if split:
            wait_until(lambda: all(n.getbestblockhash() == tip for n in returning), timeout=30)
            assert_equal(rival.getpeerinfo(), [])
            # A rejoining peer can download a block without receiving a
            # previously broadcast lock. Wait for the original peers to
            # lock this height, then let everyone hear the new child's lock.
            self.require_final(online, tip)
            assert_equal(rival.getpeerinfo(), [])
            assert_equal(rival.setnetworkactive(True), True)
            self.connect_nodes(rival.index, self.controllerPos)
            self.wait_for_mn_connections(group)
        child = miner.generate(1)[0]
        signing_quorum(miner, miner.getblockcount())
        self.require_final(self.nodes, child)
        for node in self.nodes:
            for offset, h in enumerate(branch):
                assert_equal(node.getblockhash(height + offset), h)
                assert_equal(node.getblock(h)["chainlock"], True)
        if other:
            assert_equal(rival.getblock(other)["chainlock"], False)
        self.log.info("Finality %s finished in %.3fs, recovery %.3fs", scenario,
                      time.monotonic() - started, time.monotonic() - recovery)

    def wait_for_same_tip(self):
        # getblock shows a ChainLock before the node has switched to the locked chain.
        wait_until(lambda: self.nodes[0].getbestblockhash() == self.nodes[1].getbestblockhash(), timeout=30)

    def wait_for_chainlock_tip_all_nodes(self):
        for node in self.nodes:
            tip = node.getbestblockhash()
            self.wait_for_chainlock(node, tip)

    def wait_for_chainlock_tip(self, node):
        tip = node.getbestblockhash()
        self.wait_for_chainlock(node, tip)

    def wait_for_chainlock(self, node, block_hash):
        t = time.time()
        while time.time() - t < 15:
            try:
                block = node.getblock(block_hash)
                if block["chainlock"]:
                    return
            except:
                # block might not be on the node yet
                pass
            time.sleep(0.1)
        raise AssertionError("wait_for_chainlock timed out")


if __name__ == '__main__':
    ChainLocksTest().main()
