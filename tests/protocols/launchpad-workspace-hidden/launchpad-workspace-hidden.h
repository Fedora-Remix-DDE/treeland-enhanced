// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define LAUNCHPAD_MAX_WINDOWS 4
#define LAUNCHPAD_MAX_OUTPUTS 4

struct launchpad_window_state {
    int exists;
    int hidden; /* SurfaceWrapper::hideByLaunchpad() */
    int visible; /* QQuickItem::isVisible() */
    int output; /* index into root outputs, -1 when unknown */
};

struct launchpad_visibility_state {
    int output_count;
    int workspace_opacity_percent;
    int launchpad_exists;
    int launchpad_visible;
    int launchpad_cover_enabled;
    int panel_exists;
    int panel_hidden;
    int panel_visible;
    int window_count;
    struct launchpad_window_state windows[LAUNCHPAD_MAX_WINDOWS];
};

struct launchpad_move_request {
    int window_index;
    int output_index;
};

struct launchpad_probe_request {
    int window_index;
};

void launchpad_visibility_read(void *data);
void launchpad_move_window(void *data);
void launchpad_lock_enter(void *data);
void launchpad_lock_leave(void *data);

#ifdef __cplusplus
}
#endif
