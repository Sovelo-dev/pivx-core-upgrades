// Distributed under the MIT software license, see the accompanying file COPYING.
#ifndef PIVX_QT_TEST_STAKECHARTTESTS_H
#define PIVX_QT_TEST_STAKECHARTTESTS_H

#include <QObject>

class StakeChartTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void calendarBoundaries();
    void fractionalRewards();
    void coinbaseRewards();
};

#endif
