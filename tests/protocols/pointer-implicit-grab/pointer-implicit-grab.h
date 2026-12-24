/*
 * Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
 */
#ifndef POINTER_IMPLICIT_GRAB_TEST_H
#define POINTER_IMPLICIT_GRAB_TEST_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct pointer_implicit_grab_geometry {
	int valid;
	int x; /* point inside the mapped toplevel */
	int y;
	int probe_x; /* point over a compositor QML hover item */
	int probe_y;
};

struct pointer_implicit_grab_warp {
	int x;
	int y;
};

struct pointer_implicit_grab_button {
	uint32_t button;
	int pressed;
};

void pointer_implicit_grab_read_geometry(void *data);
void pointer_implicit_grab_warp_pointer(void *data);
void pointer_implicit_grab_send_button(void *data);
void pointer_implicit_grab_send_hover_leave(void *data);
void pointer_implicit_grab_send_hover_enter(void *data);

#ifdef __cplusplus
}
#endif

#endif /* POINTER_IMPLICIT_GRAB_TEST_H */
