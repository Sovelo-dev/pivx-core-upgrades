// Distributed under the MIT software license, see the accompanying file COPYING.
#ifndef PIVX_QT_TEST_TESTWINDOW_H
#define PIVX_QT_TEST_TESTWINDOW_H

#include "pubkey.h"

#include <memory>
#include <QTemporaryDir>
#include <QTimer>

class CWallet;
class ClientModel;
class GovernanceModel;
class MNModel;
class OptionsModel;
class PIVXGUI;
class WalletModel;

/** One offscreen window at a time. Destroy it before starting the next test. */
class TestWindow
{
public:
    TestWindow();
    ~TestWindow();

    void open();
    PIVXGUI* window() const { return m_window.get(); }
    void processEvents();
    void setModalGuardEnabled(bool enabled);

private:
    static void checkModal();

    QTemporaryDir m_dataDir;
    ECCVerifyHandle m_verify;
    QTimer m_guard;
    std::unique_ptr<CWallet> m_wallet;
    std::unique_ptr<OptionsModel> m_options;
    std::unique_ptr<PIVXGUI> m_window;
    std::unique_ptr<ClientModel> m_client;
    std::unique_ptr<MNModel> m_mn;
    std::unique_ptr<GovernanceModel> m_governance;
    std::unique_ptr<WalletModel> m_walletModel;
};

#endif
