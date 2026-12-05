/*
 * Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
 *
 * Coverage level E: while a pointer button is held on a client surface, a Qt
 * hover-target change (moving over a compositor QML overlay) must not clear
 * wl_pointer focus.  The pressed client keeps the implicit grab and receives
 * the physical release; only afterwards does focus follow the pointer.
 */

#include "pointer-implicit-grab.h"
#include "client-connection.h"
#include "server-bridge-api.h"
#include "xdg-toplevel-client.h"

#include <linux/input-event-codes.h>
#include <errno.h>
#include <string.h>

#define POINTER_IMPLICIT_GRAB_PUMP_ROUNDTRIPS 20
#define POINTER_IMPLICIT_GRAB_SURFACE_SIZE 200

struct pointer_probe {
	struct wl_surface *surface;
	unsigned enter_count;
	unsigned leave_count;
	unsigned press_count;
	unsigned release_count;
	unsigned leave_after_release;
	uint32_t enter_serial;
	int button_down;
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
	if (probe->release_count > 0)
		probe->leave_after_release = 1;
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
	(void)pointer;
	(void)serial;
	(void)time;
	struct pointer_probe *probe = data;
	if (button != BTN_LEFT)
		return;
	if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
		probe->press_count++;
		probe->button_down = 1;
	} else if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
		probe->release_count++;
		probe->button_down = 0;
	}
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

static int read_geometry(struct pointer_implicit_grab_geometry *state)
{
	return TEST_READ_SERVER(pointer_implicit_grab_read_geometry, state,
		"pointer-implicit-grab: failed to read mapped geometry");
}

static int warp_pointer(int x, int y)
{
	struct pointer_implicit_grab_warp warp = { .x = x, .y = y };
	if (!invoke_on_server_thread(pointer_implicit_grab_warp_pointer, &warp)) {
		TEST_ERROR("pointer-implicit-grab: failed to warp pointer\n");
		return 1;
	}
	return 0;
}

static int send_button(uint32_t button, int pressed)
{
	struct pointer_implicit_grab_button request = {
		.button = button,
		.pressed = pressed,
	};
	if (!invoke_on_server_thread(pointer_implicit_grab_send_button, &request)) {
		TEST_ERROR("pointer-implicit-grab: failed to send pointer button\n");
		return 1;
	}
	return 0;
}

static int send_hover_leave(void)
{
	if (!invoke_on_server_thread(pointer_implicit_grab_send_hover_leave, NULL)) {
		TEST_ERROR("pointer-implicit-grab: failed to send hover leave\n");
		return 1;
	}
	return 0;
}

static int send_hover_enter(void)
{
	if (!invoke_on_server_thread(pointer_implicit_grab_send_hover_enter, NULL)) {
		TEST_ERROR("pointer-implicit-grab: failed to send hover enter\n");
		return 1;
	}
	return 0;
}

static void pump(struct wl_display *display, unsigned *counter, unsigned target)
{
	for (int i = 0; i < POINTER_IMPLICIT_GRAB_PUMP_ROUNDTRIPS && *counter < target; ++i) {
		if (wl_display_roundtrip(display) < 0)
			return;
	}
}

