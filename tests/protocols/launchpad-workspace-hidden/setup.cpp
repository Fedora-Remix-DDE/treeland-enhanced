// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "launchpad-workspace-hidden.h"

#include "core/rootsurfacecontainer.h"
#include "core/shellhandler.h"
#include "core/waylandserver.h"
#include "output/output.h"
#include "server-bridge.h"
#include "surface/surfacewrapper.h"
#include "workspace/workspace.h"

#include <wbackend.h>
#include <wlayersurface.h>
#include <woutput.h>

#include <QMetaObject>
#include <QPointer>

WAYLIB_SERVER_USE_NAMESPACE

namespace {

QList<QPointer<SurfaceWrapper>> g_windows;
QPointer<SurfaceWrapper> g_launchpad;
QPointer<SurfaceWrapper> g_panel;

int outputIndex(WaylandServer *server, Output *output)
{
    if (!server || !output)
        return -1;
    const auto &outputs = server->rootSurfaceContainer()->outputs();
    for (int i = 0; i < outputs.size(); ++i) {
        if (outputs.at(i) == output)
            return i;
    }
    return -1;
}

void onSurfaceWrapperAdded(SurfaceWrapper *wrapper)
{
    if (!wrapper)
        return;

    if (wrapper->type() == SurfaceWrapper::Type::Layer) {
        if (wrapper->isLaunchpad()) {
            g_launchpad = wrapper;
        } else {
            auto *layer = qobject_cast<WLayerSurface *>(wrapper->shellSurface());
            if (layer && layer->scope() == QStringLiteral("test-panel"))
                g_panel = wrapper;
        }
    } else if (wrapper->type() == SurfaceWrapper::Type::XdgToplevel) {
        g_windows.append(wrapper);
    }
}

void onSurfaceWrapperAboutToRemove(SurfaceWrapper *wrapper)
{
    if (wrapper == g_launchpad)
        g_launchpad = nullptr;
    if (wrapper == g_panel)
        g_panel = nullptr;
    for (auto &window : g_windows) {
        if (window == wrapper)
            window = nullptr;
    }
}

} // namespace

void protocol_test_setup(WaylandServer *server)
{
    if (!server || !server->backend())
        return;

    // This target asserts the compositor-side presentation state; effect and
    // pixel coverage lives in test_effect_blur on GLES2/Vulkan. Keep the
    // headless Pixman scene from rendering the full QML launchpad cover during
    // the rapid map/unmap/destroy transitions this test drives.
    server->disableRender();

    // The protocol harness already starts one headless output; add a second
    // so hiding can be proven scoped to the output with a launchpad cover
    // instead of blanking every display.
    add_headless_output(server->backend(), false, 1280, 720);

    QObject::connect(server->shellHandler(),
                     &ShellHandler::surfaceWrapperAdded,
                     server,
                     onSurfaceWrapperAdded);
    QObject::connect(server->shellHandler(),
                     &ShellHandler::surfaceWrapperAboutToRemove,
                     server,
                     onSurfaceWrapperAboutToRemove);
}

extern "C" void launchpad_visibility_read(void *data)
{
    auto *state = static_cast<launchpad_visibility_state *>(data);
    *state = {};

    auto *server = WaylandServer::instance();
    if (!server)
        return;
    auto *root = server->rootSurfaceContainer();
    if (!root)
        return;

    state->output_count = root->outputs().size();
    auto *workspace = server->workspace();
    state->workspace_opacity_percent = workspace
        ? qRound(workspace->opacity() * 100.0)
        : -1;

    if (g_launchpad && !g_launchpad->isAboutToRemove()) {
        state->launchpad_exists = 1;
        state->launchpad_visible = g_launchpad->isVisible() ? 1 : 0;
        state->launchpad_cover_enabled = g_launchpad->coverEnabled() ? 1 : 0;
    }
    if (g_panel && !g_panel->isAboutToRemove()) {
        state->panel_exists = 1;
        state->panel_hidden = g_panel->hideByLaunchpad() ? 1 : 0;
        state->panel_visible = g_panel->isVisible() ? 1 : 0;
    }

    for (int i = 0; i < g_windows.size() && i < LAUNCHPAD_MAX_WINDOWS; ++i) {
        auto *window = g_windows.at(i).data();
        auto &out = state->windows[i];
        if (!window || window->isAboutToRemove()) {
            out.output = -1;
            continue;
        }
        ++state->window_count;
        out.exists = 1;
        out.hidden = window->hideByLaunchpad() ? 1 : 0;
        out.visible = window->isVisible() ? 1 : 0;
        out.output = outputIndex(server, window->ownsOutput());
    }
}

extern "C" void launchpad_move_window(void *data)
{
    auto *request = static_cast<launchpad_move_request *>(data);
    auto *server = WaylandServer::instance();
    if (!server || !request || request->window_index < 0
        || request->window_index >= g_windows.size()) {
        return;
    }
    auto *window = g_windows.at(request->window_index).data();
    auto *root = server->rootSurfaceContainer();
    if (!window || !root || request->output_index < 0
        || request->output_index >= root->outputs().size()) {
        return;
    }
    Output *output = root->outputs().at(request->output_index);
    if (!output || !output->output())
        return;
    const QRectF target = output->geometry();
    window->setPositionAutomatic(false);
    window->setPosition(target.center() - QPointF(window->width(), window->height()) / 2.0);
}

extern "C" void launchpad_lock_enter(void *data)
{
    Q_UNUSED(data);
    if (auto *server = WaylandServer::instance())
        server->prepareLockScreenTransition();
}

extern "C" void launchpad_lock_leave(void *data)
{
    Q_UNUSED(data);
    if (auto *server = WaylandServer::instance())
        server->finishLockScreenTransition();
}
