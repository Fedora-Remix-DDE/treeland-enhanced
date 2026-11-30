// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#pragma once

#include <QList>
#include <QString>

#include <functional>

struct wlr_output;

namespace OutputSyncPolicy {

enum class Policy
{
    Auto,
    Enabled,
    Disabled
};

Policy parsePolicy(const QString &value);
QString policyToString(Policy policy);

// True when the Vulkan-only automatic policy owns adaptive sync for this
// output. GLES2, Pixman, headless and nested outputs keep the legacy path.
bool usesVulkanPolicy(bool isVulkan, bool physicalDrm);
bool isVulkanBackend();
bool isPhysicalDrmOutput(const wlr_output *output);
bool isVulkanDrmOutput(const wlr_output *output);

bool wantsAdaptiveSync(Policy policy, bool capable);

struct AdaptiveSyncDecision
{
    bool managed = false;
    bool enabled = false;
};

// Pure decision used by the Vulkan-only policy and its regression tests.
AdaptiveSyncDecision decideAdaptiveSync(bool isVulkan,
                                        Policy policy,
                                        bool physicalDrm,
                                        bool capable,
                                        bool testPassed);

// Translate an output-management request into an explicit policy only when
// the client asks for a different effective state than the current one.
// Unchanged requests leave an automatic or previously stored policy alone.
Policy policyForRequest(Policy currentPolicy,
                        bool requestedEnabled,
                        bool currentEffective,
                        bool *explicitChange = nullptr);

// Probe a desired state with adaptive sync first when requested, falling back
// to the same state with adaptive sync disabled when the probe rejects it.
bool chooseAdaptiveSync(bool wantEnabled,
                        const std::function<bool(bool)> &testState,
                        bool *effectiveEnabled);

// Same fallback for a synchronous commit: test with adaptive sync enabled,
// commit, and retry the identical state with adaptive sync disabled if either
// the test or the commit fails.
bool commitWithAdaptiveSyncFallback(bool wantEnabled,
                                    const std::function<bool(bool)> &testState,
                                    const std::function<bool(bool)> &commitState,
                                    bool *effectiveEnabled);

struct RetryHead
{
    bool enabled = false;
    bool adaptiveSync = false;
    bool failed = false;
};

// After a multi-head commit fails, clear adaptive sync on the failed VRR
// head(s) so the same layout can be retried. If the failed head had VRR off,
// disable the remaining VRR heads too in case of a cross-head constraint.
// Returns true when at least one head changed.
bool disableAdaptiveSyncForRetry(QList<RetryHead> &heads);

} // namespace OutputSyncPolicy
