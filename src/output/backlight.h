// Copyright (C) 2025-2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#pragma once

#include <QString>

#include <wglobal.h>

WAYLIB_SERVER_BEGIN_NAMESPACE
class WOutput;
WAYLIB_SERVER_END_NAMESPACE

WAYLIB_SERVER_USE_NAMESPACE

class Backlight
{
public:
    explicit Backlight(const QString &name);
    ~Backlight();
    static Backlight* createForOutput(WOutput* output);
    static QString selectBacklightName(const QString &outputName,
                                       uint connectorId,
                                       const QString &backlightDir = QStringLiteral("/sys/class/backlight"));
    static bool isInternalOutputName(const QString &outputName);
    bool isValid() const { return m_valid; }
    qreal brightness() const;
    qreal setBrightness(qreal brightness);
    qreal stepSize() const { return m_maxBrightness > 0 ? 1.0 / m_maxBrightness : 1.0; }
private:
    qlonglong m_maxBrightness = 0;
    qlonglong m_brightnessLevel = 0;
    QString m_name;
    bool m_valid = false;
};
