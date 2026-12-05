// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
#include "wayland-cursor-shape-v1.h"
#include "server-bridge.h"
#include "core/shellhandler.h"
#include "core/waylandserver.h"
#include "surface/surfacewrapper.h"

#include <wbackend.h>
#include <wglobal.h>
#include <wseat.h>
#include <wsurfaceitem.h>

#include <QPointer>
#include <QPointF>
#include <QtMath>

WAYLIB_SERVER_USE_NAMESPACE

namespace {
QPointer<SurfaceWrapper> g_wrapper;

constexpr int OutsideDistance = 300;
}

void protocol_test_setup(WaylandServer *server)
{
    add_headless_output(server->backend(), false);
    attach_test_pointer_device(server);

    QObject::connect(server->shellHandler(),
                     &ShellHandler::surfaceWrapperAdded,
                     server,
                     [](SurfaceWrapper *wrapper) {
                         if (wrapper->type() == SurfaceWrapper::Type::XdgToplevel)
                             g_wrapper = wrapper;
                     });
}

void cursor_shape_read_geometry(void *data)
{
    auto *state = static_cast<struct cursor_shape_geometry *>(data);
    state->valid = 0;
    if (!g_wrapper || !g_wrapper->surfaceItem())
        return;

    auto *item = g_wrapper->surfaceItem();
    if (item->width() <= 0 || item->height() <= 0)
        return;

    const QPointF center = item->mapToScene(QPointF(item->width() / 2.0, item->height() / 2.0));
    const int halfWidth = qCeil(item->width() / 2.0);
    const bool roomOnTheRight = center.x() + halfWidth + OutsideDistance < 1920 - 10;
    state->valid = 1;
    state->x = qRound(center.x());
    state->y = qRound(center.y());
    state->outside_x = roomOnTheRight ? qRound(center.x()) + halfWidth + OutsideDistance
                                      : qRound(center.x()) - halfWidth - OutsideDistance;
    state->outside_y = state->y;
}

void cursor_shape_warp_pointer(void *data)
{
    auto *warp = static_cast<struct cursor_shape_warp *>(data);
    WaylandServer::instance()->setCursorPosition(QPointF(warp->x, warp->y));
}

void cursor_shape_read_server_state(void *data)
{
    auto *state = static_cast<struct cursor_shape_server_state *>(data);
    auto *seat = WaylandServer::instance()->seat();
    if (!seat)
        return;
    state->requested_shape = static_cast<int>(seat->requestedCursorShape());
    state->has_cursor_surface = seat->requestedCursorSurface() != nullptr ? 1 : 0;
    state->default_shape = static_cast<int>(WGlobal::CursorShape::Default);
    state->pointer_shape = static_cast<int>(WGlobal::CursorShape::Pointer);
    state->text_shape = static_cast<int>(WGlobal::CursorShape::Text);
}
