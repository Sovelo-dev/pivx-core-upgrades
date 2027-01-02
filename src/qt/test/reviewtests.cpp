// Distributed under the MIT software license, see the accompanying file COPYING.
#include "qt/test/reviewtests.h"

#include "qt/pivxgui.h"
#include "qt/qtutils.h"
#include "qt/test/testwindow.h"

#include <QApplication>
#include <QDialog>
#include <QSettings>
#include <QStackedWidget>
#include <QTest>
#include <QTimer>
#include <QToolButton>

// An earlier case may leave the cold staking button switched off. The next
// window shows it again, and the screens also follow each other directly.
void ReviewTests::directWalkAfterHiddenButton()
{
    getSettings()->setValue("fShowColdStakingScreen", false);
    getSettings()->sync();

    TestWindow test;
    test.open();
    if (QTest::currentTestFailed()) return;
    auto* menu = test.window()->findChild<NavMenuWidget*>();
    auto* dashboard = test.window()->findChild<DashboardWidget*>();
    QVERIFY(menu && dashboard);
    auto* stack = qobject_cast<QStackedWidget*>(dashboard->parentWidget());
    QVERIFY(stack);

    const struct {
        const char* button;
        const char* screen;
    } walk[] = {
        {"btnSettings", "SettingsWidget"},
        {"btnGovernance", "GovernanceWidget"},
        {"btnColdStaking", "ColdStakingWidget"},
        {"btnColdStaking", "ColdStakingWidget"},
        {"btnMaster", "MasterNodesWidget"},
        {"btnAddress", "AddressesWidget"},
        {"btnReceive", "ReceiveWidget"},
        {"btnSend", "SendWidget"},
        {"btnDashboard", "DashboardWidget"},
        {"btnDashboard", "DashboardWidget"},
    };
    for (const auto& step : walk) {
        auto* button = menu->findChild<QToolButton*>(step.button);
        QVERIFY2(button && button->isVisible(), step.button);
        QTest::mouseClick(button, Qt::LeftButton);
        test.processEvents();
        QCOMPARE(QString(stack->currentWidget()->metaObject()->className()), QString(step.screen));
        QVERIFY2(stack->currentWidget()->isVisible(), step.screen);
    }
}

// A dialog in the second window of a run has to wait for its answer too, or
// neither a test nor the guard ever sees it.
void ReviewTests::dialogWaitsAfterClosedWindow()
{
    {
        TestWindow first;
        first.open();
        if (QTest::currentTestFailed()) return;
        QVERIFY(first.window()->close());
        // PIVXGUI::closeEvent() does this by itself on Linux and Windows, but not on macOS.
        QApplication::quit();
        first.processEvents();
    }

    TestWindow second;
    second.open();
    if (QTest::currentTestFailed()) return;
    second.setModalGuardEnabled(false);
    QDialog dialog(second.window());
    bool seen = false;
    QTimer::singleShot(0, &dialog, [&] {
        seen = QApplication::activeModalWidget() == &dialog;
        dialog.accept();
    });
    const int result = dialog.exec();
    QVERIFY2(seen, "The dialog did not wait for its answer");
    QCOMPARE(result, int(QDialog::Accepted));
}
