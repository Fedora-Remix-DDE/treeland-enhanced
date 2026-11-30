// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "output/outputsyncpolicy.h"

#include <QTest>

using OutputSyncPolicy::AdaptiveSyncDecision;
using OutputSyncPolicy::Policy;

class OutputSyncPolicyTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void parsesOnlyKnownPolicies()
    {
        QCOMPARE(static_cast<int>(OutputSyncPolicy::parsePolicy(QStringLiteral("auto"))),
                 static_cast<int>(Policy::Auto));
        QCOMPARE(static_cast<int>(OutputSyncPolicy::parsePolicy(QStringLiteral("enabled"))),
                 static_cast<int>(Policy::Enabled));
        QCOMPARE(static_cast<int>(OutputSyncPolicy::parsePolicy(QStringLiteral("disabled"))),
                 static_cast<int>(Policy::Disabled));
        QCOMPARE(static_cast<int>(OutputSyncPolicy::parsePolicy(QStringLiteral(" DISABLED "))),
                 static_cast<int>(Policy::Disabled));
        QCOMPARE(static_cast<int>(OutputSyncPolicy::parsePolicy(QStringLiteral("Enabled"))),
                 static_cast<int>(Policy::Enabled));
        // Malformed or old values fall back to the automatic default.
        QCOMPARE(static_cast<int>(OutputSyncPolicy::parsePolicy(QString())),
                 static_cast<int>(Policy::Auto));
        QCOMPARE(static_cast<int>(OutputSyncPolicy::parsePolicy(QStringLiteral("bogus"))),
                 static_cast<int>(Policy::Auto));

        QCOMPARE(OutputSyncPolicy::policyToString(Policy::Auto), QStringLiteral("auto"));
        QCOMPARE(OutputSyncPolicy::policyToString(Policy::Enabled), QStringLiteral("enabled"));
        QCOMPARE(OutputSyncPolicy::policyToString(Policy::Disabled), QStringLiteral("disabled"));
    }

    void vulkanOnlyPhysicalDrmDecisionMatrix()
    {
        // Vulkan + physical DRM + auto enables only after capability and a
        // successful desired-state test/commit probe.
        auto autoPass = OutputSyncPolicy::decideAdaptiveSync(
            true, Policy::Auto, true, true, true);
        QVERIFY(autoPass.managed);
        QVERIFY(autoPass.enabled);

        // A failed probe falls back to disabled rather than dropping the mode.
        auto autoFail = OutputSyncPolicy::decideAdaptiveSync(
            true, Policy::Auto, true, true, false);
        QVERIFY(autoFail.managed);
        QVERIFY(!autoFail.enabled);

        // Missing driver/display capability disables auto even if a probe was
        // never attempted.
        auto incapable = OutputSyncPolicy::decideAdaptiveSync(
            true, Policy::Auto, true, false, true);
        QVERIFY(incapable.managed);
        QVERIFY(!incapable.enabled);

        // Explicit user/DDE disable always wins over capability and probe.
        auto disabled = OutputSyncPolicy::decideAdaptiveSync(
            true, Policy::Disabled, true, true, true);
        QVERIFY(disabled.managed);
        QVERIFY(!disabled.enabled);

        // Explicit enabled still requires hardware capability and a passing
        // probe; it never bypasses the backend rejection.
        auto enabledPass = OutputSyncPolicy::decideAdaptiveSync(
            true, Policy::Enabled, true, true, true);
        QVERIFY(enabledPass.managed);
        QVERIFY(enabledPass.enabled);
        auto enabledNoCaps = OutputSyncPolicy::decideAdaptiveSync(
            true, Policy::Enabled, true, false, true);
        QVERIFY(enabledNoCaps.managed);
        QVERIFY(!enabledNoCaps.enabled);
        auto enabledFail = OutputSyncPolicy::decideAdaptiveSync(
            true, Policy::Enabled, true, true, false);
        QVERIFY(enabledFail.managed);
        QVERIFY(!enabledFail.enabled);

        // GLES2, Pixman and nested/headless outputs are not managed by this
        // policy and keep the legacy adaptiveSyncEnabled path untouched.
        for (Policy policy : { Policy::Auto, Policy::Enabled, Policy::Disabled }) {
            for (bool testPassed : { false, true }) {
                const auto nonVulkan = OutputSyncPolicy::decideAdaptiveSync(
                    false, policy, true, true, testPassed);
                QVERIFY(!nonVulkan.managed);
                QVERIFY(!nonVulkan.enabled);

                const auto nonDrm = OutputSyncPolicy::decideAdaptiveSync(
                    true, policy, false, true, testPassed);
                QVERIFY(!nonDrm.managed);
                QVERIFY(!nonDrm.enabled);
            }
        }
    }

    void outputManagementOnlyPersistsEffectiveChanges()
    {
        struct Case {
            Policy current;
            bool requested;
            bool currentEffective;
            bool expectExplicit;
            Policy expectPolicy;
        };
        const Case cases[] = {
            // Automatic VRR currently on, client only carries the current
            // state through a mode/scale apply: keep auto.
            { Policy::Auto, true, true, false, Policy::Auto },
            // Automatic VRR currently on, client explicitly disables it.
            { Policy::Auto, false, true, true, Policy::Disabled },
            // Automatic VRR currently off (incapable or probe fallback), a
            // request for off must not turn auto into an explicit disable.
            { Policy::Auto, false, false, false, Policy::Auto },
            // Automatic VRR currently off, client explicitly enables it.
            { Policy::Auto, true, false, true, Policy::Enabled },
            // Explicit policies remain in place for unchanged requests.
            { Policy::Disabled, false, false, false, Policy::Disabled },
            { Policy::Enabled, true, true, false, Policy::Enabled },
            { Policy::Enabled, false, true, true, Policy::Disabled },
            { Policy::Disabled, true, false, true, Policy::Enabled },
        };

        for (const auto &item : cases) {
            bool explicitChange = false;
            const Policy result = OutputSyncPolicy::policyForRequest(
                item.current, item.requested, item.currentEffective, &explicitChange);
            QCOMPARE(explicitChange, item.expectExplicit);
            QCOMPARE(static_cast<int>(result), static_cast<int>(item.expectPolicy));
        }
    }

    void chooseProbeFallsBackToSameStateWithoutAdaptiveSync()
    {
        QList<bool> tested;
        bool effective = true;
        QVERIFY(OutputSyncPolicy::chooseAdaptiveSync(
            true,
            [&](bool enabled) {
                tested.append(enabled);
                return enabled;
            },
            &effective));
        QCOMPARE(tested, QList<bool>({ true }));
        QVERIFY(effective);

        tested.clear();
        effective = true;
        QVERIFY(OutputSyncPolicy::chooseAdaptiveSync(
            true,
            [&](bool enabled) {
                tested.append(enabled);
                return !enabled;
            },
            &effective));
        QCOMPARE(tested, QList<bool>({ true, false }));
        QVERIFY(!effective);

        tested.clear();
        effective = true;
        QVERIFY(!OutputSyncPolicy::chooseAdaptiveSync(
            true,
            [&](bool enabled) {
                tested.append(enabled);
                return false;
            },
            &effective));
        QCOMPARE(tested, QList<bool>({ true, false }));
        QVERIFY(!effective);

        tested.clear();
        effective = true;
        QVERIFY(OutputSyncPolicy::chooseAdaptiveSync(
            false,
            [&](bool enabled) {
                tested.append(enabled);
                return true;
            },
            &effective));
        QCOMPARE(tested, QList<bool>({ false }));
        QVERIFY(!effective);
    }

    void commitRetriesIdenticalModeWithoutAdaptiveSync()
    {
        QList<bool> tested;
        QList<bool> committed;
        QList<int> committedModes;
        bool effective = true;
        QVERIFY(OutputSyncPolicy::commitWithAdaptiveSyncFallback(
            true,
            [&](bool enabled) {
                tested.append(enabled);
                return true;
            },
            [&](bool enabled) {
                // Every attempt carries the same mode value.
                committed.append(enabled);
                committedModes.append(1920);
                return true;
            },
            &effective));
        QCOMPARE(tested, QList<bool>({ true }));
        QCOMPARE(committed, QList<bool>({ true }));
        QCOMPARE(committedModes, QList<int>({ 1920 }));
        QVERIFY(effective);

        // Probe failure commits only the disabled state.
        tested.clear();
        committed.clear();
        committedModes.clear();
        effective = true;
        QVERIFY(OutputSyncPolicy::commitWithAdaptiveSyncFallback(
            true,
            [&](bool enabled) {
                tested.append(enabled);
                return false;
            },
            [&](bool enabled) {
                committed.append(enabled);
                committedModes.append(1920);
                return true;
            },
            &effective));
        QCOMPARE(tested, QList<bool>({ true }));
        QCOMPARE(committed, QList<bool>({ false }));
        QCOMPARE(committedModes, QList<int>({ 1920 }));
        QVERIFY(!effective);

        // The real commit can fail after a passing probe; retry the exact
        // same mode with adaptive sync disabled.
        tested.clear();
        committed.clear();
        committedModes.clear();
        effective = true;
        QVERIFY(OutputSyncPolicy::commitWithAdaptiveSyncFallback(
            true,
            [&](bool enabled) {
                tested.append(enabled);
                return true;
            },
            [&](bool enabled) {
                committed.append(enabled);
                committedModes.append(2560);
                return !enabled;
            },
            &effective));
        QCOMPARE(tested, QList<bool>({ true }));
        QCOMPARE(committed, QList<bool>({ true, false }));
        QCOMPARE(committedModes, QList<int>({ 2560, 2560 }));
        QVERIFY(!effective);

        // Both attempts failing is reported as a failed commit.
        committed.clear();
        committedModes.clear();
        effective = true;
        QVERIFY(!OutputSyncPolicy::commitWithAdaptiveSyncFallback(
            true,
            [&](bool enabled) {
                return true;
            },
            [&](bool enabled) {
                committed.append(enabled);
                committedModes.append(2560);
                return false;
            },
            &effective));
        QCOMPARE(committed, QList<bool>({ true, false }));
        QCOMPARE(committedModes, QList<int>({ 2560, 2560 }));
        QVERIFY(!effective);

        // Explicit disabled candidate never probes/commits the enabled state.
        tested.clear();
        committed.clear();
        committedModes.clear();
        effective = true;
        QVERIFY(OutputSyncPolicy::commitWithAdaptiveSyncFallback(
            false,
            [&](bool enabled) {
                tested.append(enabled);
                return true;
            },
            [&](bool enabled) {
                committed.append(enabled);
                committedModes.append(1920);
                return true;
            },
            &effective));
        QVERIFY(tested.isEmpty());
        QCOMPARE(committed, QList<bool>({ false }));
        QCOMPARE(committedModes, QList<int>({ 1920 }));
        QVERIFY(!effective);
    }

    void multiHeadDecisionsReturnPerHeadIndependentResults()
    {
        struct Head {
            Policy policy;
            bool capable;
            bool testPassed;
            bool expectedEnabled;
        };
        const Head heads[] = {
            { Policy::Auto, true, true, true },
            { Policy::Auto, true, false, false },
            { Policy::Auto, false, true, false },
            { Policy::Disabled, true, true, false },
            { Policy::Enabled, true, true, true },
            { Policy::Enabled, false, true, false },
        };

        QList<bool> results;
        for (const auto &head : heads) {
            const AdaptiveSyncDecision decision = OutputSyncPolicy::decideAdaptiveSync(
                true, head.policy, true, head.capable, head.testPassed);
            QVERIFY(decision.managed);
            QCOMPARE(decision.enabled, head.expectedEnabled);
            results.append(decision.enabled);
        }
        QCOMPARE(results, QList<bool>({ true, false, false, false, true, false }));
    }

    void multiHeadRetryDisablesFailedHeadFirst()
    {
        using OutputSyncPolicy::RetryHead;
        {
            // The failed head had VRR enabled: disable only that head and
            // keep the other healthy head's VRR intact.
            QList<RetryHead> heads = {
                { true, true, true },
                { true, true, false },
                { true, false, false },
                { false, true, false },
            };
            QVERIFY(OutputSyncPolicy::disableAdaptiveSyncForRetry(heads));
            QVERIFY(!heads[0].adaptiveSync);
            QVERIFY(heads[1].adaptiveSync);
            QVERIFY(!heads[2].adaptiveSync);
            QVERIFY(heads[3].adaptiveSync);
            QVERIFY(!heads[3].enabled);
        }
        {
            // The failed head had VRR disabled, so a cross-head constraint
            // can still come from another VRR head: disable all remaining VRR
            // enabled heads, preserving disabled and non-VRR heads.
            QList<RetryHead> heads = {
                { true, false, true },
                { true, true, false },
                { true, true, false },
                { false, true, false },
            };
            QVERIFY(OutputSyncPolicy::disableAdaptiveSyncForRetry(heads));
            QVERIFY(!heads[0].adaptiveSync);
            QVERIFY(!heads[1].adaptiveSync);
            QVERIFY(!heads[2].adaptiveSync);
            QVERIFY(heads[3].adaptiveSync);
            QVERIFY(!heads[3].enabled);
        }
        {
            // No enabled VRR head left (or only the failed head had VRR
            // enabled while it is alone): a failed non-VRR transaction is not
            // retried as a VRR fallback.
            QList<RetryHead> heads = {
                { true, false, true },
                { true, false, false },
                { false, true, false },
            };
            QVERIFY(!OutputSyncPolicy::disableAdaptiveSyncForRetry(heads));
            for (const auto &head : heads) {
                const bool expected = !head.enabled;
                QCOMPARE(head.adaptiveSync, expected);
            }
        }
        {
            // Multiple failed VRR heads disable all of them while healthy VRR
            // heads remain enabled.
            QList<RetryHead> heads = {
                { true, true, true },
                { true, true, true },
                { true, true, false },
            };
            QVERIFY(OutputSyncPolicy::disableAdaptiveSyncForRetry(heads));
            QVERIFY(!heads[0].adaptiveSync);
            QVERIFY(!heads[1].adaptiveSync);
            QVERIFY(heads[2].adaptiveSync);
        }
    }
};

QTEST_MAIN(OutputSyncPolicyTest)
#include "main.moc"
