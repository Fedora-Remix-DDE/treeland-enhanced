/*
 * Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
 */
#ifndef WAYLAND_CURSOR_SHAPE_TEST_H
#define WAYLAND_CURSOR_SHAPE_TEST_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Geometry of the mapped client toplevel, computed on the compositor thread.
 * The client warps the pointer into it through WaylandServer::setCursorPosition
 * so wl_pointer.enter delivers a real serial that cursor-shape requests must
 * match.
 */
struct cursor_shape_geometry {
	int valid;
	int x;
	int y;
	int outside_x;
	int outside_y;
};

struct cursor_shape_warp {
	int x;
	int y;
};

/*
 * Production WSeat state after the requests above. requested_shape is
 * WGlobal::CursorShape as an int; default/pointer/text are the same enum's
 * values for comparison from the C client.
 */
struct cursor_shape_server_state {
	int requested_shape;
	int has_cursor_surface;
	int default_shape;
	int pointer_shape;
	int text_shape;
};

void cursor_shape_read_geometry(void *data);
void cursor_shape_warp_pointer(void *data);
void cursor_shape_read_server_state(void *data);

#ifdef __cplusplus
}
#endif

#endif /* WAYLAND_CURSOR_SHAPE_TEST_H */
