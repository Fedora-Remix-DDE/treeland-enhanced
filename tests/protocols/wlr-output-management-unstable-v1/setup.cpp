// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "core/rootsurfacecontainer.h"
#include "output/output.h"
#include "server-bridge.h"
#include "core/waylandserver.h"
#include "session/sessionmanager.h"
#include "wlr-output-management-unstable-v1.h"

#include <woutput.h>
#include <woutputhelper.h>
#include <woutputitem.h>
#include <woutputlayout.h>
#include <woutputrenderwindow.h>
#include <woutputmanagerv1.h>
#include <wbackend.h>
#include <wlr_all.h>

#include <pwd.h>
#include <unistd.h>
#include <utility>

namespace {
int g_requestCount = 0;
int g_lastRequestTest = -1;
int g_lastRequestTransform = -1;
int g_lastRequestScaleMilli = -1;
QPointer<WOutput> g_secondOutput;
QList<QPointer<WOutput>> g_extraOutputs;
QList<int> g_extraWidthsBeforeFault;
const wlr_output_impl *g_originalImpl = nullptr;
wlr_output_impl g_rejectingImpl;
int g_faults = 0;
bool g_driveFirstCommit = false;
int g_rejectedCommits = 0;
int g_firstHeadCommits = 0;
int g_extraHeadsChangedAtRejection = 0;
int g_secondEnabledAtRejection = 0;
int g_secondInLayoutAtRejection = 0;
int g_secondWidthAtRejection = 0;

bool rejectOneCommit(wlr_output *output, const wlr_output_state *)
{
    output->impl = g_originalImpl;
    ++g_rejectedCommits;
    return false;
}

void rejectCommit(wlr_output *output)
{
    // This is called from precommit, after native state checks. Restore the
    // real implementation before returning the one-shot backend failure.
    g_originalImpl = output->impl;
    g_rejectingImpl = *g_originalImpl;
    g_rejectingImpl.commit = rejectOneCommit;
    output->impl = &g_rejectingImpl;
}

void onFirstPrecommit(wlr_output_event_precommit *event)
{
    if ((g_faults & REJECT_FIRST_RESTORE) && !(g_faults & REJECT_SECOND_APPLY)
        && event->output->width == 1520 && (event->state->committed & WLR_OUTPUT_STATE_MODE)
        && event->state->mode_type == WLR_OUTPUT_STATE_MODE_CUSTOM
        && event->state->custom_mode.width == 1600) {
        g_faults &= ~REJECT_FIRST_RESTORE;
        rejectCommit(event->output);
    }
    if ((g_faults & REJECT_FIRST_DISABLE) && (event->state->committed & WLR_OUTPUT_STATE_ENABLED)
        && !event->state->enabled) {
        g_faults &= ~REJECT_FIRST_DISABLE;
        g_secondEnabledAtRejection = g_secondOutput->isEnabled();
        const auto *layout = WaylandServer::instance()->rootSurfaceContainer()->outputLayout();
        g_secondInLayoutAtRejection = layout->outputs().contains(g_secondOutput.data());
        g_secondWidthAtRejection = g_secondOutput->handle()->width;
        rejectCommit(event->output);
    }
}
}

void protocol_test_setup(WaylandServer *server)
{
    auto *manager = find_server_interface<WOutputManagerV1>(server);
    Q_ASSERT(manager);
    QObject::connect(manager, &WOutputManagerV1::requestTestOrApply, server,
                      [manager](wlr_output_configuration_v1 *config, bool onlyTest) {
                         const auto states = manager->stateListPending(config);
                         ++g_requestCount;
                         g_lastRequestTest = onlyTest;
                         if (states.isEmpty())
                             return;
                         g_lastRequestTransform = static_cast<int>(states.constFirst().transform);
                          g_lastRequestScaleMilli =
                              static_cast<int>(states.constFirst().scale * 1000.0f);
                      });
}

extern "C" void output_management_add_outputs(void *data)
{
    auto *server = WaylandServer::instance();
    const auto outputs = server->rootSurfaceContainer()->outputs();
    auto &headCount = *static_cast<int *>(data);
    const auto extraCount = std::exchange(headCount, 0) - 2;
    if (outputs.size() != 1 || extraCount < 0 || extraCount > OUTPUT_MANAGEMENT_MAX_EXTRA_HEADS)
        return;
    for (int i = 0; i < extraCount; ++i) {
        auto *output = add_headless_output(server->backend(), false, 960, 640);
        if (!output)
            return;
        g_extraOutputs.append(output);
    }
    g_secondOutput = add_headless_output(server->backend(), false, 1280, 720);
    if (!g_secondOutput)
        return;
    headCount = extraCount + 2;

    auto *first = outputs.constFirst()->output();
    first->listeners()->add(&first->handle()->events.commit, server, [](wlr_output_event_commit *event) {
        if ((event->state->committed & WLR_OUTPUT_STATE_MODE)
            && event->output->width == 1600 && event->output->scale == 1.25f
            && event->output->transform == WL_OUTPUT_TRANSFORM_90)
            ++g_firstHeadCommits;
    });
    first->listeners()->add(&first->handle()->events.precommit, server,
                            [](wlr_output_event_precommit *event) { onFirstPrecommit(event); });
    g_secondOutput->listeners()->add(
        &g_secondOutput->handle()->events.precommit, server, [](wlr_output_event_precommit *event) {
            if (!(g_faults & REJECT_SECOND_APPLY) || !(event->state->committed & WLR_OUTPUT_STATE_SCALE))
                return;
            g_faults &= ~REJECT_SECOND_APPLY;
            g_extraHeadsChangedAtRejection = 0;
            for (qsizetype i = 0; i < g_extraOutputs.size(); ++i) {
                if (g_extraOutputs[i]->handle()->width != g_extraWidthsBeforeFault[i])
                    ++g_extraHeadsChangedAtRejection;
            }
            rejectCommit(event->output);
        });
}

