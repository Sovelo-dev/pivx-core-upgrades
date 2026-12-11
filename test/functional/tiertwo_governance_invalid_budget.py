#!/usr/bin/env python3
# Copyright (c) 2021 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php.

from test_framework.address import wif_to_privkey
from test_framework.key import (
    ECKey,
    SECP256K1,
    SECP256K1_G,
    SECP256K1_ORDER,
    SECP256K1_ORDER_HALF,
    modinv,
)
from test_framework.test_framework import PivxTestFramework
from test_framework.util import (
    assert_equal,
    p2p_port,
)

import base64
import os
import random
import time


def sign_compact(key, msg_hash):
    """Recoverable signature of a 32-byte hash, in the 65-byte format of CKey::SignCompact"""
    z = int.from_bytes(msg_hash, 'big')
    k = random.randrange(1, SECP256K1_ORDER)
    R = SECP256K1.affine(SECP256K1.mul([(SECP256K1_G, k)]))
    r = R[0] % SECP256K1_ORDER
    s = (modinv(k, SECP256K1_ORDER) * (z + key.secret * r)) % SECP256K1_ORDER
    recid = (R[1] & 1) | (2 if R[0] >= SECP256K1_ORDER else 0)
    if s > SECP256K1_ORDER_HALF:
        s = SECP256K1_ORDER - s
        recid ^= 1
    header = 27 + recid + (4 if key.is_compressed else 0)
    return bytes([header]) + r.to_bytes(32, 'big') + s.to_bytes(32, 'big')


