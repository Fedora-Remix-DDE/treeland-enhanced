// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-3.0-only
#include "modules/layer-shell-extension/layershellextensionmanagerinterfacev1.h"
#include "core/waylandserver.h"
#include "server-bridge.h"

#include <QPointer>

#include <wbackend.h>

namespace {
QPointer<LayerShellExtensionObjectV1> g_lastObject;
}

void protocol_test_setup(WaylandServer *server)
{
    auto *manager = find_server_interface<LayerShellExtensionManagerInterfaceV1>(server);
    Q_ASSERT(manager);
    add_headless_output(server->backend(), false);
    QObject::connect(manager,
                     &LayerShellExtensionManagerInterfaceV1::objectCreated,
                     [](LayerShellExtensionObjectV1 *object) {
                         g_lastObject = object;
                     });
}

extern "C" void lse_query_object_alive(void *data)
{
    *static_cast<int *>(data) = g_lastObject ? 1 : 0;
}
