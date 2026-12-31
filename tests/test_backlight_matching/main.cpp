// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "output/backlight.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

namespace {

bool addBacklight(const QTemporaryDir &dir, const QString &name, uint connectorId = 0)
{
    const QString deviceDir = dir.filePath(name + QStringLiteral("/device"));
    if (!QDir().mkpath(deviceDir))
        return false;

    if (connectorId == 0)
        return true;

    QFile idFile(deviceDir + QStringLiteral("/connector_id"));
    if (!idFile.open(QIODevice::WriteOnly))
        return false;
    idFile.write(QByteArray::number(connectorId));
    return true;
}

} // namespace

class BacklightMatchingTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void dsiUniqueBacklight()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(addBacklight(dir, QStringLiteral("ktz8866-backlight")));

        QCOMPARE(Backlight::selectBacklightName(QStringLiteral("DSI-1"), 42, dir.path()),
                 QStringLiteral("ktz8866-backlight"));
    }

    void edpUniqueBacklight()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(addBacklight(dir, QStringLiteral("intel_backlight")));

        QCOMPARE(Backlight::selectBacklightName(QStringLiteral("eDP-1"), 42, dir.path()),
                 QStringLiteral("intel_backlight"));
    }

    void lvdsUniqueBacklight()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(addBacklight(dir, QStringLiteral("panel-backlight")));

        QCOMPARE(Backlight::selectBacklightName(QStringLiteral("LVDS-1"), 42, dir.path()),
                 QStringLiteral("panel-backlight"));
    }

    void externalOutputIsNotMatched()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(addBacklight(dir, QStringLiteral("ktz8866-backlight")));

        QVERIFY(Backlight::selectBacklightName(QStringLiteral("HDMI-A-1"), 42, dir.path()).isEmpty());
        QVERIFY(Backlight::selectBacklightName(QStringLiteral("DP-1"), 42, dir.path()).isEmpty());
    }

    void multipleBacklightsRequireConnectorId()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(addBacklight(dir, QStringLiteral("first-backlight")));
        QVERIFY(addBacklight(dir, QStringLiteral("second-backlight")));

        QVERIFY(Backlight::selectBacklightName(QStringLiteral("DSI-1"), 42, dir.path()).isEmpty());
    }

    void connectorIdMatchHasPriority()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(addBacklight(dir, QStringLiteral("other-backlight")));
        QVERIFY(addBacklight(dir, QStringLiteral("matched-backlight"), 77));

        QCOMPARE(Backlight::selectBacklightName(QStringLiteral("DSI-1"), 77, dir.path()),
                 QStringLiteral("matched-backlight"));
    }

    void invalidBacklightFailsSafely()
    {
        Backlight backlight(QStringLiteral("treeland-test-missing-backlight"));
        QVERIFY(!backlight.isValid());
        QCOMPARE(backlight.brightness(), 0.0);
        QCOMPARE(backlight.setBrightness(0.5), 0.0);
    }
};

QTEST_GUILESS_MAIN(BacklightMatchingTest)
#include "main.moc"
