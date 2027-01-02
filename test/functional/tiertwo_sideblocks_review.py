#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""A ChainLock refuses exactly the rivals of the locked chain.

One node is alone. It knows the locked chain only as a side branch, next to
several branches of its own, at two heights. It is restarted, so its list of
side blocks is made new from the stored block index. Then it gets one real
ChainLock. Its log must name each rival once and no other block. After the node
has read all its blocks anew with -reindex, a second lock must refuse one new
branch in the same way.
"""

import os
import re

from test_framework.messages import CInv, msg_generic, msg_getdata, ser_uint256
from test_framework.mininode import MESSAGEMAP, P2PInterface, mininode_lock
from test_framework.test_framework import PivxDMNTestFramework
from test_framework.util import assert_equal, wait_until

MSG_CLSIG = 23
LLMQS_PROTO_VERSION = 70928


class msg_clsig:
    __slots__ = ("height", "block_hash", "sig")
    command = b"clsig"

    def deserialize(self, f):
        self.height = int.from_bytes(f.read(4), "little", signed=True)
        self.block_hash = f.read(32)[::-1].hex()
        self.sig = f.read()

    def __repr__(self):
        return "msg_clsig(height=%d block=%s)" % (self.height, self.block_hash)


class LockPeer(P2PInterface):
    def __init__(self):
        super().__init__()
        self.locks = {}

    def peer_connect(self, *args, **kwargs):
        create_conn = super().peer_connect(*args, **kwargs)
        self.on_connection_send_msg.nVersion = LLMQS_PROTO_VERSION
        return create_conn

    def on_inv(self, message):
        want = [i for i in message.inv if i.type == MSG_CLSIG]
        if want:
            self.send_message(msg_getdata(want))

    def on_clsig(self, message):
        self.locks[message.block_hash] = message


class SideBlocksReviewTest(PivxDMNTestFramework):

    def set_test_params(self):
        self.set_base_test_params()
        self.extra_args = [["-nuparams=v5_shield:1", "-nuparams=PIVX_v5.5:130", "-nuparams=v6_evo:130", "-debug=llmq"]] * self.num_nodes
        self.extra_args[0] = self.extra_args[0] + ["-checkblockindex=1", "-sporkkey=932HEevBSujW2ud7RfB1YF91AFygbBRQj3de3LyaCRqNzKKgWXi"]

    def log_size(self):
        return os.path.getsize(self.log_path)

    def refused_since(self, start):
        with open(self.log_path, encoding="utf-8", errors="replace") as log:
            log.seek(start)
            return re.findall(r"EnforceBestChainLock -- CLSIG .* invalidates block ([0-9a-f]{64})", log.read())

    def give_block(self, node, source, block_hash):
        node.submitblock(source.getblock(block_hash, 0))
        assert_equal(node.getblockheader(block_hash)["hash"], block_hash)

    def give_lock(self, node, lock, rivals):
        """Send one real lock, and compare the refused blocks with the rivals."""
        start = self.log_size()
        peer = node.add_p2p_connection(LockPeer())
        data = lock.height.to_bytes(4, "little", signed=True) + ser_uint256(int(lock.block_hash, 16)) + lock.sig
        peer.send_and_ping(msg_generic(b"clsig", data))
        assert_equal(node.getbestchainlock()["blockhash"], lock.block_hash)
        wait_until(lambda: node.getbestblockhash() == lock.block_hash, timeout=30)
        refused = self.refused_since(start)
        assert_equal(sorted(refused), sorted(rivals))
        node.disconnect_p2ps()

    def run_test(self):
        MESSAGEMAP[b"clsig"] = msg_clsig
        for number in range(MSG_CLSIG + 1):
            CInv.typemap.setdefault(number, "TYPE_%d" % number)

        alone = self.nodes[self.minerPos]
        source = self.nodes[self.controllerPos]
        self.log_path = os.path.join(alone.datadir, "regtest", "debug.log")
        self.setup_test()
        self.mine_quorum()
        # A quorum signs when it is at least 8 blocks deep.
        alone.generate(10)
        self.sync_all()
        parent = source.getbestblockhash()

        # The others lock four blocks that the lonely node does not see.
        alone.setnetworkactive(False)
        wait_until(lambda: alone.getconnectioncount() == 0)
        others = [n for n in self.nodes if n is not alone]
        spy = source.add_p2p_connection(LockPeer())
        locked = []
        for _ in range(4):
            block = source.generate(1)[0]
            wait_until(lambda: all(n.getbestblockhash() == block and n.getblock(block)["chainlock"] for n in others), timeout=60)
            wait_until(lambda: block in spy.locks, timeout=30, lock=mininode_lock)
            locked.append(block)
        locks = [spy.locks[block] for block in locked]

        self.log.info("Three branches beside the locked chain, and one that leaves it later")
        assert_equal(alone.getbestblockhash(), parent)
        branches = []
        for length in (5, 2, 1):
            branches.append(alone.generate(length))
            alone.invalidateblock(branches[-1][0])
            assert_equal(alone.getbestblockhash(), parent)
        self.give_block(alone, source, locked[0])
        assert_equal(alone.getbestblockhash(), locked[0])
        late = alone.generate(2)
        self.give_block(alone, source, locked[1])
        for branch in reversed(branches):
            alone.reconsiderblock(branch[0])
        own_tip = branches[0][-1]
        assert_equal(alone.getbestblockhash(), own_tip)
        rivals = [branch[0] for branch in branches] + [late[0]]
        assert_equal(len(set(rivals + locked)), 8)

        self.log.info("A restarted node refuses the four rivals of the lock, each one once")
        self.restart_node(alone.index, extra_args=self.extra_args[0])
        assert_equal(alone.getconnectioncount(), 0)
        assert_equal(alone.getbestblockhash(), own_tip)
        self.give_lock(alone, locks[1], rivals)

        self.log.info("The same after all blocks were read anew")
        # One block longer than the first branch: a reindex forgets what was refused.
        own = alone.generate(4)
        for block in locked[2:]:
            self.give_block(alone, source, block)
        assert_equal(alone.getbestblockhash(), own[-1])
        self.restart_node(alone.index, extra_args=self.extra_args[0] + ["-reindex"])
        wait_until(lambda: alone.getbestblockhash() == own[-1], timeout=60)
        self.give_lock(alone, locks[3], [own[0]])

        self.log.info("Another restart keeps the locked chain, and the node follows the others")
        self.restart_node(alone.index, extra_args=self.extra_args[0])
        assert_equal(alone.getbestblockhash(), locked[3])
        self.connect_nodes(alone.index, source.index)
        block = source.generate(1)[0]
        wait_until(lambda: all(n.getbestblockhash() == block and n.getblock(block)["chainlock"] for n in self.nodes), timeout=60)


if __name__ == '__main__':
    SideBlocksReviewTest().main()