extern "C" void output_management_set_faults(void *data)
{
    g_faults = *static_cast<int *>(data);
    g_extraWidthsBeforeFault.clear();
    for (const auto &output : std::as_const(g_extraOutputs))
        g_extraWidthsBeforeFault.append(output->handle()->width);
    // The first native frame after apply must follow the fixture's output
    // order. Otherwise the second head can fail before the first has a
    // successfully committed state to roll back.
    g_driveFirstCommit = true;
    WaylandServer::instance()->window()->setRenderEnabled(false);
}

extern "C" void output_management_pause_frames(void *)
{
    WaylandServer::instance()->window()->setRenderEnabled(false);
}

extern "C" void output_management_unplug_second(void *)
{
    if (g_secondOutput)
        wlr_output_destroy(g_secondOutput->handle());
}

extern "C" void output_management_resume_frames(void *)
{
    WaylandServer::instance()->window()->setRenderEnabled(true);
}

extern "C" void output_management_switch_session(void *data)
{
    auto *manager = WaylandServer::instance()->sessionManager();
    const auto bootstrap = manager->globalSession();
    const auto *account = getpwuid(getuid());
    if (account && bootstrap
        && (bootstrap->uid() == account->pw_uid || bootstrap->username() == QString::fromLocal8Bit(account->pw_name))) {
        account = getpwnam("nobody");
    }
    if (!account || !bootstrap || manager->activeSessionObject() != bootstrap.get())
        return;

    manager->updateActiveUserSession(QString::fromLocal8Bit(account->pw_name),
                                     QStringLiteral("output-management-test"));
    const auto *active = manager->activeSessionObject();
    *static_cast<int *>(data) = active && active != bootstrap.get() && active->isActive();
}

extern "C" void output_management_restore_session(void *)
{
    auto *manager = WaylandServer::instance()->sessionManager();
    if (const auto bootstrap = manager->globalSession())
        manager->updateActiveUserSession(bootstrap->username(), bootstrap->id());
}

extern "C" void output_management_drive_fault_frame(void *)
{
    if (!std::exchange(g_driveFirstCommit, false))
        return;

    auto *server = WaylandServer::instance();
    auto *window = server->window();
    window->setRenderEnabled(true);
    QList<QPointer<Output>> outputs;
    for (auto *output : server->rootSurfaceContainer()->outputs())
        outputs.append(output);
    for (const auto &output : std::as_const(outputs)) {
        if (output && output->screenViewport())
            window->render(output->screenViewport(), true);
    }
}

extern "C" void output_management_read_server_state(void *data)
{
    output_management_server_state state {};
    auto *root = WaylandServer::instance()->rootSurfaceContainer();
    const auto outputs = root->outputs();
    state.output_count = outputs.size();
    state.rejected_commits = g_rejectedCommits;
    state.first_head_commits = g_firstHeadCommits;
    state.extra_heads_changed_at_rejection = g_extraHeadsChangedAtRejection;
    state.second_enabled_at_rejection = g_secondEnabledAtRejection;
    state.second_in_layout_at_rejection = g_secondInLayoutAtRejection;
    state.second_width_at_rejection = g_secondWidthAtRejection;
    if (g_secondOutput) {
        const auto *item = WOutputItem::getOutputItem(g_secondOutput);
        const auto *native = g_secondOutput->handle();
        state.second_x = item ? qRound(item->x()) : 0;
        state.second_enabled = native->enabled;
        state.second_in_layout = root->outputLayout()->outputs().contains(g_secondOutput.data());
        state.second_width = native->width;
        state.second_refresh = native->refresh;
        state.second_transform = native->transform;
        state.second_scale_milli = qRound(g_secondOutput->scale() * 1000);
    }
    for (qsizetype i = 0; i < g_extraOutputs.size(); ++i) {
        const auto &output = g_extraOutputs[i];
        const auto *native = output->handle();
        const auto *layout = wlr_output_layout_get(root->outputLayout()->handle(), output->handle());
        state.extra_heads[i] = {
            .x = layout ? layout->x : 0,
            .y = layout ? layout->y : 0,
            .width = native->width,
            .height = native->height,
            .refresh = native->refresh,
            .transform = static_cast<int>(native->transform),
            .scale_milli = qRound(native->scale * 1000),
            .enabled = native->enabled,
            .in_layout = layout != nullptr,
        };
    }

    if (!outputs.isEmpty()) {
        auto *output = outputs.constFirst()->output();
        const auto *item = WOutputItem::getOutputItem(output);
        state.enabled = output->isEnabled();
        state.transform = static_cast<int>(output->orientation());
        state.scale_milli = static_cast<int>(output->scale() * 1000.0f);
        state.width = output->handle()->width;
        if (item) {
            state.x = static_cast<int>(item->x());
            state.y = static_cast<int>(item->y());
        }
        if (auto *outputHelper = WaylandServer::instance()->window()->getOutputHelper(outputs.constFirst()->screenViewport())) {
            const auto pending = outputHelper->extraState();
            state.pending_state = pending ? 1 : 0;
            if (pending) {
                state.pending_transform = static_cast<int>(pending->transform);
                state.pending_scale_milli = static_cast<int>(pending->scale * 1000.0f);
            }
        }
    }
    state.request_count = g_requestCount;
    state.last_request_test = g_lastRequestTest;
    state.last_request_transform = g_lastRequestTransform;
    state.last_request_scale_milli = g_lastRequestScaleMilli;

    *static_cast<output_management_server_state *>(data) = state;
}
