// Distributed under the MIT software license, see the accompanying file COPYING.
#include "qt/test/windowtests.h"

#include "qt/pivxgui.h"
#include "qt/test/testwindow.h"

#include <QStackedWidget>
#include <QStringList>
#include <QTest>
#include <QToolButton>

// Check the actual pages, including any extra one left visible behind the new one.
static QString visibleScreens(const QStackedWidget& stack)
{
    QStringList visible;
    for (int i = 0; i < stack.count(); ++i) {
        const QWidget* page = stack.widget(i);
        if (page->isVisible()) visible.append(page->metaObject()->className());
    }
    return visible.join(", ");
}

void WindowTests::navigateTwice()
{
    const struct {
        const char* button;
        const char* screen;
    } destinations[] = {
        {"btnSend", "SendWidget"},
        {"btnReceive", "ReceiveWidget"},
        {"btnAddress", "AddressesWidget"},
        {"btnMaster", "MasterNodesWidget"},
        {"btnColdStaking", "ColdStakingWidget"},
        {"btnGovernance", "GovernanceWidget"},
        {"btnSettings", "SettingsWidget"},
    };

    for (int pass = 0; pass < 2; ++pass) {
        TestWindow test;
        test.open();
        if (QTest::currentTestFailed()) return;
        PIVXGUI* window = test.window();
        QVERIFY(window->isVisible());
        QVERIFY(!window->styleSheet().isEmpty());
        auto* menu = window->findChild<NavMenuWidget*>();
        QVERIFY(menu && menu->isVisible());
        const auto buttons = menu->findChildren<QToolButton*>();
        QCOMPARE(buttons.size(), 8);
        for (const auto* button : buttons) {
            QVERIFY2(button->isVisible() && button->isEnabled(), qPrintable(button->objectName()));
        }
        auto* home = menu->findChild<QToolButton*>("btnDashboard");
        QVERIFY(home);
        auto* dashboard = window->findChild<DashboardWidget*>();
        QVERIFY(dashboard);
        auto* stack = qobject_cast<QStackedWidget*>(dashboard->parentWidget());
        QVERIFY(stack);
        QCOMPARE(stack->count(), 8);
        QCOMPARE(visibleScreens(*stack), QString("DashboardWidget"));

        for (const auto& destination : destinations) {
            auto* button = menu->findChild<QToolButton*>(destination.button);
            QVERIFY2(button, destination.button);
            QTest::mouseClick(button, Qt::LeftButton);
            test.processEvents();
            QCOMPARE(visibleScreens(*stack), QString::fromLatin1(destination.screen));

            QTest::mouseClick(home, Qt::LeftButton);
            test.processEvents();
            QCOMPARE(visibleScreens(*stack), QString("DashboardWidget"));
        }

        QVERIFY(window->close());
        test.processEvents();
        QVERIFY(!window->isVisible());
    }
}
