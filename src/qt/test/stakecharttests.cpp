// Distributed under the MIT software license, see the accompanying file COPYING.
#include "qt/test/stakecharttests.h"
#include "qt/dashboardwidget.h"

#include <QStandardItemModel>
#include <QTest>

void StakeChartTests::calendarBoundaries()
{
    QStandardItemModel rows;
    for (const QDateTime& date : {QDateTime(QDate(2024, 2, 29), QTime(23, 59, 59)),
                                  QDateTime(QDate(2024, 12, 31), QTime(0, 0)),
                                  QDateTime(QDate(2024, 12, 31), QTime(12, 0)),
                                  QDateTime(QDate(2025, 1, 1), QTime(0, 0))}) {
        auto* item = new QStandardItem();
        item->setData(date, TransactionTableModel::DateRole);
        rows.appendRow(item);
    }
    TransactionFilterProxy proxy;
    proxy.setSourceModel(&rows);
    proxy.setCalendarPeriod(2024);
    QCOMPARE(proxy.rowCount(), 3);
    proxy.setCalendarPeriod(2024, 12);
    QCOMPARE(proxy.rowCount(), 2);
    proxy.setCalendarPeriod(2024, 2);
    QCOMPARE(proxy.rowCount(), 1);
    proxy.clearDateRange();
    QCOMPARE(proxy.rowCount(), 4);
}

void StakeChartTests::fractionalRewards()
{
    for (bool masternodeFirst : {false, true}) {
        ChartData data;
        data.addReward(1, masternodeFirst, masternodeFirst ? 3 * COIN / 4 : 7 * COIN / 4);
        data.addReward(1, !masternodeFirst, masternodeFirst ? 7 * COIN / 4 : 3 * COIN / 4);
        data.appendBucket(1);
        QCOMPARE(data.valuesPiv.first(), qreal(1.75));
        QCOMPARE(data.valuesMN.first(), qreal(0.75));
        QCOMPARE(data.maxValue, qreal(1.75));
        QVERIFY(data.hasMasternodeRewards());
    }
    ChartData nextPeriod;
    nextPeriod.addReward(2, true, COIN);
    nextPeriod.addReward(3, false, COIN / 2);
    nextPeriod.appendBucket(3);
    QCOMPARE(nextPeriod.maxValue, qreal(0.5));
    QVERIFY(!nextPeriod.hasMasternodeRewards());
}
