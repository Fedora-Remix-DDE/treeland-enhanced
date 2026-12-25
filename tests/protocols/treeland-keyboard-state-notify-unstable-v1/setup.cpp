// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
#include "treeland-keyboard-state-notify-unstable-v1.h"
#include "modules/keyboard-state-notify/keyboardstatenotifymanagerinterfacev1.h"
#include "server-bridge.h"
#include "core/waylandserver.h"

#include <wbackend.h>
#include <wserver.h>

WAYLIB_SERVER_USE_NAMESPACE

namespace {
KeyboardStateWatcherV1 *g_latestWatcher = nullptr;
}

void protocol_test_setup(WaylandServer *server)
{
    add_headless_output(server->backend(), false);

    auto *manager = server->backend()->server()->findInterface<TreelandKeyboardStateNotifyManagerInterfaceV1>();
    Q_ASSERT(manager);
    QObject::connect(manager,
                     &TreelandKeyboardStateNotifyManagerInterfaceV1::keyboardStateWatcherCreated,
                     server,
                     [](KeyboardStateWatcherV1 *watcher) {
                         g_latestWatcher = watcher;
                         QObject::connect(watcher, &QObject::destroyed, [watcher]() {
                             if (g_latestWatcher == watcher)
                                 g_latestWatcher = nullptr;
                         });
                     });
}

extern "C" void keyboard_state_notify_query_latest(void *data)
{
    auto *state = static_cast<struct keyboard_state_notify_test_state *>(data);
    *state = {};
    if (!g_latestWatcher)
        return;
    state->watcher_valid = 1;
    state->seat_valid = g_latestWatcher->seat() != nullptr;
    state->wseat_valid = g_latestWatcher->wSeat() != nullptr;
}