int protocol_test_run(const char *socket_name)
{
	struct client_connection conn;
	if (!client_connect(&conn, socket_name)) {
		TEST_ERROR("pointer-implicit-grab: connect failed: %s\n", strerror(errno));
		return 1;
	}

	struct client_pointer_seat pointer_seat = { 0 };
	if (!client_bind_pointer_seat(&conn, wl_seat_interface.version, &pointer_seat)) {
		TEST_ERROR("pointer-implicit-grab: no pointer-capable wl_seat\n");
		client_disconnect(&conn);
		return 1;
	}

	struct pointer_probe probe = { 0 };
	wl_pointer_add_listener(pointer_seat.pointer, &pointer_listener, &probe);

	struct xdg_toplevel_client tc;
	if (!xdg_toplevel_client_create_with_solid_buffer(&conn, &tc,
							  POINTER_IMPLICIT_GRAB_SURFACE_SIZE,
							  POINTER_IMPLICIT_GRAB_SURFACE_SIZE,
							  0xff00ff00u)) {
		TEST_ERROR("pointer-implicit-grab: create toplevel failed\n");
		client_pointer_seat_destroy(&pointer_seat);
		client_disconnect(&conn);
		return 1;
	}

	struct pointer_implicit_grab_geometry geometry = { 0 };
	int failed = 0;
	for (int i = 0; i < POINTER_IMPLICIT_GRAB_PUMP_ROUNDTRIPS; ++i) {
		if (read_geometry(&geometry)) {
			failed = 1;
			break;
		}
		if (geometry.valid)
			break;
		if (wl_display_roundtrip(conn.display) < 0) {
			TEST_ERROR("pointer-implicit-grab: roundtrip failed\n");
			failed = 1;
			break;
		}
	}
	if (!failed && !geometry.valid) {
		TEST_ERROR("pointer-implicit-grab: no mapped XdgToplevel surface\n");
		failed = 1;
	}

	if (!failed && warp_pointer(geometry.x, geometry.y)) {
		failed = 1;
	}
	if (!failed) {
		pump(conn.display, &probe.enter_count, 1);
		if (probe.enter_count < 1 || probe.enter_serial == 0
		    || probe.surface != tc.surface) {
			TEST_ERROR("pointer-implicit-grab: toplevel did not receive pointer focus\n");
			failed = 1;
		}
	}

	/* Press on the client surface. */
	if (!failed) {
		if (send_button(BTN_LEFT, 1)) {
			failed = 1;
		} else {
			pump(conn.display, &probe.press_count, 1);
			if (probe.press_count != 1 || !probe.button_down) {
				TEST_ERROR("pointer-implicit-grab: client did not receive press\n");
				failed = 1;
			}
		}
	}

	/* Move over the compositor QML overlay and deliver the HoverLeave that
	 * Qt produces when the hover target changes while a button is held.  The
	 * held button owns an implicit grab, so pointer focus must stay. */
	if (!failed) {
		const unsigned leaves_before = probe.leave_count;
		if (warp_pointer(geometry.probe_x, geometry.probe_y)
		    || send_hover_leave()) {
			failed = 1;
		} else {
			for (int i = 0; i < 4; ++i)
				wl_display_roundtrip(conn.display);
			if (probe.leave_count != leaves_before) {
				TEST_ERROR("pointer-implicit-grab: hover leave cleared pointer focus while pressed\n");
				failed = 1;
			}
		}
	}

	/* Physical release must still reach the pressed client, and only then
	 * focus leaves the surface. */
	if (!failed) {
		const unsigned leaves_before = probe.leave_count;
		if (send_button(BTN_LEFT, 0)) {
			failed = 1;
		} else {
			pump(conn.display, &probe.release_count, 1);
			pump(conn.display, &probe.leave_count, leaves_before + 1);
			if (probe.release_count != 1 || probe.button_down) {
				TEST_ERROR("pointer-implicit-grab: release was dropped (releases=%u)\n",
					   probe.release_count);
				failed = 1;
			} else if (probe.leave_count <= leaves_before) {
				TEST_ERROR("pointer-implicit-grab: focus did not follow pointer after release\n");
				failed = 1;
			} else if (!probe.leave_after_release) {
				TEST_ERROR("pointer-implicit-grab: leave arrived before release\n");
				failed = 1;
			}
		}
	}

	/* Re-enter, press, leave the surface and return to the same surface while
	 * still pressed: the deferred leave must be cancelled and the release
	 * must arrive without a leave. */
	if (!failed) {
		const unsigned enters_before = probe.enter_count;
		const unsigned leaves_before = probe.leave_count;
		if (warp_pointer(geometry.x, geometry.y)) {
			failed = 1;
		} else {
			pump(conn.display, &probe.enter_count, enters_before + 1);
			if (probe.enter_count <= enters_before) {
				TEST_ERROR("pointer-implicit-grab: failed to re-enter toplevel\n");
				failed = 1;
			}
		}
		if (!failed) {
			if (send_button(BTN_LEFT, 1)) {
				failed = 1;
			} else {
				pump(conn.display, &probe.press_count, 2);
				if (probe.press_count != 2) {
					TEST_ERROR("pointer-implicit-grab: second press not delivered\n");
					failed = 1;
				}
			}
		}
		if (!failed) {
			if (send_hover_leave() || send_hover_enter()) {
				failed = 1;
			} else {
				for (int i = 0; i < 4; ++i)
					wl_display_roundtrip(conn.display);
				if (probe.leave_count != leaves_before) {
					TEST_ERROR("pointer-implicit-grab: leave/re-enter while pressed changed focus\n");
					failed = 1;
				}
			}
		}
		if (!failed) {
			if (send_button(BTN_LEFT, 0)) {
				failed = 1;
			} else {
				pump(conn.display, &probe.release_count, 2);
				if (probe.release_count != 2 || probe.button_down) {
					TEST_ERROR("pointer-implicit-grab: second release dropped\n");
					failed = 1;
				} else if (probe.leave_count != leaves_before) {
					TEST_ERROR("pointer-implicit-grab: unexpected leave after returning to surface\n");
					failed = 1;
				}
			}
		}
	}

	xdg_toplevel_client_destroy(&tc);
	client_pointer_seat_destroy(&pointer_seat);
	client_disconnect(&conn);
	return failed;
}
