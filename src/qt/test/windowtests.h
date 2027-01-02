// Distributed under the MIT software license, see the accompanying file COPYING.
#ifndef PIVX_QT_TEST_WINDOWTESTS_H
#define PIVX_QT_TEST_WINDOWTESTS_H

#include <QObject>

class WindowTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void navigateTwice();
};

#endif
