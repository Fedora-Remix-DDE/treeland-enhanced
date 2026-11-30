// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "outputsyncpolicy.h"

#include <wrenderhelper.h>

#include <QSGRendererInterface>
#include <wlr_all.h>

#include <wlr/backend/drm.h>

#include <algorithm>

WAYLIB_SERVER_USE_NAMESPACE

namespace OutputSyncPolicy {

Policy parsePolicy(const QString &value)
{
    const QString normalized = value.trimmed().toLower();
    if (normalized == QLatin1String("enabled"))
        return Policy::Enabled;
    if (normalized == QLatin1String("disabled"))
        return Policy::Disabled;
    return Policy::Auto;
}

QString policyToString(Policy policy)
{
    switch (policy) {
    case Policy::Enabled:
        return QStringLiteral("enabled");
    case Policy::Disabled:
        return QStringLiteral("disabled");
    case Policy::Auto:
    default:
        return QStringLiteral("auto");
    }
}

bool usesVulkanPolicy(bool isVulkan, bool physicalDrm)
{
    return isVulkan && physicalDrm;
}

bool isVulkanBackend()
{
    return WRenderHelper::getGraphicsApi() == QSGRendererInterface::Vulkan;
}

bool isPhysicalDrmOutput(const wlr_output *output)
{
    return output && wlr_output_is_drm(const_cast<wlr_output *>(output));
}

bool isVulkanDrmOutput(const wlr_output *output)
{
    return isVulkanBackend() && isPhysicalDrmOutput(output);
}

bool wantsAdaptiveSync(Policy policy, bool capable)
{
    return policy != Policy::Disabled && capable;
}

AdaptiveSyncDecision decideAdaptiveSync(bool isVulkan,
                                        Policy policy,
                                        bool physicalDrm,
                                        bool capable,
                                        bool testPassed)
{
    if (!usesVulkanPolicy(isVulkan, physicalDrm))
        return {};
    return { true, wantsAdaptiveSync(policy, capable) && testPassed };
}

Policy policyForRequest(Policy currentPolicy,
                        bool requestedEnabled,
                        bool currentEffective,
                        bool *explicitChange)
{
    const bool changed = requestedEnabled != currentEffective;
    if (explicitChange)
        *explicitChange = changed;
    if (!changed)
        return currentPolicy;
    return requestedEnabled ? Policy::Enabled : Policy::Disabled;
}

bool chooseAdaptiveSync(bool wantEnabled,
                        const std::function<bool(bool)> &testState,
                        bool *effectiveEnabled)
{
    if (wantEnabled && testState(true)) {
        if (effectiveEnabled)
            *effectiveEnabled = true;
        return true;
    }
    if (effectiveEnabled)
        *effectiveEnabled = false;
    return testState(false);
}

bool commitWithAdaptiveSyncFallback(bool wantEnabled,
                                    const std::function<bool(bool)> &testState,
                                    const std::function<bool(bool)> &commitState,
                                    bool *effectiveEnabled)
{
    if (wantEnabled && testState(true) && commitState(true)) {
        if (effectiveEnabled)
            *effectiveEnabled = true;
        return true;
    }
    if (effectiveEnabled)
        *effectiveEnabled = false;
    return commitState(false);
}

bool disableAdaptiveSyncForRetry(QList<RetryHead> &heads)
{
    const bool failedHadAdaptiveSync =
        std::any_of(heads.cbegin(), heads.cend(), [](const RetryHead &head) {
            return head.enabled && head.adaptiveSync && head.failed;
        });
    bool disabled = false;
    for (auto &head : heads) {
        if (!head.enabled || !head.adaptiveSync)
            continue;
        if (failedHadAdaptiveSync && !head.failed)
            continue;
        head.adaptiveSync = false;
        disabled = true;
    }
    return disabled;
}

} // namespace OutputSyncPolicy
