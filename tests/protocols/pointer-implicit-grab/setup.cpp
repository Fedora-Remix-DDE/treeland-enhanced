// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
#include "pointer-implicit-grab.h"
#include "server-bridge.h"
#include "core/shellhandler.h"
#include "core/waylandserver.h"
#include "surface/surfacewrapper.h"

#include <wbackend.h>
#include <winputdevice.h>
#include <woutputrenderwindow.h>
#include <wseat.h>
#include <wsurfaceitem.h>
#include <wlr_all.h>

#include <QCoreApplication>
#include <QHoverEvent>
#include <QPointer>
#include <QPointingDevice>
#include <QPointF>
#include <QQuickItem>

WAYLIB_SERVER_USE_NAMESPACE

namespace {
QPointer<SurfaceWrapper> g_wrapper;
wlr_pointer *g_pointer = nullptr;
const QPointingDevice *g_qtPointerDevice = nullptr;
uint32_t g_timestamp = 100;

constexpr int ProbeX = 20;
constexpr int ProbeY = 20;
constexpr int ProbeWidth = 120;
constexpr int ProbeHeight = 80;

class HoverProbeItem : public QQuickItem
{
public:
    explicit HoverProbeItem(QQuickItem *parent = nullptr)
        : QQuickItem(parent)
    {
        setAcceptHoverEvents(true);
        setAcceptedMouseButtons(Qt::NoButton);
    }

protected:
    void hoverEnterEvent(QHoverEvent *) override {}
    void hoverMoveEvent(QHoverEvent *) override {}
    void hoverLeaveEvent(QHoverEvent *) override {}
};
}

void protocol_test_setup(WaylandServer *server)
{
    add_headless_output(server->backend(), false);
    attach_test_pointer_device(server);

    const auto devices = server->seat()->deviceList();
    for (auto *dev : devices) {
        if (dev->type() == WInputDevice::Type::Pointer) {
            g_pointer = wlr_pointer_from_input_device(dev->handle());
            g_qtPointerDevice = qobject_cast<QPointingDevice *>(dev->qtDevice());
            break;
        }
    }
    Q_CHECK_PTR(g_pointer);

    auto *probe = new HoverProbeItem(server->window()->contentItem());
    probe->setX(ProbeX);
    probe->setY(ProbeY);
    probe->setWidth(ProbeWidth);
    probe->setHeight(ProbeHeight);
    probe->setZ(1e6);

    QObject::connect(server->shellHandler(),
                     &ShellHandler::surfaceWrapperAdded,
                     server,
                     [](SurfaceWrapper *wrapper) {
                         if (wrapper->type() == SurfaceWrapper::Type::XdgToplevel)
                             g_wrapper = wrapper;
                     });
}

void pointer_implicit_grab_read_geometry(void *data)
{
    auto *state = static_cast<struct pointer_implicit_grab_geometry *>(data);
    state->valid = 0;
    if (!g_wrapper || !g_wrapper->surfaceItem())
        return;

    auto *item = g_wrapper->surfaceItem();
    if (item->width() <= 0 || item->height() <= 0)
        return;

    const QPointF center = item->mapToScene(QPointF(item->width() / 2.0, item->height() / 2.0));
    const QRectF surfaceRect(item->mapToScene(QPointF(0, 0)),
                             QSizeF(item->width(), item->height()));
    const QPointF probeCenter(ProbeX + ProbeWidth / 2.0, ProbeY + ProbeHeight / 2.0);
    if (surfaceRect.contains(probeCenter))
        return;

    state->valid = 1;
    state->x = qRound(center.x());
    state->y = qRound(center.y());
    state->probe_x = ProbeX + ProbeWidth / 2;
    state->probe_y = ProbeY + ProbeHeight / 2;
}

void pointer_implicit_grab_warp_pointer(void *data)
{
    auto *warp = static_cast<struct pointer_implicit_grab_warp *>(data);
    WaylandServer::instance()->setCursorPosition(QPointF(warp->x, warp->y));
}

void pointer_implicit_grab_send_button(void *data)
{
    auto *request = static_cast<struct pointer_implicit_grab_button *>(data);
    if (!g_pointer)
        return;
    wlr_pointer_button_event event {};
    event.pointer = g_pointer;
    event.time_msec = ++g_timestamp;
    event.button = request->button;
    event.state = request->pressed ? WL_POINTER_BUTTON_STATE_PRESSED
                                   : WL_POINTER_BUTTON_STATE_RELEASED;
    wl_signal_emit_mutable(&g_pointer->events.button, &event);
    wl_signal_emit_mutable(&g_pointer->events.frame, g_pointer);
}

static void sendHoverEvent(QEvent::Type type)
{
    if (!g_wrapper || !g_wrapper->surfaceItem() || !g_qtPointerDevice)
        return;
    auto *eventItem = g_wrapper->surfaceItem()->eventItem();
    if (!eventItem)
        return;
    const QPointF pos = type == QEvent::HoverLeave
        ? QPointF(-1, -1)
        : QPointF(eventItem->width() / 2.0, eventItem->height() / 2.0);
    const QPointF oldPos = type == QEvent::HoverLeave
        ? QPointF(eventItem->width() / 2.0, eventItem->height() / 2.0)
        : QPointF(-1, -1);
    QHoverEvent event(type, pos, pos, oldPos, Qt::NoModifier, g_qtPointerDevice);
    QCoreApplication::sendEvent(eventItem, &event);
}

void pointer_implicit_grab_send_hover_leave(void *)
{
    sendHoverEvent(QEvent::HoverLeave);
}

void pointer_implicit_grab_send_hover_enter(void *)
{
    sendHoverEvent(QEvent::HoverEnter);
}
