// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "client-connection.h"
#include "launchpad-workspace-hidden.h"
#include "server-bridge-api.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-toplevel-client.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

struct layer_events {
    uint32_t serial;
    uint32_t width;
    uint32_t height;
    unsigned int configure;
    unsigned int closed;
};

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *layer,
                            uint32_t serial, uint32_t width, uint32_t height)
{
    (void)layer;
    struct layer_events *events = data;
    events->serial = serial;
    events->width = width;
    events->height = height;
    events->configure++;
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *layer)
{
    (void)layer;
    ((struct layer_events *)data)->closed++;
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

struct test_layer {
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer;
    struct wl_buffer *buffer;
    struct layer_events events;
    uint32_t buffer_width;
    uint32_t buffer_height;
};

static struct wl_buffer *make_buffer(struct wl_shm *shm, uint32_t width, uint32_t height,
                                    uint32_t argb)
{
    const uint32_t stride = width * 4;
    const size_t size = (size_t)stride * height;
    char name[64];
    snprintf(name, sizeof(name), "/treeland-launchpad-%d-%u", (int)getpid(), width);
    const int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0)
        return NULL;
    shm_unlink(name);
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        return NULL;
    }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        return NULL;
    }
    uint32_t *pixels = data;
    for (size_t i = 0; i < (size_t)width * height; ++i)
        pixels[i] = argb;
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int)size);
    struct wl_buffer *buffer = pool
        ? wl_shm_pool_create_buffer(pool, 0, (int)width, (int)height, (int)stride,
                                    WL_SHM_FORMAT_ARGB8888)
        : NULL;
    if (pool)
        wl_shm_pool_destroy(pool);
    munmap(data, size);
    close(fd);
    return buffer;
}

