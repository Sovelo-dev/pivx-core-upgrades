// Distributed under the MIT software license, see the accompanying file COPYING.
#ifndef PIVX_QT_TEST_REVIEWTESTS_H
#define PIVX_QT_TEST_REVIEWTESTS_H

#include <QObject>

class ReviewTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void directWalkAfterHiddenButton();
    void dialogWaitsAfterClosedWindow();
};

#endif
