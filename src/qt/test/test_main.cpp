// Copyright (c) 2009-2014 The Bitcoin developers
// Copyright (c) 2014-2015 The Dash developers
// Copyright (c) 2015-2021 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#if defined(HAVE_CONFIG_H)
#include "config/pivx-config.h"
#endif

#include "amount.h"
#include "interfaces/wallet.h"
#include "qt/qtutils.h"
#include "reviewtests.h"
#include "stakecharttests.h"
#include "uint256.h"
#include "uritests.h"
#include "util/system.h"
#include "windowtests.h"

#include <QApplication>
#include <QDir>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

#if defined(QT_STATICPLUGIN)
#include <QtPlugin>
#if defined(QT_QPA_PLATFORM_MINIMAL)
Q_IMPORT_PLUGIN(QMinimalIntegrationPlugin);
#endif
#if defined(QT_QPA_PLATFORM_XCB)
Q_IMPORT_PLUGIN(QXcbIntegrationPlugin);
#elif defined(QT_QPA_PLATFORM_WINDOWS)
Q_IMPORT_PLUGIN(QWindowsIntegrationPlugin);
#elif defined(QT_QPA_PLATFORM_COCOA)
Q_IMPORT_PLUGIN(QCocoaIntegrationPlugin);
#endif
Q_IMPORT_PLUGIN(QSvgPlugin);
Q_IMPORT_PLUGIN(QSvgIconPlugin);
Q_IMPORT_PLUGIN(QGifPlugin);
Q_IMPORT_PLUGIN(QWebpPlugin);
#endif

Q_DECLARE_METATYPE(bool*)
Q_DECLARE_METATYPE(CAmount)
Q_DECLARE_METATYPE(interfaces::WalletBalances)
Q_DECLARE_METATYPE(uint256)

int main(int argc, char *argv[])
{
    SetupEnvironment();
    if (qgetenv("QT_QPA_PLATFORM").isEmpty()) {
#if defined(QT_STATICPLUGIN) && defined(QT_QPA_PLATFORM_MINIMAL)
        // The static build links the minimal headless plugin.
        qputenv("QT_QPA_PLATFORM", "minimal");
#else
        qputenv("QT_QPA_PLATFORM", "offscreen");
#endif
    }
    const QByteArray qtDir = qgetenv("QTDIR");
    if (qgetenv("QT_PLUGIN_PATH").isEmpty() && !qtDir.isEmpty()) {
        qputenv("QT_PLUGIN_PATH", qtDir + "/plugins");
    }
    Q_INIT_RESOURCE(pivx);

    // getSettings() keeps its first file for the lifetime of the process.
    QTemporaryDir settingsDir;
    if (!settingsDir.isValid()) {
        qCritical("Could not create a temporary settings directory");
        return 1;
    }
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, settingsDir.path());

    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    app.setStyle("Fusion");
    app.setOrganizationName("PIVX-Qt-test");
    app.setApplicationName("Pivx-Qt-test");
    const QString settingsFile = QSettings().fileName();
    if (!QDir::cleanPath(settingsFile).startsWith(settingsDir.path() + '/') ||
        getSettings()->fileName() != settingsFile) {
        qCritical("Qt settings must stay in the temporary settings directory");
        return 1;
    }

    // Match the names used for queued calls in pivx.cpp.
    qRegisterMetaType<bool*>();
    qRegisterMetaType<CAmount>("CAmount");
    qRegisterMetaType<CAmount>("interfaces::WalletBalances");
    qRegisterMetaType<size_t>("size_t");

    bool fInvalid = false;
    URITests test1;
    if (QTest::qExec(&test1) != 0)
        fInvalid = true;

    StakeChartTests stakeCharts;
    if (QTest::qExec(&stakeCharts) != 0)
        fInvalid = true;

    WindowTests windows;
    if (QTest::qExec(&windows) != 0)
        fInvalid = true;

    ReviewTests review;
    if (QTest::qExec(&review) != 0)
        fInvalid = true;

    return fInvalid;
}
