/*
 * Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
 *
 * Coverage level E (end-to-end): a mapped toplevel receives a real
 * wl_pointer.enter serial through the production cursor warp path.  The client
 * then sends cursor-shape and cursor-surface requests with invalid, stale and
 * valid serials and reads back the production WSeat cursor state.  Only
 * requests matching the latest enter serial may change the cursor.
 */

#include "wayland-cursor-shape-v1.h"
#include "client-connection.h"
#include "server-bridge-api.h"
#include "cursor-shape-v1-client-protocol.h"
#include "xdg-toplevel-client.h"

#include <string.h>
#include <errno.h>

#define CURSOR_SHAPE_PUMP_ROUNDTRIPS 20
#define CURSOR_SHAPE_SURFACE_SIZE 200

struct pointer_probe {
	struct wl_surface *surface;
	unsigned enter_count;
	unsigned leave_count;
	uint32_t enter_serial;
};

static void pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial,
			  struct wl_surface *surface, wl_fixed_t surface_x, wl_fixed_t surface_y)
{
	(void)pointer;
	(void)surface_x;
	(void)surface_y;
	struct pointer_probe *probe = data;
	probe->enter_count++;
	probe->enter_serial = serial;
	probe->surface = surface;
}

static void pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial,
			  struct wl_surface *surface)
{
	(void)pointer;
	(void)serial;
	(void)surface;
	struct pointer_probe *probe = data;
	probe->leave_count++;
}

static void pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time,
			   wl_fixed_t surface_x, wl_fixed_t surface_y)
{
	(void)data;
	(void)pointer;
	(void)time;
	(void)surface_x;
	(void)surface_y;
}

static void pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial,
			   uint32_t time, uint32_t button, uint32_t state)
{
	(void)data;
	(void)pointer;
	(void)serial;
	(void)time;
	(void)button;
	(void)state;
}

static void pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time,
			 uint32_t axis, wl_fixed_t value)
{
	(void)data;
	(void)pointer;
	(void)time;
	(void)axis;
	(void)value;
}

static void pointer_frame(void *data, struct wl_pointer *pointer)
{
	(void)data;
	(void)pointer;
}

static void pointer_axis_source(void *data, struct wl_pointer *pointer, uint32_t axis_source)
{
	(void)data;
	(void)pointer;
	(void)axis_source;
}

static void pointer_axis_stop(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis)
{
	(void)data;
	(void)pointer;
	(void)time;
	(void)axis;
}

static void pointer_axis_discrete(void *data, struct wl_pointer *pointer, uint32_t axis,
				  int32_t discrete)
{
	(void)data;
	(void)pointer;
	(void)axis;
	(void)discrete;
}

static void pointer_axis_value120(void *data, struct wl_pointer *pointer, uint32_t axis,
				  int32_t value120)
{
	(void)data;
	(void)pointer;
	(void)axis;
	(void)value120;
}

static void pointer_axis_relative_direction(void *data, struct wl_pointer *pointer,
					    uint32_t axis, uint32_t direction)
{
	(void)data;
	(void)pointer;
	(void)axis;
	(void)direction;
}

static const struct wl_pointer_listener pointer_listener = {
	.enter = pointer_enter,
	.leave = pointer_leave,
	.motion = pointer_motion,
	.button = pointer_button,
	.axis = pointer_axis,
	.frame = pointer_frame,
	.axis_source = pointer_axis_source,
	.axis_stop = pointer_axis_stop,
	.axis_discrete = pointer_axis_discrete,
	.axis_value120 = pointer_axis_value120,
	.axis_relative_direction = pointer_axis_relative_direction,
};

static int read_geometry(struct cursor_shape_geometry *state)
{
	return TEST_READ_SERVER(cursor_shape_read_geometry, state,
		"cursor-shape: failed to read mapped geometry");
}

static int warp_pointer(int x, int y)
{
	struct cursor_shape_warp warp = { .x = x, .y = y };
	if (!invoke_on_server_thread(cursor_shape_warp_pointer, &warp)) {
		TEST_ERROR("cursor-shape: failed to warp pointer\n");
		return 1;
	}
	return 0;
}

static int read_server(struct cursor_shape_server_state *state)
{
	return TEST_READ_SERVER(cursor_shape_read_server_state, state,
		"cursor-shape: failed to read WSeat cursor state");
}