class GovernanceInvalidBudgetTest(PivxTestFramework):

    def set_test_params(self):
        self.setup_clean_chain = True
        # 3 nodes:
        # - 1 miner/mncontroller
        # - 2 remote mns
        self.num_nodes = 3
        self.extra_args = [["-sporkkey=932HEevBSujW2ud7RfB1YF91AFygbBRQj3de3LyaCRqNzKKgWXi"],
                           [],
                           [],
                           ]
        self.enable_mocktime()

        self.minerAPos = 0
        self.remoteOnePos = 1
        self.remoteTwoPos = 2

        self.masternodeOneAlias = "mnOne"
        self.masternodeTwoAlias = "mntwo"

        self.mnOnePrivkey = "9247iC59poZmqBYt9iDh9wDam6v9S1rW5XekjLGyPnDhrDkP4AK"
        self.mnTwoPrivkey = "92Hkebp3RHdDidGZ7ARgS4orxJAGyFUPDXNqtsYsiwho1HGVRbF"

    def run_test(self):
        self.minerA = self.nodes[self.minerAPos]     # also controller of mn1 and mn2
        self.mn1 = self.nodes[self.remoteOnePos]
        self.mn2 = self.nodes[self.remoteTwoPos]
        self.setupContext()

        # Create a valid proposal and vote on it
        next_superblock = self.minerA.getnextsuperblock()
        payee = self.minerA.getnewaddress()
        self.log.info("Creating a proposal to be paid at block %d" % next_superblock)
        proposalFeeTxId = self.minerA.preparebudget("test1", "https://test1.org", 2,
                                               next_superblock, payee, 300)
        self.stake_and_ping(self.minerAPos, 3, [self.mn1, self.mn2])
        proposalHash = self.minerA.submitbudget("test1", "https://test1.org", 2,
                                           next_superblock, payee, 300, proposalFeeTxId)
        time.sleep(1)
        self.stake_and_ping(self.minerAPos, 7, [self.mn1, self.mn2])
        self.log.info("Vote for the proposal and check projection...")
        self.minerA.mnbudgetvote("alias", proposalHash, "yes", self.masternodeOneAlias)
        self.minerA.mnbudgetvote("alias", proposalHash, "yes", self.masternodeTwoAlias)
        self.check_duplicate_vote("test1", proposalHash)
        time.sleep(1)
        self.stake_and_ping(self.minerAPos, 1, [self.mn1, self.mn2])
        projection = self.mn1.getbudgetprojection()[0]
        assert_equal(projection["Name"], "test1")
        assert_equal(projection["Hash"], proposalHash)
        assert_equal(projection["Yeas"], 2)

        # Try to create an invalid finalized budget, paying to an nonexistent proposal
        self.log.info("Creating invalid budget finalization...")
        self.stake_and_ping(self.minerAPos, 5, [self.mn1, self.mn2])

        budgetname = "invalid finalization"
        blockstart = self.minerA.getnextsuperblock()
        proposals = []
        badPropId = "aa0061d705de36385c37701e7632408bd9d2876626b1299a17f7dc818c0ad285"
        badPropPayee = "8c988f1a4a4de2161e0f50aac7f17e7f9555caa4"
        badPropAmount = 500
        proposals.append({"proposalid": badPropId, "payee": badPropPayee, "amount": badPropAmount})
        res = self.minerA.createrawmnfinalbudget(budgetname, blockstart, proposals)
        assert res["result"] == "tx_fee_sent"
        feeBudgetId = res["id"]
        time.sleep(1)
        self.stake_and_ping(self.minerAPos, 4, [self.mn1, self.mn2])
        res = self.minerA.createrawmnfinalbudget(budgetname, blockstart, proposals, feeBudgetId)
        assert res["result"] == "error"  # not accepted

        self.log.info("Good, invalid budget not accepted.")

    def check_duplicate_vote(self, proposalName, proposalHash):
        # The mocktime has not moved since the vote, so voting again makes the same vote (same hash)
        self.log.info("Vote again with the same masternode: rejected as a duplicate...")
        mnId = "%s-%d" % (self.mnOneCollateral.hash, self.mnOneCollateral.n)
        vote = [v for v in self.minerA.getbudgetvotes(proposalName) if v["mnId"] == mnId][0]
        dup_error = "duplicate-mvote, vote %s already received" % vote["nHash"]
        res = self.minerA.mnbudgetvote("alias", proposalHash, "yes", self.masternodeOneAlias)
        assert_equal(res["overall"], "Voted successfully 0 time(s) and failed 1 time(s).")
        assert_equal(res["detail"][0]["error"], dup_error)

        # Send the same vote, signed outside the node, through mnbudgetrawvote
        self.log.info("Relay the same vote with mnbudgetrawvote: rejected as a duplicate...")
        privkey, compressed = wif_to_privkey(self.mnOnePrivkey)
        key = ECKey()
        key.set(bytes.fromhex(privkey), compressed)
        sig = sign_compact(key, bytes.fromhex(vote["nHash"])[::-1])
        res = self.minerA.mnbudgetrawvote(self.mnOneCollateral.hash, self.mnOneCollateral.n, proposalHash,
                                          "yes", vote["nTime"], base64.b64encode(sig).decode())
        assert_equal(res, "Error voting : duplicate-mvote. vote %s already received" % vote["nHash"])

    def send_3_pings(self, mn_list):
        self.advance_mocktime(30)
        self.send_pings(mn_list)
        self.stake_and_ping(self.minerAPos, 1, mn_list)
        self.advance_mocktime(30)
        self.send_pings(mn_list)
        time.sleep(2)

    def setupContext(self):
        # First mine 250 PoW blocks (250 with minerA)
        self.log.info("Generating 259 blocks...")
        for _ in range(250):
            self.mocktime = self.generate_pow(self.minerAPos, self.mocktime)
        self.sync_blocks()
        # Then stake 9 blocks with minerA
        self.stake_and_ping(self.minerAPos, 9, [])
        for n in self.nodes:
            assert_equal(n.getblockcount(), 259)

        # Setup Masternodes
        self.log.info("Masternodes setup...")
        ownerdir = os.path.join(self.options.tmpdir, "node%d" % self.minerAPos, "regtest")
        self.mnOneCollateral = self.setupMasternode(self.minerA, self.minerA, self.masternodeOneAlias,
                                                    ownerdir, self.remoteOnePos, self.mnOnePrivkey)
        self.mnTwoCollateral = self.setupMasternode(self.minerA, self.minerA, self.masternodeTwoAlias,
                                                    ownerdir, self.remoteTwoPos, self.mnTwoPrivkey)

        # Activate masternodes
        self.log.info("Masternodes activation...")
        self.stake_and_ping(self.minerAPos, 1, [])
        time.sleep(3)
        self.advance_mocktime(10)
        remoteOnePort = p2p_port(self.remoteOnePos)
        remoteTwoPort = p2p_port(self.remoteTwoPos)
        self.mn1.initmasternode(self.mnOnePrivkey, "127.0.0.1:"+str(remoteOnePort))
        self.mn2.initmasternode(self.mnTwoPrivkey, "127.0.0.1:"+str(remoteTwoPort))
        self.stake_and_ping(self.minerAPos, 1, [])
        self.wait_until_mnsync_finished()
        self.controller_start_masternode(self.minerA, self.masternodeOneAlias)
        self.controller_start_masternode(self.minerA, self.masternodeTwoAlias)
        self.wait_until_mn_preenabled(self.mnOneCollateral.hash, 40)
        self.wait_until_mn_preenabled(self.mnOneCollateral.hash, 40)
        self.send_3_pings([self.mn1, self.mn2])
        self.wait_until_mn_enabled(self.mnOneCollateral.hash, 120, [self.mn1, self.mn2])
        self.wait_until_mn_enabled(self.mnOneCollateral.hash, 120, [self.mn1, self.mn2])

        # activate sporks
        self.log.info("Masternodes enabled. Activating sporks.")
        self.activate_spork(self.minerAPos, "SPORK_8_MASTERNODE_PAYMENT_ENFORCEMENT")
        self.activate_spork(self.minerAPos, "SPORK_9_MASTERNODE_BUDGET_ENFORCEMENT")
        self.activate_spork(self.minerAPos, "SPORK_13_ENABLE_SUPERBLOCKS")


if __name__ == '__main__':
    GovernanceInvalidBudgetTest().main()