static int map_layer(struct client_connection *connection, struct wl_compositor *compositor,
                     struct wl_shm *shm, struct zwlr_layer_shell_v1 *shell,
                     const char *scope, uint32_t width, uint32_t height, uint32_t argb,
                     struct test_layer *out)
{
    memset(out, 0, sizeof(*out));
    out->surface = wl_compositor_create_surface(compositor);
    if (!out->surface)
        return 0;
    out->layer = zwlr_layer_shell_v1_get_layer_surface(
        shell, out->surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_TOP, scope);
    if (!out->layer)
        return 0;
    zwlr_layer_surface_v1_add_listener(out->layer, &layer_listener, &out->events);
    if (width == 0 && height == 0) {
        zwlr_layer_surface_v1_set_size(out->layer, 0, 0);
        zwlr_layer_surface_v1_set_anchor(out->layer,
            ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM
            | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    } else {
        zwlr_layer_surface_v1_set_size(out->layer, width, height);
        zwlr_layer_surface_v1_set_anchor(out->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
                                                      | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
    }
    wl_surface_commit(out->surface);
    if (wl_display_roundtrip(connection->display) < 0 || !out->events.configure)
        return 0;

    zwlr_layer_surface_v1_ack_configure(out->layer, out->events.serial);
    out->buffer_width = out->events.width ? out->events.width : (width ? width : 1280);
    out->buffer_height = out->events.height ? out->events.height : (height ? height : 720);
    out->buffer = make_buffer(shm, out->buffer_width, out->buffer_height, argb);
    if (!out->buffer)
        return 0;
    wl_surface_attach(out->surface, out->buffer, 0, 0);
    wl_surface_damage(out->surface, 0, 0, (int)out->buffer_width, (int)out->buffer_height);
    wl_surface_commit(out->surface);
    return wl_display_roundtrip(connection->display) >= 0;
}

static void unmap_layer(struct client_connection *connection, struct test_layer *layer)
{
    if (!layer->surface)
        return;
    wl_surface_attach(layer->surface, NULL, 0, 0);
    wl_surface_commit(layer->surface);
    wl_display_roundtrip(connection->display);
}

static void destroy_layer(struct client_connection *connection, struct test_layer *layer)
{
    if (layer->layer)
        zwlr_layer_surface_v1_destroy(layer->layer);
    if (layer->surface)
        wl_surface_destroy(layer->surface);
    if (layer->buffer)
        wl_buffer_destroy(layer->buffer);
    memset(layer, 0, sizeof(*layer));
    if (connection->display)
        wl_display_roundtrip(connection->display);
}

static int read_state(struct launchpad_visibility_state *state)
{
    memset(state, 0, sizeof(*state));
    return invoke_on_server_thread(launchpad_visibility_read, state) ? 0 : 1;
}

static int check_window(struct launchpad_visibility_state *state, int index,
                        int hidden, int visible, int output, const char *step)
{
    if (index < 0 || index >= LAUNCHPAD_MAX_WINDOWS)
        return 0;
    const struct launchpad_window_state *window = &state->windows[index];
    if (!TEST_CHECK(window->exists)
        || !TEST_CHECK(window->hidden == hidden)
        || !TEST_CHECK(window->visible == visible)
        || !TEST_CHECK(window->output == output)) {
        TEST_ERROR("%s: window[%d] exists=%d hidden=%d (want %d) visible=%d (want %d) output=%d (want %d)\n",
                   step, index, window->exists, window->hidden, hidden,
                   window->visible, visible, window->output, output);
        return 0;
    }
    return 1;
}

int protocol_test_run(const char *socketName)
{
    struct client_connection connection;
    if (!client_connect(&connection, socketName)) {
        TEST_ERROR("client connection failed\n");
        return 1;
    }

    struct wl_compositor *compositor = client_bind(
        &connection, "wl_compositor", &wl_compositor_interface, 4);
    struct wl_shm *shm = client_bind(&connection, "wl_shm", &wl_shm_interface, 1);
    struct zwlr_layer_shell_v1 *shell = client_bind(
        &connection, "zwlr_layer_shell_v1", &zwlr_layer_shell_v1_interface, 5);
    if (!compositor || !shm || !shell) {
        TEST_ERROR("missing wl_compositor/wl_shm/zwlr_layer_shell_v1\n");
        return 1;
    }

    struct test_layer panel = {0};
    if (!map_layer(&connection, compositor, shm, shell, "test-panel", 240, 48, 0xff203040,
                   &panel)) {
        TEST_ERROR("failed to map panel layer surface\n");
        return 1;
    }

    struct xdg_toplevel_client windows[2];
    if (!xdg_toplevel_client_create_with_solid_buffer(&connection, &windows[0], 320, 240,
                                                      0xff406080)
        || !xdg_toplevel_client_create_with_solid_buffer(&connection, &windows[1], 320, 240,
                                                         0xff806040)) {
        TEST_ERROR("failed to map xdg toplevel windows\n");
        return 1;
    }

    struct launchpad_move_request move = { .window_index = 1, .output_index = 1 };
    if (!invoke_on_server_thread(launchpad_move_window, &move)) {
        TEST_ERROR("could not move window to second output\n");
        return 1;
    }
    if (wl_display_roundtrip(connection.display) < 0) {
        TEST_ERROR("roundtrip after move failed\n");
        return 1;
    }

    struct launchpad_visibility_state state;
    if (read_state(&state)) {
        TEST_ERROR("could not read initial state\n");
        return 1;
    }
    if (!TEST_CHECK(state.output_count == 2)
        || !TEST_CHECK(state.workspace_opacity_percent == 100)
        || !TEST_CHECK(state.panel_exists && !state.panel_hidden && state.panel_visible)
        || !TEST_CHECK(state.window_count == 2)
        || !check_window(&state, 0, 0, 1, 0, "initial")
        || !check_window(&state, 1, 0, 1, 1, "initial")) {
        TEST_ERROR("initial state mismatch: outputs=%d opacity=%d panel=%d/%d/%d windows=%d\n",
                   state.output_count, state.workspace_opacity_percent,
                   state.panel_exists, state.panel_hidden, state.panel_visible,
                   state.window_count);
        return 1;
    }

    struct test_layer launchpad = {0};
    if (!map_layer(&connection, compositor, shm, shell, "dde-shell/launchpad", 0, 0,
                   0x80000000, &launchpad)) {
        TEST_ERROR("failed to map launchpad layer surface\n");
        return 1;
    }
    if (wl_display_roundtrip(connection.display) < 0) {
        TEST_ERROR("roundtrip after launchpad map failed\n");
        return 1;
    }

    if (read_state(&state)) {
        TEST_ERROR("could not read mapped state\n");
        return 1;
    }
    if (!TEST_CHECK(state.launchpad_exists && state.launchpad_visible
                    && state.launchpad_cover_enabled)
        || !TEST_CHECK(state.workspace_opacity_percent == 100)
        || !TEST_CHECK(state.panel_exists && !state.panel_hidden && state.panel_visible)
        || !check_window(&state, 0, 1, 0, 0, "mapped-primary")
        || !check_window(&state, 1, 0, 1, 1, "mapped-secondary")) {
        TEST_ERROR("mapped state mismatch: launchpad=%d/%d/%d opacity=%d panelHidden=%d "
                   "win0=%d/%d/%d win1=%d/%d/%d\n",
                   state.launchpad_exists, state.launchpad_visible,
                   state.launchpad_cover_enabled, state.workspace_opacity_percent,
                   state.panel_hidden,
                   state.windows[0].hidden, state.windows[0].visible, state.windows[0].output,
                   state.windows[1].hidden, state.windows[1].visible, state.windows[1].output);
        return 1;
    }

    // A workspace window mapped after the launchpad cover is already active is
    // hidden on the covered output as well.
    struct xdg_toplevel_client late_window;
    if (!xdg_toplevel_client_create_with_solid_buffer(&connection, &late_window, 200, 150,
                                                      0xff305070)
        || wl_display_roundtrip(connection.display) < 0) {
        TEST_ERROR("failed to map late window\n");
        return 1;
    }
    if (read_state(&state)) {
        TEST_ERROR("could not read late-window state\n");
        return 1;
    }
    if (!TEST_CHECK(state.window_count == 3)
        || !check_window(&state, 2, 1, 0, 0, "late-window")) {
        TEST_ERROR("late-window state mismatch: count=%d win2=%d/%d/%d\n",
                   state.window_count, state.windows[2].exists,
                   state.windows[2].hidden, state.windows[2].output);
        return 1;
    }
    xdg_toplevel_client_destroy(&late_window);
    if (wl_display_roundtrip(connection.display) < 0) {
        TEST_ERROR("roundtrip after late window destroy failed\n");
        return 1;
    }

    // Lock screen keeps its own workspace hiding; hiding layer surfaces releases
    // the launchpad presentation while locked, and unlocking restores it when
    // the still-mapped launchpad surface comes back.
    if (!invoke_on_server_thread(launchpad_lock_enter, NULL)) {
        TEST_ERROR("could not enter lock screen\n");
        return 1;
    }
    if (read_state(&state)) {
        TEST_ERROR("could not read lock state\n");
        return 1;
    }
    if (!TEST_CHECK(state.workspace_opacity_percent == 0)
        || !TEST_CHECK(state.panel_exists && !state.panel_hidden)
        || !TEST_CHECK(state.windows[0].hidden == 0 && state.windows[0].output == 0)
        || !TEST_CHECK(state.windows[1].hidden == 0 && state.windows[1].output == 1)) {
        TEST_ERROR("lock state mismatch: opacity=%d win0=%d/%d/%d win1=%d/%d/%d\n",
                   state.workspace_opacity_percent,
                   state.windows[0].hidden, state.windows[0].visible, state.windows[0].output,
                   state.windows[1].hidden, state.windows[1].visible, state.windows[1].output);
        return 1;
    }
    if (!invoke_on_server_thread(launchpad_lock_leave, NULL)) {
        TEST_ERROR("could not leave lock screen\n");
        return 1;
    }
    if (read_state(&state)) {
        TEST_ERROR("could not read unlocked state\n");
        return 1;
    }
    if (!TEST_CHECK(state.workspace_opacity_percent == 100)
        || !TEST_CHECK(state.panel_exists && !state.panel_hidden && state.panel_visible)
        || !check_window(&state, 0, 1, 0, 0, "unlocked")
        || !check_window(&state, 1, 0, 1, 1, "unlocked")) {
        TEST_ERROR("unlock state mismatch: opacity=%d win0=%d/%d/%d win1=%d/%d/%d\n",
                   state.workspace_opacity_percent,
                   state.windows[0].hidden, state.windows[0].visible, state.windows[0].output,
                   state.windows[1].hidden, state.windows[1].visible, state.windows[1].output);
        return 1;
    }

    // Hiding the launchpad surface without destroying it releases the hidden
    // workspace windows; mapping it again hides them again.
    unmap_layer(&connection, &launchpad);
    if (read_state(&state)) {
        TEST_ERROR("could not read unmapped state\n");
        return 1;
    }
    if (!TEST_CHECK(state.workspace_opacity_percent == 100)
        || !check_window(&state, 0, 0, 1, 0, "unmapped")
        || !check_window(&state, 1, 0, 1, 1, "unmapped")) {
        TEST_ERROR("unmapped state mismatch: win0=%d/%d/%d win1=%d/%d/%d\n",
                   state.windows[0].hidden, state.windows[0].visible, state.windows[0].output,
                   state.windows[1].hidden, state.windows[1].visible, state.windows[1].output);
        return 1;
    }

    destroy_layer(&connection, &launchpad);

    // A newly mapped launchpad cover must hide the primary-output window again,
    // and destroying it while mapped must release the hidden flags.
    struct test_layer launchpad2 = {0};
    if (!map_layer(&connection, compositor, shm, shell, "dde-shell/launchpad", 0, 0,
                   0x80000000, &launchpad2)) {
        TEST_ERROR("failed to remap launchpad layer surface\n");
        return 1;
    }
    if (read_state(&state)) {
        TEST_ERROR("could not read remapped state\n");
        return 1;
    }
    if (!TEST_CHECK(state.launchpad_exists && state.launchpad_cover_enabled)
        || !check_window(&state, 0, 1, 0, 0, "remapped")
        || !check_window(&state, 1, 0, 1, 1, "remapped")) {
        TEST_ERROR("remapped state mismatch: launchpad=%d/%d/%d win0=%d/%d/%d win1=%d/%d/%d\n",
                   state.launchpad_exists, state.launchpad_visible,
                   state.launchpad_cover_enabled,
                   state.windows[0].hidden, state.windows[0].visible, state.windows[0].output,
                   state.windows[1].hidden, state.windows[1].visible, state.windows[1].output);
        return 1;
    }

    destroy_layer(&connection, &launchpad2);
    if (read_state(&state)) {
        TEST_ERROR("could not read destroyed state\n");
        return 1;
    }
    if (!TEST_CHECK(state.workspace_opacity_percent == 100)
        || !check_window(&state, 0, 0, 1, 0, "destroyed")
        || !check_window(&state, 1, 0, 1, 1, "destroyed")) {
        TEST_ERROR("destroyed state mismatch: win0=%d/%d/%d win1=%d/%d/%d\n",
                   state.windows[0].hidden, state.windows[0].visible, state.windows[0].output,
                   state.windows[1].hidden, state.windows[1].visible, state.windows[1].output);
        return 1;
    }

    destroy_layer(&connection, &panel);
    for (int i = 0; i < 2; ++i)
        xdg_toplevel_client_destroy(&windows[i]);
    client_disconnect(&connection);
    TEST_LOG("launchpad workspace visibility checks passed\n");
    return 0;
}
