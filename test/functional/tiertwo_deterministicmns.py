#!/usr/bin/env python3
# Copyright (c) 2021-2022 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Test deterministic masternodes"""

from decimal import Decimal
from random import randrange, getrandbits
import time

from test_framework.authproxy import JSONRPCException
from test_framework.blocktools import create_block, create_coinbase
from test_framework.messages import CTxOut, COIN
from test_framework.test_framework import PivxTestFramework
from test_framework.util import (
    assert_greater_than,
    assert_equal,
    assert_raises_rpc_error,
    create_new_dmn,
    get_collateral_vout,
    hex_str_to_bytes,
    is_coin_locked_by,
    spend_mn_collateral,
)


class DIP3Test(PivxTestFramework):

    def set_test_params(self):
        # 1 miner, 1 controller, 6 remote mns
        self.num_nodes = 8
        self.minerPos = 0
        self.controllerPos = 1
        self.setup_clean_chain = True
        self.extra_args = [["-nuparams=v5_shield:1", "-nuparams=v6_evo:130"]] * self.num_nodes
        self.extra_args[0].append("-sporkkey=932HEevBSujW2ud7RfB1YF91AFygbBRQj3de3LyaCRqNzKKgWXi")

    def add_new_dmn(self, mns, strType, op_keys=None, from_out=None):
        mns.append(self.register_new_dmn(2 + len(mns),
                                         self.minerPos,
                                         self.controllerPos,
                                         strType,
                                         outpoint=from_out,
                                         op_blskeys=op_keys))

    def check_mn_list(self, mns):
        for i in range(self.num_nodes):
            self.check_mn_list_on_node(i, mns)
        self.log.info("Deterministic list contains %d masternodes for all peers." % len(mns))

    def check_mn_enabled_count(self, enabled, total):
        for node in self.nodes:
            node_count = node.getmasternodecount()
            assert_equal(node_count['enabled'], enabled)
            assert_equal(node_count['total'], total)

    def get_addr_balance(self, node, addr):
        rcv = node.listreceivedbyaddress(0, False, False, addr)
        return rcv[0]['amount'] if len(rcv) > 0 else 0

    def get_last_paid_mn(self):
        return next(x['proTxHash'] for x in self.nodes[0].listmasternodes()
                    if x['dmnstate']['lastPaidHeight'] == self.nodes[0].getblockcount())

    def create_block(self, mn_payee_script, prev_block):
        coinbase = create_coinbase(prev_block["height"] + 1)
        coinbase.vout[0].nValue -= 3 * COIN
        coinbase.vout.append(CTxOut(int(3 * COIN), hex_str_to_bytes(mn_payee_script)))
        coinbase.rehash()
        return create_block(int(prev_block["hash"], 16),
                            coinbase,
                            hashFinalSaplingRoot=int(prev_block["finalsaplingroot"], 16),
                            nVersion=10)

    def restart_controller(self):
        self.restart_node(self.controllerPos, extra_args=self.extra_args[self.controllerPos])
        self.connect_to_all(self.controllerPos)
        self.connect_nodes(self.controllerPos, self.minerPos)
        self.sync_all()

    def renew_connections(self, pos):
        names = [peer["subver"] for peer in self.nodes[pos].getpeerinfo()]
        for other in range(self.num_nodes):
            if any("testnode%d" % other in name for name in names):
                self.disconnect_nodes(pos, other)
                self.connect_nodes(pos, other)

    def wait_until_mnsync_completed(self):
        SYNC_FINISHED = [999] * self.num_nodes
        synced = [-1] * self.num_nodes
        timeout = time.time() + 120
        renew = time.time() + 40
        while synced != SYNC_FINISHED and time.time() < timeout:
            synced = [node.mnsync("status")["RequestedMasternodeAssets"]
                      for node in self.nodes]
            if synced != SYNC_FINISHED:
                if time.time() > renew:
                    # RegTest only: a peer that is not synced itself yet gives no answer, and the same
                    # question comes again after ten minutes. On a new connection the node asks at once.
                    for pos, phase in enumerate(synced):
                        if phase != 999:
                            self.renew_connections(pos)
                    renew = time.time() + 40
                time.sleep(5)
        if synced != SYNC_FINISHED:
            raise AssertionError("Unable to complete mnsync: %s" % str(synced))

    def run_test(self):
        self.disable_mocktime()

        # Additional connections to miner and owner
        for nodePos in [self.minerPos, self.controllerPos]:
            self.connect_to_all(nodePos)
        miner = self.nodes[self.minerPos]
        controller = self.nodes[self.controllerPos]

        dummy_add = controller.getnewaddress("dummy")

        # Enforce mn payments and reject legacy mns at block 131
        self.activate_spork(0, "SPORK_8_MASTERNODE_PAYMENT_ENFORCEMENT")
        assert_equal("success", self.set_spork(self.minerPos, "SPORK_21_LEGACY_MNS_MAX_HEIGHT", 130))
        time.sleep(1)
        assert_equal([130] * self.num_nodes, [self.get_spork(x, "SPORK_21_LEGACY_MNS_MAX_HEIGHT")
                                              for x in range(self.num_nodes)])
        mns = []

        # Mine 100 blocks
        self.log.info("Mining...")
        miner.generate(110)
        self.sync_blocks()
        self.assert_equal_for_all(110, "getblockcount")

        # Test rejection before enforcement
        self.log.info("Testing rejection of ProRegTx before DIP3 activation...")
        assert_raises_rpc_error(-1, "Evo upgrade is not active yet", self.add_new_dmn, mns, "internal")
        assert_raises_rpc_error(-1, "Evo upgrade is not active yet", self.add_new_dmn, mns, "fund")
        # Can create the raw proReg
        dmn = create_new_dmn(2, controller, dummy_add, None)
        tx, sig = self.protx_register_ext(miner, controller, dmn, None, False)
        # but cannot send it
        assert_raises_rpc_error(-1, "Evo upgrade is not active yet", miner.protx_register_submit, tx, sig)
        self.log.info("Done. Now mine blocks till enforcement...")

        # Check that no coin has been locked by the controller yet
        assert_equal(len(controller.listlockunspent()["transparent"]), 0)

        # DIP3 activates at block 130.
        miner.generate(130 - miner.getblockcount())
        self.sync_blocks()
        self.assert_equal_for_all(130, "getblockcount")

        # -- DIP3 enforced and SPORK_21 active here --
        self.wait_until_mnsync_completed()

        # enabled/total masternodes: 0/0
        self.check_mn_enabled_count(0, 0)

        # Create 3 DMNs and init the remote nodes
        self.log.info("Initializing masternodes...")
        self.add_new_dmn(mns, "internal")
        self.add_new_dmn(mns, "external")
        self.add_new_dmn(mns, "fund")
        for mn in mns:
            self.nodes[mn.idx].initmasternode(mn.operator_sk)
            time.sleep(1)
        miner.generate(1)
        self.sync_blocks()

        # enabled/total masternodes: 3/3
        self.check_mn_enabled_count(3, 3)

        # Init the other 3 remote nodes before creating the ProReg tx
        self.log.info("Initializing more masternodes...")
        op_keys = []
        for i in range(3):
            idx = 2 + len(mns) + i
            bls_keypair = controller.generateblskeypair()
            self.nodes[idx].initmasternode(bls_keypair["secret"])
            op_keys.append([bls_keypair["public"], bls_keypair["secret"]])
            time.sleep(1)

        # Now send the ProReg txes and check list
        self.add_new_dmn(mns, "internal", op_keys[0])
        self.add_new_dmn(mns, "external", op_keys[1])
        self.add_new_dmn(mns, "fund", op_keys[2])
        miner.generate(2)
        self.sync_blocks()
        time.sleep(1)
        self.log.info("Masternodes started.")

        # enabled/total masternodes: 6/6
        self.check_mn_enabled_count(6, 6)
        self.check_mn_list(mns)

        # Check status from remote nodes
        assert_equal([self.nodes[idx].getmasternodestatus()['status'] for idx in range(2, self.num_nodes)],
                     ["Ready"] * (self.num_nodes - 2))
        self.log.info("All masternodes ready.")

        # Restart the controller and check that the collaterals are still locked
        self.log.info("Restarting controller...")
        self.restart_controller()
        time.sleep(1)
        for mn in mns:
            if not is_coin_locked_by(controller, mn.collateral):
                raise Exception(
                    "Collateral %s of mn with idx=%d is not locked" % (mn.collateral, mn.idx)
                )
        self.log.info("Collaterals still locked.")

        # Test collateral spending
        dmn = mns.pop(randrange(len(mns)))  # pop one at random
        self.log.info("Spending collateral of mn with idx=%d..." % dmn.idx)
        spend_txid = spend_mn_collateral(controller, dmn)
        self.sync_mempools([miner, controller])
        miner.generate(1)
        self.sync_blocks()
        assert_greater_than(miner.getrawtransaction(spend_txid, True)["confirmations"], 0)

        # enabled/total masternodes: 5/5
        self.check_mn_enabled_count(5, 5)
        self.check_mn_list(mns)

        # Register dmn again, with the collateral of dmn2
        # dmn must be added again to the list, and dmn2 must be removed
        dmn2 = mns.pop(randrange(len(mns)))  # pop one at random
        dmn_keys = [dmn.operator_pk, dmn.operator_sk]
        dmn2_keys = [dmn2.operator_pk, dmn2.operator_sk]
        self.log.info("Reactivating node %d reusing the collateral of node %d..." % (dmn.idx, dmn2.idx))
        mns.append(self.register_new_dmn(dmn.idx, self.minerPos, self.controllerPos, "external",
                                         outpoint=dmn2.collateral, op_blskeys=dmn_keys))
        miner.generate(1)
        self.sync_blocks()

        # enabled/total masternodes: 5/5
        self.check_mn_enabled_count(5, 5)
        self.check_mn_list(mns)

        # Now try to register dmn2 again with an already-used IP
        self.log.info("Trying duplicate IP...")
        rand_idx = mns[randrange(len(mns))].idx
        assert_raises_rpc_error(-1, "bad-protx-dup-IP-address",
                                self.register_new_dmn, rand_idx, self.minerPos, self.controllerPos, "fund",
                                op_blskeys=dmn2_keys)

        # Now try with duplicate operator key
        self.log.info("Trying duplicate operator key...")
        dmn2b = create_new_dmn(dmn2.idx, controller, dummy_add, dmn_keys)
        assert_raises_rpc_error(-1, "bad-protx-dup-operator-key",
                                self.protx_register_fund, miner, controller, dmn2b, dummy_add)

        # Now try with duplicate owner key
        self.log.info("Trying duplicate owner key...")
        dmn2c = create_new_dmn(dmn2.idx, controller, dummy_add, dmn2_keys)
        dmn2c.owner = mns[randrange(len(mns))].owner
        assert_raises_rpc_error(-1, "bad-protx-dup-owner-key",
                                self.protx_register_fund, miner, controller, dmn2c, dummy_add)

        # A ProRegTx must not spend the collateral it declares: the mempool took
        # it, then every block template failed. With only the collateral in its
        # wallet, protx_register has to fund the fee from it.
        self.log.info("Trying a ProRegTx that spends its own collateral...")
        owner = self.nodes[dmn2.idx]
        assert_equal(owner.getbalance(), 0)
        coll_txid = miner.sendtoaddress(owner.getnewaddress(), Decimal('100'))
        miner.generate(1)
        self.sync_blocks()
        coll_n = get_collateral_vout(owner.getrawtransaction(coll_txid, True))
        dmn2d = create_new_dmn(dmn2.idx, owner, dummy_add, dmn2_keys)
        assert_raises_rpc_error(-1, "bad-protx-collateral-used-as-input",
                                owner.protx_register, coll_txid, coll_n, dmn2d.ipport, dmn2d.owner,
                                dmn2d.operator_pk, dmn2d.voting, dmn2d.payee)
        assert_equal(owner.getrawmempool(), [])
        miner.generate(1)
        self.sync_blocks()

        # Finally, register it properly. This time setting 10% of the reward for the operator
        op_rew = {"reward": 10.00, "address": self.nodes[dmn2.idx].getnewaddress()}
        self.log.info("Reactivating the node with a new registration (with operator reward)...")
        dmn2c = create_new_dmn(dmn2.idx, controller, dummy_add, dmn2_keys)
        # Check both RPCs against the same already funded, otherwise valid inputs.
        # The original IPv4 registration and service update below are positive controls.
        self.sync_all()
        def services(node):
            return {m["proTxHash"]: m["dmnstate"]["service"] for m in node.listmasternodes()}

        before = services(controller)
        assert_equal(len(before), 5)
        port = dmn2c.ipport.rsplit(":", 1)[1]
        for host in ("[::1]", "pg6mmjiyjmcrsslvykfwnntlaru7p5svn6y2ymmju6nubxndf4pscryd.onion"):
            service = host + ":" + port
            for rpc, args in (
                    (controller.protx_register_fund, [dummy_add, service, dmn2c.owner,
                     dmn2c.operator_pk, dmn2c.voting, dmn2c.payee, op_rew["reward"], op_rew["address"]]),
                    (miner.protx_update_service, [mns[0].proTx, service, "", mns[0].operator_sk])):
                try:
                    rpc(*args)
                except JSONRPCException as error:
                    assert_equal(error.error["code"], -1)
                    reason = error.error["message"]
                    assert_equal("bad-protx-ipaddr" in reason and "bad-protx-ipaddr-port" not in reason, True)
                else:
                    raise AssertionError("Unexpected non-IPv4 service acceptance")
                for node in (controller, miner):
                    assert_equal(node.getrawmempool(), [])
                    assert_equal(services(node), before)
        self.log.info("Both non-IPv4 services rejected at registration and update")
        self.protx_register_fund(miner, controller, dmn2c, dummy_add, op_rew)
        mns.append(dmn2c)
        time.sleep(1)
        self.sync_mempools([miner, controller])
        miner.generate(6)
        self.sync_blocks()
        json_tx = self.nodes[dmn2c.idx].getrawtransaction(dmn2c.proTx, True)
        assert_greater_than(json_tx['confirmations'], 0)
        self.check_proreg_payload(dmn2c, json_tx)

        # enabled/total masternodes: 6/6
        self.check_mn_enabled_count(6, 6)
        self.check_mn_list(mns)     # 6 masternodes again

        # Test payments.
        # Mine 12 blocks and check that each masternode has been paid exactly twice.
        # Save last paid masternode. Check that it's the last paid also after the 12 blocks.
        # Note: dmn2 sends (2 * 0.3 PIV) to the operator, and (2 * 2.7 PIV) to the owner
        self.log.info("Testing masternode payments...")
        last_paid_mn = self.get_last_paid_mn()
        starting_balances = {"operator": self.get_addr_balance(self.nodes[dmn2c.idx], op_rew["address"])}
        for mn in mns:
            starting_balances[mn.payee] = self.get_addr_balance(controller, mn.payee)
        miner.generate(12)
        self.sync_blocks()
        for mn in mns:
            bal = self.get_addr_balance(controller, mn.payee)
            expected = starting_balances[mn.payee] + (Decimal('6.0') if mn.idx != dmn2c.idx else Decimal('5.4'))
            if bal != expected:
                raise Exception("Invalid balance (%s != %s) for node %d" % (bal, expected, mn.idx))
        self.log.info("All masternodes paid twice.")
        assert_equal(self.get_addr_balance(self.nodes[dmn2c.idx], op_rew["address"]),
                     starting_balances["operator"] + Decimal('0.6'))
        self.log.info("Operator paid twice.")
        assert_equal(last_paid_mn, self.get_last_paid_mn())
        self.log.info("Order preserved.")

        # Test invalid payment
        self.wait_until_mnsync_completed()   # just to be sure
        self.log.info("Testing invalid masternode payment...")
        mn_payee_script = miner.validateaddress(miner.getnewaddress())['scriptPubKey']
        block = self.create_block(mn_payee_script, miner.getblock(miner.getbestblockhash(), True))
        block.solve()
        assert_equal(miner.submitblock(block.serialize().hex()), "bad-cb-payee")

        # Test ProUpServ txes
        self.log.info("Trying to update a non-existent masternode...")
        assert_raises_rpc_error(-8, "not found", miner.protx_update_service,
                                "%064x" % getrandbits(256), "127.0.0.1:1000")
        self.log.info("Trying to update an IP address to an already used one...")
        assert_raises_rpc_error(-1, "bad-protx-dup-addr", miner.protx_update_service,
                                mns[0].proTx, mns[1].ipport, "", mns[0].operator_sk)
        self.log.info("Trying to update the payout address when the reward is 0...")
        assert_raises_rpc_error(-8, "Operator reward is 0. Cannot set operator payout address",
                                miner.protx_update_service, mns[0].proTx, "",
                                miner.getnewaddress(), mns[0].operator_sk)
        self.log.info("Trying to update the operator payee to an invalid address...")
        assert_raises_rpc_error(-5, "invalid PIVX address InvalidPayee",
                                miner.protx_update_service, dmn2c.proTx, "", "InvalidPayee", "")
        self.log.info("Update IP address...")
        mns[0].ipport = "127.0.0.1:1000"
        # Do it from the remote node (so no need to pass the operator BLS secret key)
        remote_node = self.nodes[mns[0].idx]
        # Send first some funds
        miner.sendtoaddress(remote_node.getnewaddress(), 1.0)
        miner.generate(1)
        self.sync_blocks()
        # Then send the ProUpServ tx from the masternode
        remote_node.protx_update_service(mns[0].proTx, mns[0].ipport)
        self.sync_mempools([miner, remote_node])
        miner.generate(1)
        self.sync_blocks()
        self.check_mn_list(mns)
        self.log.info("Update operator payout address...")
        # This time send the ProUpServ tx directly from the miner, giving the operator BLS secret key
        new_address = self.nodes[dmn2c.idx].getnewaddress()
        miner.protx_update_service(dmn2c.proTx, dmn2c.ipport, new_address, dmn2c.operator_sk)
        miner.generate(len(mns) + 1)
        self.sync_blocks()
        # Check payment to new address
        self.log.info("Checking payment...")
        assert_equal(self.get_addr_balance(self.nodes[dmn2c.idx], new_address), Decimal('0.3'))

        # Test ProUpReg txes
        self.log.info("Trying to update a non-existent masternode...")
        assert_raises_rpc_error(-8, "not found", miner.protx_update_registrar,
                                "%064x" % getrandbits(256), "", "", "")
        self.log.info("Trying to update an operator address to an already used one...")
        assert_raises_rpc_error(-1, "bad-protx-dup-key", controller.protx_update_registrar,
                                mns[0].proTx, mns[1].operator_pk, "", "")
        self.log.info("Trying to update the payee to an invalid address...")
        assert_raises_rpc_error(-5, "invalid PIVX address InvalidPayee", controller.protx_update_registrar,
                                mns[0].proTx, "", "", "InvalidPayee")
        self.log.info("Update operator keys...")
        bls_keypair = self.nodes[mns[0].idx].generateblskeypair()
        mns[0].operator_pk = bls_keypair["public"]
        mns[0].operator_sk = bls_keypair["secret"]
        # Controller should already have the key (as it was generated there), no need to pass it
        controller.protx_update_registrar(mns[0].proTx, mns[0].operator_pk, "", "")
        self.sync_mempools([miner, controller])
        miner.generate(1)
        self.sync_blocks()

        # enabled/total masternodes: 5/6
        # Updating the operator key, clears the IP (and puts the mn in PoSe banned state)
        self.check_mn_enabled_count(5, 6)
        mns[0].ipport = "[::]:0"
        self.check_mn_list(mns)

        old_mn0_balance = self.get_addr_balance(controller, mns[0].payee)
        self.log.info("Update operator address (with external key)...")
        bls_keypair = self.nodes[mns[0].idx].generateblskeypair()
        mns[0].operator_pk = bls_keypair["public"]
        mns[0].operator_sk = bls_keypair["secret"]
        ownerKey = controller.dumpprivkey(mns[0].owner)
        miner.protx_update_registrar(mns[0].proTx, mns[0].operator_pk, "", "", ownerKey)
        miner.generate(1)
        self.sync_blocks()
        self.check_mn_enabled_count(5, 6) # still not valid until new operator sends proUpServ
        self.check_mn_list(mns)
        self.log.info("Update voting address...")
        mns[1].voting = controller.getnewaddress()
        controller.protx_update_registrar(mns[1].proTx, "", mns[1].voting, "")
        self.sync_mempools([miner, controller])
        miner.generate(1)
        self.sync_blocks()
        self.check_mn_enabled_count(5, 6)
        self.check_mn_list(mns)
        self.log.info("Update payout address...")
        old_payee = mns[2].payee
        mns[2].payee = controller.getnewaddress()
        controller.protx_update_registrar(mns[2].proTx, "", "", mns[2].payee)
        self.sync_mempools([miner, controller])
        miner.generate(1)
        self.sync_blocks()
        old_mn2_bal = self.get_addr_balance(controller, old_payee)
        miner.generate(len(mns)-1)
        self.sync_blocks()
        self.check_mn_enabled_count(5, 6)
        self.check_mn_list(mns)
        # Check payment to new address
        self.log.info("Checking payments...")
        assert_equal(self.get_addr_balance(controller, old_payee), old_mn2_bal)
        assert_equal(self.get_addr_balance(controller, mns[2].payee), Decimal('3'))
        # The PoSe banned node didn't receive any more payment
        assert_equal(self.get_addr_balance(controller, mns[0].payee), old_mn0_balance)

        # Test ProUpRev txes
        self.log.info("Trying to revoke a non-existent masternode...")
        assert_raises_rpc_error(-8, "not found", miner.protx_revoke,
                                "%064x" % getrandbits(256))
        self.log.info("Trying to revoke with invalid reason...")
        assert_raises_rpc_error(-8, "invalid reason", controller.protx_revoke, mns[3].proTx, mns[3].operator_sk, 100)
        self.log.info("Revoke masternode...")
        # Do it from the remote node (so no need to pass the operator BLS secret key)
        remote_node = self.nodes[mns[3].idx]
        # Send first some funds
        miner.sendtoaddress(remote_node.getnewaddress(), 1.0)
        miner.generate(1)
        self.sync_blocks()
        # Then send the ProUpRev tx from the masternode
        remote_node.protx_revoke(mns[3].proTx, "", 1)
        mns[3].revoked()
        self.sync_mempools([miner, remote_node])
        miner.generate(1)
        self.sync_blocks()
        self.check_mn_enabled_count(4, 6)   # mn3 has been revoked
        self.check_mn_list(mns)
        old_mn3_bal = self.get_addr_balance(controller, mns[3].payee)
        # This time send the ProUpRev tx directly from the miner, giving the operator BLS secret key
        self.log.info("Revoke masternode (with external key)...")
        miner.protx_revoke(mns[4].proTx, mns[4].operator_sk, 2)
        mns[4].revoked()
        miner.generate(1)
        self.sync_blocks()
        self.check_mn_list(mns)
        old_mn4_bal = self.get_addr_balance(controller, mns[4].payee)
        miner.generate(len(mns) + 1)
        self.sync_blocks()

        # enabled/total masternodes: 3/6 (mn0 banned, mn3 and mn4 revoked)
        self.check_mn_enabled_count(3, 6)
        self.check_mn_list(mns)

        # Check (no) payments
        self.log.info("Checking payments...")
        assert_equal(self.get_addr_balance(controller, mns[3].payee), old_mn3_bal)
        assert_equal(self.get_addr_balance(controller, mns[4].payee), old_mn4_bal)

        # Test reviving a masternode
        self.log.info("Reviving a masternode...")
        bls_keypair = controller.generateblskeypair()
        mns[3].operator_pk = bls_keypair["public"]
        mns[3].operator_sk = bls_keypair["secret"]
        miner.protx_update_registrar(mns[3].proTx, mns[3].operator_pk, "", "", controller.dumpprivkey(mns[3].owner))
        miner.generate(1)
        mns[3].ipport = "127.0.0.1:3000"
        miner.protx_update_service(mns[3].proTx, mns[3].ipport, "", mns[3].operator_sk)
        miner.generate(len(mns))
        self.sync_blocks()

        # enabled/total masternodes: 4/6 (mn3 is back)
        self.check_mn_enabled_count(4, 6)
        self.check_mn_list(mns)

        self.log.info("Checking payments...")
        assert_equal(self.get_addr_balance(controller, mns[3].payee), old_mn3_bal + Decimal('3'))

        self.log.info("All good.")


if __name__ == '__main__':
    DIP3Test().main()
