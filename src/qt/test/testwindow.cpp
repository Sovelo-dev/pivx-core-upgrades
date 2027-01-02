// Distributed under the MIT software license, see the accompanying file COPYING.
#include "qt/test/testwindow.h"

#include "chainparams.h"
#include "chainparamsbase.h"
#include "evo/deterministicmns.h"
#include "evo/evodb.h"
#include "key.h"
#include "net.h"
#include "qt/clientmodel.h"
#include "qt/governancemodel.h"
#include "qt/guiutil.h"
#include "qt/mnmodel.h"
#include "qt/networkstyle.h"
#include "qt/optionsmodel.h"
#include "qt/pivxgui.h"
#include "qt/qtutils.h"
#include "qt/walletmodel.h"
#include "util/system.h"
#include "wallet/db.h"
#include "wallet/wallet.h"

#include <QApplication>
#include <QDialog>
#include <QSettings>
#include <QTest>
#include <QThreadPool>

#ifdef Q_OS_MAC
#include "qt/macdockiconhandler.h"

// The native Dock is tied to a single application window. Give each offscreen
// window its own signal source without installing a macOS application delegate.
static MacDockIconHandler* dockHandler = nullptr;

MacDockIconHandler::MacDockIconHandler() = default;

MacDockIconHandler* MacDockIconHandler::instance()
{
    if (!dockHandler) dockHandler = new MacDockIconHandler();
    return dockHandler;
}

void MacDockIconHandler::cleanup()
{
    delete dockHandler;
    dockHandler = nullptr;
}

void ForceActivation() {}
#endif

TestWindow::TestWindow()
{
    ECC_Start();
    QObject::connect(&m_guard, &QTimer::timeout, &TestWindow::checkModal);
    setModalGuardEnabled(true);
}

void TestWindow::setModalGuardEnabled(bool enabled)
{
    if (enabled) m_guard.start(100);
    else m_guard.stop();
}

void TestWindow::checkModal()
{
    QWidget* modal = QApplication::activeModalWidget();
    if (!modal) return;

    const QByteArray message = QByteArray("Unexpected modal window: ") + modal->metaObject()->className();
    if (auto* dialog = qobject_cast<QDialog*>(modal)) {
        dialog->done(QDialog::Rejected);
    } else {
        modal->close();
    }
    QFAIL(message.constData());
}

void TestWindow::processEvents()
{
    QApplication::processEvents();
    // Also catch non-blocking dialogs between timer ticks.
    if (m_guard.isActive()) checkModal();
}

void TestWindow::open()
{
    QVERIFY(!m_window);
    SelectParams(CBaseChainParams::REGTEST);
    QVERIFY(Params().IsRegTestNet());
    QVERIFY(!g_connman && vpwallets.empty());
    QVERIFY(m_dataDir.isValid());
    const fs::path root = GUIUtil::qstringToBoostPath(m_dataDir.path());
    gArgs.ForceSetArg("-datadir", root.string());
    ClearDatadirCache();
    QVERIFY(GetDataDir(false) == root);
    QVERIFY(GetDataDir().parent_path() == root);
    QCOMPARE(QSettings().fileName(), getSettings()->fileName());

    evoDb = std::make_unique<CEvoDB>(1 << 20, true, true);
    deterministicMNManager = std::make_unique<CDeterministicMNManager>(*evoDb);
    m_wallet = std::make_unique<CWallet>("qt-test", WalletDatabase::CreateMock());
    bool firstRun = false;
    QCOMPARE(m_wallet->LoadWallet(firstRun), DB_LOAD_OK);
    QVERIFY(firstRun);
    {
        LOCK(m_wallet->cs_wallet);
        QVERIFY(m_wallet->SetMinVersion(FEATURE_SAPLING));
        gArgs.ForceSetArg("-keypool", "5");
        QVERIFY(m_wallet->SetupSPKM());
    }

    QSettings().setValue("fShowColdStakingScreen", true);
    m_options = std::make_unique<OptionsModel>();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(QString::fromStdString(Params().NetworkIDString())));
    QVERIFY(style);
    m_window = std::make_unique<PIVXGUI>(style.get());

    // Follow BitcoinApplication::initializeResult without starting a node.
    m_client = std::make_unique<ClientModel>(m_options.get());
    m_window->setClientModel(m_client.get());
    m_mn = std::make_unique<MNModel>(nullptr);
    m_governance = std::make_unique<GovernanceModel>(m_client.get(), m_mn.get());
    m_walletModel = std::make_unique<WalletModel>(m_wallet.get(), m_options.get());
    m_walletModel->setClientModel(m_client.get());
    m_mn->setWalletModel(m_walletModel.get());
    m_governance->setWalletModel(m_walletModel.get());
    m_walletModel->init();
    m_mn->init();
    m_window->setGovModel(m_governance.get());
    QVERIFY(m_window->addWallet(PIVXGUI::DEFAULT_WALLET, m_walletModel.get()));
    QVERIFY(m_window->setCurrentWallet(PIVXGUI::DEFAULT_WALLET));
    m_window->setMNModel(m_mn.get());
    m_window->show();
    processEvents();
}

TestWindow::~TestWindow()
{
    if (m_window) m_window->hide();
    if (m_governance) m_governance->stop();
    if (m_walletModel) m_walletModel->stop();
    QThreadPool::globalInstance()->waitForDone();
    processEvents();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QThreadPool::globalInstance()->waitForDone();
    m_window.reset();
    m_governance.reset();
    m_mn.reset();
    m_walletModel.reset();
    m_client.reset();
    m_options.reset();
    m_wallet.reset();
    deterministicMNManager.reset();
    evoDb.reset();
    ECC_Stop();
    ClearDatadirCache();

    // On Linux and Windows, closeEvent can call quit(). Run the main loop
    // once to clear that request so the next window's dialogs wait for input.
    QTimer::singleShot(0, qApp, &QCoreApplication::quit);
    QApplication::exec();
}
