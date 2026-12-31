// Copyright (C) 2025-2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "backlight.h"

#include "woutput.h"

#include "common/treelandlogging.h"

#include <QDirIterator>
#include <QFile>

namespace {

bool readBacklightValue(const QString &path, qlonglong *value)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(lcTlOutput) << "Failed to open backlight attribute" << path
                              << ":" << file.errorString();
        return false;
    }

    bool ok = false;
    *value = file.readAll().trimmed().toLongLong(&ok);
    if (!ok) {
        qCWarning(lcTlOutput) << "Invalid backlight attribute value in" << path;
        return false;
    }
    return true;
}

} // namespace

Backlight::Backlight(const QString &name)
    : m_name(name)
{
    qlonglong maxBrightness = 0;
    if (!readBacklightValue(QStringLiteral("/sys/class/backlight/%1/max_brightness").arg(name),
                            &maxBrightness)
        || maxBrightness <= 0) {
        return;
    }

    qlonglong brightnessLevel = 0;
    if (!readBacklightValue(QStringLiteral("/sys/class/backlight/%1/brightness").arg(name),
                            &brightnessLevel)) {
        return;
    }

    m_maxBrightness = maxBrightness;
    m_brightnessLevel = brightnessLevel;
    m_valid = true;
}

Backlight::~Backlight()
{

}

qreal Backlight::brightness() const
{
    if (!m_valid || m_maxBrightness <= 0)
        return 0.0;
    return m_brightnessLevel / static_cast<qreal>(m_maxBrightness);
}

qreal Backlight::setBrightness(qreal brightness)
{
    if (!m_valid || m_maxBrightness <= 0)
        return 0.0;

    qlonglong brightnessLevel = qBound<qlonglong>(
        qlonglong(0),
        static_cast<qlonglong>(qCeil(brightness * m_maxBrightness)),
        m_maxBrightness);

    if (brightnessLevel == m_brightnessLevel) {
        return this->brightness();
    }

    QFile brightnessFile(QString("/sys/class/backlight/%1/brightness").arg(m_name));
    if (!brightnessFile.open(QIODevice::WriteOnly)) {
        qCWarning(lcTlOutput) << "Output" << m_name << ": Failed to open backlight brightness file for writing.";
        return this->brightness();
    }

    QByteArray brightnessStr = QByteArray::number(brightnessLevel);
    qint64 written = brightnessFile.write(brightnessStr);
    brightnessFile.close();
    if (written != brightnessStr.size()) {
        qCWarning(lcTlOutput) << "Output" << m_name << ": Failed to write backlight brightness file.";
        return this->brightness();
    }

    m_brightnessLevel = brightnessLevel;
    return this->brightness();
}

bool Backlight::isInternalOutputName(const QString &outputName)
{
    return outputName.startsWith(QLatin1String("eDP-"))
        || outputName.startsWith(QLatin1String("DSI-"))
        || outputName.startsWith(QLatin1String("LVDS-"));
}

QString Backlight::selectBacklightName(const QString &outputName,
                                        uint connectorId,
                                        const QString &backlightDir)
{
    QDirIterator backlightIter(backlightDir, QDir::Dirs | QDir::NoDotAndDotDot);
    QString firstBacklight;
    int backlightCount = 0;

    while (backlightIter.hasNext()) {
        backlightIter.next();
        const QString dirname = backlightIter.fileName();
        ++backlightCount;
        if (firstBacklight.isEmpty())
            firstBacklight = dirname;

        QFile idFile(backlightIter.filePath() + QStringLiteral("/device/connector_id"));
        if (!idFile.exists() || !idFile.open(QIODevice::ReadOnly))
            continue;

        bool ok = false;
        const uint id = idFile.readLine().toUInt(&ok);
        idFile.close();
        if (!ok)
            continue;
        if (connectorId == id)
            return dirname;
    }

    // External I2C backlight drivers (for example KTZ8866) are not children
    // of the DRM connector and therefore have no device/connector_id.  When
    // there is only one backlight device, bind it to an internal panel output
    // (eDP, DSI or LVDS) instead of requiring the old eDP-1 name.
    if (backlightCount == 1 && isInternalOutputName(outputName))
        return firstBacklight;

    return {};
}

Backlight* Backlight::createForOutput(WOutput* output)
{
    // query backlight driver through drm connector id
    if (wlr_output_is_drm(output->handle())) {
        const uint connectorId = wlr_drm_connector_get_id(output->handle());
        const QString name = selectBacklightName(output->name(), connectorId);
        if (name.isEmpty())
            return nullptr;

        auto *backlight = new Backlight(name);
        if (!backlight->isValid()) {
            qCWarning(lcTlOutput) << "Ignoring invalid backlight device" << name
                                  << "for output" << output->name();
            delete backlight;
            return nullptr;
        }

        qCInfo(lcTlOutput) << "Using backlight" << name << "for output" << output->name();
        return backlight;
    }
    return nullptr;
}