int protocol_test_run(const char *socket_name)
{
	struct client_connection conn;
	if (!client_connect(&conn, socket_name)) {
		TEST_ERROR("cursor-shape: connect failed\n");
		return 1;
	}

	struct client_pointer_seat pointer_seat = { 0 };
	if (!client_bind_pointer_seat(&conn, wl_seat_interface.version, &pointer_seat)) {
		TEST_ERROR("cursor-shape: no pointer-capable wl_seat\n");
		client_disconnect(&conn);
		return 1;
	}
	struct wl_pointer *pointer = pointer_seat.pointer;

	struct pointer_probe probe = { 0 };
	wl_pointer_add_listener(pointer, &pointer_listener, &probe);

	struct xdg_toplevel_client tc;
	if (!xdg_toplevel_client_create_with_solid_buffer(&conn, &tc,
							  CURSOR_SHAPE_SURFACE_SIZE,
							  CURSOR_SHAPE_SURFACE_SIZE,
							  0xff00ff00u)) {
		TEST_ERROR("cursor-shape: failed to map toplevel\n");
		client_pointer_seat_destroy(&pointer_seat);
		client_disconnect(&conn);
		return 1;
	}

	struct cursor_shape_geometry geometry = { 0 };
	int failed = 0;
	for (int i = 0; i < CURSOR_SHAPE_PUMP_ROUNDTRIPS; ++i) {
		if (read_geometry(&geometry)) {
			failed = 1;
			break;
		}
		if (geometry.valid)
			break;
		if (wl_display_roundtrip(conn.display) < 0) {
			TEST_ERROR("cursor-shape: roundtrip failed\n");
			failed = 1;
			break;
		}
	}
	if (!failed && !geometry.valid) {
		TEST_ERROR("cursor-shape: no mapped XdgToplevel surface\n");
		failed = 1;
	}
	if (!failed && warp_pointer(geometry.x, geometry.y)) {
		failed = 1;
	}
	for (int i = 0; !failed && i < CURSOR_SHAPE_PUMP_ROUNDTRIPS && probe.enter_count == 0; ++i) {
		if (wl_display_roundtrip(conn.display) < 0) {
			TEST_ERROR("cursor-shape: roundtrip failed\n");
			failed = 1;
		}
	}
	if (!failed && (probe.enter_count == 0 || probe.enter_serial == 0 || probe.surface != tc.surface)) {
		TEST_ERROR("cursor-shape: no valid wl_pointer.enter serial\n");
		failed = 1;
	}

	struct wp_cursor_shape_manager_v1 *manager =
		client_bind(&conn, wp_cursor_shape_manager_v1_interface.name,
			    &wp_cursor_shape_manager_v1_interface,
			    wp_cursor_shape_manager_v1_interface.version);
	if (manager == NULL) {
		TEST_ERROR("cursor-shape: failed to bind manager: %s\n", strerror(errno));
		failed = 1;
	}
	struct wp_cursor_shape_device_v1 *device = NULL;
	if (!failed) {
		device = wp_cursor_shape_manager_v1_get_pointer(manager, pointer);
		if (device == NULL) {
			TEST_ERROR("cursor-shape: get_pointer returned NULL\n");
			failed = 1;
		}
	}

	struct cursor_shape_server_state state = { 0 };
	if (!failed && read_server(&state)) {
		failed = 1;
	}
	const int initial_shape = state.requested_shape;
	const uint32_t enter_serial = probe.enter_serial;
	uint32_t current_enter_serial = enter_serial;

	/* Serial 0 is not the enter serial: the request must be ignored. */
	if (!failed) {
		wp_cursor_shape_device_v1_set_shape(device, 0,
						    WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER);
		wl_display_roundtrip(conn.display);
		if (read_server(&state)) {
			failed = 1;
		} else if (state.requested_shape != initial_shape) {
			TEST_ERROR("cursor-shape: invalid serial 0 changed shape from %d to %d\n",
				   initial_shape, state.requested_shape);
			failed = 1;
		}
	}

	/* The latest wl_pointer.enter serial is valid. */
	if (!failed) {
		wp_cursor_shape_device_v1_set_shape(device, enter_serial,
						    WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER);
		wl_display_roundtrip(conn.display);
		if (read_server(&state)) {
			failed = 1;
		} else if (state.requested_shape != state.pointer_shape) {
			TEST_ERROR("cursor-shape: valid enter serial did not set POINTER (%d != %d)\n",
				   state.requested_shape, state.pointer_shape);
			failed = 1;
		}
	}

	/* A stale/invalid serial must not override the accepted shape. */
	if (!failed) {
		const int accepted = state.requested_shape;
		wp_cursor_shape_device_v1_set_shape(device, 0,
						    WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT);
		wl_display_roundtrip(conn.display);
		if (read_server(&state)) {
			failed = 1;
		} else if (state.requested_shape != accepted) {
			TEST_ERROR("cursor-shape: invalid serial changed shape from %d to %d\n",
				   accepted, state.requested_shape);
			failed = 1;
		}
	}

	/* A new valid shape replaces the previous one. */
	if (!failed) {
		wp_cursor_shape_device_v1_set_shape(device, enter_serial,
						    WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT);
		wl_display_roundtrip(conn.display);
		if (read_server(&state)) {
			failed = 1;
		} else if (state.requested_shape != state.text_shape) {
			TEST_ERROR("cursor-shape: valid enter serial did not set TEXT (%d != %d)\n",
				   state.requested_shape, state.text_shape);
			failed = 1;
		}
	}

	/* Leaving and re-entering the surface produces a new enter serial.  The
	 * previous enter serial is stale and must no longer change the cursor. */
	if (!failed) {
		if (warp_pointer(geometry.outside_x, geometry.outside_y)) {
			failed = 1;
		}
	}
	if (!failed) {
		for (int i = 0; i < CURSOR_SHAPE_PUMP_ROUNDTRIPS && probe.leave_count == 0; ++i) {
			if (wl_display_roundtrip(conn.display) < 0) {
				TEST_ERROR("cursor-shape: roundtrip failed\n");
				failed = 1;
			}
		}
		if (probe.leave_count == 0) {
			TEST_ERROR("cursor-shape: pointer did not leave the toplevel\n");
			failed = 1;
		}
	}
	if (!failed) {
		const unsigned enters_before = probe.enter_count;
		if (warp_pointer(geometry.x, geometry.y)) {
			failed = 1;
		} else {
			for (int i = 0; i < CURSOR_SHAPE_PUMP_ROUNDTRIPS
					     && probe.enter_count == enters_before; ++i) {
				if (wl_display_roundtrip(conn.display) < 0) {
					TEST_ERROR("cursor-shape: roundtrip failed\n");
					failed = 1;
					break;
				}
			}
			if (probe.enter_count <= enters_before || probe.enter_serial == enter_serial
			    || probe.surface != tc.surface) {
				TEST_ERROR("cursor-shape: re-enter did not produce a new serial\n");
				failed = 1;
			}
		}
	}
	if (!failed) {
		current_enter_serial = probe.enter_serial;
		wp_cursor_shape_device_v1_set_shape(device, enter_serial,
						    WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
		wl_display_roundtrip(conn.display);
		if (read_server(&state)) {
			failed = 1;
		} else if (state.requested_shape != state.text_shape) {
			TEST_ERROR("cursor-shape: stale enter serial changed shape from %d to %d\n",
				   state.text_shape, state.requested_shape);
			failed = 1;
		}
		if (!failed) {
			wp_cursor_shape_device_v1_set_shape(device, current_enter_serial,
							    WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER);
			wl_display_roundtrip(conn.display);
			if (read_server(&state)) {
				failed = 1;
			} else if (state.requested_shape != state.pointer_shape) {
				TEST_ERROR("cursor-shape: new enter serial did not set POINTER (%d != %d)\n",
					   state.requested_shape, state.pointer_shape);
				failed = 1;
			}
		}
	}

	/* wl_pointer.set_cursor must validate the current enter serial too. */
	struct wl_surface *cursor_surface = NULL;
	if (!failed) {
		cursor_surface = wl_compositor_create_surface(tc.compositor);
		if (!cursor_surface) {
			TEST_ERROR("cursor-shape: failed to create cursor surface\n");
			failed = 1;
		}
	}
	if (!failed) {
		wl_pointer_set_cursor(pointer, 0, cursor_surface, 0, 0);
		wl_display_roundtrip(conn.display);
		if (read_server(&state)) {
			failed = 1;
		} else if (state.has_cursor_surface) {
			TEST_ERROR("cursor-shape: set_cursor with serial 0 was accepted\n");
			failed = 1;
		}
	}
	if (!failed) {
		wl_pointer_set_cursor(pointer, enter_serial, cursor_surface, 0, 0);
		wl_display_roundtrip(conn.display);
		if (read_server(&state)) {
			failed = 1;
		} else if (state.has_cursor_surface) {
			TEST_ERROR("cursor-shape: set_cursor with stale serial was accepted\n");
			failed = 1;
		}
	}
	if (!failed) {
		wl_pointer_set_cursor(pointer, current_enter_serial, cursor_surface, 0, 0);
		wl_display_roundtrip(conn.display);
		if (read_server(&state)) {
			failed = 1;
		} else if (!state.has_cursor_surface) {
			TEST_ERROR("cursor-shape: set_cursor with enter serial was ignored\n");
			failed = 1;
		}
	}

	if (cursor_surface)
		wl_surface_destroy(cursor_surface);
	if (device)
		wp_cursor_shape_device_v1_destroy(device);
	if (manager)
		wp_cursor_shape_manager_v1_destroy(manager);
	xdg_toplevel_client_destroy(&tc);
	client_pointer_seat_destroy(&pointer_seat);
	client_disconnect(&conn);
	return failed;
}
